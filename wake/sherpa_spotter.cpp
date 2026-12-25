// SPDX-License-Identifier: GPL-3.0-or-later
#include "sherpa_spotter.hpp"

#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <sys/stat.h>

#include "third_party/sherpa_c_api.h"

namespace wake {
namespace {

constexpr char kDefaultModelDir[] = "/usr/local/share/thinksmart-wakeword/sherpa-kws";
constexpr char kEncoderFile[] = "encoder-epoch-12-avg-2-chunk-16-left-64.onnx";
constexpr char kDecoderFile[] = "decoder-epoch-12-avg-2-chunk-16-left-64.onnx";
constexpr char kJoinerFile[] = "joiner-epoch-12-avg-2-chunk-16-left-64.onnx";
constexpr char kTokensFile[] = "tokens.txt";

struct SherpaApi {
    void *handle = nullptr;
    const SherpaOnnxKeywordSpotter *(*createKws)(const SherpaOnnxKeywordSpotterConfig *) = nullptr;
    void (*destroyKws)(const SherpaOnnxKeywordSpotter *) = nullptr;
    const SherpaOnnxOnlineStream *(*createStream)(const SherpaOnnxKeywordSpotter *) = nullptr;
    void (*destroyStream)(const SherpaOnnxOnlineStream *) = nullptr;
    void (*acceptWaveform)(const SherpaOnnxOnlineStream *, int32_t, const float *, int32_t) = nullptr;
    void (*inputFinished)(const SherpaOnnxOnlineStream *) = nullptr;
    int32_t (*isReady)(const SherpaOnnxKeywordSpotter *, const SherpaOnnxOnlineStream *) = nullptr;
    void (*decode)(const SherpaOnnxKeywordSpotter *, const SherpaOnnxOnlineStream *) = nullptr;
    void (*reset)(const SherpaOnnxKeywordSpotter *, const SherpaOnnxOnlineStream *) = nullptr;
    const SherpaOnnxKeywordResult *(*getResult)(const SherpaOnnxKeywordSpotter *,
                                                const SherpaOnnxOnlineStream *) = nullptr;
    void (*destroyResult)(const SherpaOnnxKeywordResult *) = nullptr;
    std::string error;

    bool ok() const {
        return handle && createKws && destroyKws && createStream && destroyStream &&
               acceptWaveform && inputFinished && isReady && decode && reset && getResult &&
               destroyResult;
    }
};

template <typename Fn>
bool loadSymbol(void *handle, const char *name, Fn &out, std::string &error) {
    void *sym = dlsym(handle, name);
    if (!sym) {
        error = std::string("missing sherpa symbol: ") + name;
        return false;
    }
    std::memcpy(&out, &sym, sizeof(out));
    return true;
}

const SherpaApi &loadSherpaApi() {
    static std::mutex mu;
    static SherpaApi api;
    static bool attempted = false;
    std::lock_guard<std::mutex> lock(mu);
    if (attempted && api.ok()) return api;
    attempted = true;
    api.error.clear();

    std::vector<std::string> candidates;
    if (const char *env = std::getenv("THINKSMART_SHERPA_LIB"); env && *env)
        candidates.emplace_back(env);
    candidates.emplace_back("/usr/local/lib/libsherpa-onnx-c-api.so");
    candidates.emplace_back("libsherpa-onnx-c-api.so");

    void *handle = nullptr;
    std::string lastErr;
    for (const auto &path : candidates) {
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (handle) break;
        const char *err = dlerror();
        if (err) lastErr = err;
    }
    if (!handle) {
        api.error = lastErr.empty() ? "cannot load libsherpa-onnx-c-api.so" : lastErr;
        return api;
    }

    SherpaApi loaded;
    loaded.handle = handle;
    std::string symErr;
    bool allOk =
        loadSymbol(handle, "SherpaOnnxCreateKeywordSpotter", loaded.createKws, symErr) &&
        loadSymbol(handle, "SherpaOnnxDestroyKeywordSpotter", loaded.destroyKws, symErr) &&
        loadSymbol(handle, "SherpaOnnxCreateKeywordStream", loaded.createStream, symErr) &&
        loadSymbol(handle, "SherpaOnnxDestroyOnlineStream", loaded.destroyStream, symErr) &&
        loadSymbol(handle, "SherpaOnnxOnlineStreamAcceptWaveform", loaded.acceptWaveform, symErr) &&
        loadSymbol(handle, "SherpaOnnxOnlineStreamInputFinished", loaded.inputFinished, symErr) &&
        loadSymbol(handle, "SherpaOnnxIsKeywordStreamReady", loaded.isReady, symErr) &&
        loadSymbol(handle, "SherpaOnnxDecodeKeywordStream", loaded.decode, symErr) &&
        loadSymbol(handle, "SherpaOnnxResetKeywordStream", loaded.reset, symErr) &&
        loadSymbol(handle, "SherpaOnnxGetKeywordResult", loaded.getResult, symErr) &&
        loadSymbol(handle, "SherpaOnnxDestroyKeywordResult", loaded.destroyResult, symErr);
    if (!allOk) {
        dlclose(handle);
        api.error = symErr;
        return api;
    }
    api = loaded;
    return api;
}

bool fileReadable(const std::string &path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

bool modelFilesExist(const std::string &dir, std::string *missing = nullptr) {
    const char *files[] = {kEncoderFile, kDecoderFile, kJoinerFile, kTokensFile};
    for (const char *name : files) {
        const std::string path = dir + "/" + name;
        if (!fileReadable(path)) {
            if (missing) *missing = std::string("missing Sherpa KWS model file: ") + path;
            return false;
        }
    }
    return true;
}

}  // namespace

std::string defaultSherpaModelDir() {
    if (const char *env = std::getenv("THINKSMART_SHERPA_MODEL_DIR"); env && *env)
        return env;
    return kDefaultModelDir;
}

bool sherpaAvailable(std::string *reason) {
    std::string missing;
    if (!modelFilesExist(defaultSherpaModelDir(), &missing)) {
        if (reason) *reason = missing;
        return false;
    }
    const SherpaApi &api = loadSherpaApi();
    if (!api.ok()) {
        if (reason) *reason = api.error;
        return false;
    }
    return true;
}

SherpaSpotter::SherpaSpotter(std::string modelDir, double keywordsScore, double keywordsThreshold,
                             std::string keyword, std::string keywordTokens, int numThreads)
    : keyword_(std::move(keyword)) {
    if (keyword_.empty()) {
        error_ = "keyword id must not be empty";
        return;
    }
    if (keywordTokens.empty()) {
        error_ = "keyword tokens must not be empty";
        return;
    }
    keywordsBuf_ = keywordTokens + " @" + keyword_ + "\n";
    if (modelDir.empty()) modelDir = defaultSherpaModelDir();
    if (!modelFilesExist(modelDir, &error_)) return;

    const SherpaApi &api = loadSherpaApi();
    if (!api.ok()) {
        error_ = api.error.empty() ? "Sherpa runtime unavailable" : api.error;
        return;
    }

    const std::string encoder = modelDir + "/" + kEncoderFile;
    const std::string decoder = modelDir + "/" + kDecoderFile;
    const std::string joiner = modelDir + "/" + kJoinerFile;
    const std::string tokens = modelDir + "/" + kTokensFile;

    SherpaOnnxKeywordSpotterConfig cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.feat_config.sample_rate = static_cast<int32_t>(kSampleRate);
    cfg.feat_config.feature_dim = 80;
    cfg.model_config.transducer.encoder = encoder.c_str();
    cfg.model_config.transducer.decoder = decoder.c_str();
    cfg.model_config.transducer.joiner = joiner.c_str();
    cfg.model_config.tokens = tokens.c_str();
    cfg.model_config.num_threads = numThreads > 0 ? numThreads : 2;
    cfg.model_config.provider = "cpu";
    cfg.model_config.debug = 0;
    cfg.max_active_paths = 8;
    cfg.num_trailing_blanks = 1;
    cfg.keywords_score = static_cast<float>(keywordsScore);
    cfg.keywords_threshold = static_cast<float>(keywordsThreshold);
    cfg.keywords_buf = keywordsBuf_.c_str();
    cfg.keywords_buf_size = static_cast<int32_t>(keywordsBuf_.size());

    kws_ = api.createKws(&cfg);
    if (!kws_) {
        error_ = "SherpaOnnxCreateKeywordSpotter failed";
        return;
    }
    stream_ = api.createStream(kws_);
    if (!stream_) {
        api.destroyKws(kws_);
        kws_ = nullptr;
        error_ = "SherpaOnnxCreateKeywordStream failed";
        return;
    }
}

SherpaSpotter::~SherpaSpotter() {
    const SherpaApi &api = loadSherpaApi();
    if (api.ok()) {
        if (stream_) api.destroyStream(stream_);
        if (kws_) api.destroyKws(kws_);
    }
    stream_ = nullptr;
    kws_ = nullptr;
}

void SherpaSpotter::reset() {
    hits_.clear();
    lastAnchor_ = 0;
    if (!kws_) return;
    const SherpaApi &api = loadSherpaApi();
    if (!api.ok()) return;
    if (stream_) {
        api.destroyStream(stream_);
        stream_ = nullptr;
    }
    stream_ = api.createStream(kws_);
    if (!stream_) error_ = "SherpaOnnxCreateKeywordStream failed on reset";
}

void SherpaSpotter::drainStream(SampleIndex anchor) {
    const SherpaApi &api = loadSherpaApi();
    if (!api.ok()) return;
    while (api.isReady(kws_, stream_)) {
        api.decode(kws_, stream_);
        const SherpaOnnxKeywordResult *r = api.getResult(kws_, stream_);
        if (r) {
            if (r->keyword && r->keyword[0] != '\0') {
                KeywordHit hit;
                hit.hit = true;
                hit.keyword = keyword_;
                // SherpaOnnxKeywordResult only reports matched keyword text without a confidence score.
                hit.score = 0.0;
                hit.hasScore = false;
                hit.anchor = anchor;
                hit.offsetMs = 0;
                hits_.push_back(std::move(hit));
                api.reset(kws_, stream_);
            }
            api.destroyResult(r);
        }
    }
}

void SherpaSpotter::feed(const GatedBlock &block) {
    if (!available() || block.pcm.empty()) return;
    const SherpaApi &api = loadSherpaApi();
    if (!api.ok()) return;

    scratch_.resize(block.pcm.size());
    constexpr float kScale = 1.0f / 32768.0f;
    for (size_t i = 0; i < block.pcm.size(); ++i)
        scratch_[i] = static_cast<float>(block.pcm[i]) * kScale;

    lastAnchor_ = block.range.end;
    api.acceptWaveform(stream_, static_cast<int32_t>(kSampleRate), scratch_.data(),
                       static_cast<int32_t>(scratch_.size()));
    drainStream(lastAnchor_);
}

void SherpaSpotter::flush() {
    if (!available() || lastAnchor_ == 0) return;
    const SherpaApi &api = loadSherpaApi();
    if (!api.ok()) return;

    // Zipformer chunk_16 + num_trailing_blanks=1 buffers the final frames
    // until enough trailing silence arrives or inputFinished() flushes the stream.
    static constexpr size_t kTailPadSamples = 6400;  // 400 ms @ 16 kHz
    scratch_.assign(kTailPadSamples, 0.0f);
    api.acceptWaveform(stream_, static_cast<int32_t>(kSampleRate), scratch_.data(),
                       static_cast<int32_t>(scratch_.size()));
    api.inputFinished(stream_);
    drainStream(lastAnchor_);
}

KeywordHit SherpaSpotter::poll() {
    if (hits_.empty()) return {};
    KeywordHit hit = std::move(hits_.front());
    hits_.pop_front();
    return hit;
}

}  // namespace wake

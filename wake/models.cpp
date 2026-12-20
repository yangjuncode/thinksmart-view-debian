// SPDX-License-Identifier: GPL-3.0-or-later
#include "models.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

#include <ncnn/mat.h>
#include <ncnn/net.h>

namespace wake {
namespace {

constexpr int64_t kFrameShiftMs = 10;
constexpr int64_t kMinKeywordMs = 400;
constexpr int64_t kMaxKeywordMs = 1350;
constexpr size_t kCampDimensions = 192;
constexpr size_t kCacheFrames = 126;
constexpr size_t kCacheChannels = 48;

std::string joinPath(const std::string &dir, const std::string &name, const char *suffix) {
    if (dir.empty()) return name + suffix;
    if (dir.back() == '/') return dir + name + suffix;
    return dir + "/" + name + suffix;
}

bool load(ncnn::Net &net, const std::string &dir, const std::string &name, bool fp16, std::string *error) {
    const std::string param = joinPath(dir, name, ".param");
    const std::string model = joinPath(dir, name, ".bin");
    net.opt.num_threads = 1;
    net.opt.use_vulkan_compute = false;
    net.opt.use_fp16_packed = false;
    net.opt.use_fp16_arithmetic = false;
    net.opt.use_fp16_storage = fp16;
    net.opt.use_bf16_storage = false;
    net.opt.use_int8_inference = false;
    net.opt.use_int8_packed = false;
    net.opt.use_int8_storage = false;
    net.opt.use_int8_arithmetic = false;
    if (net.load_param(param.c_str()) != 0) {
        if (error) *error = "cannot load " + param;
        return false;
    }
    if (net.load_model(model.c_str()) != 0) {
        if (error) *error = "cannot load " + model;
        return false;
    }
    return true;
}

bool finite(const std::vector<float> &values) {
    for (float value : values)
        if (!std::isfinite(value)) return false;
    return true;
}

bool readMat(const ncnn::Mat &mat, std::vector<float> &out) {
    if (mat.empty() || (mat.dims != 1 && mat.dims != 2)) return false;
    if (mat.elempack != 1 || mat.elemsize != sizeof(float)) return false;
    if (mat.w <= 0 || mat.h <= 0) return false;
    out.resize(static_cast<size_t>(mat.w) * static_cast<size_t>(mat.h));
    std::memcpy(out.data(), mat.data, out.size() * sizeof(float));
    return finite(out);
}

}  // namespace

struct Mdtc::Impl {
    ncnn::Net net;
    ncnn::Mat hidden;
};

Mdtc::Mdtc(const std::string &dir, bool fp16) : impl_(new Impl) {
    std::string error;
    if (!load(impl_->net, dir, "kws", fp16, &error)) {
        error_ = error;
        return;
    }
    impl_->hidden.create(static_cast<int>(kCacheFrames), static_cast<int>(kCacheChannels), sizeof(float));
    if (impl_->hidden.empty()) {
        error_ = "cannot allocate the MDTC state";
        return;
    }
    impl_->hidden.fill(0.0f);
    ready_ = true;
}

Mdtc::~Mdtc() = default;

bool Mdtc::available() const { return ready_; }

std::string Mdtc::lastError() const { return error_; }

void Mdtc::reset() {
    if (!impl_ || impl_->hidden.empty()) return;
    impl_->hidden.fill(0.0f);
}

std::vector<float> Mdtc::infer(const std::vector<Feature> &features) {
    std::vector<float> scores;
    if (!ready_ || features.empty()) return scores;
    if (features.size() > static_cast<size_t>(std::numeric_limits<int>::max())) return scores;

    const int frames = static_cast<int>(features.size());
    ncnn::Mat in0(frames, 80, sizeof(float));
    if (in0.empty() || impl_->hidden.empty()) {
        error_ = "cannot allocate the model input";
        return scores;
    }
    for (int m = 0; m < 80; ++m)
        for (int t = 0; t < frames; ++t)
            in0.row(m)[t] = features[static_cast<size_t>(t)][static_cast<size_t>(m)];

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in0) != 0 || ex.input("in1", impl_->hidden) != 0) {
        error_ = "model input refused";
        return scores;
    }
    ncnn::Mat out0, out1;
    if (ex.extract("out0", out0) != 0 || ex.extract("out1", out1) != 0) {
        error_ = "model extraction failed";
        return scores;
    }
    std::vector<float> result;
    if (!readMat(out0, result) || result.size() != features.size()) {
        error_ = "unexpected score shape";
        return scores;
    }
    if (out1.dims != 2 || out1.w != static_cast<int>(kCacheFrames) || out1.h != static_cast<int>(kCacheChannels) ||
        out1.elempack != 1 || out1.elemsize != sizeof(float)) {
        error_ = "unexpected state shape";
        return scores;
    }
    const float *state = static_cast<const float *>(out1.data);
    for (size_t i = 0; i < kCacheChannels * kCacheFrames; ++i)
        if (!std::isfinite(state[i])) {
            error_ = "non-finite model state";
            return scores;
        }
    impl_->hidden = std::move(out1);
    scores = std::move(result);
    return scores;
}

std::vector<float> Mdtc::cache() const {
    std::vector<float> out;
    if (!impl_ || impl_->hidden.empty()) return out;
    out.resize(kCacheChannels * kCacheFrames);
    std::memcpy(out.data(), impl_->hidden.data, out.size() * sizeof(float));
    if (!finite(out)) out.clear();
    return out;
}

struct CampPlus::Impl {
    ncnn::Net net;
};

CampPlus::CampPlus(const std::string &dir, bool fp16, const std::string &version) : impl_(new Impl), version_(version) {
    std::string error;
    if (!load(impl_->net, dir, "campplus", fp16, &error)) {
        error_ = error;
        return;
    }
    ready_ = true;
}

CampPlus::~CampPlus() = default;

bool CampPlus::available() const { return ready_; }

std::string CampPlus::lastError() const { return error_; }

std::string CampPlus::version() const { return version_; }

uint32_t CampPlus::featureVersion() const { return 1; }

size_t CampPlus::dimensions() const { return kCampDimensions; }

std::vector<float> CampPlus::infer(const std::vector<Feature> &features) {
    if (!ready_ || features.empty()) return {};
    if (features.size() > static_cast<size_t>(std::numeric_limits<int>::max())) return {};

    const int frames = static_cast<int>(features.size());
    ncnn::Mat in0(80, frames, sizeof(float));
    if (in0.empty()) {
        error_ = "cannot allocate the model input";
        return {};
    }
    for (int t = 0; t < frames; ++t)
        for (int m = 0; m < 80; ++m) in0.row(t)[m] = features[static_cast<size_t>(t)][static_cast<size_t>(m)];

    ncnn::Extractor ex = impl_->net.create_extractor();
    if (ex.input("in0", in0) != 0) {
        error_ = "model input refused";
        return {};
    }
    ncnn::Mat out0;
    if (ex.extract("out0", out0) != 0) {
        error_ = "model extraction failed";
        return {};
    }
    std::vector<float> result;
    if (!readMat(out0, result) || result.size() != kCampDimensions) {
        error_ = "unexpected embedding shape";
        return {};
    }
    return result;
}

bool CampPlus::embed(const PcmBuffer &keyword, std::vector<float> &out, std::string *error) {
    out.clear();
    if (!ready_) {
        if (error) *error = error_.empty() ? "model unavailable" : error_;
        return false;
    }
    const int64_t samples = static_cast<int64_t>(keyword.size());
    if (samples < ms(kMinKeywordMs) || samples > ms(kMaxKeywordMs)) {
        error_ = "keyword length out of range";
        if (error) *error = error_;
        return false;
    }

    Fbank fbank;
    std::vector<Feature> features = fbank.feed(keyword.data(), keyword.size());
    if (features.size() < 2) {
        error_ = "not enough frames";
        if (error) *error = error_;
        return false;
    }

    std::array<double, 80> mean{};
    for (const Feature &feature : features)
        for (size_t m = 0; m < 80; ++m) mean[m] += static_cast<double>(feature[m]);
    for (size_t m = 0; m < 80; ++m) mean[m] /= static_cast<double>(features.size());
    for (Feature &feature : features)
        for (size_t m = 0; m < 80; ++m) feature[m] -= static_cast<float>(mean[m]);

    std::vector<float> vector = infer(features);
    if (vector.empty()) {
        if (error) *error = error_.empty() ? "model inference failed" : error_;
        return false;
    }

    double norm = 0.0;
    for (float value : vector) norm += static_cast<double>(value) * value;
    norm = std::sqrt(norm);
    if (!(norm > 0.0)) {
        if (error) *error = "empty embedding";
        return false;
    }
    for (float &value : vector) value = static_cast<float>(static_cast<double>(value) / norm);
    if (!finite(vector)) {
        if (error) *error = "non-finite embedding";
        return false;
    }
    out = std::move(vector);
    return true;
}

WakeSpotter::WakeSpotter(const std::string &dir, double threshold, int64_t confirmMs, int64_t offsetMs,
                         bool fp16, const std::string &keyword, const std::string &version)
    : mdtc_(new Mdtc(dir, fp16)), threshold_(threshold), offsetMs_(offsetMs), keyword_(keyword),
      version_(version) {
    confirmFrames_ = std::max<int64_t>(1, (confirmMs + kFrameShiftMs - 1) / kFrameShiftMs);
    if (!mdtc_->available()) error_ = mdtc_->lastError();
}

WakeSpotter::~WakeSpotter() = default;

bool WakeSpotter::available() const { return !failed_ && mdtc_ && mdtc_->available(); }

std::string WakeSpotter::lastError() const {
    if (!error_.empty()) return error_;
    return mdtc_ ? mdtc_->lastError() : std::string();
}

std::vector<std::string> WakeSpotter::keywords() const { return {keyword_}; }

std::string WakeSpotter::version() const { return version_; }

void WakeSpotter::clearQueues() {
    pending_.clear();
    hits_.clear();
    consecutive_ = 0;
    peak_ = 0.0;
    firstEnd_ = 0;
    latched_ = false;
    streaming_ = false;
}

void WakeSpotter::markUnavailable() {
    failed_ = true;
    error_ = mdtc_ ? mdtc_->lastError() : std::string("model unavailable");
    if (error_.empty()) error_ = "model inference failed";
    fbank_.reset();
    clearQueues();
    baseFrame_ = 0;
    if (mdtc_) mdtc_->reset();
}

void WakeSpotter::reset() {
    fbank_.reset();
    if (mdtc_) mdtc_->reset();
    clearQueues();
    baseFrame_ = 0;
}

void WakeSpotter::feed(const GatedBlock &block) {
    if (!available()) return;
    if (block.pcm.size() != block.range.length()) {
        fbank_.reset();
        mdtc_->reset();
        clearQueues();
        baseFrame_ = 0;
        return;
    }
    if (!streaming_ || block.range.start != expected_) {
        fbank_.reset();
        mdtc_->reset();
        clearQueues();
        streamStart_ = block.range.start;
        baseFrame_ = 0;
        streaming_ = true;
    }
    expected_ = block.range.end;
    std::vector<Feature> frames = fbank_.feed(block.pcm.data(), block.pcm.size());
    pending_.insert(pending_.end(), std::make_move_iterator(frames.begin()),
                    std::make_move_iterator(frames.end()));
    drain();
}

void WakeSpotter::drain() {
    while (pending_.size() >= 2) {
        std::vector<float> scores = mdtc_->infer({pending_[0], pending_[1]});
        pending_.erase(pending_.begin(), pending_.begin() + 2);
        if (scores.size() != 2) {
            markUnavailable();
            return;
        }
        for (size_t i = 0; i < 2; ++i) {
            const uint64_t frame = baseFrame_ + static_cast<uint64_t>(i);
            const SampleIndex end = streamStart_ + static_cast<SampleIndex>(400 + 160 * frame);
            const double score = static_cast<double>(scores[i]);
            if (!std::isfinite(score)) continue;
            if (score >= threshold_) {
                if (consecutive_ == 0) {
                    firstEnd_ = end;
                    peak_ = score;
                }
                ++consecutive_;
                peak_ = std::max(peak_, score);
                if (!latched_ && consecutive_ >= static_cast<size_t>(confirmFrames_)) {
                    KeywordHit hit;
                    hit.hit = true;
                    hit.keyword = keyword_;
                    hit.score = peak_;
                    hit.anchor = firstEnd_;
                    hit.offsetMs = offsetMs_;
                    hits_.push_back(hit);
                    latched_ = true;
                }
            } else {
                if (consecutive_ > 0 && !latched_) {
                    ++stats_.shortRuns;
                    if (consecutive_ == 3) ++stats_.threeFrameRuns;
                }
                consecutive_ = 0;
                peak_ = 0.0;
                latched_ = false;
            }
        }
        baseFrame_ += 2;
    }
}

KeywordHit WakeSpotter::poll() {
    if (hits_.empty()) return KeywordHit{};
    KeywordHit hit = hits_.front();
    hits_.pop_front();
    return hit;
}

}  // namespace wake

// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyword_store.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>

#include <glib.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wake {
namespace {

constexpr char kMagic[] = "TSWK0001";
constexpr size_t kMagicSize = 8;
constexpr size_t kProbeSize = 12;
constexpr size_t kDigestSize = 32;
constexpr size_t kWeightsSize = 231312;
constexpr size_t kOverhead = kMagicSize + kProbeSize + kWeightsSize + kDigestSize;
constexpr float kWeightBound = 1000.0f;
constexpr char kBuiltinParamSha[] = "90286615241a44f271b4ef9663a9b1d5a702ef004179641c8b3f2a70eb3cc46d";
constexpr char kBuiltinWeightSha[] = "dd93ee4b0987680de7519ff76deff8554715b3ac1bcf73840b909eb03b264575";
constexpr char kPackageFile[] = "word.tswake";
constexpr char kParamFile[] = "kws.param";
constexpr char kWeightsFile[] = "kws.bin";

constexpr uint32_t kTags[] = {
    0,     3889,  4082,  6435,  8788,  8981,  11334, 13687, 13880, 16233, 18586, 18779,
    21132, 23485, 23678, 26031, 28384, 28577, 30930, 33283, 33476, 35829, 38182, 38375,
    40728, 43081, 43274, 45627, 47980, 48173, 50526, 52879, 53072, 55425, 57778,
};

bool fail(std::string *error, const std::string &reason) {
    if (error) *error = reason;
    return false;
}

std::string sha256Hex(const uint8_t *data, size_t size) {
    std::unique_ptr<GChecksum, decltype(&g_checksum_free)> sum(g_checksum_new(G_CHECKSUM_SHA256), g_checksum_free);
    g_checksum_update(sum.get(), data, static_cast<gssize>(size));
    return g_checksum_get_string(sum.get());
}

bool digestMatches(const uint8_t *body, size_t size, const uint8_t *trailing) {
    std::unique_ptr<GChecksum, decltype(&g_checksum_free)> sum(g_checksum_new(G_CHECKSUM_SHA256), g_checksum_free);
    g_checksum_update(sum.get(), body, static_cast<gssize>(size));
    uint8_t digest[kDigestSize];
    gsize length = kDigestSize;
    g_checksum_get_digest(sum.get(), digest, &length);
    return length == kDigestSize && std::memcmp(digest, trailing, kDigestSize) == 0;
}

std::vector<Feature> probeFrames() {
    std::vector<Feature> frames(2);
    size_t index = 0;
    for (auto &frame : frames)
        for (auto &value : frame) value = static_cast<float>(index++ % 17);
    return frames;
}

double norm(const std::vector<float> &values) {
    return std::sqrt(std::inner_product(values.begin(), values.end(), values.begin(), 0.0));
}

bool phraseValid(const uint8_t *text, size_t length) {
    if (length != 12 && length != 15 && length != 18) return false;
    if (!g_utf8_validate(reinterpret_cast<const char *>(text), static_cast<gssize>(length), nullptr)) return false;
    size_t count = 0;
    const char *cursor = reinterpret_cast<const char *>(text);
    const char *end = cursor + length;
    while (cursor < end) {
        const gunichar value = g_utf8_get_char(cursor);
        if (value < 0x4E00 || value > 0x9FFF) return false;
        ++count;
        cursor = g_utf8_next_char(cursor);
    }
    return count == length / 3;
}

bool readFile(const std::string &path, std::vector<uint8_t> &out, size_t limit, std::string *error) {
    struct stat st{};
    if (lstat(path.c_str(), &st) < 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1)
        return fail(error, "not a regular file: " + path);
    if (static_cast<uint64_t>(st.st_size) > limit) return fail(error, "file is too large: " + path);
    std::ifstream in(path, std::ios::binary);
    if (!in) return fail(error, "cannot read " + path);
    out.assign(static_cast<size_t>(st.st_size), 0);
    if (!out.empty() && !in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size())))
        return fail(error, "cannot read " + path);
    if (in.peek() != std::char_traits<char>::eof()) return fail(error, "file changed while reading " + path);
    return true;
}

bool safeDirectory(const std::string &path, bool create) {
    struct stat st{};
    if (lstat(path.c_str(), &st) < 0) {
        if (!create || errno != ENOENT) return false;
        if (mkdir(path.c_str(), 0700) < 0 && errno != EEXIST) return false;
        if (lstat(path.c_str(), &st) < 0) return false;
    }
    return S_ISDIR(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 07777) == 0700;
}

bool privateFile(const std::string &path) {
    struct stat st{};
    return lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
           (st.st_mode & 07777) == 0600 && st.st_nlink == 1;
}

bool writeFile(const std::string &path, const uint8_t *data, size_t size) {
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < size) {
        const ssize_t wrote = write(fd, data + done, size - done);
        if (wrote <= 0) {
            close(fd);
            return false;
        }
        done += static_cast<size_t>(wrote);
    }
    const bool ok = fsync(fd) == 0 && fchmod(fd, 0600) == 0;
    close(fd);
    return ok;
}

bool syncDirectory(const std::string &path) {
    const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    const bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

bool probePasses(const std::string &directory, double score0, double score1, double cacheNorm,
                 std::string *error) {
    Mdtc net(directory);
    if (!net.available()) return fail(error, net.lastError().empty() ? "cannot load keyword graph" : net.lastError());
    const auto scores = net.infer(probeFrames());
    if (scores.size() != 2) return fail(error, "keyword graph did not answer the probe");
    if (!std::isfinite(scores[0]) || !std::isfinite(scores[1]) ||
        std::abs(scores[0] - score0) > 1e-4 || std::abs(scores[1] - score1) > 1e-4)
        return fail(error, "keyword probe scores do not match the package");
    const double measured = norm(net.cache());
    if (!std::isfinite(measured) || std::abs(measured - cacheNorm) > 0.001)
        return fail(error, "keyword probe cache norm does not match the package");
    return true;
}

}  // namespace

bool validateKeywordPackage(const std::vector<uint8_t> &bytes, KeywordPackage *out, std::string *error,
                            std::string *wordOut, std::vector<uint8_t> *weightsOut) {
    if (bytes.empty()) return fail(error, "keyword package is empty");
    if (bytes.size() > KeywordStore::kMaxBytes) return fail(error, "keyword package is too large");
    if (bytes.size() < kOverhead + 12) return fail(error, "keyword package is truncated");
    if (std::memcmp(bytes.data(), kMagic, kMagicSize) != 0) return fail(error, "keyword package magic");
    const size_t phrase = bytes.size() - kOverhead;
    const std::string word(reinterpret_cast<const char *>(bytes.data() + kMagicSize), phrase);
    if (!phraseValid(bytes.data() + kMagicSize, phrase))
        return fail(error, "keyword phrase must be 4 to 6 Chinese characters");
    if (word == KeywordStore::kBuiltinLabel) return fail(error, "keyword phrase is the built-in word");
    const size_t body = bytes.size() - kDigestSize;
    if (!digestMatches(bytes.data(), body, bytes.data() + body))
        return fail(error, "keyword package digest");

    const uint8_t *probe = bytes.data() + kMagicSize + phrase;
    float scores[2];
    float cache = 0.0f;
    std::memcpy(scores, probe, sizeof(scores));
    std::memcpy(&cache, probe + sizeof(scores), sizeof(cache));
    for (float value : scores)
        if (!std::isfinite(value) || value < 0.0f || value > 1.0f)
            return fail(error, "keyword probe scores are outside 0 to 1");
    if (!std::isfinite(cache) || cache <= 0.0f) return fail(error, "keyword probe cache norm is not positive");

    const uint8_t *weights = probe + kProbeSize;
    for (size_t i = 0; i < kWeightsSize; i += 4) {
        float value = 0.0f;
        std::memcpy(&value, weights + i, 4);
        if (!std::isfinite(value) || std::abs(value) > kWeightBound)
            return fail(error, "keyword weights are not finite and bounded");
    }
    for (size_t index : kTags) {
        uint32_t bits = 0;
        std::memcpy(&bits, weights + index * 4, sizeof(bits));
        if (bits != 0u) return fail(error, "keyword weights carry an unexpected tag");
    }
    if (sha256Hex(weights, kWeightsSize) == kBuiltinWeightSha)
        return fail(error, "keyword weights are the built-in model");

    if (out) {
        const std::string whole = sha256Hex(bytes.data(), bytes.size());
        out->id = "kw-" + whole.substr(0, 24);
        out->version = "ts-" + whole;
        out->label = word;
    }
    if (wordOut) *wordOut = word;
    if (weightsOut) weightsOut->assign(weights, weights + kWeightsSize);
    return true;
}

KeywordStore::KeywordStore(std::string directory, const std::vector<uint8_t> &builtinParam,
                           const std::string &builtinWeightSha)
    : directory_(std::move(directory)), builtinWeightSha_(builtinWeightSha) {
    if (!safeDirectory(directory_, true)) {
        error_ = "unsafe keyword directory: " + directory_;
        return;
    }
    builtinParam_.assign(builtinParam.begin(), builtinParam.end());
    builtinSha_ = sha256Hex(builtinParam_.data(), builtinParam_.size());
    if (builtinSha_ != kBuiltinParamSha) error_ = "unexpected built-in keyword graph";
}

KeywordStore::~KeywordStore() = default;

bool KeywordStore::builtinWeights(const std::vector<uint8_t> &weights) const {
    if (builtinWeightSha_.empty() || builtinWeightSha_ == kBuiltinWeightSha) return false;
    return sha256Hex(weights.data(), weights.size()) == builtinWeightSha_;
}

const KeywordPackage *KeywordStore::find(const std::string &id) const {
    for (const auto &entry : packages_)
        if (entry.id == id) return &entry;
    return nullptr;
}

bool KeywordStore::usable(const std::string &id) const {
    if (id == kBuiltinId) return error_.empty();
    return find(id) != nullptr;
}

std::vector<std::string> KeywordStore::ids() const {
    std::vector<std::string> result{kBuiltinId};
    for (const auto &entry : packages_) result.push_back(entry.id);
    return result;
}

std::string KeywordStore::label(const std::string &id) const {
    if (id == kBuiltinId) return kBuiltinLabel;
    const auto *entry = find(id);
    return entry ? entry->label : std::string();
}

bool KeywordStore::check(const KeywordPackage &entry, std::string *error) const {
    if (!safeDirectory(entry.directory, false)) return fail(error, "unsafe keyword package directory");
    for (const char *name : {kPackageFile, kParamFile, kWeightsFile})
        if (!privateFile(entry.directory + "/" + name))
            return fail(error, std::string("unsafe keyword package file: ") + name);
    std::vector<uint8_t> bytes;
    if (!readFile(entry.directory + "/" + kPackageFile, bytes, kMaxBytes, error)) return false;
    KeywordPackage parsed;
    std::string word;
    std::vector<uint8_t> weights;
    if (!validateKeywordPackage(bytes, &parsed, error, &word, &weights)) return false;
    if (builtinWeights(weights)) return fail(error, "keyword weights are the built-in model");
    if (parsed.id != entry.id || parsed.version != entry.version || parsed.label != entry.label)
        return fail(error, "keyword package identity changed");
    std::vector<uint8_t> stored;
    if (!readFile(entry.directory + "/" + kWeightsFile, stored, kWeightsSize, error)) return false;
    if (stored != weights) return fail(error, "keyword weights changed on disk");
    std::vector<uint8_t> param;
    if (!readFile(entry.directory + "/" + kParamFile, param, builtinParam_.size() + 1, error)) return false;
    if (param != builtinParam_) return fail(error, "keyword graph was replaced");
    const size_t phrase = bytes.size() - kOverhead;
    float scores[2];
    float cache = 0.0f;
    std::memcpy(scores, bytes.data() + kMagicSize + phrase, sizeof(scores));
    std::memcpy(&cache, bytes.data() + kMagicSize + phrase + sizeof(scores), sizeof(cache));
    return probePasses(entry.directory, scores[0], scores[1], cache, error);
}

bool KeywordStore::verify(const std::string &id, std::string *error) const {
    if (id == kBuiltinId) return error_.empty() ? true : fail(error, error_);
    const auto *entry = find(id);
    if (!entry) return fail(error, "unsupported keyword: " + id);
    return check(*entry, error);
}

void KeywordStore::rescan() {
    packages_.clear();
    if (!error_.empty()) return;
    const std::string words = directory_ + "/words";
    if (!safeDirectory(words, false)) return;
    std::vector<std::string> names;
    std::error_code code;
    for (const auto &item : std::filesystem::directory_iterator(words, code)) {
        if (item.is_symlink()) continue;
        const std::string name = item.path().filename().string();
        if (name.rfind("kw-", 0) == 0) names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    std::map<std::string, std::string> byLabel;
    std::map<std::string, std::string> byWeights;
    for (const auto &name : names) {
        if (packages_.size() >= kMaxPackages) break;
        KeywordPackage entry;
        entry.directory = words + "/" + name;
        entry.param = entry.directory + "/" + kParamFile;
        std::string error;
        std::vector<uint8_t> bytes;
        if (!readFile(entry.directory + "/" + kPackageFile, bytes, kMaxBytes, &error)) continue;
        KeywordPackage parsed;
        std::string word;
        std::vector<uint8_t> weights;
        if (!validateKeywordPackage(bytes, &parsed, &error, &word, &weights)) continue;
        if (parsed.id != name) continue;
        if (byLabel.count(word) || builtinWeights(weights) ||
            byWeights.count(sha256Hex(weights.data(), weights.size()))) continue;
        parsed.directory = entry.directory;
        parsed.param = entry.param;
        if (!check(parsed, &error)) continue;
        entry.id = parsed.id;
        entry.version = parsed.version;
        entry.label = parsed.label;
        byLabel[word] = entry.id;
        byWeights[sha256Hex(weights.data(), weights.size())] = entry.id;
        packages_.push_back(std::move(entry));
    }
}

bool KeywordStore::import(const std::vector<uint8_t> &bytes, KeywordPackage &out, std::string *error) {
    if (!error_.empty()) return fail(error, error_);
    KeywordPackage parsed;
    std::string word;
    std::vector<uint8_t> weights;
    if (!validateKeywordPackage(bytes, &parsed, error, &word, &weights)) return false;
    if (builtinWeights(weights)) return fail(error, "keyword weights are the built-in model");
    const std::string weightSha = sha256Hex(weights.data(), weights.size());
    for (const auto &entry : packages_) {
        std::vector<uint8_t> existing;
        if (!readFile(entry.directory + "/" + kWeightsFile, existing, kWeightsSize, error)) return false;
        const bool sameWeights = sha256Hex(existing.data(), existing.size()) == weightSha;
        if (entry.id == parsed.id) {
            if (!sameWeights) return fail(error, "stored keyword package weights differ");
            if (!check(entry, error)) return false;
            out = entry;
            return true;
        }
        if (entry.label == word) return fail(error, "another keyword package already uses this phrase");
        if (sameWeights) return fail(error, "another keyword package uses these weights");
    }
    if (packages_.size() >= kMaxPackages) return fail(error, "too many keyword packages");
    const std::string words = directory_ + "/words";
    if (!safeDirectory(words, true)) return fail(error, "unsafe keyword directory");
    char pattern[] = "staging-XXXXXX";
    std::string temporary = words + "/" + pattern;
    const char *created = mkdtemp(temporary.data());
    if (!created) return fail(error, "cannot create the keyword staging directory");
    const std::string staging = created;
    bool committed = false;
    auto abandon = [&](const std::string &reason) {
        std::error_code code;
        std::filesystem::remove_all(staging, code);
        return fail(error, reason);
    };
    if (!writeFile(staging + "/" + kParamFile, builtinParam_.data(), builtinParam_.size()) ||
        !writeFile(staging + "/" + kWeightsFile, weights.data(), weights.size()) ||
        !writeFile(staging + "/" + kPackageFile, bytes.data(), bytes.size()))
        return abandon("cannot write the keyword staging files");
    if (!syncDirectory(staging)) return abandon("cannot flush the keyword staging directory");
    float scores[2];
    float cache = 0.0f;
    const size_t phrase = word.size();
    std::memcpy(scores, bytes.data() + kMagicSize + phrase, sizeof(scores));
    std::memcpy(&cache, bytes.data() + kMagicSize + phrase + sizeof(scores), sizeof(cache));
    if (!probePasses(staging, scores[0], scores[1], cache, error)) return abandon("keyword probe failed");
    const std::string final = words + "/" + parsed.id;
    std::error_code code;
    if (std::filesystem::exists(final) || std::filesystem::is_symlink(final))
        return abandon("keyword package already exists on disk");
    std::filesystem::rename(staging, final, code);
    if (code) return abandon("cannot publish the keyword package");
    committed = true;
    if (!syncDirectory(words)) {
        std::filesystem::remove_all(final, code);
        return fail(error, "cannot flush the keyword directory");
    }
    parsed.directory = final;
    parsed.param = final + "/" + kParamFile;
    if (!check(parsed, error)) {
        std::filesystem::remove_all(final, code);
        return false;
    }
    out = parsed;
    packages_.push_back(parsed);
    return committed;
}

}  // namespace wake

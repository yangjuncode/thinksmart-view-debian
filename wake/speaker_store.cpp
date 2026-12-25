// SPDX-License-Identifier: GPL-3.0-or-later
#include "speaker_store.hpp"

#include "speaker_engine.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <glib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace wake {
namespace {

constexpr char kMagic[] = "TSVVD1";
constexpr uint32_t kFormatVersion = 2;
constexpr uint32_t kMaxDimension = 4096;
constexpr size_t kMaxFileBytes = 4 * 1024 * 1024;

uint32_t crc32(const unsigned char *data, size_t length) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

template <typename T>
void put(std::string &out, T value) {
    unsigned char bytes[sizeof(T)];
    std::memcpy(bytes, &value, sizeof(T));
    out.append(reinterpret_cast<const char *>(bytes), sizeof(T));
}

template <typename T>
bool get(const std::string &in, size_t &offset, T &value) {
    if (offset + sizeof(T) > in.size()) return false;
    std::memcpy(&value, in.data() + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

void putString(std::string &out, const std::string &value) {
    put<uint32_t>(out, static_cast<uint32_t>(value.size()));
    out.append(value);
}

bool getString(const std::string &in, size_t &offset, std::string &value) {
    uint32_t length = 0;
    if (!get<uint32_t>(in, offset, length)) return false;
    if (static_cast<size_t>(length) > in.size() - offset) return false;
    value.assign(in, offset, length);
    offset += length;
    return true;
}

void putFloats(std::string &out, const std::vector<float> &values) {
    for (float v : values) {
        uint32_t bits;
        std::memcpy(&bits, &v, sizeof(bits));
        put<uint32_t>(out, bits);
    }
}

bool getFloats(const std::string &in, size_t &offset, std::vector<float> &values, size_t count) {
    values.resize(count);
    for (size_t i = 0; i < count; ++i) {
        uint32_t bits = 0;
        if (!get<uint32_t>(in, offset, bits)) return false;
        std::memcpy(&values[i], &bits, sizeof(bits));
    }
    return true;
}

// An id appears in the file, the key and the D-Bus surface: letters, digits and a few separators only.
bool validId(const std::string &id) {
    if (id.empty() || id.size() > 64) return false;
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_' || c == '.';
        if (!ok) return false;
    }
    return true;
}

// The store writes only its own private directory and file: a symbolic link at either path is refused and an
// existing directory must be exactly 0700, because it holds family templates.
bool privateDirectory(const struct stat &st) {
    return S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode) && st.st_uid == geteuid() &&
           (st.st_mode & 07777) == 0700;
}

bool safeDirectory(const std::string &directory, std::string *error) {
    struct stat st;
    if (lstat(directory.c_str(), &st) == 0) {
        if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
            if (error) *error = directory + " is not a real directory";
            return false;
        }
        if (!privateDirectory(st)) {
            if (error) *error = directory + " is not private (owner or mode is wrong)";
            return false;
        }
        return true;
    }
    if (errno != ENOENT) {
        if (error) *error = std::string("cannot check ") + directory + ": " + std::strerror(errno);
        return false;
    }
    if (g_mkdir_with_parents(directory.c_str(), 0700) != 0) {
        if (error) *error = std::string("cannot create ") + directory + ": " + std::strerror(errno);
        return false;
    }
    if (lstat(directory.c_str(), &st) != 0 || !privateDirectory(st)) {
        if (error) *error = directory + " is not private after creation";
        return false;
    }
    return true;
}

bool privateFile(const struct stat &st) {
    return S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode) && st.st_nlink == 1 && st.st_uid == geteuid() &&
           (st.st_mode & 07777) == 0600;
}

bool readPrivate(const std::string &path, std::string &data, std::string *error) {
    const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (error) *error = std::string("cannot open ") + path + ": " + std::strerror(errno);
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        if (error) *error = std::string("cannot check ") + path + ": " + std::strerror(errno);
        close(fd);
        return false;
    }
    if (!privateFile(st)) {
        if (error) *error = path + " is not a private regular file";
        close(fd);
        return false;
    }
    if (static_cast<size_t>(st.st_size) > kMaxFileBytes) {
        if (error) *error = path + " is too large";
        close(fd);
        return false;
    }
    data.clear();
    data.resize(static_cast<size_t>(st.st_size));
    size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t got = read(fd, data.data() + offset, data.size() - offset);
        if (got <= 0) {
            close(fd);
            if (error) *error = std::string("cannot read ") + path;
            return false;
        }
        offset += static_cast<size_t>(got);
    }
    char extra = 0;
    const ssize_t more = read(fd, &extra, 1);
    close(fd);
    if (more != 0) {
        if (error) *error = std::string("cannot read ") + path;
        return false;
    }
    return true;
}

bool syncDirectory(const std::string &path) {
    const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    const bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}
bool moveAside(const std::string &path, const std::string &directory) {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::string suffix;
        for (int i = 0; i < 8; ++i) suffix.push_back("0123456789abcdefghijklmnopqrstuvwxyz"[g_random_int_range(0, 36)]);
        const std::string target = path + ".incompatible." + suffix;
        if (renameat2(AT_FDCWD, path.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0)
            return syncDirectory(directory);
        if (errno != EEXIST) return false;
    }
    return false;
}


}  // namespace

SpeakerStore::SpeakerStore(std::string directory, SpeakerConfig config)
    : directory_(std::move(directory)), config_(config) {}

SpeakerStore::~SpeakerStore() = default;

std::string SpeakerStore::key(const std::string &speakerId, const std::string &keywordId) {
    return speakerId + '\n' + keywordId;
}

double SpeakerStore::cosine(const std::vector<float> &a, const std::vector<float> &b) {
    if (a.size() != b.size() || a.empty()) return -1.0;
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        dot += static_cast<double>(a[i]) * b[i];
        na += static_cast<double>(a[i]) * a[i];
        nb += static_cast<double>(b[i]) * b[i];
    }
    if (na <= 0.0 || nb <= 0.0) return -1.0;
    return dot / std::sqrt(na * nb);
}

bool SpeakerStore::dimensionsKnown(size_t dimensions) const {
    if (dimensions == 0 || dimensions > kMaxDimension) return false;
    if (engine_ && engine_->dimensions() != 0 && engine_->dimensions() != dimensions) return false;
    if (!entries_.empty() && entries_.begin()->second.centroid.size() != dimensions) return false;
    return true;
}

bool SpeakerStore::prepare(const std::vector<float> &sample, std::vector<float> &normalised,
                           std::string *error) const {
    if (!dimensionsKnown(sample.size())) {
        if (error) *error = "embedding dimension mismatch";
        return false;
    }
    // The first sample of an enrollment fixes the dimension for the rest of that enrollment, even when the
    // store itself is still empty.
    if (pending_ && !pending_->samples.empty() && pending_->samples.front().size() != sample.size()) {
        if (error) *error = "embedding dimension mismatch";
        return false;
    }
    double norm = 0.0;
    for (float v : sample) {
        if (!std::isfinite(v)) {
            if (error) *error = "non-finite embedding";
            return false;
        }
        norm += static_cast<double>(v) * v;
    }
    if (norm <= 0.0) {
        if (error) *error = "zero embedding";
        return false;
    }
    norm = std::sqrt(norm);
    normalised.resize(sample.size());
    for (size_t i = 0; i < sample.size(); ++i) normalised[i] = static_cast<float>(sample[i] / norm);
    return true;
}

void SpeakerStore::recompute(Entry &entry) const {
    if (entry.exemplars.empty()) return;
    const size_t dimensions = entry.exemplars.front().size();
    std::vector<double> sum(dimensions, 0.0);
    for (const auto &sample : entry.exemplars)
        for (size_t i = 0; i < dimensions; ++i) sum[i] += sample[i];
    double norm = 0.0;
    for (size_t i = 0; i < dimensions; ++i) norm += sum[i] * sum[i];
    norm = std::sqrt(norm);
    entry.centroid.assign(dimensions, 0.0f);
    if (norm <= 0.0) return;
    for (size_t i = 0; i < dimensions; ++i) entry.centroid[i] = static_cast<float>(sum[i] / norm);
}

bool SpeakerStore::load(uint32_t featureVersion, const std::string &modelVersion, std::string *error,
                        bool quarantine) {
    quarantined_ = false;
    // The active store is only replaced by a load that fully succeeds: a broken file on disk must not throw
    // away templates this process already has.
    const std::string proposedPath = file();
    if (!safeDirectory(directory_, error)) return false;
    struct stat st;
    if (lstat(proposedPath.c_str(), &st) != 0) {
        if (errno == ENOENT) {
            entries_.clear();
            speakers_.clear();
            featureVersion_ = featureVersion;
            modelVersion_ = modelVersion;
            pending_.reset();
            return true;
        }
        if (error) *error = std::string("cannot check ") + proposedPath + ": " + std::strerror(errno);
        return false;
    }
    if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
        if (error) *error = proposedPath + " is not a regular file";
        return false;
    }
    std::string data;
    if (!readPrivate(proposedPath, data, error)) return false;

    auto reject = [&](const char *why) {
        if (error) *error = std::string("incompatible speakers.bin: ") + why;
        return false;
    };
    auto quarantineVersion = [&](const char *why) {
        if (!quarantine) return reject(why);
        if (!moveAside(proposedPath, directory_)) {
            if (error) *error = std::string("cannot set aside ") + proposedPath + ": " + std::strerror(errno);
            return false;
        }
        entries_.clear();
        speakers_.clear();
        featureVersion_ = featureVersion;
        modelVersion_ = modelVersion;
        pending_.reset();
        quarantined_ = true;
        return true;
    };
    if (data.size() < sizeof(kMagic) - 1 + 4 * sizeof(uint32_t) + sizeof(uint32_t)) return reject("truncated");
    const uint32_t checksum = crc32(reinterpret_cast<const unsigned char *>(data.data()),
                                    data.size() - sizeof(uint32_t));
    uint32_t stored = 0;
    std::memcpy(&stored, data.data() + data.size() - sizeof(uint32_t), sizeof(uint32_t));
    if (stored != checksum) return reject("CRC32 mismatch");
    if (std::memcmp(data.data(), kMagic, sizeof(kMagic) - 1) != 0) return reject("not a speakers.bin");

    size_t offset = sizeof(kMagic) - 1;
    uint32_t format = 0, fileFeature = 0;
    if (!get<uint32_t>(data, offset, format)) return reject("truncated");
    if (format != kFormatVersion) return quarantineVersion("format version");
    if (!get<uint32_t>(data, offset, fileFeature)) return reject("truncated");
    if (fileFeature != featureVersion) return quarantineVersion("feature version");

    std::string fileModel;
    if (!getString(data, offset, fileModel)) return reject("truncated");
    if (fileModel != modelVersion) return quarantineVersion("model version");

    uint32_t count = 0, dimensions = 0;
    if (!get<uint32_t>(data, offset, count) || count > config_.maxSpeakers * 8) return reject("truncated");
    if (!get<uint32_t>(data, offset, dimensions)) return reject("truncated");
    // An empty store has no dimension yet; a store with templates must name one.
    if ((dimensions == 0) != (count == 0)) return reject("dimension");
    if (dimensions > kMaxDimension) return reject("dimension");
    if (engine_ && engine_->dimensions() != 0 && dimensions != 0 && engine_->dimensions() != dimensions)
        return reject("dimension");

    std::map<std::string, Entry> entries;
    std::map<std::string, std::string> speakers;
    for (uint32_t i = 0; i < count; ++i) {
        Entry entry;
        uint32_t exemplars = 0;
        if (!getString(data, offset, entry.speakerId) || !getString(data, offset, entry.speakerName) ||
            !getString(data, offset, entry.keywordId))
            return reject("truncated");
        if (!validId(entry.speakerId) || !validId(entry.keywordId)) return reject("invalid id");
        if (!get<uint32_t>(data, offset, entry.sampleCount)) return reject("truncated");
        if (!get<uint32_t>(data, offset, exemplars) || exemplars > config_.maxExemplars) return reject("exemplars");
        if (exemplars == 0) return reject("no exemplars");
        if (!getFloats(data, offset, entry.centroid, dimensions)) return reject("truncated");
        entry.exemplars.resize(exemplars);
        for (uint32_t e = 0; e < exemplars; ++e)
            if (!getFloats(data, offset, entry.exemplars[e], dimensions)) return reject("truncated");
        for (float v : entry.centroid)
            if (!std::isfinite(v)) return reject("non-finite centroid");
        for (const auto &exemplar : entry.exemplars)
            for (float v : exemplar)
                if (!std::isfinite(v)) return reject("non-finite exemplar");
        const std::string id = key(entry.speakerId, entry.keywordId);
        if (entries.count(id)) return reject("duplicate entry");
        speakers[entry.speakerId] = entry.speakerName;
        entries[id] = std::move(entry);
    }
    if (offset != data.size() - sizeof(uint32_t)) return reject("trailing data");
    if (speakers.size() > config_.maxSpeakers) return reject("too many speakers");

    entries_ = std::move(entries);
    speakers_ = std::move(speakers);
    featureVersion_ = featureVersion;
    modelVersion_ = modelVersion;
    pending_.reset();
    return true;
}

SaveResult SpeakerStore::save(std::string *error) const {
    return persist(entries_, error);
}

// Writes exactly the given state; the in-memory store is only touched by the caller after SaveResult::Ok.
SaveResult SpeakerStore::persist(const std::map<std::string, Entry> &entries, std::string *error) const {
    if (!safeDirectory(directory_, error)) {
        // An existing directory of the wrong mode is a refused write of this data, never a silent success.
        return g_file_test(directory_.c_str(), G_FILE_TEST_IS_DIR) ? SaveResult::CannotWrite
                                                                  : SaveResult::CannotCreateDirectory;
    }
    std::string body(kMagic, sizeof(kMagic) - 1);
    put<uint32_t>(body, kFormatVersion);
    put<uint32_t>(body, featureVersion_);
    putString(body, modelVersion_);
    const uint32_t dimensions = entries.empty() ? 0 : static_cast<uint32_t>(entries.begin()->second.centroid.size());
    put<uint32_t>(body, static_cast<uint32_t>(entries.size()));
    put<uint32_t>(body, dimensions);
    for (const auto &item : entries) {
        const Entry &entry = item.second;
        putString(body, entry.speakerId);
        putString(body, entry.speakerName);
        putString(body, entry.keywordId);
        put<uint32_t>(body, entry.sampleCount);
        put<uint32_t>(body, static_cast<uint32_t>(entry.exemplars.size()));
        putFloats(body, entry.centroid);
        for (const auto &exemplar : entry.exemplars) putFloats(body, exemplar);
    }
    put<uint32_t>(body, crc32(reinterpret_cast<const unsigned char *>(body.data()), body.size()));

    const std::string path = file();
    struct stat st;
    if (lstat(path.c_str(), &st) == 0 && !privateFile(st)) {
        if (error) *error = path + " is not a private regular file";
        return SaveResult::CannotWrite;
    }
    GError *gerror = nullptr;
    if (!g_file_set_contents_full(path.c_str(), body.data(), static_cast<gssize>(body.size()),
                                  GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT |
                                                        G_FILE_SET_CONTENTS_DURABLE),
                                  0600, &gerror)) {
        if (error) *error = gerror ? gerror->message : std::string("cannot write ") + path;
        if (gerror) g_error_free(gerror);
        return SaveResult::CannotWrite;
    }
    return SaveResult::Ok;
}

std::vector<SpeakerInfo> SpeakerStore::speakers() const {
    std::vector<SpeakerInfo> out;
    for (const auto &item : speakers_) {
        SpeakerInfo info;
        info.speakerId = item.first;
        info.speakerName = item.second;
        for (const auto &entry : entries_) {
            if (entry.second.speakerId != item.first) continue;
            info.keywords.push_back(entry.second.keywordId);
            info.samples += entry.second.sampleCount;
        }
        out.push_back(std::move(info));
    }
    return out;
}

bool SpeakerStore::hasTemplate(const std::string &speakerId, const std::string &keywordId) const {
    return entries_.count(key(speakerId, keywordId)) != 0;
}

bool SpeakerStore::beginEnroll(const std::string &speakerId, const std::string &speakerName,
                               const std::string &keywordId, bool append, std::string *error) {
    if (speakerId.empty() || keywordId.empty()) {
        if (error) *error = "empty speaker or keyword";
        return false;
    }
    const bool known = speakers_.count(speakerId) != 0;
    if (!known && speakers_.size() >= config_.maxSpeakers) {
        if (error) *error = "too many speakers";
        return false;
    }
    if (append && !hasTemplate(speakerId, keywordId)) {
        if (error) *error = "no template to append";
        return false;
    }
    if (!validId(speakerId) || !validId(keywordId)) {
        if (error) *error = "invalid speaker or keyword id";
        return false;
    }
    pending_ = std::make_unique<Pending>();
    pending_->speakerId = speakerId;
    pending_->speakerName = speakerName.empty() ? speakerId : speakerName;
    pending_->keywordId = keywordId;
    pending_->append = append;
    if (append) {
        auto existing = entries_.find(key(speakerId, keywordId));
        if (existing != entries_.end()) pending_->baseSamples = existing->second.sampleCount;
    }
    return true;
}

const std::string &SpeakerStore::pendingKeyword() const {
    static const std::string none;
    return pending_ ? pending_->keywordId : none;
}

bool SpeakerStore::enroll(const std::vector<float> &embedding, std::string *error) {
    if (!pending_) {
        if (error) *error = "no enrollment in progress";
        return false;
    }
    std::vector<float> normalised;
    if (!prepare(embedding, normalised, error)) return false;
    if (pending_->samples.size() >= config_.maxSamples) {
        if (error) *error = "enough samples";
        return false;
    }
    if (pending_->append) {
        auto existing = entries_.find(key(pending_->speakerId, pending_->keywordId));
        if (existing != entries_.end() && !existing->second.centroid.empty() &&
            cosine(existing->second.centroid, normalised) < config_.outlierCosine) {
            if (error) *error = "outlier";
            return false;
        }
    }
    if (pending_->samples.size() >= 2) {
        std::vector<double> mean(normalised.size(), 0.0);
        for (const auto &sample : pending_->samples)
            for (size_t i = 0; i < mean.size(); ++i) mean[i] += sample[i];
        std::vector<float> direction(mean.size());
        for (size_t i = 0; i < mean.size(); ++i) direction[i] = static_cast<float>(mean[i]);
        if (cosine(direction, normalised) < config_.outlierCosine) {
            if (error) *error = "outlier";
            return false;
        }
    }
    pending_->samples.push_back(std::move(normalised));
    return true;
}

void SpeakerStore::cancel() { pending_.reset(); }

SaveResult SpeakerStore::commit(std::string *error) {
    if (!pending_ || pending_->samples.size() < config_.minSamples) {
        if (error) *error = "not enough samples";
        return SaveResult::NotCommitted;
    }
    std::map<std::string, Entry> nextEntries = entries_;
    std::map<std::string, std::string> nextSpeakers = speakers_;
    const std::string id = key(pending_->speakerId, pending_->keywordId);
    Entry entry;
    if (pending_->append) {
        auto existing = nextEntries.find(id);
        if (existing == nextEntries.end()) {
            if (error) *error = "no template to append";
            return SaveResult::NotCommitted;
        }
        entry.exemplars = existing->second.exemplars;
    }
    entry.speakerId = pending_->speakerId;
    entry.speakerName = pending_->speakerName;
    entry.keywordId = pending_->keywordId;
    // Appending adds to the samples already recorded for this key; replacing starts from zero.
    entry.sampleCount = static_cast<uint32_t>(pending_->baseSamples + pending_->samples.size());
    entry.exemplars.insert(entry.exemplars.end(), pending_->samples.begin(), pending_->samples.end());
    // Representative vectors: the samples closest to the running centroid are kept up to maxExemplars.
    while (entry.exemplars.size() > config_.maxExemplars) {
        std::vector<float> provisional;
        {
            Entry probe;
            probe.exemplars = entry.exemplars;
            recompute(probe);
            provisional = probe.centroid;
        }
        size_t worst = 0;
        double worstScore = 2.0;
        for (size_t i = 0; i < entry.exemplars.size(); ++i) {
            const double score = cosine(entry.exemplars[i], provisional);
            if (score < worstScore) {
                worstScore = score;
                worst = i;
            }
        }
        entry.exemplars.erase(entry.exemplars.begin() + static_cast<std::ptrdiff_t>(worst));
    }
    recompute(entry);
    if (entry.centroid.empty()) {
        if (error) *error = "empty template";
        return SaveResult::NotCommitted;
    }
    nextEntries[id] = std::move(entry);
    nextSpeakers[pending_->speakerId] = pending_->speakerName;

    const SaveResult result = persist(nextEntries, error);
    if (result != SaveResult::Ok) return result;
    entries_ = std::move(nextEntries);
    speakers_ = std::move(nextSpeakers);
    pending_.reset();
    return SaveResult::Ok;
}

MatchResult SpeakerStore::match(const std::string &keywordId, const std::vector<float> &embedding) const {
    MatchResult result;
    std::vector<float> query;
    std::string ignored;
    if (!prepare(embedding, query, &ignored)) {
        result.status = MatchStatus::Unknown;
        return result;
    }
    std::vector<std::pair<double, const Entry *>> scored;
    for (const auto &item : entries_) {
        const Entry &entry = item.second;
        if (entry.keywordId != keywordId || entry.centroid.size() != query.size() || entry.exemplars.empty())
            continue;
        const double centroid = cosine(entry.centroid, query);
        if (centroid < -1.0) continue;
        double best = -1.0;
        for (const auto &exemplar : entry.exemplars) best = std::max(best, cosine(exemplar, query));
        const double score = best < -1.0 ? centroid
                                         : config_.centroidWeight * centroid + (1.0 - config_.centroidWeight) * best;
        scored.emplace_back(score, &entry);
    }
    if (scored.empty()) {
        result.status = MatchStatus::Unenrolled;
        return result;
    }
    std::sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    result.score = scored[0].first;
    result.secondScore = scored.size() > 1 ? scored[1].first : 0.0;
    result.speakerId = scored[0].second->speakerId;
    result.speakerName = scored[0].second->speakerName;
    if (result.score < config_.absoluteThreshold) {
        result.status = MatchStatus::Unknown;
        result.speakerId.clear();
        result.speakerName.clear();
        return result;
    }
    if (scored.size() > 1 && result.score - result.secondScore < config_.ambiguityGap) {
        result.status = MatchStatus::Ambiguous;
        result.speakerId.clear();
        result.speakerName.clear();
        return result;
    }
    result.status = MatchStatus::Matched;
    return result;
}

bool SpeakerStore::removeSpeaker(const std::string &speakerId) {
    // The removal is persisted like an enrollment: on a write failure nothing is deleted.
    std::map<std::string, Entry> nextEntries = entries_;
    std::map<std::string, std::string> nextSpeakers = speakers_;
    bool removed = false;
    for (auto it = nextEntries.begin(); it != nextEntries.end();) {
        if (it->second.speakerId == speakerId) {
            it = nextEntries.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    if (!removed) return false;
    nextSpeakers.erase(speakerId);
    std::string error;
    if (persist(nextEntries, &error) != SaveResult::Ok) return false;
    entries_ = std::move(nextEntries);
    speakers_ = std::move(nextSpeakers);
    return true;
}

}  // namespace wake

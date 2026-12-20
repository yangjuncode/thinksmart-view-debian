// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "pcm.hpp"

namespace wake {

class SpeakerEngine;

struct SpeakerConfig {
    double centroidWeight = 0.6;
    double absoluteThreshold = 0.55;
    double ambiguityGap = 0.06;
    size_t maxExemplars = 5;
    size_t minSamples = 5;
    size_t maxSamples = 8;
    size_t maxSpeakers = 8;
    double outlierCosine = 0.65;
};

enum class MatchStatus { Unenrolled, Unknown, Ambiguous, Matched };

struct MatchResult {
    MatchStatus status = MatchStatus::Unenrolled;
    std::string speakerId;
    std::string speakerName;
    double score = 0.0;
    double secondScore = 0.0;
    const char *statusName() const {
        switch (status) {
            case MatchStatus::Matched: return "matched";
            case MatchStatus::Unknown: return "unknown";
            case MatchStatus::Ambiguous: return "ambiguous";
            default: return "unenrolled";
        }
    }
};

struct SpeakerInfo {
    std::string speakerId;
    std::string speakerName;
    std::vector<std::string> keywords;
    uint32_t samples = 0;
};

enum class SaveResult { Ok, CannotCreateDirectory, CannotWrite, NotCommitted };

class SpeakerStore {
public:
    explicit SpeakerStore(std::string directory, SpeakerConfig config = {});
    ~SpeakerStore();

    const SpeakerConfig &config() const { return config_; }
    void setConfig(const SpeakerConfig &config) { config_ = config; }
    void setEngine(const SpeakerEngine *engine) { engine_ = engine; }

    // Loads <directory>/speakers.bin. A file of another model version, dimension, feature version or format is
    // refused and left untouched; a missing file is an empty store.
    bool load(uint32_t featureVersion, const std::string &modelVersion, std::string *error,
              bool quarantine = false);
    bool quarantined() const { return quarantined_; }
    SaveResult save(std::string *error) const;

    size_t speakerCount() const { return speakers_.size(); }
    size_t templateCount() const { return entries_.size(); }
    std::vector<SpeakerInfo> speakers() const;
    bool hasTemplate(const std::string &speakerId, const std::string &keywordId) const;

    bool beginEnroll(const std::string &speakerId, const std::string &speakerName, const std::string &keywordId,
                     bool append, std::string *error);
    bool enroll(const std::vector<float> &embedding, std::string *error);
    SaveResult commit(std::string *error);
    void cancel();
    bool pending() const { return pending_ != nullptr; }
    uint32_t pendingSamples() const { return pending_ ? static_cast<uint32_t>(pending_->samples.size()) : 0; }
    const std::string &pendingKeyword() const;

    MatchResult match(const std::string &keywordId, const std::vector<float> &embedding) const;
    bool removeSpeaker(const std::string &speakerId);

private:
    struct Entry {
        std::string speakerId;
        std::string speakerName;
        std::string keywordId;
        std::vector<std::vector<float>> exemplars;
        std::vector<float> centroid;
        uint32_t sampleCount = 0;
    };
    struct Pending {
        std::string speakerId, speakerName, keywordId;
        bool append = false;
        std::vector<std::vector<float>> samples;
        size_t baseSamples = 0;  // samples already stored under this key (appended to on commit)
    };

    bool prepare(const std::vector<float> &sample, std::vector<float> &normalised, std::string *error) const;
    bool dimensionsKnown(size_t dimensions) const;
    SaveResult persist(const std::map<std::string, Entry> &entries, std::string *error) const;
    void recompute(Entry &entry) const;
    static double cosine(const std::vector<float> &a, const std::vector<float> &b);
    static std::string key(const std::string &speakerId, const std::string &keywordId);
    std::string file() const { return directory_ + "/speakers.bin"; }

    std::string directory_;
    SpeakerConfig config_;
    const SpeakerEngine *engine_ = nullptr;
    std::map<std::string, Entry> entries_;
    std::map<std::string, std::string> speakers_;
    uint32_t featureVersion_ = 0;
    std::string modelVersion_;
    std::unique_ptr<Pending> pending_;
    bool quarantined_ = false;
};

}  // namespace wake

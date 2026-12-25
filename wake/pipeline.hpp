// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "boundary.hpp"
#include "config.hpp"
#include "debug_recorder.hpp"
#include "energy_gate.hpp"
#include "kws_engine.hpp"
#include "pcm.hpp"
#include "ring_buffer.hpp"
#include "speaker_engine.hpp"

namespace wake {

struct WakeCandidate {
    std::string eventId;
    std::string keyword;
    double keywordScore = 0.0;
    bool hasKeywordScore = false;
    int64_t timestampMs = 0;
    bool hasKeywordEnd = false;
    SampleIndex keywordEndSample = 0;
    uint64_t streamGeneration = 0;
};

struct WakeDetected {
    std::string eventId;
    std::string keyword;
    double keywordScore = 0.0;
    bool hasKeywordScore = false;
    int64_t timestampMs = 0;
    bool hasKeywordEnd = false;
    SampleIndex keywordEndSample = 0;
    uint64_t streamGeneration = 0;
    std::string status;
    bool accepted = false;
    std::string speakerId;
    std::string speakerName;
    double speakerScore = 0.0;
    double secondScore = 0.0;
    bool hasSpeakerScores = false;
};

struct SpeakerJob {
    WakeCandidate candidate;
    PcmBuffer pcm;
    bool enrollment = false;
    uint64_t epoch = 0;
};

struct MatchResult;

struct PipelineStats {
    uint64_t streamGeneration = 0;
    uint64_t discontinuities = 0;
    uint64_t gateOpened = 0;
    uint64_t blocks = 0;
    uint64_t candidates = 0;
    uint64_t detected = 0;
    uint64_t busy = 0;
    uint64_t deduplicated = 0;
    uint64_t rejected = 0;
    uint64_t kwsSamples = 0;
};

struct AudioChunk {
    SampleIndex start = 0;
    const Sample *pcm = nullptr;
    size_t count = 0;
};

class Pipeline {
public:
    struct Callbacks {
        std::function<void(const WakeCandidate &)> onCandidate;
        std::function<void(const WakeDetected &)> onDetected;
        std::function<bool(const SpeakerJob &)> onJob;
        std::function<void(const std::string &)> onRejected;
        std::function<void(DebugSegment &&)> onDebugSegment;
    };

    Pipeline(std::shared_ptr<KeywordSpotter> spotter, Callbacks callbacks, Config config = {});
    ~Pipeline();

    Pipeline(const Pipeline &) = delete;
    Pipeline &operator=(const Pipeline &) = delete;

    // Configuration and enrollment changes reach the daemon through onRejected("config_changed").
    void setConfig(const Config &config);
    const Config &config() const { return config_; }

    void feed(const AudioChunk &chunk);
    void breakStream();

    // Enrollment replaces recognition: no ordinary wake event is reported while it is on.
    void setEnrolling(bool enrolling);
    bool enrolling() const { return enrolling_; }
    // Every result issued so far becomes stale: its final event is dropped instead of arriving late.
    void invalidate();
    bool isCurrent(const SpeakerJob &job) const;
    bool complete(const SpeakerJob &job, const std::string &status, const MatchResult *match = nullptr);

    const PipelineStats &stats() const { return stats_; }
    KwsStats kwsStats() const { return spotter_->stats(); }
    bool modelAvailable() const { return spotter_ && spotter_->available(); }
    std::string modelVersion() const { return spotter_ ? spotter_->version() : std::string(); }
    std::vector<std::string> keywords() const { return spotter_ ? spotter_->keywords() : std::vector<std::string>{}; }

    static constexpr int64_t kBoundaryWaitMs = 120;

private:
    static constexpr size_t kMaxDebugSamples = static_cast<size_t>(kSampleRate) * 60;

    void resetState(uint64_t generation);
    void drainSpotter();
    void handleHit(const KeywordHit &hit);
    void flushDeferred();
    void flushDebug();
    void announce(const WakeCandidate &candidate);
    void resolve(const WakeCandidate &candidate, const std::string &status, const MatchResult *match = nullptr);
    void dispatch(SpeakerJob &job);
    bool deduplicated(SampleIndex anchor) const;

    struct Pending {
        WakeCandidate candidate;
        SampleIndex anchor = 0;
        int64_t offsetMs = 0;
        bool enrollment = false;
        int64_t deferredSince = 0;
    };
    std::shared_ptr<KeywordSpotter> spotter_;
    Callbacks callbacks_;
    Config config_;
    BoundaryConfig boundary_;

    RingBuffer ring_;
    EnergyGate gate_;
    std::deque<SampleIndex> dedup_;
    std::vector<Pending> pending_;

    PipelineStats stats_;
    uint64_t epoch_ = 0;
    std::string awaitingId_;
    bool haveFed_ = false;
    SampleIndex lastFed_ = 0;
    bool enrolling_ = false;
    PcmBuffer debugPcm_;
    bool debugHit_ = false;
    double debugPeak_ = 0.0;
    bool debugHasPeak_ = false;
};

}  // namespace wake

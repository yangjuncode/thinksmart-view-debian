// SPDX-License-Identifier: GPL-3.0-or-later
#include "pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <glib.h>

#include "speaker_store.hpp"

namespace wake {
namespace {

std::string newEventId() {
    gchar *uuid = g_uuid_string_random();
    std::string id = uuid;
    g_free(uuid);
    return id;
}

}  // namespace

Pipeline::Pipeline(std::shared_ptr<KeywordSpotter> spotter, Callbacks callbacks, Config config)
    : spotter_(std::move(spotter)), callbacks_(std::move(callbacks)), config_(config),
      gate_(GateConfig()) {
    if (!spotter_) {
        struct NullSpotter final : KeywordSpotter {
            std::string version() const override { return {}; }
            std::vector<std::string> keywords() const override { return {}; }
            void reset() override {}
            void feed(const GatedBlock &) override {}
            KeywordHit poll() override { return {}; }
            bool available() const override { return false; }
            std::string lastError() const override { return "keyword model unavailable"; }
        };
        spotter_ = std::make_shared<NullSpotter>();
    }
    GateConfig gateConfig;
    gateConfig.threshold_dbfs = static_cast<double>(config_.gateThresholdDbfs);
    gateConfig.pre_roll_ms = config_.preRollMs;
    gateConfig.hold_ms = config_.holdMs;
    gate_ = EnergyGate(gateConfig);
    boundary_.min_ms = config_.minKeywordMs;
    boundary_.max_ms = config_.maxKeywordMs;
    boundary_.min_voiced_ms = config_.minVoicedMs;
    ring_.start(epoch_);
}

Pipeline::~Pipeline() { flushDebug(); }

void Pipeline::flushDebug() {
    if (debugPcm_.empty()) return;
    DebugSegment segment;
    segment.pcm = std::move(debugPcm_);
    segment.hit = debugHit_;
    segment.peakScore = debugPeak_;
    segment.hasPeakScore = debugHasPeak_;
    debugPcm_.clear();
    debugHit_ = false;
    debugPeak_ = 0.0;
    debugHasPeak_ = false;
    if (callbacks_.onDebugSegment) callbacks_.onDebugSegment(std::move(segment));
}

void Pipeline::setConfig(const Config &config) {
    const bool gateChanged = config.gateThresholdDbfs != config_.gateThresholdDbfs ||
                             config.preRollMs != config_.preRollMs || config.holdMs != config_.holdMs;
    const bool debugOff = config_.debugWake && !config.debugWake;
    config_ = config;
    boundary_.min_ms = config_.minKeywordMs;
    boundary_.max_ms = config_.maxKeywordMs;
    boundary_.min_voiced_ms = config_.minVoicedMs;
    if (gateChanged) {
        flushDebug();
        GateConfig gateConfig;
        gateConfig.threshold_dbfs = static_cast<double>(config_.gateThresholdDbfs);
        gateConfig.pre_roll_ms = config_.preRollMs;
        gateConfig.hold_ms = config_.holdMs;
        gate_ = EnergyGate(gateConfig);
    } else if (debugOff) {
        flushDebug();
    }
    invalidate();
    if (callbacks_.onRejected) callbacks_.onRejected("config_changed");
}

void Pipeline::invalidate() {
    ++epoch_;
    pending_.clear();
    awaitingId_.clear();
}

bool Pipeline::isCurrent(const SpeakerJob &job) const {
    return job.epoch == epoch_ && job.candidate.streamGeneration == ring_.generation() &&
           job.enrollment == enrolling_;
}

bool Pipeline::complete(const SpeakerJob &job, const std::string &status, const MatchResult *match) {
    if (!isCurrent(job) || job.enrollment || awaitingId_.empty() ||
        awaitingId_ != job.candidate.eventId)
        return false;
    if (match) {
        if (status != match->statusName()) return false;
        if (status == "matched" &&
            (match->status != MatchStatus::Matched || match->speakerId.empty()))
            return false;
    } else if (status != "timeout" && status != "unavailable") {
        return false;
    }
    awaitingId_.clear();
    resolve(job.candidate, status, match);
    return true;
}

void Pipeline::setEnrolling(bool enrolling) {
    if (enrolling_ == enrolling) return;
    invalidate();
    enrolling_ = enrolling;
}

void Pipeline::breakStream() {
    ++stats_.discontinuities;
    ++epoch_;
    resetState(epoch_);
}

void Pipeline::resetState(uint64_t generation) {
    flushDebug();
    ring_.start(generation);
    gate_ = EnergyGate(gate_.config());
    spotter_->reset();
    dedup_.clear();
    pending_.clear();
    awaitingId_.clear();
    stats_.streamGeneration = generation;
    haveFed_ = false;
}

bool Pipeline::deduplicated(SampleIndex anchor) const {
    const SampleIndex window = ms(std::max<int64_t>(config_.dedupMs, 0));
    if (window <= 0) return false;
    for (SampleIndex previous : dedup_)
        if (std::llabs(anchor - previous) < window) return true;
    return false;
}

void Pipeline::feed(const AudioChunk &chunk) {
    if (chunk.count == 0 || !chunk.pcm) return;
    if (haveFed_ && chunk.start != lastFed_) {
        ++stats_.discontinuities;
        ++epoch_;
        resetState(epoch_);
    }
    haveFed_ = true;
    lastFed_ = chunk.start + static_cast<SampleIndex>(chunk.count);

    for (size_t offset = 0; offset < chunk.count; offset += kBlockSamples) {
        const size_t take = std::min(kBlockSamples, chunk.count - offset);
        const SampleIndex start = chunk.start + static_cast<SampleIndex>(offset);
        ring_.append(start, chunk.pcm + offset, take);
        ++stats_.blocks;

        const GateOutput gated = gate_.process(start, chunk.pcm + offset, take);
        for (const auto &block : gated.blocks) {
            spotter_->feed(block);
            stats_.kwsSamples += block.pcm.size();
            if (config_.debugWake && callbacks_.onDebugSegment) {
                debugPcm_.insert(debugPcm_.end(), block.pcm.begin(), block.pcm.end());
                if (debugPcm_.size() >= kMaxDebugSamples) flushDebug();
            }
        }
        drainSpotter();
        // A closed or reset gate ends the audio the spotter has seen: its cache is dropped only after the
        // blocks of that window were consumed, so the tail silence is never replayed into the next pre-roll.
        for (const auto &event : gated.events) {
            if (event.type == GateEvent::Type::Opened) ++stats_.gateOpened;
            if (event.type == GateEvent::Type::Closed) {
                spotter_->flush();
                drainSpotter();
            }
            if (event.type == GateEvent::Type::Closed || event.type == GateEvent::Type::Reset) {
                flushDebug();
                spotter_->reset();
            }
        }
    }
    flushDeferred();
}

void Pipeline::drainSpotter() {
    for (KeywordHit hit = spotter_->poll(); hit.hit; hit = spotter_->poll()) {
        if (config_.debugWake) {
            debugHit_ = true;
            if (hit.hasScore) {
                debugPeak_ = debugHasPeak_ ? std::max(debugPeak_, hit.score) : hit.score;
                debugHasPeak_ = true;
            }
        }
        handleHit(hit);
    }
}

void Pipeline::handleHit(const KeywordHit &hit) {
    if (hit.anchor <= ring_.oldest() || hit.anchor > ring_.writeEnd()) {
        ++stats_.rejected;
        return;
    }
    if (deduplicated(hit.anchor)) {
        ++stats_.deduplicated;
        return;
    }
    dedup_.push_back(hit.anchor);
    const SampleIndex keep = ms(std::max<int64_t>(config_.dedupMs, 1000) * 2);
    while (!dedup_.empty() && hit.anchor - dedup_.front() > keep) dedup_.pop_front();

    Pending entry;
    entry.candidate.eventId = newEventId();
    entry.candidate.keyword = hit.keyword.empty() ? config_.keyword : hit.keyword;
    entry.candidate.keywordScore = hit.score;
    entry.candidate.hasKeywordScore = hit.hasScore;
    entry.candidate.timestampMs = monotonicMs();
    entry.candidate.streamGeneration = ring_.generation();
    entry.anchor = hit.anchor;
    entry.offsetMs = hit.offsetMs;
    entry.enrollment = enrolling_;
    entry.deferredSince = 0;

    if (enrolling_) {
        // Enrollment is not a wake: no candidate, no detected event; a problem is only reported.
        if (entry.candidate.keyword != config_.keyword) {
            ++stats_.rejected;
            if (callbacks_.onRejected) callbacks_.onRejected("wrong_keyword");
            return;
        }
    } else {
        ++stats_.candidates;
    }

    if (!enrolling_ && config_.speakerMode == "off") {
        announce(entry.candidate);
        resolve(entry.candidate, "unknown");
        return;
    }

    BoundaryResult bounds;
    PcmBuffer audio;
    if (ring_.read(ring_.generation(), {ring_.oldest(), ring_.writeEnd()}, audio))
        bounds = locateKeyword(audio, ring_.oldest(), entry.anchor, boundary_, entry.offsetMs);
    if (bounds.status == BoundaryResult::Status::NotReady) {
        // The estimated word end has not been captured yet: wait for it, but not forever.
        pending_.push_back(std::move(entry));
        return;
    }
    if (bounds.status != BoundaryResult::Status::Ok) {
        if (enrolling_) {
            ++stats_.rejected;
            if (callbacks_.onRejected) callbacks_.onRejected(bounds.reason());
            return;
        }
        announce(entry.candidate);
        resolve(entry.candidate, bounds.reason());
        return;
    }

    PcmBuffer keyword;
    if (!ring_.read(ring_.generation(), bounds.speaker, keyword)) {
        if (enrolling_) {
            if (callbacks_.onRejected) callbacks_.onRejected("uncertain_bounds");
            return;
        }
        announce(entry.candidate);
        resolve(entry.candidate, "uncertain_bounds");
        return;
    }

    SpeakerJob job;
    job.candidate = entry.candidate;
    job.candidate.hasKeywordEnd = true;
    job.candidate.keywordEndSample = bounds.keyword.end;
    job.pcm = std::move(keyword);
    job.enrollment = entry.enrollment;
    job.epoch = epoch_;

    dispatch(job);
}

void Pipeline::flushDeferred() {
    for (auto it = pending_.begin(); it != pending_.end();) {
        BoundaryResult bounds;
        PcmBuffer audio;
        const bool ready = ring_.read(ring_.generation(), {ring_.oldest(), ring_.writeEnd()}, audio);
        if (ready) bounds = locateKeyword(audio, ring_.oldest(), it->anchor, boundary_, it->offsetMs);
        if (bounds.status == BoundaryResult::Status::NotReady) {
            if (it->deferredSince == 0) it->deferredSince = monotonicMs();
            const int64_t waited = monotonicMs() - it->deferredSince;
            if (waited < kBoundaryWaitMs) {
                ++it;
                continue;
            }
        }
        Pending entry = std::move(*it);
        it = pending_.erase(it);
        if (bounds.status != BoundaryResult::Status::Ok) {
            if (entry.enrollment) {
                if (callbacks_.onRejected) callbacks_.onRejected(bounds.reason());
                continue;
            }
            announce(entry.candidate);
            resolve(entry.candidate, bounds.reason());
            continue;
        }
        PcmBuffer keyword;
        if (!ring_.read(ring_.generation(), bounds.speaker, keyword)) {
            if (entry.enrollment) {
                if (callbacks_.onRejected) callbacks_.onRejected("uncertain_bounds");
                continue;
            }
            announce(entry.candidate);
            resolve(entry.candidate, "uncertain_bounds");
            continue;
        }
        SpeakerJob job;
        job.candidate = entry.candidate;
        job.candidate.hasKeywordEnd = true;
        job.candidate.keywordEndSample = bounds.keyword.end;
        job.pcm = std::move(keyword);
        job.enrollment = entry.enrollment;
        job.epoch = epoch_;
        dispatch(job);
    }
}

void Pipeline::dispatch(SpeakerJob &job) {
    announce(job.candidate);
    if (!callbacks_.onJob || !callbacks_.onJob(job)) {
        ++stats_.busy;
        if (callbacks_.onRejected) callbacks_.onRejected("busy");
        if (!job.enrollment) resolve(job.candidate, "busy");
        return;
    }
    if (!job.enrollment) awaitingId_ = job.candidate.eventId;
}

void Pipeline::announce(const WakeCandidate &candidate) {
    if (enrolling_ || !callbacks_.onCandidate) return;
    callbacks_.onCandidate(candidate);
}

void Pipeline::resolve(const WakeCandidate &candidate, const std::string &status, const MatchResult *match) {
    WakeDetected result;
    result.eventId = candidate.eventId;
    result.keyword = candidate.keyword;
    result.keywordScore = candidate.keywordScore;
    result.hasKeywordScore = candidate.hasKeywordScore;
    result.timestampMs = candidate.timestampMs;
    result.hasKeywordEnd = candidate.hasKeywordEnd;
    result.keywordEndSample = candidate.keywordEndSample;
    result.streamGeneration = candidate.streamGeneration;
    result.status = status;
    if (match && (status == "matched" || status == "ambiguous" || status == "unknown")) {
        result.hasSpeakerScores = true;
        result.speakerScore = match->score;
        result.secondScore = match->secondScore;
    }
    if (status == "matched" && match && match->status == MatchStatus::Matched) {
        result.speakerId = match->speakerId;
        result.speakerName = match->speakerName;
    }
    const bool guest = !config_.rejectUnknownWake;
    result.accepted = status == "matched" || (guest && (status == "unknown" || status == "unenrolled"));
    if (!result.accepted) ++stats_.rejected;
    ++stats_.detected;
    if (callbacks_.onDetected) callbacks_.onDetected(result);
}

}  // namespace wake

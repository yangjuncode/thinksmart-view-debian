// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>

#include "pcm.hpp"

namespace wake {

struct BoundaryConfig {
    int64_t anchor_offset_ms = 0;
    int64_t min_ms = 650;
    int64_t max_ms = 1350;
    int64_t lead_silence_ms = 150;
    int64_t tail_speech_ms = 30;
    int64_t internal_gap_ms = 60;
    int64_t head_pad_ms = 20;
    int64_t tail_pad_ms = 60;
    int64_t min_voiced_ms = 400;
    double onset_dbfs = -40.0;
    double silent_dbfs = -50.0;
};

struct BoundaryResult {
    enum class Status { Ok, TooShort, UncertainBounds, NotReady };
    Status status = Status::UncertainBounds;
    SampleRange keyword;
    SampleRange speaker;
    size_t voicedSamples = 0;
    const char *reason() const {
        switch (status) {
            case Status::Ok: return "ok";
            case Status::TooShort: return "too_short";
            case Status::NotReady: return "not_ready";
            default: return "uncertain_bounds";
        }
    }
};

namespace detail {

inline double frameDbfs(const Sample *pcm, size_t count) {
    if (count == 0) return -120.0;
    double mean = static_cast<double>(sumSquares(pcm, count)) / static_cast<double>(count);
    if (mean <= 0.0) return -120.0;
    return 20.0 * std::log10(std::max(std::sqrt(mean), 1e-6) / 32768.0);
}

inline bool silentFrame(const Sample *pcm, const BoundaryConfig &config) {
    return frameDbfs(pcm, kBlockSamples) < config.silent_dbfs;
}

inline bool voicedFrame(const Sample *pcm, const BoundaryConfig &config) {
    return frameDbfs(pcm, kBlockSamples) >= config.onset_dbfs;
}

}  // namespace detail

// `audio` holds [start, start + audio.size()) of one stream generation; `anchor` is the KWS frame position and
// `offsetMs` the measured anchor-to-word-end distance of the model package.
inline BoundaryResult locateKeyword(const PcmBuffer &audio, SampleIndex start, SampleIndex anchor,
                                    const BoundaryConfig &config, int64_t offsetMs = 0) {
    BoundaryResult result;
    const SampleRange buffer{start, start + static_cast<SampleIndex>(audio.size())};
    if (anchor <= buffer.start || anchor > buffer.end) {
        result.status = BoundaryResult::Status::UncertainBounds;
        return result;
    }

    const SampleIndex end = anchor - ms(config.anchor_offset_ms + offsetMs);
    if (end > buffer.end) {
        result.status = BoundaryResult::Status::NotReady;
        return result;
    }
    if (end <= buffer.start) {
        result.status = BoundaryResult::Status::UncertainBounds;
        return result;
    }

    const SampleIndex lastFrame = end - kBlockSamples;
    if (lastFrame < buffer.start) {
        result.status = BoundaryResult::Status::TooShort;
        return result;
    }

    auto frameStart = [](SampleIndex sample) -> SampleIndex {
        const SampleIndex block = static_cast<SampleIndex>(kBlockSamples);
        return (sample / block) * block;
    };
    auto audible = [&](SampleIndex sample) {
        const SampleIndex frame = frameStart(sample);
        return frame >= buffer.start && frame + static_cast<SampleIndex>(kBlockSamples) <= buffer.end;
    };
    auto silentAt = [&](SampleIndex sample) {
        return audible(sample) &&
               detail::silentFrame(audio.data() + (frameStart(sample) - buffer.start), config);
    };
    auto voicedAt = [&](SampleIndex sample) {
        return audible(sample) &&
               detail::voicedFrame(audio.data() + (frameStart(sample) - buffer.start), config);
    };

    auto alignUp = [](SampleIndex sample) -> SampleIndex {
        const SampleIndex block = static_cast<SampleIndex>(kBlockSamples);
        return ((sample + block - 1) / block) * block;
    };
    auto alignDown = [](SampleIndex sample) -> SampleIndex {
        const SampleIndex block = static_cast<SampleIndex>(kBlockSamples);
        return (sample / block) * block;
    };
    const SampleIndex searchFrom = alignUp(std::max(buffer.start, end - ms(config.max_ms)));
    const SampleIndex latestStart = alignDown(end - ms(config.min_ms));
    if (latestStart < searchFrom) {
        result.status = BoundaryResult::Status::TooShort;
        return result;
    }

    auto frameSilent = [&](SampleIndex pos, SampleIndex limit) {
        if (pos < buffer.start || pos + static_cast<SampleIndex>(kBlockSamples) > limit) return false;
        return detail::silentFrame(audio.data() + (pos - buffer.start), config);
    };
    auto frameVoiced = [&](SampleIndex pos, SampleIndex limit) {
        if (pos < buffer.start || pos + static_cast<SampleIndex>(kBlockSamples) > limit) return false;
        return detail::voicedFrame(audio.data() + (pos - buffer.start), config);
    };

    // The calibrated end is the word end; the onset is searched backwards from it. Speech that continues
    // into an instruction never moves the word end, because the end comes from the model calibration.
    SampleIndex onset = -1;
    for (SampleIndex candidate = latestStart; candidate >= searchFrom; candidate -= static_cast<SampleIndex>(kBlockSamples)) {
        const SampleIndex leadStart = candidate - ms(config.lead_silence_ms);
        if (leadStart < buffer.start) continue;
        bool quietLead = true;
        for (SampleIndex probe = leadStart;
             probe + static_cast<SampleIndex>(kBlockSamples) <= candidate;
             probe += static_cast<SampleIndex>(kBlockSamples))
            if (!silentAt(probe)) {
                quietLead = false;
                break;
            }
        if (!quietLead) continue;

        SampleIndex resolved = -1;
        if (voicedAt(candidate)) {
            resolved = candidate;
        } else if (frameSilent(candidate - kBlockSamples, end) &&
                   !frameSilent(candidate, end) && !frameVoiced(candidate, end) &&
                   candidate + 2 * static_cast<SampleIndex>(kBlockSamples) <= end &&
                   frameVoiced(candidate + static_cast<SampleIndex>(kBlockSamples), end)) {
            const SampleIndex fineFrom = std::max(buffer.start, end - ms(config.max_ms));
            const SampleIndex fineTo = end - ms(config.min_ms);
            for (SampleIndex fine = candidate + static_cast<SampleIndex>(kBlockSamples);
                 fine >= candidate; fine -= ms(1)) {
                if (fine < fineFrom) break;
                if (fine > fineTo) continue;
                bool quiet = true;
                for (SampleIndex probe = fine - ms(config.lead_silence_ms);
                     probe < fine;
                     probe += static_cast<SampleIndex>(kBlockSamples))
                    if (!frameSilent(probe, end)) {
                        quiet = false;
                        break;
                    }
                if (!quiet || !frameVoiced(fine, end) ||
                    !frameVoiced(fine + static_cast<SampleIndex>(kBlockSamples), end))
                    continue;
                resolved = fine;
                break;
            }
        }
        if (resolved < 0) continue;

        // The word must be voiced right up to its end: the last tail_speech_ms before the end are loud.
        bool tailVoiced = false;
        for (SampleIndex probe = end - ms(config.tail_speech_ms) - kBlockSamples;
             probe + static_cast<SampleIndex>(kBlockSamples) <= end;
             probe += static_cast<SampleIndex>(kBlockSamples))
            if (voicedAt(probe)) tailVoiced = true;
        if (!tailVoiced) continue;

        // A silent stretch of at least the lead-silence length inside the word is a second onset.
        bool repeated = false;
        SampleIndex silentRun = -1;
        for (SampleIndex probe = resolved;
             probe + static_cast<SampleIndex>(kBlockSamples) <= end;
             probe += static_cast<SampleIndex>(kBlockSamples)) {
            if (frameSilent(probe, end)) {
                if (silentRun < 0) silentRun = probe;
                continue;
            }
            if (silentRun >= 0 && probe - silentRun >= ms(config.lead_silence_ms)) {
                repeated = true;
                break;
            }
            silentRun = -1;
        }
        if (repeated) continue;
        onset = resolved;
        break;
    }

    if (onset < 0) {
        result.status = BoundaryResult::Status::UncertainBounds;
        return result;
    }

    const SampleIndex voicedFrom = onset + ms(config.head_pad_ms);
    const SampleIndex voicedTo = end - ms(config.tail_pad_ms);
    if (voicedTo <= voicedFrom) {
        result.status = BoundaryResult::Status::TooShort;
        return result;
    }
    size_t voiced = 0;
    for (SampleIndex probe = voicedFrom; probe + static_cast<SampleIndex>(kBlockSamples) <= voicedTo;
         probe += static_cast<SampleIndex>(kBlockSamples))
        if (frameVoiced(probe, voicedTo)) voiced += kBlockSamples;
    result.voicedSamples = voiced;
    result.keyword = {onset, end};
    if (voiced < static_cast<size_t>(ms(config.min_voiced_ms))) {
        result.status = BoundaryResult::Status::TooShort;
        return result;
    }
    result.speaker = {voicedFrom, voicedTo};
    result.status = BoundaryResult::Status::Ok;
    return result;
}

}  // namespace wake

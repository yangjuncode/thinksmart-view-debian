// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <vector>

#include "pcm.hpp"

namespace wake {

struct GateConfig {
    double threshold_dbfs = -48.0;
    int64_t pre_roll_ms = 160;
    int64_t hold_ms = 800;
};

struct GateEvent {
    enum class Type { Opened, Closed, Reset };
    Type type = Type::Opened;
    SampleIndex at = 0;
};

struct GatedBlock {
    SampleRange range;
    PcmBuffer pcm;
};

struct GateOutput {
    std::vector<GatedBlock> blocks;
    std::vector<GateEvent> events;
};

class EnergyGate {
public:
    explicit EnergyGate(const GateConfig &config = {});

    const GateConfig &config() const { return config_; }
    bool open() const { return open_; }
    uint64_t opened() const { return opened_; }

    GateOutput reset(SampleIndex at);
    GateOutput process(SampleIndex start, const Sample *pcm, size_t count);

private:
    void pushHistory(SampleIndex start, const Sample *pcm, size_t count);
    void trimHistory(SampleIndex currentWindow);
    void emit(GateOutput &out, SampleRange range);
    bool aboveThreshold(const Sample *window) const;

    GateConfig config_;
    int64_t threshold_sum_ = 0;
    size_t history_capacity_ = 0;
    std::deque<Sample> history_;
    SampleIndex history_start_ = 0;
    PcmBuffer partial_;
    SampleIndex partial_start_ = 0;
    bool have_partial_ = false;
    bool open_ = false;
    SampleIndex last_above_ = 0;
    SampleIndex next_ = 0;
    bool have_next_ = false;
    uint64_t opened_ = 0;
};

inline EnergyGate::EnergyGate(const GateConfig &config) : config_(config) {
    double amplitude = std::pow(10.0, config_.threshold_dbfs / 20.0) * 32768.0;
    threshold_sum_ = static_cast<int64_t>(amplitude * amplitude * static_cast<double>(kWindowSamples));
    int64_t pre_roll = std::max<int64_t>(config_.pre_roll_ms, 0) * static_cast<int64_t>(kSamplesPerMs);
    history_capacity_ = static_cast<size_t>(pre_roll) + kWindowSamples;
}

inline bool EnergyGate::aboveThreshold(const Sample *window) const {
    return sumSquares(window, kWindowSamples) >= threshold_sum_;
}

inline void EnergyGate::pushHistory(SampleIndex start, const Sample *pcm, size_t count) {
    if (history_.empty()) history_start_ = start;
    if (history_start_ + static_cast<SampleIndex>(history_.size()) != start) {
        history_.clear();
        history_start_ = start;
    }
    history_.insert(history_.end(), pcm, pcm + count);
}

inline void EnergyGate::trimHistory(SampleIndex currentWindow) {
    const SampleIndex keepFrom = currentWindow - static_cast<SampleIndex>(history_capacity_) +
                                 static_cast<SampleIndex>(kWindowSamples);
    while (!history_.empty() && history_start_ < keepFrom && history_.size() > history_capacity_) {
        history_.pop_front();
        ++history_start_;
    }
}

inline void EnergyGate::emit(GateOutput &out, SampleRange range) {
    if (range.empty() || range.start < history_start_) return;
    const SampleIndex available = history_start_ + static_cast<SampleIndex>(history_.size());
    if (available < range.end) return;
    auto begin = history_.begin() + static_cast<std::ptrdiff_t>(range.start - history_start_);
    GatedBlock block;
    block.range = range;
    block.pcm.assign(begin, begin + static_cast<std::ptrdiff_t>(range.length()));
    out.blocks.push_back(std::move(block));
}

inline GateOutput EnergyGate::reset(SampleIndex at) {
    GateOutput out;
    if (open_) out.events.push_back({GateEvent::Type::Closed, at});
    out.events.push_back({GateEvent::Type::Reset, at});
    history_.clear();
    history_start_ = at;
    partial_.clear();
    have_partial_ = false;
    open_ = false;
    last_above_ = at;
    next_ = at;
    have_next_ = true;
    return out;
}

inline GateOutput EnergyGate::process(SampleIndex start, const Sample *pcm, size_t count) {
    GateOutput out;
    if (count == 0 || !pcm) return out;
    if (have_next_ && start != next_) out = reset(start);
    have_next_ = true;
    next_ = start + static_cast<SampleIndex>(count);

    size_t offset = 0;
    SampleIndex pos = start;
    while (offset < count) {
        if (!have_partial_) {
            partial_.clear();
            partial_start_ = pos;
            have_partial_ = true;
        }
        size_t take = std::min(kWindowSamples - partial_.size(), count - offset);
        pushHistory(pos, pcm + offset, take);
        partial_.insert(partial_.end(), pcm + offset, pcm + offset + take);
        offset += take;
        pos += static_cast<SampleIndex>(take);
        if (partial_.size() < kWindowSamples) break;

        const SampleIndex window = partial_start_;
        const bool loud = aboveThreshold(partial_.data());
        partial_.clear();
        have_partial_ = false;
        if (loud) last_above_ = window;
        if (!open_) {
            if (loud) {
                open_ = true;
                ++opened_;
                const SampleIndex from = std::max(window - static_cast<SampleIndex>(config_.pre_roll_ms) *
                                                             static_cast<SampleIndex>(kSamplesPerMs),
                                                  history_start_);
                out.events.push_back({GateEvent::Type::Opened, window});
                emit(out, {from, window + static_cast<SampleIndex>(kWindowSamples)});
            }
        } else {
            emit(out, {window, window + static_cast<SampleIndex>(kWindowSamples)});
            const SampleIndex hold = static_cast<SampleIndex>(config_.hold_ms *
                                                             static_cast<int64_t>(kSamplesPerMs));
            // The window that opened the gate is the last one above the threshold: with hold 0 the gate closes
            // on the first quiet window after it, never in the same window that opened it.
            if (!loud && window > last_above_ && window - last_above_ >= hold) {
                open_ = false;
                out.events.push_back({GateEvent::Type::Closed, window});
            }
        }
        trimHistory(window);
    }
    return out;
}

}  // namespace wake

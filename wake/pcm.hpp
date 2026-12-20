// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <time.h>
#include <vector>

namespace wake {

constexpr int kSampleRate = 16000;
constexpr int kChannels = 1;
constexpr size_t kSamplesPerMs = kSampleRate / 1000;
constexpr size_t kBlockSamples = 10 * kSamplesPerMs;
constexpr size_t kWindowSamples = 2 * kBlockSamples;
constexpr size_t kRingSamples = 3 * kSampleRate;

using Sample = int16_t;
using SampleIndex = int64_t;
using PcmBuffer = std::vector<Sample>;

struct SampleRange {
    SampleIndex start = 0;
    SampleIndex end = 0;
    size_t length() const { return end > start ? static_cast<size_t>(end - start) : 0; }
    bool empty() const { return end <= start; }
    bool operator==(const SampleRange &other) const { return start == other.start && end == other.end; }
};

inline int64_t monotonicMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

inline SampleIndex ms(int64_t milliseconds) {
    return milliseconds * static_cast<int64_t>(kSamplesPerMs);
}

inline int64_t sumSquares(const Sample *pcm, size_t count) {
    int64_t sum = 0;
    for (size_t i = 0; i < count; ++i) {
        int64_t v = pcm[i];
        sum += v * v;
    }
    return sum;
}

}  // namespace wake

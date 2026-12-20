// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gio/gio.h>

#include "pcm.hpp"

namespace wake {

constexpr size_t kCaptureBlock = 160;
constexpr size_t kCaptureBlocks = 64;
constexpr size_t kCaptureCapacity = kCaptureBlock * kCaptureBlocks;

struct CaptureStatus {
    bool audioHealthy = false;
    bool connected = false;
    bool listening = false;
    uint64_t generation = 0;
    uint64_t dropped = 0;
    uint64_t samples = 0;
    uint64_t upstreamDiscontinuities = 0;
    uint64_t ringOverflows = 0;
    std::string error;
};

struct AudioHealth {
    bool healthy = false;
    bool enhancementEnabled = false;
    bool aecEnabled = false;
    bool captureActive = false;
    bool enhancementActive = false;
};

bool parseAudioHealth(GVariant *status, AudioHealth &health);

class CaptureCore {
public:
    enum class Action { None, Connect, Disconnect };
    enum class Discontinuity { Upstream, RingOverflow };
    using Consume = std::function<void(uint64_t, const Sample *, size_t)>;

    explicit CaptureCore(Consume consume, size_t capacity = kCaptureCapacity);
    ~CaptureCore();
    CaptureCore(const CaptureCore &) = delete;
    CaptureCore &operator=(const CaptureCore &) = delete;

    void setEnabled(bool on);
    Action update(const AudioHealth &health);
    void setStream(bool valid, std::string error);
    void setSource(bool valid, std::string error);
    Action streamLost(std::string error);
    void push(const Sample *pcm, size_t count);
    void markDiscontinuity(Discontinuity reason = Discontinuity::Upstream);
    bool drain();
    CaptureStatus status() const;

private:
    void bumpLocked();
    void reconcileLocked();
    bool runningLocked() const;

    Consume consume_;
    const size_t capacity_;
    std::vector<Sample> ring_;
    std::vector<uint64_t> tags_;
    std::atomic<size_t> write_{0};
    std::atomic<size_t> read_{0};
    std::atomic<uint64_t> epoch_{0};
    std::atomic<uint64_t> sampledEpoch_{0};
    std::atomic<uint64_t> upstreamDiscontinuities_{0};
    std::atomic<uint64_t> ringOverflows_{0};
    std::atomic<uint64_t> samples_{0};
    mutable std::mutex state_;
    mutable std::mutex delivery_;
    bool enabled_ = false;
    bool connected_ = false;
    bool listening_ = false;
    bool streamValid_ = false;
    bool sourceValid_ = false;
    AudioHealth health_;
    std::string error_;
    std::vector<Sample> staging_;
};

class AudioCapture {
public:
    using Consume = CaptureCore::Consume;

    AudioCapture(GDBusConnection *session, Consume consume);
    ~AudioCapture();
    AudioCapture(const AudioCapture &) = delete;
    AudioCapture &operator=(const AudioCapture &) = delete;

    void setEnabled(bool on);
    CaptureStatus status() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

}  // namespace wake

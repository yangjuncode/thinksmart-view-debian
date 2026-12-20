// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "pipeline.hpp"
#include "speaker_engine.hpp"

namespace wake {

struct SpeakerResult {
    SpeakerJob job;
    uint64_t generation = 0;
    std::vector<float> embedding;
    std::string error;
};

class SpeakerWorker {
public:
    using Factory = std::function<std::shared_ptr<SpeakerEngine>()>;

    static constexpr int64_t kTimeoutMs = 1200;

    explicit SpeakerWorker(std::function<void()> onReady = {});
    ~SpeakerWorker();
    SpeakerWorker(const SpeakerWorker &) = delete;
    SpeakerWorker &operator=(const SpeakerWorker &) = delete;

    bool submit(const SpeakerJob &job, uint64_t generation, Factory factory);
    std::optional<SpeakerResult> poll(int64_t nowMs);
    void invalidate();
    uint64_t calls() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace wake

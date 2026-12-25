// SPDX-License-Identifier: GPL-3.0-or-later
#include "speaker_worker.hpp"

#include <atomic>
#include <utility>

#include <sys/resource.h>

namespace wake {
namespace {

void lowerPriority() { setpriority(PRIO_PROCESS, 0, 10); }

}  // namespace

struct SpeakerWorker::State {
    mutable std::mutex mutex;
    std::condition_variable ready;
    std::thread thread;
    std::atomic<uint64_t> calls{0};
    bool stopping = false;

    std::optional<SpeakerResult> active;
    PcmBuffer pcm;
    Factory factory;
    bool running = false;
    bool finished = false;
    const std::function<void()> onReady;

    explicit State(std::function<void()> notify)
        : onReady(std::move(notify)) {}

    void clear() noexcept {
        active.reset();
        pcm.clear();
        factory = nullptr;
        finished = false;
    }

    void loop() {
        lowerPriority();
        for (;;) {
            Factory taskFactory;
            PcmBuffer taskPcm;
            int64_t timestampMs = 0;
            {
                std::unique_lock<std::mutex> lock(mutex);
                ready.wait(lock, [this] {
                    return stopping || (active && !running && !finished);
                });
                if (stopping) return;
                running = true;
                taskFactory = std::move(factory);
                taskPcm = std::move(pcm);
                timestampMs = active->job.candidate.timestampMs;
            }

            std::string error;
            std::vector<float> embedding;
            try {
                const auto engine = taskFactory();
                if (!engine || !engine->available()) {
                    error = "unavailable";
                } else {
                    calls.fetch_add(1, std::memory_order_relaxed);
                    if (!engine->embed(taskPcm, embedding, &error)) {
                        embedding.clear();
                        if (error.empty()) error = "unavailable";
                    }
                }
            } catch (...) {
                embedding.clear();
                error = "unavailable";
            }
            taskPcm.clear();
            taskFactory = nullptr;

            const int64_t completedAt = monotonicMs();
            bool published = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                running = false;
                if (active) {
                    if (completedAt >= timestampMs + SpeakerWorker::kTimeoutMs) {
                        active->embedding.clear();
                        active->error = "timeout";
                    } else {
                        active->embedding = std::move(embedding);
                        active->error = std::move(error);
                    }
                    finished = true;
                    published = true;
                }
                ready.notify_all();
            }
            if (published && onReady) onReady();
        }
    }
};

SpeakerWorker::SpeakerWorker(std::function<void()> onReady)
    : state_(std::make_shared<State>(std::move(onReady))) {
    std::shared_ptr<State> state = state_;
    state->thread = std::thread([state] { state->loop(); });
}

SpeakerWorker::~SpeakerWorker() {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->stopping = true;
        state_->clear();
    }
    state_->ready.notify_all();
    if (state_->thread.joinable()) state_->thread.join();
}

bool SpeakerWorker::submit(const SpeakerJob &job, uint64_t generation, Factory factory) {
    if (!factory) return false;
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->active || state_->running) return false;
    SpeakerResult out;
    out.job.candidate = job.candidate;
    out.job.enrollment = job.enrollment;
    out.job.epoch = job.epoch;
    out.generation = generation;
    state_->active = std::move(out);
    state_->pcm = job.pcm;
    state_->factory = std::move(factory);
    state_->finished = false;
    state_->ready.notify_one();
    return true;
}

std::optional<SpeakerResult> SpeakerWorker::poll(int64_t nowMs) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->active) return std::nullopt;
    if (state_->finished) {
        SpeakerResult out = std::move(*state_->active);
        state_->clear();
        return out;
    }
    if (nowMs < state_->active->job.candidate.timestampMs + SpeakerWorker::kTimeoutMs) return std::nullopt;
    SpeakerResult out = std::move(*state_->active);
    state_->clear();
    out.embedding.clear();
    out.error = "timeout";
    return out;
}

void SpeakerWorker::invalidate() {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->clear();
}

uint64_t SpeakerWorker::calls() const { return state_->calls.load(std::memory_order_relaxed); }

}  // namespace wake

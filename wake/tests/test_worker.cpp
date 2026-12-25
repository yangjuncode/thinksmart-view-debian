// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "speaker_worker.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);            \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        const auto _a = (a);                                                     \
        const auto _b = (b);                                                     \
        if (!(_a == _b)) {                                                       \
            std::printf("FAIL %s:%d %s != %s\n", __FILE__, __LINE__, #a, #b);     \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

int64_t nowMs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

struct FakeEngine : wake::SpeakerEngine {
    std::mutex mutex;
    std::atomic<int> embeds{0};
    std::atomic<bool> ready{true};
    std::atomic<bool> fail{false};
    std::atomic<bool> block{false};
    std::vector<wake::Sample> seen;
    std::vector<float> output{1.0f, 2.0f};

    void release() { block.store(false); }

    std::string version() const override { return "fake-1"; }
    uint32_t featureVersion() const override { return 1; }
    size_t dimensions() const override { return output.size(); }
    bool available() const override { return ready.load(); }

    bool embed(const wake::PcmBuffer &keyword, std::vector<float> &out, std::string *error) override {
        {
            std::lock_guard<std::mutex> guard(mutex);
            seen = keyword;
        }
        embeds.fetch_add(1);
        while (block.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (fail.load()) {
            if (error) *error = "embed failed";
            return false;
        }
        out = output;
        return true;
    }
};

wake::SpeakerJob jobOf(int64_t timestamp, size_t samples = 320) {
    wake::SpeakerJob job;
    job.candidate.eventId = "event-" + std::to_string(timestamp);
    job.candidate.keyword = "xiaohong";
    job.candidate.keywordScore = 0.9;
    job.candidate.timestampMs = timestamp;
    job.pcm.assign(samples, static_cast<wake::Sample>(timestamp % 1000));
    return job;
}

bool waitResult(wake::SpeakerWorker &worker, std::optional<wake::SpeakerResult> &out,
                int attempts = 400) {
    for (int i = 0; i < attempts; ++i) {
        out = worker.poll(nowMs());
        if (out) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

bool waitEmbeds(const std::shared_ptr<FakeEngine> &engine) {
    for (int i = 0; i < 400 && engine->embeds.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return engine->embeds.load() == 1;
}

void testSuccessAndSnapshot() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    const int64_t ts = nowMs();
    wake::SpeakerJob job = jobOf(ts);
    CHECK(worker.submit(job, 7, [engine] { return std::static_pointer_cast<wake::SpeakerEngine>(engine); }));
    job.pcm[0] = 12345;
    job.pcm.clear();
    std::optional<wake::SpeakerResult> result;
    CHECK(waitResult(worker, result));
    if (!result) return;
    CHECK_EQ(result->generation, 7u);
    CHECK(result->error.empty());
    CHECK(result->embedding.size() == 2);
    CHECK(result->job.pcm.empty());
    CHECK_EQ(result->job.candidate.eventId, "event-" + std::to_string(ts));
    CHECK_EQ(result->job.candidate.timestampMs, ts);
    CHECK_EQ(worker.calls(), 1u);
    CHECK(engine->embeds.load() == 1);
    CHECK(!engine->seen.empty());
    if (!engine->seen.empty()) CHECK(engine->seen.front() == static_cast<wake::Sample>(ts % 1000));
    CHECK(waitResult(worker, result, 5) == false);
}

void testBusy() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    engine->block.store(true);
    auto factory = [engine] { return std::static_pointer_cast<wake::SpeakerEngine>(engine); };
    const int64_t ts = nowMs();
    CHECK(worker.submit(jobOf(ts), 1, factory));
    CHECK(!worker.submit(jobOf(ts + 100), 2, factory));
    engine->release();
    std::optional<wake::SpeakerResult> result;
    CHECK(waitResult(worker, result));
    CHECK(result && result->job.candidate.timestampMs == ts);
}

void testBusyUntilPolled() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    auto factory = [engine] { return std::static_pointer_cast<wake::SpeakerEngine>(engine); };
    const int64_t ts = nowMs();
    CHECK(worker.submit(jobOf(ts), 1, factory));
    CHECK(waitEmbeds(engine));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!worker.submit(jobOf(ts + 100), 2, factory));
    std::optional<wake::SpeakerResult> result = worker.poll(nowMs());
    CHECK(result && result->job.candidate.timestampMs == ts);
    const int64_t ts2 = nowMs();
    CHECK(worker.submit(jobOf(ts2), 3, factory));
    std::optional<wake::SpeakerResult> second;
    CHECK(waitResult(worker, second));
    CHECK(second && second->job.candidate.timestampMs == ts2);
}

void testTimeoutOnce() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    engine->block.store(true);
    auto factory = [engine] { return std::static_pointer_cast<wake::SpeakerEngine>(engine); };
    const int64_t ts = nowMs();
    wake::SpeakerJob job = jobOf(ts);
    job.enrollment = true;
    job.epoch = 9;
    CHECK(worker.submit(job, 4, factory));
    CHECK(waitEmbeds(engine));
    std::optional<wake::SpeakerResult> result = worker.poll(ts + 1201);
    CHECK(result && result->error == "timeout");
    CHECK(result && result->job.pcm.empty());
    CHECK(result && result->job.candidate.timestampMs == ts);
    CHECK(result && result->job.candidate.eventId == "event-" + std::to_string(ts));
    CHECK(result && result->job.enrollment);
    CHECK(result && result->job.epoch == 9);
    CHECK(result && result->generation == 4);
    CHECK(result && result->embedding.empty());
    CHECK(worker.poll(ts + 1201) == std::nullopt);
    CHECK(!worker.submit(jobOf(ts + 50), 2, factory));
    engine->release();
    bool accepted = false;
    for (int i = 0; i < 400 && !accepted; ++i) {
        accepted = worker.submit(jobOf(nowMs()), 2, factory);
        if (!accepted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(accepted);
    std::optional<wake::SpeakerResult> second;
    CHECK(waitResult(worker, second));
    CHECK(second && second->generation == 2);
    CHECK(second && second->error.empty());
}

void testExpiredAndLatePoll() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    auto factory = [engine] { return std::static_pointer_cast<wake::SpeakerEngine>(engine); };
    const int64_t expired = nowMs() - 5000;
    CHECK(worker.submit(jobOf(expired), 1, factory));
    CHECK(waitEmbeds(engine));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::optional<wake::SpeakerResult> result = worker.poll(nowMs());
    CHECK(result && result->error == "timeout");
    CHECK(result && result->embedding.empty());
    CHECK(result && result->job.pcm.empty());
    CHECK(result && result->job.candidate.timestampMs == expired);
    CHECK(result && result->job.candidate.eventId == "event-" + std::to_string(expired));
    CHECK(worker.poll(nowMs()) == std::nullopt);

    FakeEngine slow;
    auto slowEngine = std::make_shared<FakeEngine>();
    const int64_t fresh = nowMs();
    CHECK(worker.submit(jobOf(fresh), 2,
                        [slowEngine] { return std::static_pointer_cast<wake::SpeakerEngine>(slowEngine); }));
    CHECK(waitEmbeds(slowEngine));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::optional<wake::SpeakerResult> late = worker.poll(fresh + 100000);
    CHECK(late && late->error.empty());
    CHECK(late && late->embedding.size() == 2);
    CHECK(late && late->job.candidate.timestampMs == fresh);
    CHECK(worker.poll(fresh + 100000) == std::nullopt);
}

void testUnavailableAndFailing() {
    wake::SpeakerWorker worker;
    auto missing = std::make_shared<FakeEngine>();
    missing->ready.store(false);
    CHECK(worker.submit(jobOf(nowMs()), 1,
                        [missing] { return std::static_pointer_cast<wake::SpeakerEngine>(missing); }));
    std::optional<wake::SpeakerResult> result;
    CHECK(waitResult(worker, result));
    CHECK(result && result->error == "unavailable");
    CHECK(result && result->job.pcm.empty());
    CHECK_EQ(worker.calls(), 0u);

    auto failing = std::make_shared<FakeEngine>();
    failing->fail.store(true);
    CHECK(worker.submit(jobOf(nowMs()), 2,
                        [failing] { return std::static_pointer_cast<wake::SpeakerEngine>(failing); }));
    CHECK(waitResult(worker, result));
    CHECK(result && result->error == "embed failed");
    CHECK(failing->embeds.load() == 1);

    CHECK(worker.submit(jobOf(nowMs()), 3,
                        []() -> std::shared_ptr<wake::SpeakerEngine> { return nullptr; }));
    CHECK(waitResult(worker, result));
    CHECK(result && result->error == "unavailable");
}

void testInvalidate() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    engine->block.store(true);
    auto factory = [engine] { return std::static_pointer_cast<wake::SpeakerEngine>(engine); };
    const int64_t ts = nowMs();
    CHECK(worker.submit(jobOf(ts), 1, factory));
    CHECK(waitEmbeds(engine));
    worker.invalidate();
    std::optional<wake::SpeakerResult> result;
    CHECK(worker.poll(nowMs() + 5000) == std::nullopt);
    CHECK(!worker.submit(jobOf(nowMs()), 2, factory));
    engine->release();
    bool accepted = false;
    const int64_t ts2 = nowMs();
    for (int i = 0; i < 400 && !accepted; ++i) {
        accepted = worker.submit(jobOf(ts2), 2, factory);
        if (!accepted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(accepted);
    std::optional<wake::SpeakerResult> second;
    CHECK(waitResult(worker, second));
    CHECK(second && second->generation == 2);
    CHECK(second && second->job.candidate.timestampMs == ts2);
}

void testReuse() {
    wake::SpeakerWorker worker;
    auto engine = std::make_shared<FakeEngine>();
    std::atomic<int> creations{0};
    auto factory = [engine, &creations] {
        creations.fetch_add(1);
        return std::static_pointer_cast<wake::SpeakerEngine>(engine);
    };
    for (int i = 0; i < 3; ++i) {
        const int64_t ts = nowMs();
        CHECK(worker.submit(jobOf(ts), static_cast<uint64_t>(i), factory));
        std::optional<wake::SpeakerResult> result;
        CHECK(waitResult(worker, result));
        CHECK(result && result->generation == static_cast<uint64_t>(i));
    }
    CHECK_EQ(worker.calls(), 3u);
    CHECK(engine->embeds.load() == 3);
    CHECK(creations.load() == 3);
}

}  // namespace

int main() {
    testSuccessAndSnapshot();
    testBusy();
    testBusyUntilPolled();
    testTimeoutOnce();
    testExpiredAndLatePoll();
    testUnavailableAndFailing();
    testInvalidate();
    testReuse();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all worker checks passed\n");
    return 0;
}

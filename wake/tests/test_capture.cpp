// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <atomic>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <glib.h>

#include "audio_capture.hpp"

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

struct Delivered {
    uint64_t generation = 0;
    wake::PcmBuffer pcm;
};

wake::AudioHealth healthy() {
    wake::AudioHealth health;
    health.healthy = true;
    health.enhancementEnabled = true;
    health.aecEnabled = true;
    health.captureActive = true;
    health.enhancementActive = true;
    return health;
}

GVariant *statusOf(const char *healthy, const char *enhancement, const char *aec, const char *capture,
                   const char *enhancementActive) {
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    auto add = [&](const char *key, const char *value) {
        if (value) g_variant_builder_add(&builder, "{sv}", key, g_variant_new_boolean(!std::strcmp(value, "1")));
    };
    add("Healthy", healthy);
    add("EnhancementEnabled", enhancement);
    add("AecEnabled", aec);
    add("CaptureActive", capture);
    add("EnhancementActive", enhancementActive);
    GVariant *dict = g_variant_builder_end(&builder);
    GVariant *tuple = g_variant_new_tuple(&dict, 1);
    return g_variant_ref_sink(tuple);
}

void testHealthParsing() {
    wake::AudioHealth health;
    GVariant *full = statusOf("1", "1", "1", "1", "1");
    CHECK(wake::parseAudioHealth(full, health));
    CHECK(health.healthy && health.enhancementEnabled && health.aecEnabled);
    CHECK(health.captureActive && health.enhancementActive);
    g_variant_unref(full);

    const char *missing[][5] = {
        {nullptr, "1", "1", "1", "1"}, {"1", nullptr, "1", "1", "1"}, {"1", "1", nullptr, "1", "1"},
        {"1", "1", "1", nullptr, "1"}, {"1", "1", "1", "1", nullptr},
    };
    for (const auto &fields : missing) {
        GVariant *partial = statusOf(fields[0], fields[1], fields[2], fields[3], fields[4]);
        wake::AudioHealth replacement;
        replacement.healthy = false;
        CHECK(!wake::parseAudioHealth(partial, replacement));
        CHECK(!replacement.healthy);
        g_variant_unref(partial);
    }

    wake::AudioHealth off;
    GVariant *disabled = statusOf("0", "1", "1", "1", "1");
    CHECK(wake::parseAudioHealth(disabled, off));
    CHECK(!off.healthy);
    g_variant_unref(disabled);

    CHECK(!wake::parseAudioHealth(nullptr, off));
}

GVariant *statusWithPlayback(const char *aecActive, const char *referenceActive) {
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    auto add = [&](const char *key, const char *value) {
        g_variant_builder_add(&builder, "{sv}", key, g_variant_new_boolean(!std::strcmp(value, "1")));
    };
    add("Healthy", "1");
    add("EnhancementEnabled", "1");
    add("AecEnabled", "1");
    add("CaptureActive", "1");
    add("EnhancementActive", "1");
    add("AecActive", aecActive);
    add("ReferenceActive", referenceActive);
    GVariant *dict = g_variant_builder_end(&builder);
    return g_variant_ref_sink(g_variant_new_tuple(&dict, 1));
}

struct Harness {
    std::vector<Delivered> delivered;
    std::unique_ptr<wake::CaptureCore> core;

    explicit Harness(size_t capacity = 0) {
        auto consume = [this](uint64_t generation, const wake::Sample *pcm, size_t count) {
            Delivered item;
            item.generation = generation;
            item.pcm.assign(pcm, pcm + count);
            delivered.push_back(std::move(item));
        };
        core = std::make_unique<wake::CaptureCore>(consume, capacity);
    }

    wake::PcmBuffer ramp(size_t count, int start) {
        wake::PcmBuffer pcm(count);
        for (size_t i = 0; i < count; ++i) pcm[i] = static_cast<wake::Sample>(start + static_cast<int>(i));
        return pcm;
    }

    size_t count() const { return delivered.size(); }
};

void testGateBeforeListening() {
    Harness harness;
    wake::AudioHealth health = healthy();
    health.captureActive = false;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(health);
    CHECK(harness.core->status().connected);
    harness.core->push(harness.ramp(320, 0).data(), 320);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(0));
    harness.core->push(harness.ramp(320, 0).data(), 320);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(0));
    CHECK(!harness.core->status().listening);
}

void testMissingFieldNoInference() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    wake::AudioHealth health = healthy();
    health.enhancementActive = false;
    harness.core->update(health);
    harness.core->push(harness.ramp(320, 0).data(), 320);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(0));
    CHECK(!harness.core->status().listening);
}

void testWrongSourceNoInference() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    wake::AudioHealth health = healthy();
    harness.core->update(health);
    CHECK(harness.core->status().connected);
    CHECK(!harness.core->status().listening);
    harness.core->push(harness.ramp(wake::kCaptureBlock, 0).data(), wake::kCaptureBlock);
    harness.core->drain();
    CHECK(harness.core->status().listening);
    const size_t before = harness.count();
    CHECK_EQ(before, static_cast<size_t>(1));
    harness.core->setSource(false, "wrong link source");
    CHECK(!harness.core->status().listening);
    CHECK_EQ(harness.core->status().error, std::string("wrong link source"));
    harness.core->push(harness.ramp(wake::kCaptureBlock, 500).data(), wake::kCaptureBlock);
    CHECK_EQ(harness.count(), before);
}

void testPlaybackDoesNotBump() {
    wake::AudioHealth idle;
    wake::AudioHealth playing;
    GVariant *idleVariant = statusWithPlayback("0", "0");
    GVariant *playingVariant = statusWithPlayback("1", "1");
    CHECK(wake::parseAudioHealth(idleVariant, idle));
    CHECK(wake::parseAudioHealth(playingVariant, playing));
    g_variant_unref(idleVariant);
    g_variant_unref(playingVariant);
    CHECK(idle.healthy == playing.healthy);
    CHECK(idle.enhancementEnabled == playing.enhancementEnabled);
    CHECK(idle.aecEnabled == playing.aecEnabled);
    CHECK(idle.captureActive == playing.captureActive);
    CHECK(idle.enhancementActive == playing.enhancementActive);

    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(idle);
    const uint64_t before = harness.core->status().generation;
    harness.core->update(playing);
    harness.core->update(idle);
    CHECK_EQ(harness.core->status().generation, before);
    harness.core->push(harness.ramp(wake::kCaptureBlock, 0).data(), wake::kCaptureBlock);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(1));
    CHECK_EQ(harness.core->status().generation, before);
    if (harness.count() == 1) CHECK_EQ(harness.delivered.front().generation, before);
}

void testDiscontinuitySplits() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    const uint64_t before = harness.core->status().generation;
    harness.core->push(harness.ramp(wake::kCaptureBlock, 0).data(), wake::kCaptureBlock);
    harness.core->drain();
    harness.core->push(harness.ramp(wake::kCaptureBlock / 2, 1000).data(), wake::kCaptureBlock / 2);
    harness.core->markDiscontinuity();
    CHECK_EQ(harness.core->status().upstreamDiscontinuities, static_cast<uint64_t>(1));
    CHECK_EQ(harness.core->status().ringOverflows, static_cast<uint64_t>(0));
    CHECK_EQ(harness.core->status().dropped, static_cast<uint64_t>(1));
    harness.core->push(harness.ramp(wake::kCaptureBlock, 2000).data(), wake::kCaptureBlock);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(2));
    if (harness.count() == 2) {
        CHECK(harness.delivered[1].generation > before);
        CHECK_EQ(harness.delivered[1].pcm.front(), static_cast<wake::Sample>(2000));
        CHECK(harness.delivered[1].pcm.size() == wake::kCaptureBlock);
    }
    CHECK(harness.core->status().generation > before);
}

void testQueueFullSplits() {
    Harness harness(wake::kCaptureBlock * 2);
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    const uint64_t before = harness.core->status().generation;
    harness.core->push(harness.ramp(wake::kCaptureBlock * 2, 0).data(), wake::kCaptureBlock * 2);
    harness.core->push(harness.ramp(wake::kCaptureBlock, 5000).data(), wake::kCaptureBlock);
    CHECK_EQ(harness.core->status().dropped, static_cast<uint64_t>(1));
    CHECK_EQ(harness.core->status().ringOverflows, static_cast<uint64_t>(1));
    CHECK_EQ(harness.core->status().upstreamDiscontinuities, static_cast<uint64_t>(0));
    CHECK(harness.core->status().generation > before);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(0));
    harness.core->push(harness.ramp(wake::kCaptureBlock, 6000).data(), wake::kCaptureBlock);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(1));
    if (harness.count() == 1) CHECK_EQ(harness.delivered.front().pcm.front(), static_cast<wake::Sample>(6000));
}

void testRegrouping() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    wake::PcmBuffer source;
    for (size_t chunk : {1, 3, 7, 160, 999, 4096, 2}) {
        const wake::PcmBuffer piece = harness.ramp(chunk, static_cast<int>(source.size()));
        source.insert(source.end(), piece.begin(), piece.end());
        harness.core->push(piece.data(), piece.size());
        harness.core->drain();
        for (const Delivered &item : harness.delivered)
            CHECK_EQ(item.pcm.size(), wake::kCaptureBlock);
    }
    size_t expected = source.size() / wake::kCaptureBlock;
    CHECK_EQ(harness.count(), expected);
    for (size_t i = 0; i < harness.delivered.size(); ++i)
        for (size_t j = 0; j < wake::kCaptureBlock; ++j)
            CHECK_EQ(harness.delivered[i].pcm[j],
                     source[i * wake::kCaptureBlock + j]);
}

void testWrapAround() {
    Harness harness(wake::kCaptureBlock * 3);
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    wake::PcmBuffer source;
    for (int i = 0; i < 10; ++i) {
        const wake::PcmBuffer piece = harness.ramp(wake::kCaptureBlock, i * static_cast<int>(wake::kCaptureBlock));
        source.insert(source.end(), piece.begin(), piece.end());
        harness.core->push(piece.data(), piece.size());
        harness.core->drain();
    }
    CHECK_EQ(harness.count(), static_cast<size_t>(10));
    for (size_t i = 0; i < harness.delivered.size(); ++i)
        CHECK_EQ(harness.delivered[i].pcm.front(),
                 static_cast<wake::Sample>(static_cast<int>(i * wake::kCaptureBlock)));
}

void testDisableDropsGenerations() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    harness.core->push(harness.ramp(wake::kCaptureBlock, 0).data(), wake::kCaptureBlock);
    const uint64_t before = harness.core->status().generation;
    harness.core->setEnabled(false);
    CHECK(harness.core->status().generation > before);
    CHECK(!harness.core->status().listening);
    harness.core->push(harness.ramp(wake::kCaptureBlock, 100).data(), wake::kCaptureBlock);
    harness.core->drain();
    CHECK_EQ(harness.count(), static_cast<size_t>(0));
    CHECK(!harness.core->status().connected);
}

void testHealthLossDisconnects() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    const uint64_t before = harness.core->status().generation;
    wake::AudioHealth lost = healthy();
    lost.healthy = false;
    CHECK(harness.core->update(lost) == wake::CaptureCore::Action::Disconnect);
    CHECK(harness.core->status().generation > before);
    CHECK(!harness.core->status().connected);
    CHECK(!harness.core->status().listening);
}

void testStreamLossReconnects() {
    Harness harness;
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    const uint64_t before = harness.core->status().generation;
    CHECK(harness.core->streamLost("stream disconnected") == wake::CaptureCore::Action::Connect);
    CHECK(harness.core->status().generation > before);
    CHECK(!harness.core->status().connected);
}

void testConcurrentNoSplice() {
    Harness harness(wake::kCaptureBlock * 8);
    harness.core->setEnabled(true);
    harness.core->setStream(true, {});
    harness.core->setSource(true, {});
    harness.core->update(healthy());
    constexpr size_t rounds = 64;
    std::atomic<size_t> delivered{0};
    std::thread producer([&] {
        for (size_t i = 1; i <= rounds; ++i) {
            wake::PcmBuffer chunk(200, static_cast<wake::Sample>(i));
            harness.core->markDiscontinuity();
            harness.core->push(chunk.data(), chunk.size());
            while (delivered.load() < i) std::this_thread::yield();
        }
    });
    for (size_t i = 1; i <= rounds; ++i) {
        while (harness.count() < i && harness.core->status().samples < i * 200) {
            harness.core->drain();
            std::this_thread::yield();
        }
        harness.core->drain();
        delivered.store(i);
    }
    producer.join();
    CHECK_EQ(harness.count(), rounds);
    for (size_t i = 0; i < harness.count(); ++i) {
        const auto &item = harness.delivered[i];
        CHECK(item.pcm == wake::PcmBuffer(160, static_cast<wake::Sample>(i + 1)));
        if (i) CHECK(item.generation > harness.delivered[i - 1].generation);
    }
}

}  // namespace

int main() {
    testHealthParsing();
    testGateBeforeListening();
    testMissingFieldNoInference();
    testWrongSourceNoInference();
    testPlaybackDoesNotBump();
    testDiscontinuitySplits();
    testQueueFullSplits();
    testRegrouping();
    testWrapAround();
    testDisableDropsGenerations();
    testHealthLossDisconnects();
    testStreamLossReconnects();
    testConcurrentNoSplice();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all capture checks passed\n");
    return 0;
}

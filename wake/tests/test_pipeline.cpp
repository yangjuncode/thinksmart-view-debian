// SPDX-License-Identifier: GPL-3.0-or-later
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <glib.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include "boundary.hpp"
#include "config.hpp"
#include "energy_gate.hpp"
#include "kws_engine.hpp"
#include "pipeline.hpp"
#include "ring_buffer.hpp"
#include "speaker_engine.hpp"
#include "speaker_store.hpp"

namespace {

using wake::ms;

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

wake::PcmBuffer loud(size_t samples, int seed = 0) {
    wake::PcmBuffer out(samples);
    for (size_t i = 0; i < samples; ++i) {
        const int phase = static_cast<int>(i) + seed;
        out[i] = static_cast<wake::Sample>(8000 * ((phase % 16) - 8) / 8);
    }
    return out;
}

wake::PcmBuffer silent(size_t samples) { return wake::PcmBuffer(samples, 0); }

// Speech-like: loud() with alternating sign blocks so it is clearly above the onset threshold.
wake::PcmBuffer speech(size_t samples) {
    wake::PcmBuffer out = loud(samples);
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<wake::Sample>(out[i] * 3);
    return out;
}

uint32_t wakeTestCrc32(const unsigned char *data, size_t length) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string tmpdir(const char *name) {
    gchar *path = g_dir_make_tmp(name, nullptr);
    if (!path) {
        std::printf("FAIL cannot create a temporary directory\n");
        std::exit(2);
    }
    std::string result = path;
    g_free(path);
    return result;
}

size_t countOf(const std::vector<int> &values, int value) {
    size_t n = 0;
    for (int v : values)
        if (v == value) ++n;
    return n;
}

// Deterministic keyword spotter: reports one hit per fed sample position listed in `hits`.
class TestSpotter final : public wake::KeywordSpotter {
public:
    // Keyword intervals on the sample axis, both closed: a hit is reported once the audio covering
    // (start, end] has been fed contiguously, with the anchor at the right-closed word end.
    struct Word {
        wake::SampleIndex start = 0;
        wake::SampleIndex end = 0;
    };
    std::vector<Word> words;
    int64_t offsetMs = 0;
    bool available_ = true;
    int resets = 0;
    size_t fed = 0;

    std::string version() const override { return "test-1"; }
    std::vector<std::string> keywords() const override { return {"xiaohong"}; }
    void reset() override {
        ++resets;
        // A reset drops the audio history: a word that already ended must be spoken again.
        continuous_ = false;
        armed_.clear();
        fed = 0;
    }
    void feed(const wake::GatedBlock &block) override {
        fed += block.range.length();
        // Any discontinuity between blocks breaks the contiguity the interval check relies on.
        if (!continuous_ || last_ != block.range.start) first_ = block.range.start;
        last_ = block.range.end;
        continuous_ = true;
        while (next_ < words.size()) {
            const auto &word = words[next_];
            if (word.start < first_) {
                ++next_;
                continue;
            }
            if (word.end + ms(offsetMs) > last_) break;
            armed_.push_back(next_++);
        }
    }
    wake::KeywordHit poll() override {
        wake::KeywordHit result;
        if (!armed_.empty()) {
            const auto i = armed_.front();
            armed_.pop_front();
            result.hit = true;
            result.keyword = "xiaohong";
            result.score = 0.9;
            result.anchor = words[i].end + ms(offsetMs);
            result.offsetMs = offsetMs;
            return result;
        }
        return result;
    }
    bool available() const override { return available_; }

private:
    // True when the retained audio covers [start, end] without a hole.
    bool continuous_ = false;
    wake::SampleIndex first_ = 0, last_ = 0;
    size_t next_ = 0;
    std::deque<size_t> armed_;
};

class TestEngine final : public wake::SpeakerEngine {
public:
    std::vector<float> vector{1.0f, 0.0f, 0.0f, 0.0f};
    bool available_ = true;
    int calls = 0;

    std::string version() const override { return "test-speaker-1"; }
    uint32_t featureVersion() const override { return 3; }
    size_t dimensions() const override { return vector.size(); }
    bool embed(const wake::PcmBuffer &, std::vector<float> &out, std::string *error) override {
        ++calls;
        if (!available_) {
            if (error) *error = "unavailable";
            return false;
        }
        out = vector;
        return true;
    }
    bool available() const override { return available_; }
};

// A scenario built from audio segments: silence, speech, and the sample position the spotter hits at.
struct Scenario {
    wake::PcmBuffer pcm;
    std::vector<wake::SampleIndex> hits;
    std::vector<TestSpotter::Word> words;

    Scenario &quiet(int64_t milliseconds) {
        pcm.resize(pcm.size() + static_cast<size_t>(ms(milliseconds)), 0);
        return *this;
    }
    Scenario &say(int64_t milliseconds, bool hit) {
        const wake::PcmBuffer audio = speech(static_cast<size_t>(ms(milliseconds)));
        if (hit) {
            TestSpotter::Word word;
            word.start = static_cast<wake::SampleIndex>(pcm.size());
            word.end = word.start + ms(milliseconds);
            words.push_back(word);
        }
        pcm.insert(pcm.end(), audio.begin(), audio.end());
        return *this;
    }
    Scenario &utter(int64_t milliseconds) {
        const wake::PcmBuffer audio = speech(static_cast<size_t>(ms(milliseconds)));
        pcm.insert(pcm.end(), audio.begin(), audio.end());
        return *this;
    }
};

struct Harness {
    std::vector<int> types;  // 0 candidate, 1 detected, 2 job, 3 rejected
    std::vector<wake::WakeCandidate> candidates;
    std::vector<wake::WakeDetected> detected;
    std::vector<wake::SpeakerJob> jobs;
    std::vector<std::string> rejected;
    std::shared_ptr<TestSpotter> spotter = std::make_shared<TestSpotter>();
    bool busy = false;
    wake::Config config;
    std::unique_ptr<wake::Pipeline> pipeline;

    void build(wake::Config settings = {}) {
        config = settings;
        wake::Pipeline::Callbacks callbacks;
        callbacks.onCandidate = [this](const wake::WakeCandidate &candidate) {
            types.push_back(0);
            candidates.push_back(candidate);
        };
        callbacks.onDetected = [this](const wake::WakeDetected &result) {
            types.push_back(1);
            detected.push_back(result);
        };
        callbacks.onJob = [this](const wake::SpeakerJob &job) {
            if (busy) return false;
            types.push_back(2);
            jobs.push_back(job);
            return true;
        };
        callbacks.onRejected = [this](const std::string &reason) {
            types.push_back(3);
            rejected.push_back(reason);
        };
        pipeline = std::make_unique<wake::Pipeline>(spotter, callbacks, config);
    }

    void feed(wake::SampleIndex start, const wake::PcmBuffer &pcm) {
        wake::AudioChunk chunk;
        chunk.start = start;
        chunk.pcm = pcm.data();
        chunk.count = pcm.size();
        pipeline->feed(chunk);
    }

    size_t count(int type) const { return countOf(types, type); }
};

// Feeds the whole buffer in chunks of `chunk` samples.
void feedChunked(Harness &harness, const wake::PcmBuffer &pcm, size_t chunk) {
    for (size_t offset = 0; offset < pcm.size(); offset += chunk) {
        const size_t take = std::min(chunk, pcm.size() - offset);
        wake::AudioChunk audio;
        audio.start = static_cast<wake::SampleIndex>(offset);
        audio.pcm = pcm.data() + offset;
        audio.count = take;
        harness.pipeline->feed(audio);
    }
}

// ---------------------------------------------------------------------------------------------------------
// ring buffer

void testRing() {
    wake::RingBuffer ring(1000);
    ring.start(4);
    const wake::PcmBuffer samples = loud(600, 1);
    CHECK(ring.append(0, samples.data(), samples.size()) == wake::RingBuffer::AppendResult::Ok);
    wake::PcmBuffer out;
    CHECK(ring.read(4, {100, 600}, out));
    CHECK_EQ(out.size(), static_cast<size_t>(500));
    if (out.size() == 500) CHECK_EQ(out[0], samples[100]);
    CHECK(!ring.read(5, {100, 600}, out));
    CHECK(!ring.read(4, {400, 700}, out));

    // Wrap-around: 1000 samples of capacity, 2500 pushed in contiguous steps.
    wake::RingBuffer wrapped(1000);
    wrapped.start(1);
    const wake::PcmBuffer big = loud(1000, 2);
    for (int i = 0; i < 3; ++i) CHECK(wrapped.append(i * 1000, big.data(), big.size()) == wake::RingBuffer::AppendResult::Ok);
    CHECK_EQ(wrapped.size(), static_cast<size_t>(1000));
    CHECK_EQ(wrapped.oldest(), static_cast<wake::SampleIndex>(2000));
    CHECK(wrapped.read(1, {2000, 3000}, out));
    CHECK_EQ(out.size(), static_cast<size_t>(1000));
    if (out.size() == 1000) CHECK_EQ(out[999], big[999]);

    // A gap drops everything and moves to a new generation.
    CHECK(ring.append(900, samples.data(), samples.size()) == wake::RingBuffer::AppendResult::Discontinuity);
    CHECK_EQ(ring.generation(), static_cast<uint64_t>(5));
    CHECK_EQ(ring.oldest(), static_cast<wake::SampleIndex>(900));
    CHECK(!ring.read(4, {0, 600}, out));
    CHECK(ring.read(5, {900, 1500}, out));
}

// ---------------------------------------------------------------------------------------------------------
// chunking invariance

void testChunking() {
    static const size_t chunks[] = {160, 480, 1, 7, 999, 4096};
    bool failed = false;
    for (size_t chunk : chunks) {
        Harness harness;
        wake::Config config;
        harness.build(config);
        Scenario scenario;
        scenario.quiet(300).say(900, true).quiet(300);
        harness.spotter->words = scenario.words;
        feedChunked(harness, scenario.pcm, chunk);
        if (harness.count(0) != 1) {
            std::printf("chunk %zu: expected one candidate, got %zu\n", chunk, harness.count(0));
            failed = true;
        }
    }
    CHECK(!failed);
}

// ---------------------------------------------------------------------------------------------------------
// a full scenario, and the keyword range must exclude the following instruction

void testKeywordRange() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "on";
    harness.build(config);
    Scenario scenario;
    scenario.quiet(400).say(900, true).utter(500).quiet(400);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);

    CHECK_EQ(harness.count(0), static_cast<size_t>(1));
    CHECK_EQ(harness.count(2), static_cast<size_t>(1));
    const wake::PcmBuffer instruction = speech(static_cast<size_t>(ms(500)));
    if (!harness.jobs.empty()) {
        const wake::SpeakerJob &job = harness.jobs.front();
        const wake::SampleIndex speechStart = ms(400);
        const wake::SampleIndex speechEnd = ms(400 + 900);
        CHECK(job.pcm.size() >= static_cast<size_t>(ms(400)));
        CHECK(job.pcm.size() <= static_cast<size_t>(ms(900)));
        CHECK(job.candidate.keywordEndSample <= speechEnd);
        CHECK(job.candidate.keywordEndSample >= speechStart + static_cast<wake::SampleIndex>(ms(300)));
        // The job must not contain the instruction: its samples stay before the instruction started.
        CHECK(job.pcm.size() < static_cast<size_t>(ms(900 + 500)));
    } else {
        CHECK(false);
    }
    (void)instruction;
}

// ---------------------------------------------------------------------------------------------------------
// the speaker segment is inset from the word on both sides

void testSpeakerInset() {
    const wake::BoundaryConfig config;
    const wake::SampleIndex wordStart = ms(320);
    const wake::SampleIndex wordEnd = ms(1220);
    for (int64_t offset : {0, 15}) {
        wake::PcmBuffer pcm = silent(static_cast<size_t>(wordStart));
        const wake::PcmBuffer word = speech(static_cast<size_t>(wordEnd - wordStart));
        pcm.insert(pcm.end(), word.begin(), word.end());
        const wake::PcmBuffer instruction = loud(static_cast<size_t>(ms(500)), 7);
        pcm.insert(pcm.end(), instruction.begin(), instruction.end());
        const wake::SampleIndex anchor = wordEnd + ms(offset);
        const wake::BoundaryResult bounds = wake::locateKeyword(pcm, 0, anchor, config, offset);
        CHECK(bounds.status == wake::BoundaryResult::Status::Ok);
        CHECK_EQ(bounds.keyword.start, wordStart);
        CHECK_EQ(bounds.keyword.end, wordEnd);
        CHECK_EQ(bounds.speaker.start, wordStart + ms(config.head_pad_ms));
        CHECK_EQ(bounds.speaker.end, wordEnd - ms(config.tail_pad_ms));

        Harness harness;
        wake::Config settings;
        settings.speakerMode = "on";
        harness.build(settings);
        harness.spotter->words.push_back({wordStart, wordEnd});
        harness.spotter->offsetMs = offset;
        harness.feed(0, pcm);
        CHECK_EQ(harness.count(2), static_cast<size_t>(1));
        if (harness.jobs.empty()) continue;
        const wake::SpeakerJob &job = harness.jobs.front();
        CHECK_EQ(job.candidate.keywordEndSample, ms(1220));
        CHECK_EQ(job.pcm.size(), static_cast<size_t>(ms(1220 - 320 - config.head_pad_ms - config.tail_pad_ms)));
        CHECK(job.pcm == wake::PcmBuffer(pcm.begin() + ms(340), pcm.begin() + ms(1160)));
    }
}

// ---------------------------------------------------------------------------------------------------------
// the onset is found on the absolute 10 ms grid whatever the word end estimate is

void testGridOnset() {
    const wake::BoundaryConfig config;
    wake::PcmBuffer pcm = silent(static_cast<size_t>(ms(320)));
    const wake::PcmBuffer word = speech(static_cast<size_t>(ms(900)));
    pcm.insert(pcm.end(), word.begin(), word.end());
    const wake::PcmBuffer instruction = speech(static_cast<size_t>(ms(500)));
    pcm.insert(pcm.end(), instruction.begin(), instruction.end());
    for (int64_t end : {ms(1220), ms(1215)}) {
        const wake::BoundaryResult bounds = wake::locateKeyword(pcm, 0, end, config, 0);
        CHECK(bounds.status == wake::BoundaryResult::Status::Ok);
        CHECK_EQ(bounds.keyword.start, ms(320));
    }
}

void testTransitionOnset() {
    const wake::BoundaryConfig config;
    auto square = [](size_t samples, int amplitude) {
        wake::PcmBuffer out(samples);
        for (size_t i = 0; i < samples; ++i)
            out[i] = static_cast<wake::Sample>((i % 32) < 16 ? amplitude : -amplitude);
        return out;
    };
    const size_t wordLength = static_cast<size_t>(ms(900));
    const wake::SampleIndex wordStart = ms(320) + 100;
    {
        wake::PcmBuffer pcm = silent(static_cast<size_t>(wordStart));
        const wake::PcmBuffer word = square(wordLength, 520);
        pcm.insert(pcm.end(), word.begin(), word.end());
        const wake::SampleIndex instructionStart = wordStart + ms(900);
        const wake::PcmBuffer instruction = loud(static_cast<size_t>(ms(500)), 7);
        pcm.insert(pcm.end(), instruction.begin(), instruction.end());
        const wake::BoundaryResult bounds = wake::locateKeyword(pcm, 0, instructionStart, config, 0);
        CHECK(bounds.status == wake::BoundaryResult::Status::Ok);
        CHECK(bounds.speaker.start >= wordStart && bounds.speaker.start < instructionStart);
        CHECK(bounds.speaker.end <= instructionStart - ms(60));
    }
    {
        wake::PcmBuffer pcm = loud(static_cast<size_t>(ms(500)), 3);
        const wake::PcmBuffer word = square(wordLength, 560);
        pcm.insert(pcm.end(), word.begin(), word.end());
        const wake::SampleIndex instructionStart = ms(500) + ms(900);
        const wake::PcmBuffer instruction = loud(static_cast<size_t>(ms(500)), 7);
        pcm.insert(pcm.end(), instruction.begin(), instruction.end());
        const wake::BoundaryResult bounds = wake::locateKeyword(pcm, 0, instructionStart, config, 0);
        CHECK(bounds.status != wake::BoundaryResult::Status::Ok);
        CHECK(bounds.speaker.empty());
    }
    {
        wake::PcmBuffer pcm = silent(static_cast<size_t>(ms(100)));
        const wake::PcmBuffer word = square(wordLength, 560);
        pcm.insert(pcm.end(), word.begin(), word.end());
        const wake::SampleIndex instructionStart = ms(100) + ms(900);
        const wake::PcmBuffer instruction = loud(static_cast<size_t>(ms(500)), 7);
        pcm.insert(pcm.end(), instruction.begin(), instruction.end());
        const wake::BoundaryResult bounds = wake::locateKeyword(pcm, 0, instructionStart, config, 0);
        CHECK(bounds.status != wake::BoundaryResult::Status::Ok);
        CHECK(bounds.speaker.empty());
    }
    {
        wake::BoundaryConfig strict = config;
        strict.min_voiced_ms = 1000;
        wake::PcmBuffer pcm = silent(static_cast<size_t>(ms(320)));
        const wake::PcmBuffer word = square(wordLength, 560);
        pcm.insert(pcm.end(), word.begin(), word.end());
        const wake::BoundaryResult bounds = wake::locateKeyword(pcm, 0, ms(320) + ms(900), strict, 0);
        CHECK(bounds.status == wake::BoundaryResult::Status::TooShort);
        CHECK(bounds.speaker.empty());
    }
}

// ---------------------------------------------------------------------------------------------------------
// no hit, no job

void testNoHit() {
    Harness harness;
    harness.build();
    Scenario scenario;
    scenario.quiet(500).utter(900).quiet(500);
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(0), static_cast<size_t>(0));
    CHECK_EQ(harness.count(2), static_cast<size_t>(0));
    CHECK_EQ(harness.detected.size(), static_cast<size_t>(0));
}

// ---------------------------------------------------------------------------------------------------------
// missing samples: an offset chunk must never produce a cross-gap hit

void testGap() {
    Harness harness;
    harness.build();
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    // A 100 ms hole in the middle of the word: the two sides are never spliced into one hit.
    const TestSpotter::Word &word = scenario.words.front();
    const wake::SampleIndex middle = (word.start + word.end) / 2;
    const size_t before = static_cast<size_t>(middle);
    const size_t after = static_cast<size_t>(middle + ms(100));
    harness.feed(0, wake::PcmBuffer(scenario.pcm.begin(), scenario.pcm.begin() + static_cast<long>(before)));
    wake::PcmBuffer rest(scenario.pcm.begin() + static_cast<long>(after), scenario.pcm.end());
    harness.feed(static_cast<wake::SampleIndex>(after), rest);
    CHECK_EQ(harness.count(0), static_cast<size_t>(0));
    CHECK_EQ(harness.count(2), static_cast<size_t>(0));
    CHECK_EQ(harness.pipeline->stats().discontinuities, 1u);
    const auto previous = scenario.pcm.size();
    scenario.quiet(900);
    scenario.say(900, true);
    scenario.quiet(300);
    harness.spotter->words.push_back(scenario.words.back());
    harness.feed(previous, wake::PcmBuffer(scenario.pcm.begin() + previous, scenario.pcm.end()));
    CHECK_EQ(harness.count(0), 1u);
    CHECK_EQ(harness.detected.size(), 1u);
    if (!harness.detected.empty()) CHECK_EQ(harness.detected.front().streamGeneration, 1u);
}

// ---------------------------------------------------------------------------------------------------------
// energy gate: pre-roll and hold, and hold 0

void testGate() {
    wake::GateConfig config;
    config.threshold_dbfs = -48;
    config.pre_roll_ms = 160;
    config.hold_ms = 800;
    wake::EnergyGate gate(config);

    // 200 ms of silence, then speech: the opened gate must re-include 160 ms of the silence.
    wake::PcmBuffer quietPart = silent(static_cast<size_t>(ms(200)));
    wake::GateOutput out = gate.process(0, quietPart.data(), quietPart.size());
    CHECK(out.blocks.empty());
    CHECK(out.events.empty());

    wake::PcmBuffer speechPart = speech(static_cast<size_t>(ms(200)));
    out = gate.process(ms(200), speechPart.data(), speechPart.size());
    CHECK_EQ(out.events.size(), static_cast<size_t>(1));
    CHECK(out.events.front().type == wake::GateEvent::Type::Opened);
    bool hasPreRoll = false;
    for (const auto &block : out.blocks)
        if (block.range.start == ms(200) - ms(160)) hasPreRoll = true;
    CHECK(hasPreRoll);

    // Hold: after speech stops, the gate stays open for 800 ms, then closes.
    int64_t position = ms(400);
    for (int i = 0; i < 40; ++i) {
        wake::PcmBuffer block = silent(static_cast<size_t>(ms(20)));
        out = gate.process(position, block.data(), block.size());
        position += static_cast<int64_t>(ms(20));
        for (const auto &event : out.events) {
            if (event.type == wake::GateEvent::Type::Closed) {
                CHECK(position >= ms(400 + 800));
                return;
            }
        }
    }
    CHECK(false);
}

void testGateHoldZero() {
    wake::GateConfig config;
    config.hold_ms = 0;
    wake::EnergyGate gate(config);
    wake::PcmBuffer speechPart = speech(static_cast<size_t>(ms(20)));
    wake::GateOutput out = gate.process(0, speechPart.data(), speechPart.size());
    CHECK_EQ(out.blocks.size(), static_cast<size_t>(1));
    // Opening is reported, but the gate must not close again in the window that opened it.
    CHECK_EQ(out.events.size(), static_cast<size_t>(1));
    CHECK(out.events.front().type == wake::GateEvent::Type::Opened);
    CHECK(gate.open());
    wake::PcmBuffer quietPart = silent(static_cast<size_t>(ms(20)));
    out = gate.process(ms(20), quietPart.data(), quietPart.size());
    CHECK_EQ(out.events.size(), static_cast<size_t>(1));
    CHECK(out.events.front().type == wake::GateEvent::Type::Closed);
    CHECK(!gate.open());
}

// ---------------------------------------------------------------------------------------------------------
// dedup: two hits inside the dedup window produce one candidate

void testDedup() {
    Harness harness;
    wake::Config config;
    config.dedupMs = 2000;
    config.speakerMode = "on";
    harness.build(config);
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(100).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(0), static_cast<size_t>(1));
    CHECK(harness.pipeline->stats().deduplicated >= 1);
}

// ---------------------------------------------------------------------------------------------------------
// enrollment reports no wake event

void testEnrollment() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "on";
    harness.build(config);
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.pipeline->setEnrolling(true);
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(0), static_cast<size_t>(0));
    CHECK_EQ(harness.detected.size(), static_cast<size_t>(0));
    CHECK_EQ(harness.count(2), static_cast<size_t>(1));
    if (!harness.jobs.empty()) CHECK(harness.jobs.front().enrollment);
}

// ---------------------------------------------------------------------------------------------------------
// busy: the daemon refuses the job

void testBusy() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "on";
    harness.build(config);
    harness.busy = true;
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(2), static_cast<size_t>(0));
    CHECK(harness.pipeline->stats().busy >= 1);
    CHECK(!harness.rejected.empty() && harness.rejected.back() == "busy");

    Harness guest;
    guest.build(config);
    guest.busy = true;
    guest.spotter->words = scenario.words;
    guest.feed(0, scenario.pcm);
    CHECK_EQ(guest.count(0), static_cast<size_t>(1));
    CHECK_EQ(guest.count(1), static_cast<size_t>(1));
    CHECK_EQ(guest.rejected.size(), static_cast<size_t>(1));
    if (!guest.detected.empty()) {
        CHECK(guest.detected.back().status == "busy");
        CHECK(!guest.detected.back().accepted);
        if (!guest.candidates.empty()) CHECK_EQ(guest.detected.back().eventId, guest.candidates.back().eventId);
    } else {
        CHECK(false);
    }
    CHECK_EQ(guest.count(1), static_cast<size_t>(1));

    Harness strict;
    wake::Config strictConfig = config;
    strictConfig.rejectUnknownWake = true;
    strict.build(strictConfig);
    strict.busy = true;
    strict.spotter->words = scenario.words;
    strict.feed(0, scenario.pcm);
    CHECK_EQ(strict.count(1), static_cast<size_t>(1));
    if (!strict.detected.empty()) CHECK(!strict.detected.back().accepted);
    CHECK_EQ(strict.rejected.size(), static_cast<size_t>(1));

    Harness enrolling;
    wake::Config enrollConfig = config;
    enrollConfig.speakerMode = "on";
    enrolling.build(enrollConfig);
    enrolling.pipeline->setEnrolling(true);
    enrolling.busy = true;
    enrolling.spotter->words = scenario.words;
    enrolling.feed(0, scenario.pcm);
    CHECK_EQ(enrolling.count(0), static_cast<size_t>(0));
    CHECK_EQ(enrolling.count(1), static_cast<size_t>(0));
    CHECK_EQ(enrolling.rejected.size(), static_cast<size_t>(1));
    if (!enrolling.rejected.empty()) CHECK(enrolling.rejected.back() == "busy");

    Harness deferred;
    deferred.build(config);
    deferred.busy = true;
    deferred.spotter->offsetMs = -60;
    deferred.spotter->words = scenario.words;
    const size_t cut = static_cast<size_t>(ms(1140));
    deferred.feed(0, wake::PcmBuffer(scenario.pcm.begin(), scenario.pcm.begin() + static_cast<std::ptrdiff_t>(cut)));
    CHECK_EQ(deferred.count(0), static_cast<size_t>(0));
    CHECK_EQ(deferred.count(1), static_cast<size_t>(0));
    CHECK(deferred.rejected.empty());
    deferred.feed(static_cast<wake::SampleIndex>(cut),
                 wake::PcmBuffer(scenario.pcm.begin() + static_cast<std::ptrdiff_t>(cut), scenario.pcm.end()));
    CHECK_EQ(deferred.count(0), static_cast<size_t>(1));
    CHECK_EQ(deferred.count(1), static_cast<size_t>(1));
    CHECK_EQ(deferred.count(2), static_cast<size_t>(0));
    CHECK_EQ(deferred.rejected.size(), static_cast<size_t>(1));
    if (!deferred.rejected.empty()) CHECK(deferred.rejected.back() == "busy");
    if (!deferred.detected.empty()) {
        CHECK(deferred.detected.back().status == "busy");
        CHECK(!deferred.detected.back().accepted);
        if (!deferred.candidates.empty())
            CHECK_EQ(deferred.detected.back().eventId, deferred.candidates.back().eventId);
    } else {
        CHECK(false);
    }
}

// ---------------------------------------------------------------------------------------------------------
// speaker mode off: unknown without a job and without a reliable boundary

void testSpeakerOff() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "off";
    harness.build(config);
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(2), static_cast<size_t>(0));
    CHECK_EQ(harness.detected.size(), static_cast<size_t>(1));
    if (!harness.detected.empty()) {
        CHECK(harness.detected.front().status == "unknown");
        CHECK(harness.detected.front().accepted);
    }
}

// ---------------------------------------------------------------------------------------------------------
// strict mode: unknown is not accepted, matched is

void testStrict() {
    Harness harness;
    wake::Config config;
    config.rejectUnknownWake = true;
    harness.build(config);
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);
    // The pipeline does not decide the identity; the daemon does. The pipeline's own unknown path
    // (speaker mode off) must reject in strict mode.
    Harness off;
    off.config.speakerMode = "off";
    off.config.rejectUnknownWake = true;
    off.build(off.config);
    off.spotter->words = scenario.words;
    off.feed(0, scenario.pcm);
    CHECK_EQ(off.detected.size(), static_cast<size_t>(1));
    if (!off.detected.empty()) {
        CHECK(off.detected.front().status == "unknown");
        CHECK(!off.detected.front().accepted);
    }
}

// ---------------------------------------------------------------------------------------------------------
// boundary: unreliable bounds are a reason, never a job

void testBoundaryRejected() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "on";
    harness.build(config);
    // Only speech from the very first sample: there is no 150 ms of silence before the onset.
    Scenario scenario;
    scenario.say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(2), static_cast<size_t>(0));
    CHECK_EQ(harness.detected.size(), static_cast<size_t>(1));
    if (!harness.detected.empty()) {
        CHECK(harness.detected.front().status == "uncertain_bounds");
        CHECK(!harness.detected.empty());
    }
}

// ---------------------------------------------------------------------------------------------------------
// a job of a broken stream is no longer current

void testJobEpoch() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "on";
    harness.build(config);
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);
    harness.spotter->words = scenario.words;
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(2), static_cast<size_t>(1));
    if (harness.jobs.empty()) return;
    const wake::SpeakerJob job = harness.jobs.front();
    CHECK(harness.pipeline->isCurrent(job));
    harness.pipeline->breakStream();
    CHECK(!harness.pipeline->isCurrent(job));
    Harness enrolling;
    wake::Config enrollingConfig;
    enrollingConfig.speakerMode = "on";
    enrolling.build(enrollingConfig);
    enrolling.spotter->words = scenario.words;
    enrolling.feed(0, scenario.pcm);
    CHECK_EQ(enrolling.count(2), static_cast<size_t>(1));
    if (enrolling.jobs.empty()) return;
    const wake::SpeakerJob enrollJob = enrolling.jobs.front();
    CHECK(enrolling.pipeline->isCurrent(enrollJob));
    enrolling.pipeline->setEnrolling(true);
    CHECK(!enrolling.pipeline->isCurrent(enrollJob));
}

// ---------------------------------------------------------------------------------------------------------
void testComplete() {
    wake::Config config;
    config.speakerMode = "on";
    config.rejectUnknownWake = true;
    Scenario scenario;
    scenario.quiet(300).say(900, true).quiet(300);

    struct Case {
        const char *status;
        wake::MatchStatus kind;
        bool accepted;
        const char *speakerId;
        double score;
    };
    const Case cases[] = {
        {"matched", wake::MatchStatus::Matched, true, "dad", 0.82},
        {"unknown", wake::MatchStatus::Unknown, false, "", 0.2},
        {"unenrolled", wake::MatchStatus::Unenrolled, false, "", 0.0},
        {"ambiguous", wake::MatchStatus::Ambiguous, false, "", 0.7},
    };
    for (const auto &item : cases) {
        Harness fresh;
        fresh.build(config);
        fresh.spotter->words = scenario.words;
        fresh.feed(0, scenario.pcm);
        CHECK_EQ(fresh.count(2), static_cast<size_t>(1));
        if (fresh.jobs.empty()) continue;
        const wake::SpeakerJob job = fresh.jobs.front();
        wake::MatchResult match;
        match.status = item.kind;
        match.speakerId = "dad";
        match.speakerName = "Dad";
        match.score = item.score;
        match.secondScore = 0.1;
        CHECK(fresh.pipeline->complete(job, item.status, &match));
        CHECK_EQ(fresh.count(1), static_cast<size_t>(1));
        if (!fresh.detected.empty()) {
            const wake::WakeDetected &result = fresh.detected.back();
            CHECK(result.status == item.status);
            CHECK_EQ(result.accepted, item.accepted);
            if (item.kind != wake::MatchStatus::Unenrolled) {
                CHECK(std::fabs(result.speakerScore - item.score) < 1e-9);
                CHECK(std::fabs(result.secondScore - 0.1) < 1e-9);
            }
            CHECK_EQ(result.speakerId, std::string(item.speakerId));
            if (item.speakerId[0]) CHECK_EQ(result.speakerName, std::string("Dad"));
            else CHECK(result.speakerName.empty());
        }
        if (item.kind == wake::MatchStatus::Matched) {
            const size_t before = fresh.detected.size();
            CHECK(!fresh.pipeline->complete(job, "matched", &match));
            CHECK_EQ(fresh.detected.size(), before);
        }
    }

    Harness noMatch;
    noMatch.build(config);
    noMatch.spotter->words = scenario.words;
    noMatch.feed(0, scenario.pcm);
    CHECK_EQ(noMatch.count(2), static_cast<size_t>(1));
    if (!noMatch.jobs.empty()) {
        const wake::SpeakerJob job = noMatch.jobs.front();
        CHECK(!noMatch.pipeline->complete(job, "matched", nullptr));
        CHECK_EQ(noMatch.detected.size(), static_cast<size_t>(0));
    }

    wake::Config guestConfig;
    guestConfig.speakerMode = "on";
    guestConfig.rejectUnknownWake = false;
    for (const auto &item : cases) {
        Harness guest;
        guest.build(guestConfig);
        guest.spotter->words = scenario.words;
        guest.feed(0, scenario.pcm);
        CHECK_EQ(guest.count(2), static_cast<size_t>(1));
        if (guest.jobs.empty()) continue;
        wake::MatchResult match;
        match.status = item.kind;
        match.speakerId = "dad";
        match.speakerName = "Dad";
        match.score = item.score;
        CHECK(guest.pipeline->complete(guest.jobs.front(), item.status, &match));
        if (!guest.detected.empty()) {
            const wake::WakeDetected &result = guest.detected.back();
            CHECK(result.status == item.status);
            const bool expected = item.kind == wake::MatchStatus::Matched ||
                                  item.kind == wake::MatchStatus::Unknown ||
                                  item.kind == wake::MatchStatus::Unenrolled;
            CHECK_EQ(result.accepted, expected);
            CHECK_EQ(result.speakerId, std::string(item.speakerId));
        }
    }

    Harness stale;
    stale.build(config);
    stale.spotter->words = scenario.words;
    stale.feed(0, scenario.pcm);
    CHECK_EQ(stale.count(2), static_cast<size_t>(1));
    if (!stale.jobs.empty()) {
        const wake::SpeakerJob job = stale.jobs.front();
        wake::MatchResult match;
        match.status = wake::MatchStatus::Matched;
        stale.pipeline->breakStream();
        CHECK(!stale.pipeline->complete(job, "matched", &match));
        CHECK(stale.detected.empty());
    }

    Harness enrolling;
    enrolling.build(config);
    enrolling.pipeline->setEnrolling(true);
    enrolling.spotter->words = scenario.words;
    enrolling.feed(0, scenario.pcm);
    CHECK_EQ(enrolling.count(2), static_cast<size_t>(1));
    if (!enrolling.jobs.empty()) {
        wake::MatchResult match;
        match.status = wake::MatchStatus::Matched;
        CHECK(!enrolling.pipeline->complete(enrolling.jobs.front(), "matched", &match));
        CHECK(enrolling.detected.empty());
    }
}

// ---------------------------------------------------------------------------------------------------------
// keyword offset: the anchor is moved past the word end, the reported range stays the word

void testOffset() {
    Harness harness;
    wake::Config config;
    config.speakerMode = "on";
    harness.build(config);
    Scenario scenario;
    // The word is 400..1150 ms and speech continues to 1300 ms, so the tail is ambiguous from the audio
    // alone: a model that reports its anchor 60 ms after the word end must still yield the word range.
    scenario.quiet(400).say(750, true).utter(150).quiet(400);
    const wake::SampleIndex wordEnd = scenario.words.front().end;
    harness.spotter->words = scenario.words;
    harness.spotter->offsetMs = 60;
    harness.feed(0, scenario.pcm);
    CHECK_EQ(harness.count(2), static_cast<size_t>(1));
    if (!harness.jobs.empty()) {
        const wake::SpeakerJob &job = harness.jobs.front();
        // The anchor sits 150 ms after the word; the reported end must be the word end, not the anchor.
        CHECK(job.candidate.keywordEndSample <= wordEnd);
        CHECK(job.candidate.keywordEndSample >= wordEnd - ms(80));
    }
}

// ---------------------------------------------------------------------------------------------------------
// JSON configuration

void testConfig() {
    wake::Config config = wake::parseConfig(
        "{\"enabled\": true, \"vad_mode\": \"off\", \"dedup_ms\": 1500, \"sherpa_keywords_threshold\": 0.35}");
    CHECK(config.enabled);
    CHECK_EQ(config.dedupMs, static_cast<int64_t>(1500));
    CHECK(std::fabs(config.sherpaKeywordsThreshold - 0.35) < 1e-9);

    bool threw = false;
    try {
        wake::parseConfig("{\"enabled\": true, \"unknown_key\": 1}");
    } catch (const std::exception &) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        wake::parseConfig("{\"sherpa_keywords_threshold\": 1.5}");
    } catch (const std::exception &) {
        threw = true;
    }
    CHECK(threw);

    threw = false;
    try {
        wake::parseConfig("{\"vad_mode\": \"shadow\"}");
    } catch (const std::exception &) {
        threw = true;
    }
    CHECK(threw);

    const std::string text = wake::serializeConfig(config);
    const wake::Config again = wake::parseConfig(text);
    CHECK_EQ(again.dedupMs, config.dedupMs);

    const std::string dir = tmpdir("wake-config-XXXXXX");
    wake::ConfigStore store(dir + "/wakeword.json");
    wake::Config loaded;
    std::string error;
    bool missing = false;
    CHECK(store.load(loaded, &error, &missing));
    CHECK(missing);
    CHECK(store.save(config, &error));
    CHECK(store.load(loaded, &error, &missing));
    CHECK(!missing);
    CHECK_EQ(loaded.dedupMs, config.dedupMs);
}

// ---------------------------------------------------------------------------------------------------------
// speaker store

void enroll(wake::SpeakerStore &store, const std::string &speaker, const std::string &name,
            const std::string &keyword, const std::vector<float> &base, bool append = false) {
    std::string error;
    CHECK(store.beginEnroll(speaker, name, keyword, append, &error));
    for (size_t i = 0; i < store.config().minSamples; ++i) {
        std::vector<float> sample = base;
        for (size_t d = 0; d < sample.size(); ++d) sample[d] += static_cast<float>(i) * 0.005f;
        CHECK(store.enroll(sample, &error));
    }
}

void testSpeakerStore() {
    const std::string dir = tmpdir("wake-speaker-XXXXXX");
    wake::SpeakerStore store(dir);
    std::string error;
    CHECK(store.load(3, "test-speaker-1", &error));
    CHECK_EQ(store.speakerCount(), static_cast<size_t>(0));
    CHECK_EQ(store.templateCount(), static_cast<size_t>(0));

    // An empty store: the first pending sample fixes the dimension, a different one is refused before it can
    // reach recompute.
    CHECK(store.beginEnroll("dad", "Dad", "xiaohong", false, &error));
    CHECK(store.enroll({1.0f, 0.0f, 0.0f, 0.0f}, &error));
    CHECK(!store.enroll({1.0f, 0.0f, 0.0f}, &error));
    CHECK(!store.enroll({1.0f, 0.0f, 0.0f, 0.0f, 0.0f}, &error));
    CHECK_EQ(store.pendingSamples(), static_cast<uint32_t>(1));
    store.cancel();
    CHECK(!store.pending());

    // A configured engine fixes the dimension on load and on enrollment.
    {
        TestEngine engine;
        wake::SpeakerStore withEngine(dir);
        withEngine.setEngine(&engine);
        CHECK(withEngine.load(3, "test-speaker-1", &error));
        CHECK(withEngine.beginEnroll("dad", "Dad", "xiaohong", false, &error));
        CHECK(!withEngine.enroll({1.0f, 0.0f, 0.0f}, &error));
        CHECK(withEngine.enroll({1.0f, 0.0f, 0.0f, 0.0f}, &error));
        withEngine.cancel();
    }

    // A full enrollment is written atomically by commit.
    enroll(store, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(store.pending());
    CHECK_EQ(store.commit(&error), wake::SaveResult::Ok);
    CHECK_EQ(store.speakerCount(), static_cast<size_t>(1));
    CHECK(store.hasTemplate("dad", "xiaohong"));

    // The same model and feature version reload; another version is refused.
    wake::SpeakerStore reloaded(dir);
    CHECK(reloaded.load(3, "test-speaker-1", &error));
    CHECK_EQ(reloaded.speakerCount(), static_cast<size_t>(1));
    {
        wake::SpeakerStore otherFeature(dir);
        CHECK(!otherFeature.load(4, "test-speaker-1", &error));
        wake::SpeakerStore otherModel(dir);
        CHECK(!otherModel.load(3, "other-model-2", &error));
    }

    wake::MatchResult result = reloaded.match("xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(result.status == wake::MatchStatus::Matched);
    CHECK(result.speakerId == "dad");
    CHECK(reloaded.match("xiaohong", {0.0f, 1.0f, 0.0f, 0.0f}).status == wake::MatchStatus::Unknown);
    CHECK(reloaded.match("otherkeyword", {1.0f, 0.0f, 0.0f, 0.0f}).status == wake::MatchStatus::Unenrolled);

    // append rejects samples that diverge from the existing template even on the first sample.
    CHECK(reloaded.beginEnroll("dad", "Dad", "xiaohong", true, &error));
    CHECK(!reloaded.enroll({0.0f, 1.0f, 0.0f, 0.0f}, &error));
    CHECK_EQ(error, "outlier");
    CHECK_EQ(reloaded.pendingSamples(), static_cast<size_t>(0));
    reloaded.cancel();

    // append adds to the stored count; the other keyword of the member keeps its template.
    enroll(reloaded, "dad", "Dad", "xiaohong2", {0.0f, 1.0f, 0.0f, 0.0f});
    CHECK_EQ(reloaded.commit(&error), wake::SaveResult::Ok);
    const uint32_t beforeAppend = reloaded.speakers().at(0).samples;
    enroll(reloaded, "dad", "Dad", "xiaohong", {1.0f, 0.01f, 0.0f, 0.0f}, true);
    CHECK_EQ(reloaded.commit(&error), wake::SaveResult::Ok);
    const uint32_t afterAppend = reloaded.speakers().at(0).samples;
    CHECK(afterAppend > beforeAppend);
    CHECK(reloaded.hasTemplate("dad", "xiaohong2"));
    {
        wake::SpeakerStore appended(dir);
        CHECK(appended.load(3, "test-speaker-1", &error));
        CHECK_EQ(appended.speakers().at(0).samples, afterAppend);
    }

    // Too few samples and a cancel leave the store unchanged.
    CHECK(reloaded.beginEnroll("mom", "Mom", "xiaohong", false, &error));
    CHECK(reloaded.enroll({0.0f, 0.0f, 1.0f, 0.0f}, &error));
    CHECK_EQ(reloaded.commit(&error), wake::SaveResult::NotCommitted);
    CHECK(!reloaded.hasTemplate("mom", "xiaohong"));
    enroll(reloaded, "mom", "Mom", "xiaohong", {0.0f, 0.0f, 1.0f, 0.0f});
    reloaded.cancel();
    CHECK(!reloaded.hasTemplate("mom", "xiaohong"));

    // Non-finite and all-zero vectors are refused.
    CHECK(reloaded.beginEnroll("mom", "Mom", "xiaohong", false, &error));
    CHECK(!reloaded.enroll({std::nanf(""), 0.0f, 0.0f, 0.0f}, &error));
    CHECK(!reloaded.enroll({0.0f, 0.0f, 0.0f, 0.0f}, &error));
    reloaded.cancel();

    // Two members with the same direction are ambiguous until one is deleted.
    enroll(reloaded, "mom", "Mom", "xiaohong", {1.0f, 0.001f, 0.0f, 0.0f});
    CHECK_EQ(reloaded.commit(&error), wake::SaveResult::Ok);
    CHECK(reloaded.match("xiaohong", {1.0f, 0.0f, 0.0f, 0.0f}).status == wake::MatchStatus::Ambiguous);

    // removeSpeaker is persisted; a failed removal changes nothing.
    CHECK(reloaded.removeSpeaker("mom"));
    CHECK(reloaded.match("xiaohong", {1.0f, 0.0f, 0.0f, 0.0f}).status == wake::MatchStatus::Matched);
    {
        wake::SpeakerStore afterDelete(dir);
        CHECK(afterDelete.load(3, "test-speaker-1", &error));
        CHECK_EQ(afterDelete.speakerCount(), static_cast<size_t>(1));
        CHECK(!afterDelete.hasTemplate("mom", "xiaohong"));
    }
    {
        wake::SpeakerStore refused(dir);
        CHECK(refused.load(3, "test-speaker-1", &error));
        CHECK(chmod(dir.c_str(), 0500) == 0);
        CHECK(!refused.removeSpeaker("dad"));
        CHECK(chmod(dir.c_str(), 0700) == 0);
        CHECK(refused.hasTemplate("dad", "xiaohong"));
    }

    // The last member can go; the empty store reloads with no templates and no dimension.
    {
        wake::SpeakerStore last(dir);
        CHECK(last.load(3, "test-speaker-1", &error));
        CHECK(last.removeSpeaker("dad"));
        CHECK_EQ(last.speakerCount(), static_cast<size_t>(0));
        CHECK_EQ(last.templateCount(), static_cast<size_t>(0));
    }
    {
        wake::SpeakerStore empty(dir);
        CHECK(empty.load(3, "test-speaker-1", &error));
        CHECK_EQ(empty.templateCount(), static_cast<size_t>(0));
    }

    // An existing directory of the wrong mode is refused; a write never succeeds silently.
    const std::string openDir = tmpdir("wake-speaker-open-XXXXXX");
    CHECK(chmod(openDir.c_str(), 0755) == 0);
    {
        wake::SpeakerStore open(openDir);
        CHECK(!open.load(3, "test-speaker-1", &error));
        enroll(open, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(open.commit(&error), wake::SaveResult::CannotWrite);
        CHECK_EQ(open.templateCount(), static_cast<size_t>(0));
    }
    CHECK(chmod(openDir.c_str(), 0700) == 0);
    {
        wake::SpeakerStore open(openDir);
        CHECK(open.load(3, "test-speaker-1", &error));
        CHECK_EQ(open.templateCount(), static_cast<size_t>(0));
    }

    // A write that cannot reach the directory keeps the old bytes and rolls the store back.
    const std::string keepDir = tmpdir("wake-speaker-keep-XXXXXX");
    {
        wake::SpeakerStore keep(keepDir);
        CHECK(keep.load(3, "test-speaker-1", &error));
        enroll(keep, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(keep.commit(&error), wake::SaveResult::Ok);
    }
    gchar *beforeBytes = nullptr;
    gsize beforeLength = 0;
    CHECK(g_file_get_contents((keepDir + "/speakers.bin").c_str(), &beforeBytes, &beforeLength, nullptr));
    {
        wake::SpeakerStore keep(keepDir);
        CHECK(keep.load(3, "test-speaker-1", &error));
        enroll(keep, "kid", "Kid", "xiaohong", {0.0f, 0.0f, 0.0f, 1.0f});
        CHECK(chmod(keepDir.c_str(), 0500) == 0);
        CHECK(keep.commit(&error) == wake::SaveResult::CannotWrite);
        CHECK(chmod(keepDir.c_str(), 0700) == 0);
        CHECK_EQ(keep.templateCount(), static_cast<size_t>(1));
        CHECK(!keep.hasTemplate("kid", "xiaohong"));
    }
    gchar *afterBytes = nullptr;
    gsize afterLength = 0;
    CHECK(g_file_get_contents((keepDir + "/speakers.bin").c_str(), &afterBytes, &afterLength, nullptr));
    CHECK(beforeBytes && afterBytes);
    CHECK_EQ(beforeLength, afterLength);
    if (beforeBytes && afterBytes && beforeLength == afterLength)
        CHECK(std::memcmp(beforeBytes, afterBytes, beforeLength) == 0);
    g_free(beforeBytes);
    g_free(afterBytes);

    // The store's own file is private: 0600 inside the 0700 directory.
    struct stat fileStat;
    CHECK(stat((dir + "/speakers.bin").c_str(), &fileStat) == 0);
    CHECK_EQ(fileStat.st_mode & 0777, static_cast<mode_t>(0600));

    // A symbolic link at the state file is refused instead of followed, and the link stays.
    const std::string linkDir = tmpdir("wake-speaker-link-XXXXXX");
    const std::string outside = linkDir + "/outside.bin";
    CHECK(g_file_set_contents(outside.c_str(), "keep", 4, nullptr));
    CHECK(symlink(outside.c_str(), (linkDir + "/speakers.bin").c_str()) == 0);
    {
        wake::SpeakerStore linked(linkDir);
        CHECK(!linked.load(3, "test-speaker-1", &error));
        enroll(linked, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(linked.commit(&error), wake::SaveResult::CannotWrite);
    }
    gchar *outsideBytes = nullptr;
    gsize outsideLength = 0;
    CHECK(g_file_get_contents(outside.c_str(), &outsideBytes, &outsideLength, nullptr));
    CHECK_EQ(outsideLength, static_cast<gsize>(4));
    g_free(outsideBytes);

    // A corrupted file is refused and left exactly as it was found.
    const std::string badDir = tmpdir("wake-speaker-bad-XXXXXX");
    {
        wake::SpeakerStore writer(badDir);
        CHECK(writer.load(3, "test-speaker-1", &error));
        enroll(writer, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(writer.commit(&error), wake::SaveResult::Ok);
    }
    const std::string badPath = badDir + "/speakers.bin";
    gchar *raw = nullptr;
    gsize rawLength = 0;
    CHECK(g_file_get_contents(badPath.c_str(), &raw, &rawLength, nullptr));
    if (raw && rawLength) {
        raw[rawLength / 2] = static_cast<char>(raw[rawLength / 2] ^ 0x1);
        CHECK(g_file_set_contents(badPath.c_str(), raw, static_cast<gssize>(rawLength), nullptr));
    }
    g_free(raw);
    gchar *corruptBytes = nullptr;
    gsize corruptLength = 0;
    CHECK(g_file_get_contents(badPath.c_str(), &corruptBytes, &corruptLength, nullptr));
    {
        wake::SpeakerStore corrupted(badDir);
        CHECK(!corrupted.load(3, "test-speaker-1", &error));
        CHECK_EQ(corrupted.templateCount(), static_cast<size_t>(0));
    }
    gchar *stillBytes = nullptr;
    gsize stillLength = 0;
    CHECK(g_file_get_contents(badPath.c_str(), &stillBytes, &stillLength, nullptr));
    CHECK(corruptBytes && stillBytes);
    CHECK_EQ(corruptLength, stillLength);
    if (corruptBytes && stillBytes && corruptLength == stillLength)
        CHECK(std::memcmp(corruptBytes, stillBytes, corruptLength) == 0);
    g_free(corruptBytes);
    g_free(stillBytes);


    {
        const std::string formatDir = tmpdir("wake-speaker-format-XXXXXX");
        {
            wake::SpeakerStore writer(formatDir);
            CHECK(writer.load(3, "test-speaker-1", &error));
            enroll(writer, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
            CHECK_EQ(writer.commit(&error), wake::SaveResult::Ok);
        }
        const std::string formatPath = formatDir + "/speakers.bin";
        gchar *bytes = nullptr;
        gsize length = 0;
        CHECK(g_file_get_contents(formatPath.c_str(), &bytes, &length, nullptr));
        if (bytes && length > 10) {
            bytes[6] = static_cast<char>(0x7F);
            const uint32_t crc = wakeTestCrc32(reinterpret_cast<const unsigned char *>(bytes),
                                               static_cast<size_t>(length) - 4);
            std::memcpy(bytes + length - 4, &crc, sizeof(crc));
            CHECK(g_file_set_contents(formatPath.c_str(), bytes, static_cast<gssize>(length), nullptr));
        }
        g_free(bytes);
        wake::SpeakerStore patched(formatDir);
        CHECK(!patched.load(3, "test-speaker-1", &error));
        CHECK_EQ(patched.templateCount(), static_cast<size_t>(0));
    }
    const std::string looseDir = tmpdir("wake-speaker-loose-XXXXXX");
    {
        wake::SpeakerStore writer(looseDir);
        CHECK(writer.load(3, "test-speaker-1", &error));
        enroll(writer, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(writer.commit(&error), wake::SaveResult::Ok);
    }
    const std::string loosePath = looseDir + "/speakers.bin";
    CHECK(chmod(loosePath.c_str(), 0644) == 0);
    gchar *looseBytes = nullptr;
    gsize looseLength = 0;
    CHECK(g_file_get_contents(loosePath.c_str(), &looseBytes, &looseLength, nullptr));
    {
        wake::SpeakerStore loose(looseDir);
        CHECK(!loose.load(3, "test-speaker-1", &error));
        enroll(loose, "mom", "Mom", "xiaohong", {0.0f, 0.0f, 0.0f, 1.0f});
        CHECK_EQ(loose.commit(&error), wake::SaveResult::CannotWrite);
        CHECK_EQ(loose.templateCount(), static_cast<size_t>(0));
    }
    gchar *stillLoose = nullptr;
    gsize stillLooseLength = 0;
    CHECK(g_file_get_contents(loosePath.c_str(), &stillLoose, &stillLooseLength, nullptr));
    CHECK(looseBytes && stillLoose);
    CHECK_EQ(looseLength, stillLooseLength);
    if (looseBytes && stillLoose && looseLength == stillLooseLength)
        CHECK(std::memcmp(looseBytes, stillLoose, looseLength) == 0);
    g_free(looseBytes);
    g_free(stillLoose);
    CHECK(chmod(loosePath.c_str(), 0600) == 0);
    {
        wake::SpeakerStore loose(looseDir);
        CHECK(loose.load(3, "test-speaker-1", &error));
        CHECK_EQ(loose.templateCount(), static_cast<size_t>(1));
    }

    const std::string hardDir = tmpdir("wake-speaker-hard-XXXXXX");
    {
        wake::SpeakerStore writer(hardDir);
        CHECK(writer.load(3, "test-speaker-1", &error));
        enroll(writer, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(writer.commit(&error), wake::SaveResult::Ok);
    }
    const std::string hardPath = hardDir + "/speakers.bin";
    const std::string hardCopy = hardDir + "/copy.bin";
    CHECK(link(hardPath.c_str(), hardCopy.c_str()) == 0);
    {
        wake::SpeakerStore hard(hardDir);
        CHECK(!hard.load(3, "test-speaker-1", &error));
        enroll(hard, "mom", "Mom", "xiaohong", {0.0f, 0.0f, 0.0f, 1.0f});
        CHECK_EQ(hard.commit(&error), wake::SaveResult::CannotWrite);
        CHECK_EQ(hard.templateCount(), static_cast<size_t>(0));
    }
    gchar *hardCopyBytes = nullptr;
    gsize hardCopyLength = 0;
    CHECK(g_file_get_contents(hardCopy.c_str(), &hardCopyBytes, &hardCopyLength, nullptr));
    CHECK(hardCopyLength > 0);
    g_free(hardCopyBytes);

    {
        const std::string versionDir = tmpdir("wake-speaker-version-XXXXXX");
        {
            wake::SpeakerStore writer(versionDir);
            CHECK(writer.load(3, "test-speaker-1", &error));
            enroll(writer, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
            CHECK_EQ(writer.commit(&error), wake::SaveResult::Ok);
        }
        gchar *before = nullptr;
        gsize originalLength = 0;
        CHECK(g_file_get_contents((versionDir + "/speakers.bin").c_str(), &before, &originalLength, nullptr));
        {
            wake::SpeakerStore plain(versionDir);
            CHECK(!plain.load(4, "test-speaker-1", &error));
            CHECK(!plain.quarantined());
            CHECK(g_file_test((versionDir + "/speakers.bin").c_str(), G_FILE_TEST_EXISTS));
        }
        wake::SpeakerStore recovered(versionDir);
        CHECK(recovered.load(4, "test-speaker-1", &error, true));
        CHECK(recovered.quarantined());
        CHECK_EQ(recovered.templateCount(), static_cast<size_t>(0));
        CHECK(!g_file_test((versionDir + "/speakers.bin").c_str(), G_FILE_TEST_EXISTS));
        enroll(recovered, "mom", "Mom", "xiaohong", {0.0f, 0.0f, 0.0f, 1.0f});
        CHECK_EQ(recovered.commit(&error), wake::SaveResult::Ok);
        CHECK_EQ(recovered.templateCount(), static_cast<size_t>(1));
        GDir *entries = g_dir_open(versionDir.c_str(), 0, nullptr);
        CHECK(entries != nullptr);
        bool foundBackup = false;
        const gchar *name = nullptr;
        while (entries && (name = g_dir_read_name(entries)) != nullptr) {
            const std::string entry = name;
            if (entry.rfind("speakers.bin.incompatible.", 0) != 0) continue;
            foundBackup = true;
            gchar *saved = nullptr;
            gsize savedLength = 0;
            CHECK(g_file_get_contents((versionDir + "/" + entry).c_str(), &saved, &savedLength, nullptr));
            CHECK(before && saved);
            CHECK_EQ(originalLength, savedLength);
            if (before && saved && originalLength == savedLength)
                CHECK(std::memcmp(before, saved, originalLength) == 0);
            g_free(saved);
        }
        if (entries)
            g_dir_close(entries);
        CHECK(foundBackup);
        g_free(before);
    }

    {
        const std::string crcDir = tmpdir("wake-speaker-crc-XXXXXX");
        {
            wake::SpeakerStore writer(crcDir);
            CHECK(writer.load(3, "test-speaker-1", &error));
            enroll(writer, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
            CHECK_EQ(writer.commit(&error), wake::SaveResult::Ok);
        }
        const std::string crcPath = crcDir + "/speakers.bin";
        gchar *bytes = nullptr;
        gsize length = 0;
        CHECK(g_file_get_contents(crcPath.c_str(), &bytes, &length, nullptr));
        if (bytes && length)
            bytes[length / 2] = static_cast<char>(bytes[length / 2] ^ 0x1);
        CHECK(g_file_set_contents(crcPath.c_str(), bytes, static_cast<gssize>(length), nullptr));
        g_free(bytes);
        wake::SpeakerStore broken(crcDir);
        CHECK(!broken.load(4, "test-speaker-1", &error, true));
        CHECK(!broken.quarantined());
        CHECK(g_file_test(crcPath.c_str(), G_FILE_TEST_EXISTS));
    }

    // A load failure does not clear a good active store; a successful load clears a pending enrollment.
    const std::string liveDir = tmpdir("wake-speaker-live-XXXXXX");
    {
        wake::SpeakerStore live(liveDir);
        CHECK(live.load(3, "test-speaker-1", &error));
        enroll(live, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
        CHECK_EQ(live.commit(&error), wake::SaveResult::Ok);

        // Break the file behind the store's back, then attempt a reload that must fail.
        gchar *bytes = nullptr;
        gsize length = 0;
        CHECK(g_file_get_contents((liveDir + "/speakers.bin").c_str(), &bytes, &length, nullptr));
        if (bytes && length) {
            bytes[length / 2] = static_cast<char>(bytes[length / 2] ^ 0x2);
            CHECK(g_file_set_contents((liveDir + "/speakers.bin").c_str(), bytes,
                                      static_cast<gssize>(length), nullptr));
        }
        g_free(bytes);
        CHECK(!live.load(3, "test-speaker-1", &error));
        CHECK_EQ(live.speakerCount(), static_cast<size_t>(1));
        CHECK(live.hasTemplate("dad", "xiaohong"));
        CHECK(live.match("xiaohong", {1.0f, 0.0f, 0.0f, 0.0f}).status == wake::MatchStatus::Matched);

        // A failing load leaves a pending enrollment alone; a successful one clears it.
        CHECK(live.beginEnroll("mom", "Mom", "xiaohong", false, &error));
        CHECK(!live.load(3, "test-speaker-1", &error));
        CHECK(live.pending());
        const std::string healthyDir = tmpdir("wake-speaker-healthy-XXXXXX");
        {
            wake::SpeakerStore seed(healthyDir);
            CHECK(seed.load(3, "test-speaker-1", &error));
            enroll(seed, "dad", "Dad", "xiaohong", {1.0f, 0.0f, 0.0f, 0.0f});
            CHECK_EQ(seed.commit(&error), wake::SaveResult::Ok);
        }
        {
            wake::SpeakerStore same(healthyDir);
            CHECK(same.load(3, "test-speaker-1", &error));
            CHECK(same.beginEnroll("mom", "Mom", "xiaohong", false, &error));
            CHECK(same.pending());
            CHECK(same.load(3, "test-speaker-1", &error));
            CHECK(!same.pending());
            CHECK_EQ(same.speakerCount(), static_cast<size_t>(1));
        }
    }
    {
        wake::SpeakerStore healthy(liveDir);
        CHECK(healthy.load(3, "test-speaker-1", &error) == false);
        CHECK(healthy.beginEnroll("mom", "Mom", "xiaohong", false, &error));
        CHECK(healthy.pending());
        wake::SpeakerStore missing(liveDir + "/none");
        CHECK(missing.load(3, "test-speaker-1", &error));
        CHECK(!missing.pending());
    }

    // Nine speakers do not fit: the store keeps room for exactly eight.
    {
        const std::string manyDir = tmpdir("wake-speaker-many-XXXXXX");
        wake::SpeakerStore many(manyDir);
        CHECK(many.load(3, "test-speaker-1", &error));
        for (int i = 0; i < 8; ++i) {
            std::vector<float> base(4, 0.0f);
            base[static_cast<size_t>(i % 4)] = 1.0f;
            base[static_cast<size_t>((i + 1) % 4)] = static_cast<float>(i) * 0.37f;
            const std::string id = "member" + std::to_string(i);
            enroll(many, id, id, "xiaohong", base);
            CHECK_EQ(many.commit(&error), wake::SaveResult::Ok);
        }
        CHECK_EQ(many.speakerCount(), static_cast<size_t>(8));
        CHECK(!many.beginEnroll("member8", "member8", "xiaohong", false, &error));
    }

    // Ids with a newline or a path separator are refused both when enrolling and when loading.
    {
        const std::string idDir = tmpdir("wake-speaker-id-XXXXXX");
        wake::SpeakerStore ids(idDir);
        CHECK(ids.load(3, "test-speaker-1", &error));
        CHECK(!ids.beginEnroll("da\nd", "D", "xiaohong", false, &error));
        CHECK(!ids.beginEnroll("dad", "D", "xiao/hong", false, &error));
        CHECK(!ids.beginEnroll("dad", "D", "xiao\n", false, &error));
    }
}

void testDebugRecorder() {
    const std::string dir = tmpdir("wake-debug-XXXXXX");
    {
        wake::DebugRecorder rec(dir, 12000);  // Tight cap to verify FIFO pruning while keeping last 2 clips
        wake::PcmBuffer pcm(16000, 0);
        for (size_t i = 0; i < pcm.size(); ++i) {
            pcm[i] = static_cast<wake::Sample>(8000.0 * std::sin(2.0 * 3.14159265 * 440.0 * i / 16000.0));
        }
        for (int n = 0; n < 5; ++n) {
            wake::DebugSegment seg;
            seg.pcm = pcm;
            seg.hit = (n == 3 || n == 4);
            seg.peakScore = (n == 4) ? 0.88 : 0.0;
            seg.hasPeakScore = (n == 4);
            rec.enqueue(std::move(seg));
        }
        rec.stop();
    }
    namespace fs = std::filesystem;
    std::vector<std::string> names;
    uint64_t total = 0;
    for (const auto &entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        names.push_back(entry.path().filename().string());
        total += entry.file_size();
    }
    CHECK(!names.empty());
    CHECK(total <= 12000);
    bool sawWake = false;
    bool sawNoScore = false;
    bool sawOpus = false;
    for (const auto &name : names) {
        if (name.find("_wake_0.88.opus") != std::string::npos) {
            sawWake = true;
            sawOpus = true;
            gchar *bytes = nullptr;
            gsize len = 0;
            CHECK(g_file_get_contents((dir + "/" + name).c_str(), &bytes, &len, nullptr));
            CHECK(bytes && len > 32 && std::memcmp(bytes, "OggS", 4) == 0);
            g_free(bytes);
        }
        if (name.find("_wake_noscore.opus") != std::string::npos) {
            sawNoScore = true;
        }
    }
    CHECK(sawWake && sawNoScore && sawOpus);
}

}  // namespace

int main() {
    testRing();
    testChunking();
    testKeywordRange();
    testSpeakerInset();
    testGridOnset();
    testTransitionOnset();
    testNoHit();
    testGap();
    testGate();
    testGateHoldZero();
    testDedup();
    testEnrollment();
    testBusy();
    testSpeakerOff();
    testStrict();
    testBoundaryRejected();
    testOffset();
    testJobEpoch();
    testComplete();
    testConfig();
    testSpeakerStore();
    testDebugRecorder();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::puts("all pipeline checks passed");
    return 0;
}

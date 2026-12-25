// SPDX-License-Identifier: GPL-3.0-or-later
#include "models.hpp"
#include "boundary.hpp"
#include "keyword_store.hpp"
#include "sherpa_spotter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>

namespace {
using namespace wake;
constexpr size_t frames = 158, bins = 80;

void require(bool ok, const std::string &what) {
    if (!ok) throw std::runtime_error(what);
}

template<typename T>
std::vector<T> readCase(const std::string &path, size_t count) {
    std::ifstream in(path, std::ios::binary);
    std::vector<T> values(count);
    in.read(reinterpret_cast<char *>(values.data()), count * sizeof(T));
    require(in && in.peek() == EOF, "missing or invalid fixture: " + path);
    return values;
}

PcmBuffer readWavPcm16(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    require(static_cast<bool>(in), "missing WAV fixture: " + path);
    char riff[12];
    in.read(riff, sizeof(riff));
    require(static_cast<bool>(in) && std::memcmp(riff, "RIFF", 4) == 0 && std::memcmp(riff + 8, "WAVE", 4) == 0,
            "invalid WAV header: " + path);
    while (in) {
        char hdr[8];
        if (!in.read(hdr, sizeof(hdr))) break;
        const uint32_t size = static_cast<uint8_t>(hdr[4]) | (static_cast<uint32_t>(static_cast<uint8_t>(hdr[5])) << 8) |
                              (static_cast<uint32_t>(static_cast<uint8_t>(hdr[6])) << 16) |
                              (static_cast<uint32_t>(static_cast<uint8_t>(hdr[7])) << 24);
        if (std::memcmp(hdr, "data", 4) == 0) {
            require(size > 0 && (size % sizeof(Sample)) == 0, "invalid WAV data chunk: " + path);
            PcmBuffer out(size / sizeof(Sample));
            in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(size));
            require(static_cast<bool>(in), "truncated WAV data: " + path);
            return out;
        }
        in.seekg(static_cast<std::streamoff>(size + (size & 1u)), std::ios::cur);
    }
    throw std::runtime_error("WAV missing data chunk: " + path);
}

double compare(const std::vector<float> &actual, const float *expected, size_t count, double tolerance) {
    require(actual.size() == count, "wrong output length");
    double peak = 0;
    for (size_t i = 0; i < count; ++i) {
        const double error = std::abs(static_cast<double>(actual[i]) - expected[i]);
        require(std::isfinite(error), "non-finite output or reference");
        peak = std::max(peak, error);
    }
    require(peak <= tolerance, "maximum absolute error: " + std::to_string(peak));
    return peak;
}

void checkFbank(const std::string &dir, const PcmBuffer &pcm) {
    std::ifstream refFile(dir + "/kws.f32", std::ios::binary);
    const bool haveRef = static_cast<bool>(refFile);
    std::vector<float> ref;
    if (haveRef) {
        ref.resize(frames * bins);
        refFile.read(reinterpret_cast<char *>(ref.data()), static_cast<std::streamsize>(ref.size() * sizeof(float)));
        require(static_cast<bool>(refFile), "short kws.f32 fixture");
    }
    Fbank bank;
    for (size_t chunk : {25520, 1, 7, 160, 999, 4096}) {
        bank.reset();
        std::vector<Feature> input;
        for (size_t i = 0; i < pcm.size(); i += chunk) {
            const size_t n = std::min(chunk, pcm.size() - i);
            const auto block = bank.feed(pcm.data() + i, n);
            input.insert(input.end(), block.begin(), block.end());
        }
        require(input.size() == frames, "Fbank frame count");
        if (haveRef) {
            std::vector<float> flat;
            flat.reserve(frames * bins);
            for (size_t b = 0; b < bins; ++b)
                for (const auto &frame : input) flat.push_back(frame[b]);
            const double err = compare(flat, ref.data(), frames * bins, 1e-4);
            std::printf("pcm_chunk=%zu fbank_max=%g\n", chunk, err);
        }
    }
}

void checkSherpa() {
    std::string reason;
    require(sherpaAvailable(&reason), "Sherpa KWS unavailable: " + reason);
    const std::string modelDir = defaultSherpaModelDir();
    const PcmBuffer positive = readWavPcm16(modelDir + "/test_wavs/3.wav");
    const PcmBuffer negative = readWavPcm16(modelDir + "/test_wavs/0.wav");

    SherpaSpotter kws(modelDir, 2.0, 0.2, "wensente", "w én s ēn t è k ǎ s uǒ");
    require(kws.available(), "SherpaSpotter unavailable: " + kws.lastError());

    // Positive real-audio clip across streaming chunk sizes.
    for (size_t chunk : {positive.size(), size_t{160}, size_t{320}, size_t{999}, size_t{4096}}) {
        kws.reset();
        const SampleIndex base = 1000003;
        int hits = 0;
        KeywordHit first{};
        for (size_t i = 0; i < positive.size(); i += chunk) {
            const size_t n = std::min(chunk, positive.size() - i);
            const SampleIndex start = base + static_cast<SampleIndex>(i);
            kws.feed({{start, start + static_cast<SampleIndex>(n)}, {positive.begin() + i, positive.begin() + i + n}});
            for (auto h = kws.poll(); h.hit; h = kws.poll()) {
                if (!hits++) first = h;
            }
        }
        kws.flush();
        for (auto h = kws.poll(); h.hit; h = kws.poll()) {
            if (!hits++) first = h;
        }
        require(kws.available(), "Sherpa inference failed: " + kws.lastError());
        require(hits == 1, "chunk " + std::to_string(chunk) + ": expected 1 hit, got " + std::to_string(hits));
        require(first.keyword == "wensente" && !first.hasScore && first.anchor > base &&
                    first.anchor <= base + static_cast<SampleIndex>(positive.size()),
                "Sherpa hit metadata mismatch");
        std::printf("sherpa_chunk=%zu anchor_offset=%lld\n", chunk, static_cast<long long>(first.anchor - base));
    }

    // Negative real-audio clip must not trigger false wake.
    kws.reset();
    for (size_t i = 0; i < negative.size(); i += 320) {
        const size_t n = std::min<size_t>(320, negative.size() - i);
        kws.feed({{static_cast<SampleIndex>(i), static_cast<SampleIndex>(i + n)},
                  {negative.begin() + i, negative.begin() + i + n}});
        require(!kws.poll().hit, "unexpected false positive on negative clip");
    }
    kws.flush();
    require(!kws.poll().hit, "unexpected false positive on negative clip flush");

    // Reset must discard any pending hit.
    kws.reset();
    kws.feed({{0, static_cast<SampleIndex>(positive.size())}, positive});
    kws.flush();
    kws.reset();
    require(!kws.poll().hit, "stale Sherpa hit after reset");

    // Verify EnergyGate + SherpaSpotter across shifted alignments.
    for (int64_t shift : {int64_t{0}, int64_t{100}, int64_t{160}}) {
        const int64_t base = 16000 + shift;
        PcmBuffer audio(static_cast<size_t>(base), 0);
        audio.insert(audio.end(), positive.begin(), positive.end());
        audio.insert(audio.end(), 16000, 0);
        EnergyGate gate;
        kws.reset();
        int hits = 0;
        for (size_t off = 0; off < audio.size(); off += 320) {
            const size_t n = std::min<size_t>(320, audio.size() - off);
            const GateOutput out = gate.process(static_cast<SampleIndex>(off), audio.data() + off, n);
            for (const auto &block : out.blocks) kws.feed(block);
            for (auto h = kws.poll(); h.hit; h = kws.poll()) ++hits;
            for (const auto &event : out.events) {
                if (event.type == GateEvent::Type::Closed) {
                    kws.flush();
                    for (auto h = kws.poll(); h.hit; h = kws.poll()) ++hits;
                    kws.reset();
                }
            }
        }
        require(hits == 1, "shift " + std::to_string(shift) + ": expected 1 gated hit, got " + std::to_string(hits));
        std::printf("sherpa_shift=%lld hits=%d\n", static_cast<long long>(shift), hits);
    }
}

void checkSpeaker(const std::string &dir, bool fp16, const PcmBuffer &pcm) {
    CampPlus net(dir, fp16);
    require(net.available() && net.dimensions() == 192, "CAM++ unavailable");
    std::vector<float> embedding;
    std::string error;
    for (size_t n : {38, 79, 100, 133}) {
        auto ref = readCase<float>(dir + "/campplus-" + std::to_string(n) + ".f32", n * bins + 192);
        std::vector<Feature> x(n);
        for (size_t i = 0; i < n; ++i) std::copy_n(ref.data() + i * bins, bins, x[i].begin());
        auto *expected = ref.data() + n * bins;
        const auto peak = compare(net.infer(x), expected, 192, 5e-4);
        std::printf("camp_frames=%zu embedding_max=%g\n", n, peak);
        if (n != 100) continue;
        const auto start = pcm.begin() + 27 * 160;
        require(net.embed({start, start + 99 * 160 + 400}, embedding, &error), "CAM++ PCM inference");
        const double norm = std::sqrt(std::inner_product(expected, expected + 192, expected, 0.0));
        for (size_t i = 0; i < 192; ++i) expected[i] /= norm;
        std::printf("camp_pcm_l2_max=%g\n", compare(embedding, expected, 192, 1e-4));
    }
    for (size_t n : {ms(400) - 1, ms(1350) + 1})
        require(!net.embed({pcm.begin(), pcm.begin() + n}, embedding, &error) && embedding.empty(), "invalid duration");
    for (size_t n : {ms(400), ms(1350)})
        require(net.embed({pcm.begin(), pcm.begin() + n}, embedding, &error) && embedding.size() == 192, "duration limit");
}
}  // namespace

int main(int argc, char **argv) try {
    require(argc == 2 || (argc == 3 && std::string(argv[2]) == "--fp16-storage"), "test_models DIR [--fp16-storage]");
    const std::string dir = argv[1];
    const auto pcm = readCase<Sample>(dir + "/input.s16", 25520);
    checkFbank(dir, pcm);
    checkSherpa();
    checkSpeaker(dir, argc == 3, pcm);
    SherpaSpotter absent(dir + "/missing", 2.0, 0.2, KeywordStore::kDefaultId, KeywordStore::kDefaultTokens);
    require(!absent.available() && !absent.lastError().empty() && !absent.poll().hit, "missing Sherpa KWS");
    SherpaSpotter emptyTok(defaultSherpaModelDir(), 2.0, 0.2, KeywordStore::kDefaultId, "");
    require(!emptyTok.available() && !emptyTok.lastError().empty() && !emptyTok.poll().hit, "empty Sherpa tokens");
    CampPlus noSpeaker(dir + "/missing");
    require(!noSpeaker.available(), "missing speaker model");
    std::puts("model checks passed");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
}

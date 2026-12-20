// SPDX-License-Identifier: GPL-3.0-or-later
#include "models.hpp"
#include "boundary.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>

namespace {
using namespace wake;
constexpr size_t frames = 158, bins = 80, state = 48 * 126;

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

void checkStream(const std::string &dir, bool fp16, const PcmBuffer &pcm) {
    const auto ref = readCase<float>(dir + "/kws.f32", frames * (bins + 1) + state);
    Fbank bank;
    Mdtc net(dir, fp16);
    require(net.available(), "MDTC unavailable");
    WakeSpotter kws(dir, .65, 40, 30, fp16);
    require(kws.available(), "KWS unavailable");
    for (size_t chunk : {25520, 1, 7, 160, 999, 4096}) {
        bank.reset();
        kws.reset();
        const KwsStats baseline = kws.stats();
        std::vector<Feature> input;
        const SampleIndex base = 1000003;
        for (size_t i = 0; i < pcm.size(); i += chunk) {
            const size_t n = std::min(chunk, pcm.size() - i);
            const auto block = bank.feed(pcm.data() + i, n);
            input.insert(input.end(), block.begin(), block.end());
            const auto start = base + static_cast<SampleIndex>(i);
            kws.feed({{start, start + static_cast<SampleIndex>(n)}, {pcm.begin() + i, pcm.begin() + i + n}});
        }
        require(input.size() == frames, "Fbank frame count");
        std::vector<float> flat;
        for (size_t b = 0; b < bins; ++b)
            for (const auto &frame : input) flat.push_back(frame[b]);
        const double err = compare(flat, ref.data(), frames * bins, 1e-4);
        std::printf("pcm_chunk=%zu fbank_max=%g\n", chunk, err);
        require(kws.available(), "KWS inference failed: " + kws.lastError());
        const auto hit = kws.poll();
        require(hit.hit && hit.keyword == "xiaohong" && hit.anchor == base + 400 + 131 * 160 &&
                hit.offsetMs == 30 && std::abs(hit.score - ref[frames * bins + 133]) < 1e-4 && !kws.poll().hit,
                "confirmation, score, anchor or duplicate hit");
        const KwsStats counted = kws.stats();
        require(counted.shortRuns == baseline.shortRuns + 1,
                "chunk " + std::to_string(chunk) + ": short runs did not grow by one");
        require(counted.threeFrameRuns == baseline.threeFrameRuns,
                "chunk " + std::to_string(chunk) + ": three frame run counted");
        if (chunk != pcm.size()) continue;
        for (size_t step : {158, 1, 2, 7, 10, 16}) {
            net.reset();
            compare(net.cache(), std::vector<float>(state).data(), state, 0);
            std::vector<float> scores;
            for (size_t i = 0; i < frames; i += step) {
                const auto end = std::min(frames, i + step);
                const auto out = net.infer({input.begin() + i, input.begin() + end});
                require(out.size() == end - i, "MDTC inference");
                scores.insert(scores.end(), out.begin(), out.end());
            }
            const auto scoreError = compare(scores, ref.data() + frames * bins, frames, 1e-4);
            const auto cacheError = compare(net.cache(), ref.data() + frames * (bins + 1), state, 5e-4);
            std::printf("frame_chunk=%zu score_max=%g cache_max=%g\n", step, scoreError, cacheError);
        }
    }
    kws.reset();
    constexpr SampleIndex cut = 400 + 133 * 160;
    kws.feed({{0, cut}, {pcm.begin(), pcm.begin() + cut}});
    require(!kws.poll().hit, "premature hit");
    kws.feed({{cut + 1, static_cast<SampleIndex>(pcm.size()) + 1}, {pcm.begin() + cut, pcm.end()}});
    require(!kws.poll().hit, "cross-gap confirmation");
    kws.feed({{0, static_cast<SampleIndex>(pcm.size())}, pcm});
    kws.reset();
    require(!kws.poll().hit, "stale hit after reset");
}

void checkShifted(const std::string &dir, const PcmBuffer &pcm) {
    constexpr int64_t shifts[] = {0, 21, 93, 100, 159, 160, 181, 253, 319};
    for (size_t si = 0; si < sizeof(shifts) / sizeof(shifts[0]); ++si) {
        const int64_t shift = shifts[si];
        const int64_t base = 16000 + shift;
        PcmBuffer audio(static_cast<size_t>(base), 0);
        audio.insert(audio.end(), pcm.begin(), pcm.end());
        audio.insert(audio.end(), 16000, 0);
        EnergyGate gate;
        WakeSpotter kws(dir, .65, 40, 15);
        require(kws.available(), "KWS unavailable");
        int hits = 0;
        BoundaryResult last;
        bool haveLast = false;
        for (size_t off = 0; off < audio.size(); off += 320) {
            const size_t n = std::min<size_t>(320, audio.size() - off);
            const GateOutput out = gate.process(static_cast<SampleIndex>(off), audio.data() + off, n);
            for (const auto &block : out.blocks) kws.feed(block);
            for (KeywordHit hit = kws.poll(); hit.hit; hit = kws.poll()) {
                ++hits;
                require(hits <= 1, "shift " + std::to_string(shift) + ": multiple hits");
                last = locateKeyword(audio, 0, hit.anchor, BoundaryConfig{}, hit.offsetMs);
                haveLast = true;
                require(last.status != BoundaryResult::Status::Ok || last.speaker.end > last.speaker.start,
                        "shift " + std::to_string(shift) + ": empty speaker slice on ok");
                require(last.status == BoundaryResult::Status::Ok || last.speaker.end <= last.speaker.start,
                        "shift " + std::to_string(shift) + ": speaker slice with non-ok status");
            }
            for (const auto &event : out.events)
                if (event.type == GateEvent::Type::Closed) kws.reset();
        }
        if (shift == 21 || shift == 181) {
            const KwsStats now = kws.stats();
            require(now.threeFrameRuns == 1, "shift " + std::to_string(shift) + ": expected one three frame run");
            require(!haveLast, "shift " + std::to_string(shift) + ": event without confirmation");
        }
        if (shift == 0 || shift == 93 || shift == 100 || shift == 160 || shift == 253)
            require(haveLast && last.status == BoundaryResult::Status::Ok,
                    "shift " + std::to_string(shift) + ": expected ok");
        if (!haveLast) {
            std::printf("shift=%lld miss\n", static_cast<long long>(shift));
            continue;
        }
        std::printf("shift=%lld status=%s keyword=[%lld,%lld] speaker=[%lld,%lld]\n",
                    static_cast<long long>(shift), last.reason(),
                    static_cast<long long>(last.keyword.start), static_cast<long long>(last.keyword.end),
                    static_cast<long long>(last.speaker.start), static_cast<long long>(last.speaker.end));
        if (last.status == BoundaryResult::Status::Ok) {
            require(last.speaker.start >= base + 4160,
                    "shift " + std::to_string(shift) + ": speaker start before bound");
            require(last.speaker.end <= base + 21760,
                    "shift " + std::to_string(shift) + ": speaker end after bound");
            require(last.speaker.start >= last.keyword.start && last.speaker.end <= last.keyword.end,
                    "shift " + std::to_string(shift) + ": speaker outside keyword");
        }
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
}

int main(int argc, char **argv) try {
    require(argc == 2 || (argc == 3 && std::string(argv[2]) == "--fp16-storage"), "test_models DIR [--fp16-storage]");
    const std::string dir = argv[1];
    const auto pcm = readCase<Sample>(dir + "/input.s16", 25520);
    checkStream(dir, argc == 3, pcm);
    checkShifted(dir, pcm);
    checkSpeaker(dir, argc == 3, pcm);
    WakeSpotter absent(dir + "/missing", .65, 40, 0);
    require(!absent.available() && !absent.lastError().empty() && !absent.poll().hit, "missing KWS");
    CampPlus noSpeaker(dir + "/missing");
    require(!noSpeaker.available(), "missing speaker model");
    std::puts("model checks passed");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
}

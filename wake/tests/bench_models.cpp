// SPDX-License-Identifier: GPL-3.0-or-later
#include "keyword_store.hpp"
#include "models.hpp"
#include "sherpa_spotter.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace wake;
using Clock = std::chrono::steady_clock;

long pss() {
    std::ifstream in("/proc/self/smaps_rollup");
    std::string key;
    long value;
    while (in >> key) {
        if (key == "Pss:" && in >> value) return value;
        std::getline(in, key);
    }
    throw std::runtime_error("PSS unavailable");
}

template<typename F>
void measure(const char *name, int count, F run) {
    std::vector<double> times;
    times.reserve(count);
    const auto cpu = std::clock();
    for (int i = 0; i < count; ++i) {
        const auto start = Clock::now();
        run();
        times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
    const double cpuMs = 1000.0 * (std::clock() - cpu) / CLOCKS_PER_SEC / count;
    std::sort(times.begin(), times.end());
    std::printf("%s n=%d p50_ms=%.3f p95_ms=%.3f mean_cpu_ms=%.3f pss_kib=%ld\n", name, count,
                times[(count - 1) / 2], times[(count * 95 - 1) / 100], cpuMs, pss());
}

void run(const std::string &dir, bool speaker, bool fp16, bool memory) {
    PcmBuffer pcm(25520);
    std::ifstream input(dir + "/input.s16", std::ios::binary);
    if (!input.read(reinterpret_cast<char *>(pcm.data()), pcm.size() * sizeof(Sample)))
        throw std::runtime_error("missing PCM fixture");
    const PcmBuffer word(pcm.begin() + 4320, pcm.begin() + 20560);
    const std::string sherpaDir = defaultSherpaModelDir();
    PcmBuffer sherpaPcm;
    if (!speaker) {
        std::ifstream wav(sherpaDir + "/test_wavs/3.wav", std::ios::binary);
        if (!wav) throw std::runtime_error("missing Sherpa test_wavs/3.wav");
        wav.seekg(0, std::ios::end);
        const auto bytes = static_cast<size_t>(wav.tellg()) - 44;
        wav.seekg(44, std::ios::beg);
        sherpaPcm.resize(bytes / sizeof(Sample));
        if (!wav.read(reinterpret_cast<char *>(sherpaPcm.data()),
                      static_cast<std::streamsize>(sherpaPcm.size() * sizeof(Sample))))
            throw std::runtime_error("cannot read Sherpa test_wavs/3.wav");
    }
    std::printf("model=%s storage_requested=%d baseline_pss_kib=%ld\n", speaker ? "campplus" : "sherpa", fp16, pss());
    std::unique_ptr<CampPlus> cam;
    std::unique_ptr<SherpaSpotter> spotter;
    auto load = [&] {
        if (speaker) {
            cam = std::make_unique<CampPlus>(dir, fp16);
            if (!cam->available()) throw std::runtime_error("CAM++ unavailable");
        } else {
            spotter = std::make_unique<SherpaSpotter>(sherpaDir, 2.0, 0.2, "wensente", "w én s ēn t è k ǎ s uǒ");
            if (!spotter->available()) throw std::runtime_error("Sherpa KWS unavailable: " + spotter->lastError());
        }
    };
    auto infer = [&] {
        if (speaker) {
            std::vector<float> out;
            std::string error;
            if (!cam->embed(word, out, &error) || out.size() != 192) throw std::runtime_error(error);
        } else {
            spotter->reset();
            int hits = 0;
            for (SampleIndex i = 0; i < static_cast<SampleIndex>(sherpaPcm.size()); i += 320) {
                const SampleIndex end = std::min<SampleIndex>(i + 320, static_cast<SampleIndex>(sherpaPcm.size()));
                spotter->feed({{i, end}, {sherpaPcm.begin() + i, sherpaPcm.begin() + end}});
                while (spotter->poll().hit) ++hits;
            }
            spotter->flush();
            while (spotter->poll().hit) ++hits;
            if (hits != 1) throw std::runtime_error("unexpected Sherpa KWS result");
        }
    };
    auto clear = [&] { cam.reset(); spotter.reset(); };
    if (memory) {
        std::atomic<bool> stop{false};
        long peak = pss();
        std::thread sampler([&] {
            while (!stop.load()) {
                peak = std::max(peak, pss());
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        try {
            load();
            infer();
            infer();
        } catch (...) {
            stop = true;
            sampler.join();
            throw;
        }
        stop = true;
        sampler.join();
        std::printf("sampled_peak_pss_kib=%ld\n", std::max(peak, pss()));
    } else {
        measure("first_load", 1, load);
        measure("first_pcm", 1, infer);
        measure("resident_pcm", 50, infer);
        clear();
        measure("reload_pcm_release", 50, [&] { load(); infer(); clear(); });
        Fbank bank;
        measure("fbank_only", 50, [&] {
            bank.reset();
            const auto &audio = speaker ? word : pcm;
            if (bank.feed(audio.data(), audio.size()).size() != (speaker ? 100u : 158u))
                throw std::runtime_error("invalid frame count");
        });
    }
    clear();
    std::printf("released_pss_kib=%ld\n", pss());
}
}  // namespace

int main(int argc, char **argv) try {
    if (argc != 5 || (std::string(argv[2]) != "kws" && std::string(argv[2]) != "campplus") ||
        (std::string(argv[3]) != "0" && std::string(argv[3]) != "1") ||
        (std::string(argv[4]) != "time" && std::string(argv[4]) != "memory"))
        throw std::runtime_error("bench_models DIR kws|campplus 0|1 time|memory");
    run(argv[1], std::string(argv[2]) == "campplus", argv[3][0] == '1', std::string(argv[4]) == "memory");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "FAIL: %s\n", e.what());
    return 1;
}

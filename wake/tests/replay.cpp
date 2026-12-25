// SPDX-License-Identifier: GPL-3.0-or-later
#include "boundary.hpp"
#include "keyword_store.hpp"
#include "sherpa_spotter.hpp"
#include <charconv>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace wake;

int integer(std::string_view arg, int lower, int upper) {
    int value;
    auto result = std::from_chars(arg.begin(), arg.end(), value);
    if (result.ec != std::errc() || result.ptr != arg.end() || value < lower || value > upper)
        throw std::runtime_error("invalid integer argument");
    return value;
}
}  // namespace

int main(int argc, char **argv) try {
    if (argc != 7 || (std::string_view(argv[2]) != "off" && std::string_view(argv[2]) != "continuous"))
        throw std::runtime_error("replay MODEL_DIR off|continuous SCORE_X10 THRESHOLD_PERCENT DEDUP_MS TOKENS < audio.s16");
    const bool gated = std::string_view(argv[2]) == "off";
    const double score = integer(argv[3], 0, 100) / 10.0;
    const double threshold = integer(argv[4], 1, 99) / 100.0;
    const SampleIndex dedup = ms(integer(argv[5], 0, 30000));
    const std::string tokens = std::string_view(argv[6]) == "-" ? KeywordStore::kDefaultTokens : argv[6];
    SherpaSpotter kws(argv[1], score, threshold, KeywordStore::kDefaultId, tokens);
    if (!kws.available()) throw std::runtime_error(kws.lastError());
    PcmBuffer pcm;
    EnergyGate gate;
    std::vector<KeywordHit> hits;
    size_t forwarded = 0;
    auto collect = [&](SampleIndex maxAnchor) {
        for (auto hit = kws.poll(); hit.hit; hit = kws.poll()) {
            if (hit.anchor <= 0 || hit.anchor > maxAnchor) throw std::runtime_error("invalid anchor");
            if (hits.empty() || hit.anchor - hits.back().anchor >= dedup) hits.push_back(hit);
        }
    };
    auto feed = [&](const GatedBlock &block) {
        forwarded += block.pcm.size();
        kws.feed(block);
        if (!kws.available()) throw std::runtime_error(kws.lastError());
        collect(block.range.end);
    };
    Sample samples[kWindowSamples];
    while (std::cin.read(reinterpret_cast<char *>(samples), sizeof(samples)) || std::cin.gcount()) {
        if (std::cin.gcount() % sizeof(Sample)) throw std::runtime_error("partial PCM sample");
        const size_t count = std::cin.gcount() / sizeof(Sample);
        const auto start = static_cast<SampleIndex>(pcm.size());
        if (start + static_cast<SampleIndex>(count) > ms(60000)) throw std::runtime_error("clip over 60 s");
        pcm.insert(pcm.end(), samples, samples + count);
        if (!gated) {
            feed({{start, start + static_cast<SampleIndex>(count)}, {samples, samples + count}});
            continue;
        }
        const auto out = gate.process(start, samples, count);
        for (const auto &block : out.blocks) feed(block);
        for (auto event : out.events) {
            if (event.type == GateEvent::Type::Closed) {
                kws.flush();
                collect(static_cast<SampleIndex>(pcm.size()));
                kws.reset();
            }
        }
    }
    if (!std::cin.eof() || pcm.empty()) throw std::runtime_error("missing PCM");
    kws.flush();
    collect(static_cast<SampleIndex>(pcm.size()));
    std::printf("{\"samples\":%zu,\"forwarded\":%zu,\"hits\":[", pcm.size(), forwarded);
    bool comma = false;
    for (const auto &hit : hits) {
        auto result = locateKeyword(pcm, 0, hit.anchor, BoundaryConfig{}, hit.offsetMs);
        if (comma) std::putchar(',');
        std::printf("{\"anchor\":%lld,\"score_available\":%s,\"reason\":\"%s\"",
                    static_cast<long long>(hit.anchor), hit.hasScore ? "true" : "false", result.reason());
        if (result.status == BoundaryResult::Status::Ok)
            std::printf(",\"start\":%lld,\"end\":%lld,\"speaker_start\":%lld,\"speaker_end\":%lld",
                        static_cast<long long>(result.keyword.start), static_cast<long long>(result.keyword.end),
                        static_cast<long long>(result.speaker.start), static_cast<long long>(result.speaker.end));
        std::putchar('}');
        comma = true;
    }
    std::puts("]}");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "replay: %s\n", e.what());
    return 1;
}

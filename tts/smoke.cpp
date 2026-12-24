// SPDX-License-Identifier: GPL-3.0-or-later
#include <neutts.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <string_view>
#include <sys/resource.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::literals;
using Model = std::unique_ptr<neutts_model, decltype(&neutts_model_close)>;
using Voice = std::unique_ptr<neutts_voice, decltype(&neutts_voice_close)>;
using Audio = std::unique_ptr<neutts_audio, decltype(&neutts_audio_free)>;
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559 &&
              std::endian::native == std::endian::little);
constexpr size_t limit = 30 * 24000;

double ms(Clock::time_point start, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

struct Capture {
    Clock::time_point first{};
    size_t count = 0, chunks = 0;
    bool cancel = false, invalid = false, audible = false;
    std::vector<std::pair<Clock::time_point, size_t>> arrivals;
    std::vector<float> pcm = std::vector<float>(limit);
};

int collect(const float *data, size_t n, void *user) noexcept {
    auto &c = *static_cast<Capture *>(user);
    if (!data || !n || n > limit - c.count || c.invalid) {
        c.invalid = true;
        return 0;
    }
    const auto now = Clock::now();
    if (!c.chunks++) c.first = now;
    if (c.arrivals.size() < c.arrivals.capacity()) c.arrivals.emplace_back(now, c.count);
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(data[i]) || std::abs(data[i]) > 1.0f) {
            c.invalid = true;
            return 0;
        }
        c.audible |= data[i] != 0;
    }
    std::copy_n(data, n, c.pcm.data() + c.count);
    c.count += n;
    return !c.cancel;
}

int self_test(neutts_options options) {
    Capture c;
    const float sample[] = {0, -1, 1, .25f};
    if (!collect(sample, 4, &c) || c.count != 4 || !c.audible ||
        std::memcmp(sample, c.pcm.data(), sizeof sample)) return 1;
    c.cancel = true;
    if (collect(sample, 1, &c) || c.invalid || c.count != 5) return 1;
    c.cancel = false;
    for (float x : {NAN, INFINITY, 1.1f}) {
        c.invalid = false;
        if (collect(&x, 1, &c) || !c.invalid) return 1;
    }
    c.invalid = false;
    if (collect(sample, limit, &c) || !c.invalid) return 1;
    neutts_model *raw = nullptr;
    auto status = neutts_model_open("/dev/null/missing", "/dev/null/missing", &options, &raw);
    Model model(raw, neutts_model_close);
    if (status == NEUTTS_OK || model) return 1;
    std::fprintf(stderr, "self_test=pass telemetry=off missing_model_status=%d\n", int(status));
    return 0;
}

struct Prompt { int voice; const char *text; };
constexpr Prompt prompts[] = {
    {0, "你好，今天是星期三。"}, {1, "Good morning. How are you?"},
    {0, "现在是上午八点三十分。"}, {1, "The temperature is 21 degrees."},
    {0, "圆周率约等于3.14。"}, {1, "Your meeting starts at 9:30."},
    {0, "日期是2026年5月1日。"}, {1, "Please switch off the lights."},
    {0, "请打开客厅的灯。"}, {1, "Today is Wednesday, May first."}
};
}

int main(int argc, char **argv) {
    auto options = neutts_options_default();
    if (neutts_telemetry_enabled()) return 1;
    options.telemetry = 0;
    options.neural_engine = NEUTTS_NEURAL_ENGINE_OFF;
    if (argc == 2 && argv[1] == "--self-test"sv) return self_test(options);
    if (argc != 6 || (argv[4] != "1"sv && argv[4] != "2"sv && argv[4] != "4"sv && argv[4] != "6"sv && argv[4] != "8"sv) ||
        (argv[5] != "10"sv && argv[5] != "100"sv && argv[5] != "cancel"sv && argv[5] != "trace"sv)) {
        std::fprintf(stderr, "usage: %s MODEL_DIR DATA_DIR VOICE_DIR 1|2|4|6|8 10|100|cancel|trace > audio.f32le\n", argv[0]);
        return 2;
    }
    const std::filesystem::path dir(argv[1]), voices(argv[3]);
    options.n_threads = argv[4][0] - '0';
    options.data_dir = argv[2];
    const auto start = Clock::now();
    neutts_model *raw = nullptr;
    auto status = neutts_model_open((dir / "neutts-backbone-q8_0.gguf").c_str(),
        (dir / "neutts-decoder-q8_0.gguf").c_str(), &options, &raw);
    Model model(raw, neutts_model_close);
    if (status != NEUTTS_OK || !model) {
        std::fprintf(stderr, "model_unavailable status=%d\n", int(status));
        return 1;
    }
    const auto loaded = Clock::now();
    constexpr const char *languages[] = {"zh", "en"};
    constexpr const char *files[] = {"mei.mtv", "amelia.mtv"};
    constexpr const char *scripts[] = {"薄墙不可能长时间抵抗得住一次坚决的", "It is part of the National Underground Railroad Network"};
    std::vector<Voice> handles;
    for (int i = 0; i < 2; ++i) {
        neutts_voice *voice = nullptr;
        status = neutts_voice_open(model.get(), (voices / files[i]).c_str(), scripts[i], languages[i], &voice);
        handles.emplace_back(voice, neutts_voice_close);
        if (status != NEUTTS_OK || !voice) {
            std::fprintf(stderr, "voice_unavailable index=%d status=%d\n", i, int(status));
            return 1;
        }
    }
    std::fprintf(stderr, "threads=%d model_ms=%.3f voices_ms=%.3f format=f32le rate=24000 channels=1\n",
                 options.n_threads, ms(start, loaded), ms(loaded, Clock::now()));
    const bool cancel = argv[5] == "cancel"sv;
    const int runs = cancel ? 1 : argv[5] == "100"sv ? 100 : 10;
    for (int i = 0; i < runs; ++i) {
        auto [v, text] = prompts[i % std::size(prompts)];
        Capture c;
        c.arrivals.reserve(4096);
        c.cancel = cancel;
        if (argv[5] == "trace"sv) {
            if (i == 6) text = "今天是星期三，天气晴朗，预计下午会有短时间的阵雨，出门的时候记得带上雨伞。";
            if (i == 7) text = "Good morning. The weather will be sunny today, with a small chance of rain in the afternoon. Please remember to bring an umbrella.";
            if (i == 8) text = "我们正在测试语音播报的效果，看看长一些的段落能否保持流畅。现在请打开客厅里的灯，把窗帘拉开，然后播放一首轻松的音乐。";
            if (i == 9) { v = 0; text = "你好。"; }
        }
        neutts_audio *result = nullptr;
        const auto begin = Clock::now();
        status = neutts_synthesize_stream(model.get(), handles[v].get(), text, languages[v], 42, collect, &c, &result);
        const auto end = Clock::now();
        Audio audio(result, neutts_audio_free);
        const bool cut = audio && neutts_audio_cut_short(audio.get());
        if (status != NEUTTS_OK || c.invalid || !c.count || cut || (cancel && c.chunks != 1)) {
            std::fprintf(stderr, "failed index=%d status=%d invalid=%d cut_short=%d chunks=%zu\n", i, int(status), c.invalid, cut, c.chunks);
            return 1;
        }
        if (cancel) {
            std::fprintf(stderr, "callback_stop=1 first_ms=%.3f return_ms=%.3f\n", ms(begin, c.first), ms(c.first, end));
            return 0;
        }
        size_t n = 0;
        const auto *data = audio ? neutts_audio_samples(audio.get(), &n) : nullptr;
        if (!data || !c.audible || n != c.count || std::memcmp(data, c.pcm.data(), n * sizeof(float))) {
            std::fprintf(stderr, "pcm_mismatch index=%d streamed=%zu returned=%zu\n", i, c.count, n);
            return 1;
        }
        if (argv[5] == "trace"sv) {
            if (c.arrivals.size() != c.chunks) return 1;
            double delay = 0;
            for (auto [at, preceding] : c.arrivals)
                delay = std::max(delay, ms(c.first, at) - preceding / 24.);
            std::fprintf(stderr, "chunks=%zu first_audio_ms=%.2f min_extra_ms=%.2f\n", c.chunks,
                         (c.chunks > 1 ? c.arrivals[1].second : n) / 24., delay);
        }
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) || std::fwrite(data, sizeof(float), n, stdout) != n || std::fflush(stdout)) return 1;
        std::fprintf(stderr, "index=%d language=%s samples=%zu first_ms=%.3f total_ms=%.3f audio_ms=%.3f rtf=%.5f peak_rss_kib=%ld\n",
                     i, languages[v], n, ms(begin, c.first), ms(begin, end), n / 24., ms(begin, end) * 24 / n, usage.ru_maxrss);
    }
}

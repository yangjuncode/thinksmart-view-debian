// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <utility>

namespace tts {
namespace {
using Audio = std::unique_ptr<neutts_audio, decltype(&neutts_audio_free)>;

constexpr const char *voice_file(VoiceId voice) {
    return voice == VoiceId::mei ? "mei.mtv" : "amelia.mtv";
}

constexpr const char *voice_transcript(VoiceId voice) {
    return voice == VoiceId::mei ? "薄墙不可能长时间抵抗得住一次坚决的"
                                 : "It is part of the National Underground Railroad Network";
}

constexpr const char *voice_language(VoiceId voice) {
    return voice == VoiceId::mei ? "zh" : "en";
}

struct CallbackState {
    const Engine::Callback *callback = nullptr;
    bool cancelled = false;
    bool invalid = false;
    bool exception = false;
    size_t frames = 0;
};

int forward_audio(const float *samples, size_t n_samples, void *user) noexcept {
    auto &state = *static_cast<CallbackState *>(user);
    if (!samples || !n_samples) {
        state.invalid = true;
        return 0;
    }
    for (size_t i = 0; i < n_samples; ++i) {
        if (!std::isfinite(samples[i]) || samples[i] < -1.0f || samples[i] > 1.0f) {
            state.invalid = true;
            return 0;
        }
    }
    state.frames += n_samples;
    bool keepGoing = false;
    try {
        keepGoing = (*state.callback)(samples, n_samples);
    } catch (...) {
        state.exception = true;
        return 0;
    }
    if (!keepGoing)
        state.cancelled = true;
    return keepGoing ? 1 : 0;
}

std::string status_error(neutts_status status, const char *what) {
    std::string result = what;
    result += " status=" + std::to_string(static_cast<int>(status));
    const char *detail = neutts_last_error();
    if (detail && *detail) {
        result += ": ";
        result += detail;
    }
    return result;
}
} // namespace

Engine::Engine(std::string asset_dir, int threads)
    : asset_dir_(std::move(asset_dir)), threads_(threads) {}

bool Engine::ensure_open(std::string &error) {
    if (model_)
        return true;

    const std::filesystem::path dir(asset_dir_);
    auto options = neutts_options_default();
    options.telemetry = 0;
    options.neural_engine = NEUTTS_NEURAL_ENGINE_OFF;
    options.n_threads = threads_;
    const std::string data = (dir / "data").string();
    options.data_dir = data.c_str();

    neutts_model *raw = nullptr;
    const auto status = neutts_model_open((dir / "neutts-backbone-q8_0.gguf").c_str(),
                                          (dir / "neutts-decoder-q8_0.gguf").c_str(), &options, &raw);
    model_.reset(raw);
    if (status != NEUTTS_OK || !model_) {
        error = status_error(status, "model_open");
        model_.reset();
        return false;
    }

    for (VoiceId id : {VoiceId::mei, VoiceId::amelia}) {
        neutts_voice *voice = nullptr;
        const auto voice_status = neutts_voice_open(model_.get(), (dir / voice_file(id)).c_str(),
                                                    voice_transcript(id), voice_language(id), &voice);
        if (voice_status != NEUTTS_OK || !voice) {
            if (voice)
                neutts_voice_close(voice);
            error = status_error(voice_status, "voice_open");
            amelia_.reset();
            mei_.reset();
            model_.reset();
            return false;
        }
        if (id == VoiceId::mei)
            mei_.reset(voice);
        else
            amelia_.reset(voice);
    }
    return true;
}

StreamResult Engine::stream(const std::string &text, const std::string &language, VoiceId voice,
                            uint64_t seed, const Callback &callback) {
    std::lock_guard lock(mutex_);
    StreamResult result;
    if (!callback) {
        result.message = "empty audio callback";
        return result;
    }
    if (!ensure_open(result.message))
        return result;

    CallbackState state{&callback};
    neutts_audio *raw_audio = nullptr;
    auto *selected = voice == VoiceId::mei ? mei_.get() : amelia_.get();
    const auto status = neutts_synthesize_stream(model_.get(), selected, text.c_str(), language.c_str(),
                                                 seed, forward_audio, &state, &raw_audio);
    Audio audio(raw_audio, neutts_audio_free);

    if (state.cancelled) {
        result.state = StreamState::cancelled;
        result.message = "cancelled";
        return result;
    }
    if (state.exception) {
        result.message = "audio callback exception";
        return result;
    }
    if (state.invalid) {
        result.message = "invalid audio samples";
        return result;
    }
    if (status != NEUTTS_OK) {
        result.message = status_error(status, "synthesize_stream");
        return result;
    }
    if (!audio) {
        result.message = "synthesize_stream returned no audio";
        return result;
    }
    size_t returned_frames = 0;
    const float *returned_samples = neutts_audio_samples(audio.get(), &returned_frames);
    if (!returned_samples || returned_frames != state.frames) {
        result.message = "synthesize_stream returned incomplete audio";
        return result;
    }
    result.state = StreamState::ok;
    result.cut_short = neutts_audio_cut_short(audio.get()) != 0;
    return result;
}

} // namespace tts

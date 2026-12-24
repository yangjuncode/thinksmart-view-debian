// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <neutts.h>

namespace tts {

enum class VoiceId { mei, amelia };

enum class StreamState { ok, cancelled, error };

struct StreamResult {
    StreamState state = StreamState::error;
    std::string message;
    bool cut_short = false;
};

class Engine {
public:
    Engine(std::string asset_dir, int threads);
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    using Callback = std::function<bool(const float *, size_t)>;
    StreamResult stream(const std::string &text, const std::string &language, VoiceId voice,
                        uint64_t seed, const Callback &callback);

    const std::string &asset_dir() const { return asset_dir_; }
    int threads() const { return threads_; }

private:
    using Model = std::unique_ptr<neutts_model, decltype(&neutts_model_close)>;
    using Voice = std::unique_ptr<neutts_voice, decltype(&neutts_voice_close)>;

    bool ensure_open(std::string &error);

    std::string asset_dir_;
    int threads_;
    std::mutex mutex_;
    Model model_{nullptr, neutts_model_close};
    Voice mei_{nullptr, neutts_voice_close};
    Voice amelia_{nullptr, neutts_voice_close};
};

} // namespace tts

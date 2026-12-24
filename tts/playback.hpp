// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <span>
#include <string>

namespace tts {

enum class PlaybackState { ok, cancelled, deadline_exceeded, error };

struct PlaybackResult {
    PlaybackState state = PlaybackState::error;
    std::string message;
    size_t frames_written = 0;
    size_t underruns = 0;
};

class Playback {
public:
    struct Impl;

    Playback(float gain, int prebuffer_ms, const std::atomic<bool> &stop_token,
             const std::atomic<bool> *deadline_token = nullptr);
    Playback(const Playback &) = delete;
    Playback &operator=(const Playback &) = delete;
    ~Playback();

    bool push(std::span<const float> samples);
    PlaybackResult finish();

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace tts

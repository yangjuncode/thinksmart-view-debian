// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <modules/audio_processing/include/audio_processing.h>
#include <algorithm>
#include <array>
#include <deque>
#include <stdexcept>

struct Settings {
    bool aec = true, enhancement = true;
    bool operator==(const Settings &other) const {
        return aec == other.aec && enhancement == other.enhancement;
    }
};

class Processor {
    using APM = webrtc::AudioProcessing;
    using Block = std::array<int16_t, 480>;
    rtc::scoped_refptr<APM> apm{webrtc::AudioProcessingBuilder().Create()};
    webrtc::StreamConfig format{48000, 1};
    Block render{}, reverseOut{}, capture{}, zeros{};
    size_t rendered = 0, captured = 0;
    std::deque<int16_t> output;
    bool duplex = false;
    size_t quantum = 480;
    bool armed = false;
    size_t reverseBlocks = 0;
    static constexpr size_t kMinQuantum = 128;
    static constexpr size_t kMaxQuantum = 4096;
    static constexpr size_t kMaxOutput = 3 * kMaxQuantum;
    static constexpr size_t kLead = 479;
    static constexpr size_t kMaxReverseBlocks = 10;

    void configure(bool echo) {
        APM::Config config;
        config.echo_canceller.enabled = echo;
        config.high_pass_filter.enabled = settings.enhancement;
        config.noise_suppression.enabled = settings.enhancement;
        config.gain_controller1.enabled = settings.enhancement;
        config.gain_controller1.mode = APM::Config::GainController1::kAdaptiveDigital;
        apm->ApplyConfig(config);
        duplex = echo;
    }
    void arm(size_t q) {
        q = std::clamp<size_t>(q, kMinQuantum, kMaxQuantum);
        quantum = armed ? std::max(quantum, q) : q;
        armed = true;
        captured = 0;
        output.assign(quantum + kLead, 0);
    }
    bool reverseBlock(const int16_t *p, bool real) {
        if (apm->ProcessReverseStream(p, format, format, reverseOut.data())) return false;
        if (real) reverseBlocks = std::min(reverseBlocks + 1, kMaxReverseBlocks);
        return true;
    }
public:
    const Settings settings;
    explicit Processor(Settings s) : settings(s) {
        if (!apm || apm->Initialize() != 0) throw std::runtime_error("WebRTC initialization failed");
        configure(false);
        clear();
    }
    void clear() {
        if (duplex) configure(false);
        captured = 0;
        rendered = 0;
        reverseBlocks = 0;
        output.clear();
        armed = false;
    }
    bool reference(const int16_t *p, size_t count) {
        if (!settings.aec) return true;
        if (!duplex) configure(true);
        while (count--) {
            render[rendered++] = *p++;
            if (rendered != render.size()) continue;
            rendered = 0;
            if (!reverseBlock(render.data(), true)) return false;
        }
        return true;
    }
    bool record(const int16_t *p, size_t count, int delay) {
        if (!armed) arm(count);
        while (count--) {
            capture[captured++] = *p++;
            if (captured != capture.size()) continue;
            captured = 0;
            if (duplex) {
                if (reverseBlocks > 0) --reverseBlocks;
                else { rendered = 0; if (!reverseBlock(zeros.data(), false)) return false; }
                if (apm->set_stream_delay_ms(std::clamp(delay, 0, 500))) return false;
            }
            if ((duplex || settings.enhancement) &&
                apm->ProcessStream(capture.data(), format, format, capture.data())) return false;
            output.insert(output.end(), capture.begin(), capture.end());
        }
        while (output.size() > kMaxOutput) output.pop_front();
        return true;
    }
    void read(int16_t *p, size_t count) {
        if (!armed) arm(count);
        if (output.size() < count) {
            std::fill_n(p, count, 0);
            captured = 0;
            rendered = 0;
            reverseBlocks = 0;
            output.clear();
            armed = false;
            return;
        }
        std::copy_n(output.begin(), count, p);
        output.erase(output.begin(), output.begin() + count);
    }
};

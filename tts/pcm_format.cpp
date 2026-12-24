// SPDX-License-Identifier: GPL-3.0-or-later
#include "pcm_format.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace tts {
namespace {
static_assert(sizeof(float) == 4);
static_assert(std::numeric_limits<float>::is_iec559);
static_assert(std::endian::native == std::endian::little);

void put_u16le(std::vector<uint8_t> &out, size_t offset, uint16_t value) {
    out[offset] = static_cast<uint8_t>(value & 0xff);
    out[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xff);
}

void put_u32le(std::vector<uint8_t> &out, size_t offset, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        out[offset + shift / 8] = static_cast<uint8_t>((value >> shift) & 0xff);
}

void put_tag(std::vector<uint8_t> &out, size_t offset, const char tag[4]) {
    std::memcpy(out.data() + offset, tag, 4);
}
} // namespace

bool parse_pcm_format(const std::string &value, PcmFormat &format) {
    if (value == "f32le") {
        format = PcmFormat::f32le;
        return true;
    }
    if (value == "s16le") {
        format = PcmFormat::s16le;
        return true;
    }
    if (value == "wav-f32le") {
        format = PcmFormat::wav_f32le;
        return true;
    }
    if (value == "wav-s16le") {
        format = PcmFormat::wav_s16le;
        return true;
    }
    return false;
}

const char *pcm_format_name(PcmFormat format) {
    switch (format) {
    case PcmFormat::f32le: return "f32le";
    case PcmFormat::s16le: return "s16le";
    case PcmFormat::wav_f32le: return "wav-f32le";
    case PcmFormat::wav_s16le: return "wav-s16le";
    }
    return "unknown";
}

const char *pcm_payload_format_name(PcmFormat format) {
    switch (format) {
    case PcmFormat::f32le:
    case PcmFormat::wav_f32le:
        return "f32le";
    case PcmFormat::s16le:
    case PcmFormat::wav_s16le:
        return "s16le";
    }
    return "unknown";
}

bool pcm_format_is_wav(PcmFormat format) {
    return format == PcmFormat::wav_f32le || format == PcmFormat::wav_s16le;
}

uint32_t pcm_bits_per_sample(PcmFormat format) {
    switch (format) {
    case PcmFormat::f32le:
    case PcmFormat::wav_f32le:
        return 32;
    case PcmFormat::s16le:
    case PcmFormat::wav_s16le:
        return 16;
    }
    return 0;
}

uint32_t pcm_bytes_per_frame(PcmFormat format) {
    return pcm_bits_per_sample(format) / 8 * pcm_channels;
}

uint16_t wav_audio_format_tag(PcmFormat format) {
    switch (format) {
    case PcmFormat::wav_f32le: return 3;
    case PcmFormat::wav_s16le: return 1;
    case PcmFormat::f32le:
    case PcmFormat::s16le:
        break;
    }
    return 0;
}

float apply_linear_gain(float sample, float gain) {
    return sample * gain;
}

std::vector<uint8_t> float_to_f32le(std::span<const float> samples) {
    std::vector<uint8_t> out(samples.size() * sizeof(float));
    if (!samples.empty())
        std::memcpy(out.data(), samples.data(), out.size());
    return out;
}

std::vector<uint8_t> float_to_s16le(std::span<const float> samples) {
    std::vector<uint8_t> out(samples.size() * sizeof(int16_t));
    for (size_t i = 0; i < samples.size(); ++i) {
        const float clipped = std::clamp(samples[i], -1.0f, 1.0f);
        const long value = std::lrintf(clipped * 32767.0f);
        const auto sample = static_cast<int16_t>(std::clamp(value, -32768L, 32767L));
        out[i * 2] = static_cast<uint8_t>(sample & 0xff);
        out[i * 2 + 1] = static_cast<uint8_t>((sample >> 8) & 0xff);
    }
    return out;
}

std::vector<uint8_t> pcm_encode(PcmFormat format, std::span<const float> samples) {
    switch (format) {
    case PcmFormat::f32le:
    case PcmFormat::wav_f32le:
        return float_to_f32le(samples);
    case PcmFormat::s16le:
    case PcmFormat::wav_s16le:
        return float_to_s16le(samples);
    }
    throw std::logic_error("unknown PCM format");
}

std::vector<uint8_t> wav_header(PcmFormat format, uint32_t data_bytes) {
    if (!pcm_format_is_wav(format))
        throw std::invalid_argument("WAV header requested for a raw PCM format");
    std::vector<uint8_t> out(44);
    put_tag(out, 0, "RIFF");
    put_u32le(out, 4, 36 + data_bytes);
    put_tag(out, 8, "WAVE");
    put_tag(out, 12, "fmt ");
    put_u32le(out, 16, 16);
    put_u16le(out, 20, wav_audio_format_tag(format));
    put_u16le(out, 22, static_cast<uint16_t>(pcm_channels));
    put_u32le(out, 24, pcm_sample_rate);
    put_u32le(out, 28, pcm_sample_rate * pcm_bytes_per_frame(format));
    put_u16le(out, 32, static_cast<uint16_t>(pcm_bytes_per_frame(format)));
    put_u16le(out, 34, static_cast<uint16_t>(pcm_bits_per_sample(format)));
    put_tag(out, 36, "data");
    put_u32le(out, 40, data_bytes);
    return out;
}

} // namespace tts

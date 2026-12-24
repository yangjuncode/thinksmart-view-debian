// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace tts {

enum class PcmFormat { f32le, s16le, wav_f32le, wav_s16le };

constexpr uint32_t pcm_sample_rate = 24000;
constexpr uint32_t pcm_channels = 1;

bool parse_pcm_format(const std::string &value, PcmFormat &format);
const char *pcm_format_name(PcmFormat format);
const char *pcm_payload_format_name(PcmFormat format);
bool pcm_format_is_wav(PcmFormat format);
uint32_t pcm_bits_per_sample(PcmFormat format);
uint32_t pcm_bytes_per_frame(PcmFormat format);
uint16_t wav_audio_format_tag(PcmFormat format);

float apply_linear_gain(float sample, float gain);
std::vector<uint8_t> float_to_f32le(std::span<const float> samples);
std::vector<uint8_t> float_to_s16le(std::span<const float> samples);
std::vector<uint8_t> pcm_encode(PcmFormat format, std::span<const float> samples);
std::vector<uint8_t> wav_header(PcmFormat format, uint32_t data_bytes);

} // namespace tts

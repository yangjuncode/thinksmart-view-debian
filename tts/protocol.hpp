// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tts {

constexpr uint32_t protocol_version = 1;
constexpr uint32_t max_request_bytes = 64 * 1024;
constexpr uint32_t max_json_frame_bytes = 64 * 1024;
constexpr uint32_t max_pcm_frame_bytes = 1024 * 1024;
constexpr int default_deadline_ms = 60000;
constexpr int min_deadline_ms = 1000;
constexpr int max_deadline_ms = 120000;

enum class IoResult { ok, eof, stopped, error };

using IoStop = std::function<bool()>;

bool set_nonblocking(int fd);
IoResult read_exact_poll(int fd, void *data, size_t size, const IoStop &should_stop, int *error_number = nullptr);
IoResult write_exact_poll(int fd, const void *data, size_t size, const IoStop &should_stop, int *error_number = nullptr);
IoResult write_frame(int fd, char type, const void *data, size_t size, const IoStop &should_stop, int *error_number = nullptr);
IoResult read_frame(int fd, char &type, std::vector<uint8_t> &payload, uint32_t max_payload,
                    const IoStop &should_stop, int *error_number = nullptr);

struct Request {
    uint32_t version = protocol_version;
    std::string operation;
    std::optional<std::string> request_id;
    std::optional<std::string> text;
    std::optional<std::string> language;
    std::optional<std::string> voice_id;
    std::optional<uint64_t> seed;
    std::optional<std::string> format;
    std::optional<double> volume;
    std::optional<int> deadline_ms;
    std::optional<int> threads;
};

struct ParseResult {
    bool ok = false;
    std::string error_code;
    std::string message;
    Request request;
};

ParseResult parse_request_json(const std::string &payload);
std::string make_request_json(const Request &request);
bool valid_request_id(const std::string &value);
std::string generate_request_id();

} // namespace tts

// SPDX-License-Identifier: GPL-3.0-or-later
#include "protocol.hpp"

#include "pcm_format.hpp"

#include <glib.h>
#include <json-c/json.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <random>
#include <set>
#include <sys/socket.h>
#include <unistd.h>

namespace tts {
namespace {
bool not_stopped(const IoStop &should_stop) {
    return !should_stop || !should_stop();
}

IoResult wait_fd(int fd, short events, const IoStop &should_stop, int *error_number) {
    while (not_stopped(should_stop)) {
        pollfd entry{};
        entry.fd = fd;
        entry.events = events;
        const int rc = poll(&entry, 1, 50);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            if (error_number)
                *error_number = errno;
            return IoResult::error;
        }
        if (rc == 0)
            continue;
        if (entry.revents & (POLLERR | POLLNVAL)) {
            if (error_number)
                *error_number = EPIPE;
            return IoResult::error;
        }
        if ((entry.revents & events) || (entry.revents & POLLHUP))
            return IoResult::ok;
    }
    return IoResult::stopped;
}
} // namespace

bool set_nonblocking(int fd) {
    const int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

IoResult read_exact_poll(int fd, void *data, size_t size, const IoStop &should_stop, int *error_number) {
    auto *out = static_cast<uint8_t *>(data);
    size_t offset = 0;
    while (offset < size && not_stopped(should_stop)) {
        const IoResult wait = wait_fd(fd, POLLIN, should_stop, error_number);
        if (wait != IoResult::ok)
            return wait;
        const ssize_t count = recv(fd, out + offset, size - offset, 0);
        if (count == 0)
            return IoResult::eof;
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            if (error_number)
                *error_number = errno;
            return IoResult::error;
        }
        offset += static_cast<size_t>(count);
    }
    return offset == size ? IoResult::ok : IoResult::stopped;
}

IoResult write_exact_poll(int fd, const void *data, size_t size, const IoStop &should_stop, int *error_number) {
    const auto *input = static_cast<const uint8_t *>(data);
    size_t offset = 0;
    while (offset < size && not_stopped(should_stop)) {
        const IoResult wait = wait_fd(fd, POLLOUT, should_stop, error_number);
        if (wait != IoResult::ok)
            return wait;
        const ssize_t count = send(fd, input + offset, size - offset, MSG_NOSIGNAL);
        if (count < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            if (error_number)
                *error_number = errno;
            return IoResult::error;
        }
        if (count == 0) {
            if (error_number)
                *error_number = EPIPE;
            return IoResult::error;
        }
        offset += static_cast<size_t>(count);
    }
    return offset == size ? IoResult::ok : IoResult::stopped;
}

IoResult write_frame(int fd, char type, const void *data, size_t size, const IoStop &should_stop, int *error_number) {
    if (size > max_pcm_frame_bytes) {
        if (error_number)
            *error_number = EMSGSIZE;
        return IoResult::error;
    }
    uint8_t header[5];
    header[0] = static_cast<uint8_t>(type);
    const uint32_t length = static_cast<uint32_t>(size);
    for (size_t i = 0; i < 4; ++i)
        header[1 + i] = static_cast<uint8_t>((length >> (24 - i * 8)) & 0xff);
    const IoResult first = write_exact_poll(fd, header, sizeof(header), should_stop, error_number);
    if (first != IoResult::ok)
        return first;
    return write_exact_poll(fd, data, size, should_stop, error_number);
}

IoResult read_frame(int fd, char &type, std::vector<uint8_t> &payload, uint32_t max_payload,
                    const IoStop &should_stop, int *error_number) {
    uint8_t header[5];
    const IoResult first = read_exact_poll(fd, header, sizeof(header), should_stop, error_number);
    if (first != IoResult::ok)
        return first;
    type = static_cast<char>(header[0]);
    uint32_t length = 0;
    for (size_t i = 1; i < sizeof(header); ++i)
        length = (length << 8) | header[i];
    if (length == 0 || length > max_payload ||
        (type != 'J' && type != 'P') ||
        (type == 'J' && length > max_json_frame_bytes)) {
        if (error_number)
            *error_number = EBADMSG;
        return IoResult::error;
    }
    payload.resize(length);
    return read_exact_poll(fd, payload.data(), payload.size(), should_stop, error_number);
}

bool valid_request_id(const std::string &value) {
    if (value.empty() || value.size() > 64)
        return false;
    for (const unsigned char c : value) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok)
            return false;
    }
    return true;
}

std::string generate_request_id() {
    static std::atomic<uint64_t> counter{0};
    std::random_device random;
    const uint64_t value = (static_cast<uint64_t>(random()) << 32) ^ random() ^ counter.fetch_add(1);
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "r-";
    for (int shift = 60; shift >= 0; shift -= 4)
        out.push_back(hex[(value >> shift) & 0xf]);
    return out;
}

namespace {
std::string json_type_error(const std::string &field) {
    return "field " + field + " has an invalid type";
}

bool utf8_valid(const std::string &value) {
    return g_utf8_validate(value.data(), static_cast<gssize>(value.size()), nullptr) != 0;
}

bool json_string_field(json_object *object, const char *name, std::string &value) {
    json_object *field = nullptr;
    if (!json_object_object_get_ex(object, name, &field) || !json_object_is_type(field, json_type_string))
        return false;
    const char *text = json_object_get_string(field);
    const int length = json_object_get_string_len(field);
    if (!text || length < 0 || memchr(text, '\0', static_cast<size_t>(length)))
        return false;
    value.assign(text, static_cast<size_t>(length));
    return utf8_valid(value);
}

ParseResult failure(std::string code, std::string message) {
    ParseResult result;
    result.error_code = std::move(code);
    result.message = std::move(message);
    return result;
}
} // namespace

ParseResult parse_request_json(const std::string &payload) {
    json_tokener *tokener = json_tokener_new();
    json_object *root = json_tokener_parse_ex(tokener, payload.data(), static_cast<int>(payload.size()));
    const enum json_tokener_error parse_error = json_tokener_get_error(tokener);
    const size_t parse_end = json_tokener_get_parse_end(tokener);
    json_tokener_free(tokener);
    if (!root || parse_error != json_tokener_success) {
        if (root)
            json_object_put(root);
        return failure("invalid_request", "request is not valid JSON");
    }
    for (size_t i = parse_end; i < payload.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(payload[i]);
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            json_object_put(root);
            return failure("invalid_request", "request has trailing data after the JSON object");
        }
    }
    if (!json_object_is_type(root, json_type_object)) {
        json_object_put(root);
        return failure("invalid_request", "request must be a JSON object");
    }

    static const std::set<std::string> known = {
        "version", "operation", "request_id", "text", "language", "voice_id",
        "seed", "format", "volume", "deadline_ms", "threads",
    };
    json_object_object_foreach(root, key, value) {
        (void)value;
        if (!known.contains(key)) {
            const std::string unknown = key;
            json_object_put(root);
            return failure("invalid_request", "unknown field " + unknown);
        }
    }

    ParseResult result;
    Request &request = result.request;
    json_object *field = nullptr;
    if (!json_object_object_get_ex(root, "version", &field) || !json_object_is_type(field, json_type_int) ||
        json_object_get_int64(field) != protocol_version) {
        json_object_put(root);
        return failure("invalid_request", "version must be integer 1");
    }
    if (!json_string_field(root, "operation", request.operation)) {
        json_object_put(root);
        return failure("invalid_request", json_type_error("operation"));
    }
    if (request.operation != "status" && request.operation != "voices" && request.operation != "cancel" &&
        request.operation != "text-to-pcm" && request.operation != "speak") {
        json_object_put(root);
        return failure("unsupported_parameter", "unknown operation");
    }

    const bool synthesis = request.operation == "text-to-pcm" || request.operation == "speak";
    if (json_object_object_get_ex(root, "request_id", &field)) {
        std::string value;
        if (!json_object_is_type(field, json_type_string) || !json_string_field(root, "request_id", value) ||
            !valid_request_id(value)) {
            json_object_put(root);
            return failure("invalid_request", "request_id must be 1..64 ASCII letters, digits, '-', '_' or '.'");
        }
        request.request_id = value;
    }
    if (json_object_object_get_ex(root, "deadline_ms", &field)) {
        if (!json_object_is_type(field, json_type_int)) {
            json_object_put(root);
            return failure("invalid_request", json_type_error("deadline_ms"));
        }
        const int64_t value = json_object_get_int64(field);
        if (value < min_deadline_ms || value > max_deadline_ms) {
            json_object_put(root);
            return failure("unsupported_parameter", "deadline_ms is outside the supported range");
        }
        request.deadline_ms = static_cast<int>(value);
    }
    if (json_object_object_get_ex(root, "threads", &field)) {
        if (!json_object_is_type(field, json_type_int)) {
            json_object_put(root);
            return failure("invalid_request", json_type_error("threads"));
        }
        const int64_t value = json_object_get_int64(field);
        if (value != 4 && value != 6 && value != 8) {
            json_object_put(root);
            return failure("unsupported_parameter", "threads must be 4, 6 or 8");
        }
        request.threads = static_cast<int>(value);
    }
    if (json_object_object_get_ex(root, "seed", &field)) {
        if (!json_object_is_type(field, json_type_int) || json_object_get_int64(field) < 0) {
            json_object_put(root);
            return failure("invalid_request", "seed must be a non-negative integer");
        }
        request.seed = static_cast<uint64_t>(json_object_get_int64(field));
    }
    if (json_object_object_get_ex(root, "volume", &field)) {
        if (!json_object_is_type(field, json_type_double) && !json_object_is_type(field, json_type_int)) {
            json_object_put(root);
            return failure("invalid_request", json_type_error("volume"));
        }
        const double value = json_object_get_double(field);
        if (!(value >= 0.0 && value <= 1.0)) {
            json_object_put(root);
            return failure("unsupported_parameter", "volume must be between 0.0 and 1.0");
        }
        request.volume = value;
    }
    if (json_object_object_get_ex(root, "text", &field)) {
        std::string value;
        if (!json_string_field(root, "text", value) || value.empty()) {
            json_object_put(root);
            return failure("invalid_request", json_type_error("text"));
        }
        request.text = value;
    }
    if (json_object_object_get_ex(root, "language", &field)) {
        std::string value;
        if (!json_string_field(root, "language", value)) {
            json_object_put(root);
            return failure("invalid_request", json_type_error("language"));
        }
        if (value != "zh" && value != "en") {
            json_object_put(root);
            return failure("unsupported_parameter", "language must be zh or en");
        }
        request.language = value;
    }
    if (json_object_object_get_ex(root, "voice_id", &field)) {
        std::string value;
        if (!json_string_field(root, "voice_id", value)) {
            json_object_put(root);
            return failure("invalid_request", json_type_error("voice_id"));
        }
        if (value != "mei" && value != "amelia") {
            json_object_put(root);
            return failure("unsupported_parameter", "voice_id must be mei or amelia");
        }
        request.voice_id = value;
    }
    if (json_object_object_get_ex(root, "format", &field)) {
        std::string value;
        PcmFormat parsed{};
        if (!json_string_field(root, "format", value) || !parse_pcm_format(value, parsed)) {
            json_object_put(root);
            return failure("unsupported_parameter", "format must be f32le, s16le, wav-f32le or wav-s16le");
        }
        request.format = value;
    }

    if (!synthesis && (request.text || request.language || request.voice_id || request.seed ||
                       request.format || request.volume || request.deadline_ms || request.threads)) {
        json_object_put(root);
        return failure("invalid_request", "control operations do not accept synthesis parameters");
    }
    if (request.operation == "cancel" && !request.request_id) {
        json_object_put(root);
        return failure("invalid_request", "cancel requires request_id");
    }
    if (synthesis) {
        if (!request.text) {
            json_object_put(root);
            return failure("invalid_request", "synthesis requires text");
        }
        if (!request.language)
            request.language = request.voice_id == "amelia" ? "en" : "zh";
        if (!request.voice_id)
            request.voice_id = request.language == "en" ? "amelia" : "mei";
        if (!request.seed)
            request.seed = 42;
        if (!request.deadline_ms)
            request.deadline_ms = default_deadline_ms;
        if (!request.threads)
            request.threads = 6;
        if ((*request.voice_id == "mei") != (*request.language == "zh")) {
            json_object_put(root);
            return failure("invalid_request", "voice_id and language do not match");
        }
        if (request.operation == "text-to-pcm") {
            if (request.volume) {
                json_object_put(root);
                return failure("invalid_request", "volume is only valid for speak");
            }
            if (!request.format)
                request.format = "f32le";
        } else {
            if (request.format) {
                json_object_put(root);
                return failure("invalid_request", "format is only valid for text-to-pcm");
            }
            if (!request.volume)
                request.volume = 1.0;
        }
    }

    json_object_put(root);
    result.ok = true;
    return result;
}

std::string make_request_json(const Request &request) {
    json_object *root = json_object_new_object();
    json_object_object_add(root, "version", json_object_new_int(static_cast<int>(request.version)));
    json_object_object_add(root, "operation", json_object_new_string(request.operation.c_str()));
    if (request.request_id)
        json_object_object_add(root, "request_id", json_object_new_string(request.request_id->c_str()));
    if (request.text)
        json_object_object_add(root, "text", json_object_new_string(request.text->c_str()));
    if (request.language)
        json_object_object_add(root, "language", json_object_new_string(request.language->c_str()));
    if (request.voice_id)
        json_object_object_add(root, "voice_id", json_object_new_string(request.voice_id->c_str()));
    if (request.seed)
        json_object_object_add(root, "seed", json_object_new_int64(static_cast<int64_t>(*request.seed)));
    if (request.format)
        json_object_object_add(root, "format", json_object_new_string(request.format->c_str()));
    if (request.volume)
        json_object_object_add(root, "volume", json_object_new_double(*request.volume));
    if (request.deadline_ms)
        json_object_object_add(root, "deadline_ms", json_object_new_int(*request.deadline_ms));
    if (request.threads)
        json_object_object_add(root, "threads", json_object_new_int(*request.threads));
    const char *serialized = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
    std::string out = serialized ? serialized : "{}";
    json_object_put(root);
    return out;
}

} // namespace tts

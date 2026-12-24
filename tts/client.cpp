// SPDX-License-Identifier: GPL-3.0-or-later
#include "client.hpp"

#include <json-c/json.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace tts {
namespace {
int connect_unix(const std::string &path, int *error_number) {
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) {
        if (error_number)
            *error_number = ENAMETOOLONG;
        return -1;
    }
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (error_number)
            *error_number = errno;
        return -1;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0) {
        if (error_number)
            *error_number = errno;
        close(fd);
        return -1;
    }
    if (!set_nonblocking(fd)) {
        if (error_number)
            *error_number = errno;
        close(fd);
        return -1;
    }
    return fd;
}

IoResult write_request_json(int fd, const std::string &payload, const IoStop &should_stop, int *error_number) {
    if (payload.empty() || payload.size() > max_request_bytes) {
        if (error_number)
            *error_number = EMSGSIZE;
        return IoResult::error;
    }
    uint8_t header[4];
    const uint32_t length = static_cast<uint32_t>(payload.size());
    for (size_t i = 0; i < 4; ++i)
        header[i] = static_cast<uint8_t>((length >> (24 - i * 8)) & 0xff);
    const IoResult first = write_exact_poll(fd, header, sizeof(header), should_stop, error_number);
    if (first != IoResult::ok)
        return first;
    return write_exact_poll(fd, payload.data(), payload.size(), should_stop, error_number);
}

ClientEvent parse_event(const uint8_t *data, size_t size) {
    ClientEvent out;
    out.raw_json.assign(reinterpret_cast<const char *>(data), size);
    json_object *root = json_tokener_parse(out.raw_json.c_str());
    if (!root || !json_object_is_type(root, json_type_object)) {
        if (root)
            json_object_put(root);
        return out;
    }
    json_object *field = nullptr;
    if (json_object_object_get_ex(root, "ok", &field) && json_object_is_type(field, json_type_boolean))
        out.ok = json_object_get_boolean(field);
    if (json_object_object_get_ex(root, "event", &field) && json_object_is_type(field, json_type_string))
        out.event = json_object_get_string(field);
    if (json_object_object_get_ex(root, "request_id", &field) && json_object_is_type(field, json_type_string))
        out.request_id = json_object_get_string(field);
    if (json_object_object_get_ex(root, "error_code", &field) && json_object_is_type(field, json_type_string))
        out.error_code = json_object_get_string(field);
    if (json_object_object_get_ex(root, "message", &field) && json_object_is_type(field, json_type_string))
        out.message = json_object_get_string(field);
    json_object_put(root);
    return out;
}

bool is_final_event(const std::string &event) {
    return event == "status" || event == "voices" || event == "cancel_result" ||
           event == "pcm_finished" || event == "playback_finished" ||
           event == "cancelled" || event == "error";
}

bool is_success_event(const std::string &event) {
    return event == "status" || event == "voices" || event == "cancel_result" ||
           event == "pcm_finished" || event == "playback_finished";
}
} // namespace

ClientResult execute_request(const std::string &socket_path, const Request &request,
                             const std::atomic<bool> *stop_token,
                             const ClientEventCallback &event_callback,
                             const ClientPcmCallback &pcm_callback) {
    ClientResult result;
    const std::string payload = make_request_json(request);
    int error_number = 0;
    const int fd = connect_unix(socket_path, &error_number);
    if (fd < 0) {
        result.error_code = "connect_failed";
        result.message = strerror(error_number);
        return result;
    }

    int timeout_ms = request.deadline_ms.value_or(default_deadline_ms);
    if (request.operation == "status" || request.operation == "voices" || request.operation == "cancel")
        timeout_ms = 10000;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms + 5000);
    const IoStop should_stop = [&] {
        if (stop_token && stop_token->load(std::memory_order_relaxed))
            return true;
        return std::chrono::steady_clock::now() >= deadline;
    };

    IoResult io = write_request_json(fd, payload, should_stop, &error_number);
    while (io == IoResult::ok) {
        char type = 0;
        std::vector<uint8_t> frame;
        io = read_frame(fd, type, frame, max_pcm_frame_bytes, should_stop, &error_number);
        if (io != IoResult::ok)
            break;
        if (type == 'P') {
            if (result.pcm.size() + frame.size() > max_client_pcm_bytes) {
                result.error_code = "resource_exhausted";
                result.message = "PCM response exceeds the client memory limit";
                close(fd);
                return result;
            }
            if (pcm_callback)
                pcm_callback(frame.data(), frame.size());
            else
                result.pcm.insert(result.pcm.end(), frame.begin(), frame.end());
            continue;
        }
        ClientEvent event = parse_event(frame.data(), frame.size());
        if (event_callback)
            event_callback(event);
        if (!event.event.empty()) {
            if (is_final_event(event.event)) {
                result.final_received = true;
                result.final_event = event.event;
                result.final_raw_json = event.raw_json;
                result.error_code = event.error_code;
                result.message = event.message;
                result.transport_ok = true;
                result.ok = event.ok && is_success_event(event.event);
                result.events.push_back(std::move(event));
                close(fd);
                return result;
            }
            result.events.push_back(std::move(event));
        }
    }

    close(fd);
    if (!result.error_code.empty())
        return result;
    if (io == IoResult::stopped) {
        result.error_code = stop_token && stop_token->load(std::memory_order_relaxed) ? "cancelled" : "timeout";
        result.message = result.error_code;
    } else if (io == IoResult::eof) {
        result.error_code = "disconnected";
        result.message = "service closed the connection before a final event";
    } else {
        result.error_code = "io_error";
        result.message = strerror(error_number);
    }
    return result;
}

ClientResult control_request(const std::string &socket_path, const std::string &operation) {
    Request request;
    request.operation = operation;
    return execute_request(socket_path, request);
}

ClientResult cancel_request(const std::string &socket_path, const std::string &request_id) {
    Request request;
    request.operation = "cancel";
    request.request_id = request_id;
    return execute_request(socket_path, request);
}

} // namespace tts

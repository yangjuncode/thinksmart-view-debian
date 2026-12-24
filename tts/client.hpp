// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "protocol.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tts {

inline constexpr const char *default_socket_path = "/run/user/0/thinksmart-tts/tts.sock";
constexpr size_t max_client_pcm_bytes = 256 * 1024 * 1024;

struct ClientEvent {
    bool ok = false;
    std::string raw_json;
    std::string event;
    std::string request_id;
    std::string error_code;
    std::string message;
};

struct ClientResult {
    bool transport_ok = false;
    bool final_received = false;
    bool ok = false;
    std::string final_event;
    std::string final_raw_json;
    std::string error_code;
    std::string message;
    std::vector<ClientEvent> events;
    std::vector<uint8_t> pcm;
};

using ClientEventCallback = std::function<void(const ClientEvent &)>;
using ClientPcmCallback = std::function<void(const uint8_t *, size_t)>;

ClientResult execute_request(const std::string &socket_path, const Request &request,
                             const std::atomic<bool> *stop_token = nullptr,
                             const ClientEventCallback &event_callback = {},
                             const ClientPcmCallback &pcm_callback = {});
ClientResult control_request(const std::string &socket_path, const std::string &operation);
ClientResult cancel_request(const std::string &socket_path, const std::string &request_id);

} // namespace tts

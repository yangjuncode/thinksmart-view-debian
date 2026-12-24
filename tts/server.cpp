// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "client.hpp"
#include "engine.hpp"
#include "pcm_format.hpp"
#include "playback.hpp"
#include "protocol.hpp"
#include "text_split.hpp"

#include <glib.h>
#include <json-c/json.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace tts {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int max_io_connections = 16;
constexpr size_t max_synthesis_requests = 3;
constexpr size_t max_segment_frames = 30 * pcm_sample_rate;
constexpr int speak_prebuffer_ms = 200;
constexpr const char *default_assets = "/run/thinksmart-tts-demo/model";

struct AssetFile {
    const char *relative;
    const char *sha256;
};

constexpr AssetFile asset_files[] = {
    {"neutts-backbone-q8_0.gguf", "03385d49ed39ff33cb560cb996b4d687c2bd504d9f9cc4bc1e829ee6deb7c119"},
    {"neutts-decoder-q8_0.gguf", "3d08dd4dc9ba827b15aa14dc6e3f84bf5fee78d72f4e70ceb204090025bdc72d"},
    {"mei.mtv", "e590e90b3300548838bf66dbe6608e39f7bdaa089818bafce715e20631640819"},
    {"amelia.mtv", "70269ae8443989c559e65ff56c9d2e30bc9dd5f64bd411f4cc375f782011a48e"},
    {"data/zh_g2p.bin", "07db49a42334a808513a469bdc49d0b710fbabf855e69af0b8482a3f8c2aee30"},
    {"data/base/acronyms.txt", "9e653d0477290c36e0570901d3f6dbf35f369e06aa551dc23770bb700e154555"},
    {"data/english/acronyms.txt", "8e4a9a8337bda4ae2a708e32fba44eb5ac858e1200830604634dedad0e613251"},
};

struct AssetStatus {
    bool available = false;
    std::string error;
};

bool sha256_file(const std::filesystem::path &path, std::string &hex) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    GChecksum *checksum = g_checksum_new(G_CHECKSUM_SHA256);
    if (!checksum)
        return false;
    std::vector<char> buffer(64 * 1024);
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count > 0)
            g_checksum_update(checksum, reinterpret_cast<const guchar *>(buffer.data()), count);
    }
    const char *digest = g_checksum_get_string(checksum);
    if (digest)
        hex = digest;
    g_checksum_free(checksum);
    return input.good() || input.eof();
}

AssetStatus validate_assets(const std::string &asset_dir) {
    AssetStatus status;
    const std::filesystem::path root(asset_dir);
    for (const AssetFile &asset : asset_files) {
        const std::filesystem::path path = root / asset.relative;
        std::string digest;
        if (!sha256_file(path, digest)) {
            status.error = std::string("missing or unreadable asset: ") + asset.relative;
            return status;
        }
        if (digest != asset.sha256) {
            status.error = std::string("asset hash mismatch: ") + asset.relative;
            return status;
        }
    }
    status.available = true;
    return status;
}

enum class SessionState { queued, running, done };

bool try_acquire_connection_slot(std::atomic<int> &active_connections) {
    int current = active_connections.load(std::memory_order_relaxed);
    for (;;) {
        if (current >= max_io_connections)
            return false;
        if (active_connections.compare_exchange_weak(current, current + 1, std::memory_order_relaxed))
            return true;
    }
}

enum class StopReason { none = 0, client_cancel, disconnected, deadline };

struct Session {
    explicit Session(int input_fd, Request input_request)
        : fd(input_fd), request(std::move(input_request)) {
        if (!request.request_id)
            request.request_id = generate_request_id();
        deadline = created + std::chrono::milliseconds(request.deadline_ms.value_or(default_deadline_ms));
    }

    ~Session() {
        if (fd >= 0)
            close(fd);
    }

    void request_stop(StopReason reason) {
        StopReason expected = StopReason::none;
        if (stop_reason.compare_exchange_strong(expected, reason)) {
            deadline_stop.store(reason == StopReason::deadline, std::memory_order_relaxed);
            cancel_requested.store(true, std::memory_order_release);
        }
    }

    StopReason stop_reason_value() const {
        return stop_reason.load();
    }

    int fd;
    Request request;
    const Clock::time_point created = Clock::now();
    Clock::time_point deadline;
    std::atomic<bool> cancel_requested{false};
    std::atomic<bool> disconnected{false};
    std::atomic<bool> response_done{false};
    std::atomic<bool> deadline_stop{false};
    std::atomic<StopReason> stop_reason{StopReason::none};
    std::mutex write_mutex;
    SessionState state = SessionState::queued;
};

bool deadline_passed(const Session &session) {
    return Clock::now() >= session.deadline;
}

bool session_stopped(Session &session) {
    if (session.cancel_requested.load(std::memory_order_acquire) ||
        session.disconnected.load(std::memory_order_relaxed))
        return true;
    if (deadline_passed(session)) {
        session.request_stop(StopReason::deadline);
        return true;
    }
    return false;
}

bool write_session_frame_direct(const std::shared_ptr<Session> &session, char type, const void *data, size_t size) {
    const auto started = Clock::now();
    const IoStop bounded = [&] {
        return session->disconnected.load(std::memory_order_relaxed) ||
               Clock::now() - started > std::chrono::seconds(2);
    };
    int error_number = 0;
    if (write_frame(session->fd, type, data, size, bounded, &error_number) == IoResult::ok)
        return true;
    session->disconnected.store(true);
    shutdown(session->fd, SHUT_RDWR);
    return false;
}

bool write_session_frame(const std::shared_ptr<Session> &session, char type, const void *data, size_t size) {
    std::lock_guard lock(session->write_mutex);
    return write_session_frame_direct(session, type, data, size);
}

void add_string(json_object *object, const char *name, const std::string &value) {
    json_object_object_add(object, name, json_object_new_string(value.c_str()));
}

void add_int64(json_object *object, const char *name, int64_t value) {
    json_object_object_add(object, name, json_object_new_int64(value));
}

void add_double(json_object *object, const char *name, double value) {
    json_object_object_add(object, name, json_object_new_double(value));
}

std::string event_json(const std::shared_ptr<Session> &session, const std::string &event,
                       const std::function<void(json_object *)> &fill = {}) {
    json_object *root = json_object_new_object();
    add_int64(root, "version", protocol_version);
    add_string(root, "event", event);
    add_string(root, "request_id", session->request.request_id.value_or(""));
    if (fill)
        fill(root);
    const char *serialized = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
    std::string out = serialized ? serialized : "{}";
    json_object_put(root);
    return out;
}

bool send_event(const std::shared_ptr<Session> &session, const std::string &event,
                const std::function<void(json_object *)> &fill = {}) {
    const std::string payload = event_json(session, event, fill);
    if (payload.size() > max_json_frame_bytes)
        return false;
    return write_session_frame(session, 'J', payload.data(), payload.size());
}

bool send_error(const std::shared_ptr<Session> &session, const std::string &code, const std::string &message,
                size_t completed_segments = 0, size_t total_segments = 0, bool partial_output = false) {
    return send_event(session, "error", [&](json_object *root) {
        json_object_object_add(root, "ok", json_object_new_boolean(false));
        add_string(root, "error_code", code);
        add_string(root, "message", message);
        add_int64(root, "segments_completed", static_cast<int64_t>(completed_segments));
        add_int64(root, "segments_total", static_cast<int64_t>(total_segments));
        json_object_object_add(root, "partial_output", json_object_new_boolean(partial_output));
    });
}

bool send_cancelled(const std::shared_ptr<Session> &session, size_t completed_segments = 0,
                    size_t total_segments = 0, bool partial_output = false) {
    return send_event(session, "cancelled", [&](json_object *root) {
        json_object_object_add(root, "ok", json_object_new_boolean(false));
        add_string(root, "error_code", "cancelled");
        add_int64(root, "segments_completed", static_cast<int64_t>(completed_segments));
        add_int64(root, "segments_total", static_cast<int64_t>(total_segments));
        json_object_object_add(root, "partial_output", json_object_new_boolean(partial_output));
    });
}

struct ServerState {
    std::mutex mutex;
    std::condition_variable queue_changed;
    std::atomic<bool> stopping{false};
    std::deque<std::shared_ptr<Session>> queued;
    std::unordered_map<std::string, std::shared_ptr<Session>> sessions;
    bool running = false;
};

enum class EnqueueResult { ok, busy, duplicate };

EnqueueResult enqueue_session(ServerState &server, const std::shared_ptr<Session> &session, size_t *queue_depth) {
    std::lock_guard lock(server.mutex);
    const std::string id = *session->request.request_id;
    if (server.sessions.contains(id))
        return EnqueueResult::duplicate;
    if (server.stopping || server.sessions.size() >= max_synthesis_requests)
        return EnqueueResult::busy;
    session->state = SessionState::queued;
    server.queued.push_back(session);
    server.sessions[id] = session;
    if (queue_depth)
        *queue_depth = server.queued.size();
    server.queue_changed.notify_all();
    return EnqueueResult::ok;
}

bool remove_queued_locked(ServerState &server, const std::shared_ptr<Session> &session) {
    const auto it = std::find(server.queued.begin(), server.queued.end(), session);
    if (it == server.queued.end())
        return false;
    server.queued.erase(it);
    server.sessions.erase(*session->request.request_id);
    session->state = SessionState::done;
    return true;
}

enum class CancelOutcome { not_found, queued, running };

CancelOutcome cancel_session(ServerState &server, const std::string &id, std::shared_ptr<Session> &target) {
    std::lock_guard lock(server.mutex);
    const auto it = server.sessions.find(id);
    if (it == server.sessions.end())
        return CancelOutcome::not_found;
    target = it->second;
    target->request_stop(StopReason::client_cancel);
    if (target->state == SessionState::queued && remove_queued_locked(server, target))
        return CancelOutcome::queued;
    return CancelOutcome::running;
}

bool expire_queued_session(ServerState &server, const std::shared_ptr<Session> &session) {
    std::lock_guard lock(server.mutex);
    if (session->state != SessionState::queued)
        return false;
    return remove_queued_locked(server, session);
}

void note_disconnected(ServerState &server, const std::shared_ptr<Session> &session) {
    session->disconnected.store(true, std::memory_order_relaxed);
    session->request_stop(StopReason::disconnected);
    shutdown(session->fd, SHUT_RDWR);
    std::lock_guard lock(server.mutex);
    if (session->state == SessionState::queued)
        remove_queued_locked(server, session);
}

void finish_session(ServerState &server, const std::shared_ptr<Session> &session) {
    {
        std::lock_guard lock(server.mutex);
        server.sessions.erase(*session->request.request_id);
        server.running = false;
        session->state = SessionState::done;
    }
    session->response_done.store(true, std::memory_order_relaxed);
    server.queue_changed.notify_all();
}

struct QueueSnapshot {
    bool running = false;
    size_t queued = 0;
    size_t active_requests = 0;
};

QueueSnapshot queue_snapshot(ServerState &server) {
    std::lock_guard lock(server.mutex);
    return {server.running, server.queued.size(), server.sessions.size()};
}

int control_write_json(int fd, json_object *root, const ServerState &server) {
    const char *serialized = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
    if (!serialized)
        return -1;
    const std::string payload(serialized);
    const auto started = Clock::now();
    const IoStop stop = [&] {
        return server.stopping.load(std::memory_order_relaxed) ||
               Clock::now() - started > std::chrono::seconds(2);
    };
    int error_number = 0;
    return write_frame(fd, 'J', payload.data(), payload.size(), stop, &error_number) == IoResult::ok ? 0 : -1;
}

json_object *control_base(const char *event, const std::optional<std::string> &request_id) {
    json_object *root = json_object_new_object();
    add_int64(root, "version", protocol_version);
    add_string(root, "event", event);
    if (request_id)
        add_string(root, "request_id", *request_id);
    return root;
}

void send_control_error(int fd, const ServerState &server, const std::optional<std::string> &request_id,
                        const std::string &code, const std::string &message) {
    json_object *root = control_base("error", request_id);
    json_object_object_add(root, "ok", json_object_new_boolean(false));
    add_string(root, "error_code", code);
    add_string(root, "message", message);
    control_write_json(fd, root, server);
    json_object_put(root);
}

void add_pcm_format_fields(json_object *root, PcmFormat format, double volume, bool playback) {
    add_string(root, "format", pcm_format_name(format));
    add_string(root, "payload_format", pcm_payload_format_name(format));
    add_string(root, "endianness", "little");
    add_int64(root, "sample_rate", pcm_sample_rate);
    add_int64(root, "channels", pcm_channels);
    add_int64(root, "bits_per_sample", pcm_bits_per_sample(format));
    add_string(root, "sample_format", pcm_bits_per_sample(format) == 32 ? "float32" : "s16");
    if (playback)
        add_double(root, "volume", volume);
}

struct SynthesisMetrics {
    size_t samples = 0;
    size_t frames_written = 0;
    size_t underruns = 0;
    size_t segments_completed = 0;
    size_t segments_total = 0;
    int prebuffer_ms = 0;
    bool first_audio = false;
    int64_t synthesis_ms = 0;
    Clock::time_point started = Clock::now();
};

int64_t elapsed_ms(const SynthesisMetrics &metrics) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - metrics.started).count();
}

void add_metrics_fields(json_object *root, const SynthesisMetrics &metrics) {
    const double audio_ms = static_cast<double>(metrics.samples) * 1000.0 / pcm_sample_rate;
    const double elapsed = static_cast<double>(elapsed_ms(metrics));
    add_int64(root, "samples", static_cast<int64_t>(metrics.samples));
    add_double(root, "audio_ms", audio_ms);
    add_double(root, "elapsed_ms", elapsed);
    add_double(root, "synthesis_ms", static_cast<double>(metrics.synthesis_ms));
    add_double(root, "rtf", audio_ms > 0.0 ? static_cast<double>(metrics.synthesis_ms) / audio_ms : 0.0);
    add_int64(root, "segments_completed", static_cast<int64_t>(metrics.segments_completed));
    add_int64(root, "segments_total", static_cast<int64_t>(metrics.segments_total));
    add_int64(root, "underruns", static_cast<int64_t>(metrics.underruns));
    add_int64(root, "prebuffer_ms", metrics.prebuffer_ms);
    if (metrics.frames_written)
        add_int64(root, "frames_written", static_cast<int64_t>(metrics.frames_written));
}

void process_synthesis(ServerState &server, const std::shared_ptr<Session> &session,
                       const AssetStatus &assets, const std::string &asset_dir,
                       std::unique_ptr<Engine> &engine) {
    (void)server;
    SynthesisMetrics metrics{.started = session->created};
    if (session_stopped(*session)) {
        if (session->stop_reason_value() == StopReason::deadline)
            send_error(session, "deadline_exceeded", "request deadline expired");
        else if (!session->disconnected)
            send_cancelled(session);
        return;
    }
    const Request &request = session->request;
    const bool pcm = request.operation == "text-to-pcm";
    PcmFormat format = PcmFormat::f32le;
    if (pcm && !parse_pcm_format(request.format.value_or("f32le"), format)) {
        send_error(session, "unsupported_parameter", "unsupported PCM format");
        return;
    }

    const std::string language = request.language.value_or("zh");
    const std::string voice_id = request.voice_id.value_or("mei");
    SplitResult split = split_tts_text(request.text.value_or(""), language);
    if (!split.ok) {
        send_error(session, split.error_code, split.message);
        return;
    }

    if (!assets.available) {
        send_error(session, "model_unavailable", assets.error);
        return;
    }
    metrics.segments_total = split.segments.size();
    const uint64_t seed = request.seed.value_or(42);
    const int threads = request.threads.value_or(6);
    const VoiceId voice = voice_id == "mei" ? VoiceId::mei : VoiceId::amelia;

    if (!engine || engine->threads() != threads)
        engine = std::make_unique<Engine>(asset_dir, threads);

    if (!pcm)
        metrics.prebuffer_ms = speak_prebuffer_ms;

    bool io_failed = false;
    for (size_t segment_index = 0; segment_index < split.segments.size(); ++segment_index) {
        if (session_stopped(*session))
            break;
        const size_t event_segment = segment_index;
        if (!send_event(session, "synthesis_started", [&](json_object *root) {
                add_int64(root, "segment_index", static_cast<int64_t>(event_segment));
                add_int64(root, "segments_total", static_cast<int64_t>(metrics.segments_total));
            })) {
            io_failed = true;
            break;
        }

        std::vector<float> segment_pcm;
        bool segment_overflow = false;
        if (!pcm)
            segment_pcm.reserve(std::min<size_t>(max_segment_frames, 24000));
        const auto synthesis_started = Clock::now();
        const auto result = engine->stream(split.segments[segment_index], language, voice, seed,
            [&](const float *samples, size_t count) {
                if (session_stopped(*session))
                    return false;
                if (!pcm) {
                    if (count > max_segment_frames - segment_pcm.size()) {
                        segment_overflow = true;
                        return false;
                    }
                    segment_pcm.insert(segment_pcm.end(), samples, samples + count);
                    return true;
                }
                metrics.samples += count;
                const std::vector<uint8_t> encoded = pcm_encode(format, std::span<const float>(samples, count));
                if (!write_session_frame(session, 'P', encoded.data(), encoded.size())) {
                    io_failed = true;
                    return false;
                }
                return true;
            });
        metrics.synthesis_ms += std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now() - synthesis_started).count();

        if (io_failed || session->disconnected.load(std::memory_order_relaxed))
            break;
        if (segment_overflow) {
            send_error(session, "resource_exhausted", "segment exceeds the 30 second memory limit",
                       metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
            return;
        }
        if (result.state == StreamState::error) {
            send_error(session, "synthesis_error", result.message, metrics.segments_completed,
                       metrics.segments_total, metrics.samples != 0);
            return;
        }
        if (result.cut_short) {
            send_error(session, "cut_short", "NeuTTS stopped at the 30 second output limit",
                       metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
            return;
        }
        if (result.state == StreamState::cancelled || session_stopped(*session))
            break;
        if (!pcm) {
            metrics.samples += segment_pcm.size();
            if (!metrics.first_audio) {
                metrics.first_audio = true;
                if (!send_event(session, "first_audio", [&](json_object *root) {
                        add_int64(root, "segment_index", static_cast<int64_t>(segment_index));
                    })) {
                    io_failed = true;
                    break;
                }
            }

            /* Every text segment owns one playback stream. finish() drains it completely
               before the next segment is synthesized, so a later segment cannot truncate or
               starve audio that has already been accepted for playback. */
            Playback segment_playback(static_cast<float>(request.volume.value_or(1.0)),
                                      metrics.prebuffer_ms, session->cancel_requested,
                                      &session->deadline_stop);
            const bool pushed = segment_playback.push(
                std::span<const float>(segment_pcm.data(), segment_pcm.size()));
            const PlaybackResult playback_result = segment_playback.finish();
            metrics.frames_written += playback_result.frames_written;
            metrics.underruns += playback_result.underruns;
            if (!pushed && playback_result.state == PlaybackState::ok) {
                send_error(session, "playback_error", "failed to queue the complete segment for playback",
                           metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
                return;
            }
            if (playback_result.state == PlaybackState::error) {
                send_error(session, "playback_error", playback_result.message,
                           metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
                return;
            }
            if (playback_result.state == PlaybackState::deadline_exceeded) {
                send_error(session, "deadline_exceeded", "request deadline expired",
                           metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
                return;
            }
            if (playback_result.state == PlaybackState::cancelled) {
                send_cancelled(session, metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
                return;
            }
        }
        ++metrics.segments_completed;
        if (!send_event(session, "segment_finished", [&](json_object *root) {
                add_int64(root, "segment_index", static_cast<int64_t>(segment_index));
                add_int64(root, "segments_completed", static_cast<int64_t>(metrics.segments_completed));
                add_int64(root, "segments_total", static_cast<int64_t>(metrics.segments_total));
            })) {
            io_failed = true;
            break;
        }
    }

    if (io_failed || session->disconnected.load(std::memory_order_relaxed))
        return;
    const StopReason stop_reason = session->stop_reason_value();
    if (stop_reason == StopReason::deadline ||
        (stop_reason == StopReason::none && deadline_passed(*session))) {
        send_error(session, "deadline_exceeded", "request deadline expired", metrics.segments_completed,
                   metrics.segments_total, metrics.samples != 0);
        return;
    }
    if (stop_reason != StopReason::none || metrics.segments_completed != metrics.segments_total) {
        send_cancelled(session, metrics.segments_completed, metrics.segments_total, metrics.samples != 0);
        return;
    }

    if (!pcm) {
        send_event(session, "playback_finished", [&](json_object *root) {
            json_object_object_add(root, "ok", json_object_new_boolean(true));
            add_pcm_format_fields(root, PcmFormat::f32le, request.volume.value_or(1.0), true);
            add_metrics_fields(root, metrics);
            json_object_object_add(root, "cut_short", json_object_new_boolean(false));
        });
        return;
    }

    send_event(session, "pcm_finished", [&](json_object *root) {
        json_object_object_add(root, "ok", json_object_new_boolean(true));
        add_pcm_format_fields(root, format, 1.0, false);
        add_metrics_fields(root, metrics);
        json_object_object_add(root, "cut_short", json_object_new_boolean(false));
    });
}

void worker_main(ServerState &server, const AssetStatus &assets, const std::string &asset_dir, int idle_sec) {
    std::unique_ptr<Engine> engine;
    auto last_activity = Clock::now();
    for (;;) {
        std::shared_ptr<Session> session;
        {
            std::unique_lock lock(server.mutex);
            while (server.queued.empty()) {
                if (server.stopping)
                    return;
                if (engine && idle_sec > 0 && Clock::now() - last_activity >= std::chrono::seconds(idle_sec))
                    engine.reset();
                server.queue_changed.wait_for(lock, std::chrono::seconds(1));
            }
            session = server.queued.front();
            server.queued.pop_front();
            session->state = SessionState::running;
            server.running = true;
        }
        try {
            process_synthesis(server, session, assets, asset_dir, engine);
        } catch (const std::exception &error) {
            send_error(session, "internal_error", error.what());
        } catch (...) {
            send_error(session, "internal_error", "unknown service error");
        }
        finish_session(server, session);
        last_activity = Clock::now();
    }
}

bool ensure_socket_parent(const std::filesystem::path &parent, std::string &error) {
    std::error_code ec;
    if (!std::filesystem::exists(parent, ec)) {
        if (g_mkdir_with_parents(parent.c_str(), 0700) != 0) {
            error = strerror(errno);
            return false;
        }
    }
    struct stat st {};
    if (stat(parent.c_str(), &st) != 0) {
        error = strerror(errno);
        return false;
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) != 0) {
        error = "socket parent is not a private directory owned by the service uid";
        return false;
    }
    return true;
}

bool unix_socket_is_live(const std::string &path) {
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return true;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0) {
        close(fd);
        return true;
    }
    const int connect_error = errno;
    close(fd);
    if (connect_error == ECONNREFUSED || connect_error == ENOENT)
        return false;
    return true;
}

int open_listen_socket(const std::string &path, std::string &error) {
    if (path.empty() || path.size() >= sizeof(sockaddr_un::sun_path)) {
        error = "socket path is empty or too long";
        return -1;
    }
    const std::filesystem::path socket_path(path);
    if (!ensure_socket_parent(socket_path.parent_path(), error))
        return -1;

    struct stat existing {};
    if (lstat(path.c_str(), &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode)) {
            error = "socket path exists and is not a socket";
            return -1;
        }
        if (unix_socket_is_live(path)) {
            error = "socket path is already in use by a live service";
            return -1;
        }
        if (unlink(path.c_str()) != 0) {
            error = strerror(errno);
            return -1;
        }
    }

    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        error = strerror(errno);
        return -1;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    const mode_t previous_umask = umask(0177);
    const int bind_rc = bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address));
    umask(previous_umask);
    if (bind_rc != 0) {
        error = strerror(errno);
        close(fd);
        return -1;
    }
    if (chmod(path.c_str(), 0600) != 0 || listen(fd, 16) != 0) {
        error = strerror(errno);
        close(fd);
        unlink(path.c_str());
        return -1;
    }
    return fd;
}

bool peer_same_uid(int fd) {
    struct ucred credentials {};
    socklen_t length = sizeof(credentials);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0 &&
           length == sizeof(credentials) && credentials.uid == geteuid();
}

void send_status(int fd, const Request &request, ServerState &server, const AssetStatus &assets,
                 int idle_sec, Clock::time_point started, std::atomic<int> &active_connections) {
    const QueueSnapshot snapshot = queue_snapshot(server);
    json_object *root = control_base("status", request.request_id);
    json_object_object_add(root, "ok", json_object_new_boolean(true));
    json_object_object_add(root, "model_available", json_object_new_boolean(assets.available));
    if (!assets.available)
        add_string(root, "model_error", assets.error);
    json_object_object_add(root, "queue_running", json_object_new_boolean(snapshot.running));
    add_int64(root, "queue_depth", static_cast<int64_t>(snapshot.queued));
    add_int64(root, "active_requests", static_cast<int64_t>(snapshot.active_requests));
    add_int64(root, "active_connections", active_connections.load(std::memory_order_relaxed));
    add_int64(root, "idle_sec", idle_sec);
    add_int64(root, "uptime_ms", std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count());
    json_object *formats = json_object_new_array();
    for (const char *format : {"f32le", "s16le", "wav-f32le", "wav-s16le"})
        json_object_array_add(formats, json_object_new_string(format));
    json_object_object_add(root, "formats", formats);
    control_write_json(fd, root, server);
    json_object_put(root);
}

void send_voices(int fd, const Request &request, const ServerState &server) {
    json_object *root = control_base("voices", request.request_id);
    json_object_object_add(root, "ok", json_object_new_boolean(true));
    json_object *voices = json_object_new_array();
    for (const auto &[id, language] : {std::pair{"mei", "zh"}, std::pair{"amelia", "en"}}) {
        json_object *voice = json_object_new_object();
        add_string(voice, "id", id);
        add_string(voice, "language", language);
        json_object_array_add(voices, voice);
    }
    json_object_object_add(root, "voices", voices);
    control_write_json(fd, root, server);
    json_object_put(root);
}

bool read_request_payload(int fd, std::string &payload, const ServerState &server) {
    uint8_t header[4];
    const auto started = Clock::now();
    const IoStop timeout = [&] {
        return server.stopping || Clock::now() - started > std::chrono::seconds(10);
    };
    int error_number = 0;
    if (read_exact_poll(fd, header, sizeof(header), timeout, &error_number) != IoResult::ok)
        return false;
    uint32_t length = 0;
    for (uint8_t byte : header)
        length = (length << 8) | byte;
    if (length == 0 || length > max_request_bytes)
        return false;
    payload.resize(length);
    return read_exact_poll(fd, payload.data(), payload.size(), timeout, &error_number) == IoResult::ok;
}

void monitor_synthesis_connection(ServerState &server, std::shared_ptr<Session> session) {
    while (!session->response_done.load(std::memory_order_relaxed)) {
        if (deadline_passed(*session)) {
            if (expire_queued_session(server, session)) {
                send_error(session, "deadline_exceeded", "request deadline expired while queued");
                session->response_done.store(true, std::memory_order_relaxed);
                break;
            }
            session->request_stop(StopReason::deadline);
        }
        pollfd entry{};
        entry.fd = session->fd;
        entry.events = POLLIN;
        const int rc = poll(&entry, 1, 50);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            note_disconnected(server, session);
            break;
        }
        if (rc == 0)
            continue;
        if (!(entry.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
            continue;
        char byte = 0;
        const ssize_t peeked = recv(session->fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        if (peeked == 0 || (entry.revents & (POLLHUP | POLLERR | POLLNVAL))) {
            note_disconnected(server, session);
            break;
        }
        if (peeked > 0) {
            // Protocol v1 accepts exactly one request per connection. Extra
            // bytes are a protocol violation and terminate the request.
            note_disconnected(server, session);
            break;
        }
    }
}

void handle_connection(int fd, ServerState &server, const AssetStatus &assets, int idle_sec,
                       Clock::time_point started, std::atomic<int> &active_connections) {
    const auto finish = [&] {
        active_connections.fetch_sub(1, std::memory_order_relaxed);
    };
    if (!peer_same_uid(fd)) {
        close(fd);
        finish();
        return;
    }
    set_nonblocking(fd);

    std::string payload;
    if (!read_request_payload(fd, payload, server)) {
        send_control_error(fd, server, std::nullopt, "invalid_request", "missing, oversized or incomplete request frame");
        close(fd);
        finish();
        return;
    }
    ParseResult parsed = parse_request_json(payload);
    if (!parsed.ok) {
        send_control_error(fd, server, std::nullopt, parsed.error_code, parsed.message);
        close(fd);
        finish();
        return;
    }
    Request &request = parsed.request;

    if (request.operation == "status") {
        send_status(fd, request, server, assets, idle_sec, started, active_connections);
        close(fd);
        finish();
        return;
    }
    if (request.operation == "voices") {
        send_voices(fd, request, server);
        close(fd);
        finish();
        return;
    }
    if (request.operation == "cancel") {
        const std::string id = request.request_id.value_or("");
        std::shared_ptr<Session> target;
        const CancelOutcome outcome = cancel_session(server, id, target);
        json_object *root = control_base("cancel_result", request.request_id);
        json_object_object_add(root, "ok", json_object_new_boolean(outcome != CancelOutcome::not_found));
        add_string(root, "target_request_id", id);
        json_object_object_add(root, "cancelled", json_object_new_boolean(outcome != CancelOutcome::not_found));
        add_string(root, "state", outcome == CancelOutcome::not_found ? "not_found" :
                                  outcome == CancelOutcome::queued ? "queued" : "running");
        control_write_json(fd, root, server);
        json_object_put(root);
        close(fd);

        if (outcome == CancelOutcome::queued && target) {
            send_cancelled(target);
            target->response_done.store(true, std::memory_order_relaxed);
        }
        finish();
        return;
    }

    auto session = std::make_shared<Session>(fd, request);
    EnqueueResult queued;
    size_t queue_depth = 0;
    bool accepted_written = false;
    {
        /* Keep every later progress, cancel, or terminal frame behind the same mutex until
           the accepted frame is physically written. */
        std::lock_guard write_lock(session->write_mutex);
        queued = enqueue_session(server, session, &queue_depth);
        if (queued == EnqueueResult::ok) {
            const std::string payload = event_json(session, "accepted", [&](json_object *root) {
                add_int64(root, "queue_depth", static_cast<int64_t>(queue_depth));
            });
            accepted_written = payload.size() <= max_json_frame_bytes &&
                               write_session_frame_direct(session, 'J', payload.data(), payload.size());
        }
    }
    if (queued != EnqueueResult::ok) {
        if (queued == EnqueueResult::busy)
            send_error(session, "busy", "synthesis queue is full");
        else
            send_error(session, "invalid_request", "duplicate request_id");
        finish();
        return;
    }
    if (!accepted_written) {
        note_disconnected(server, session);
        finish();
        return;
    }
    monitor_synthesis_connection(server, session);
    finish();
}

void print_usage(const char *argv0) {
    std::fprintf(stderr, "usage: %s --assets DIR [--socket PATH] [--idle-sec N]\n", argv0);
}

} // namespace
} // namespace tts

int main(int argc, char **argv) {
    using namespace tts;
    std::string assets_dir = default_assets;
    std::string socket_path = default_socket_path;
    int idle_sec = 30;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto need_value = [&](std::string &out) {
            if (i + 1 >= argc)
                return false;
            out = argv[++i];
            return true;
        };
        if (arg == "--assets") {
            if (!need_value(assets_dir)) {
                print_usage(argv[0]);
                return 2;
            }
        } else if (arg == "--socket") {
            if (!need_value(socket_path)) {
                print_usage(argv[0]);
                return 2;
            }
        } else if (arg == "--idle-sec") {
            std::string value;
            if (!need_value(value)) {
                print_usage(argv[0]);
                return 2;
            }
            char *end = nullptr;
            const long parsed = std::strtol(value.c_str(), &end, 10);
            if (!end || *end || parsed < 0 || parsed > 3600) {
                print_usage(argv[0]);
                return 2;
            }
            idle_sec = static_cast<int>(parsed);
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    if (pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0)
        return 1;
    const int signal_fd = signalfd(-1, &signals, SFD_CLOEXEC);
    if (signal_fd < 0)
        return 1;
    const AssetStatus assets = validate_assets(assets_dir);
    if (!assets.available)
        std::fprintf(stderr, "thinksmart-ttsd: model_unavailable: %s\n", assets.error.c_str());

    std::string socket_error;
    const int listener = open_listen_socket(socket_path, socket_error);
    if (listener < 0) {
        std::fprintf(stderr, "thinksmart-ttsd: socket error: %s\n", socket_error.c_str());
        return 1;
    }

    if (!set_nonblocking(listener)) {
        close(listener);
        unlink(socket_path.c_str());
        return 1;
    }
    ServerState server;
    std::atomic<int> active_connections{0};
    const auto started = Clock::now();
    std::vector<std::future<void>> connections;
    connections.reserve(max_io_connections);
    std::thread worker(worker_main, std::ref(server), std::cref(assets), std::cref(assets_dir), idle_sec);
    int status = 0;
    pollfd events[] = {{listener, POLLIN, 0}, {signal_fd, POLLIN, 0}};
    while (true) {
        if (poll(events, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            status = 1;
            break;
        }
        if (events[1].revents & POLLIN)
            break;
        if (!(events[0].revents & POLLIN)) {
            status = 1;
            break;
        }
        const int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED)
                continue;
            std::fprintf(stderr, "thinksmart-ttsd: accept: %s\n", strerror(errno));
            status = 1;
            break;
        }
        std::erase_if(connections, [](auto &task) {
            return task.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
        if (connections.size() >= max_io_connections || !try_acquire_connection_slot(active_connections)) {
            close(fd);
            continue;
        }
        try {
            connections.push_back(std::async(std::launch::async, handle_connection, fd,
                std::ref(server), std::cref(assets), idle_sec, started, std::ref(active_connections)));
        } catch (...) {
            active_connections.fetch_sub(1, std::memory_order_relaxed);
            close(fd);
        }
    }
    unlink(socket_path.c_str());
    close(listener);
    close(signal_fd);
    {
        std::lock_guard lock(server.mutex);
        server.stopping = true;
        for (auto &[id, session] : server.sessions)
            session->request_stop(StopReason::client_cancel);
    }
    server.queue_changed.notify_all();
    worker.join();
    for (auto &connection : connections)
        connection.wait();
    return status;
}

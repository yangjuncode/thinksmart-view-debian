// SPDX-License-Identifier: GPL-3.0-or-later
#include "playback.hpp"

#include "pcm_format.hpp"

#include <neutts.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/utils/dict.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace tts {
namespace {
constexpr uint32_t sample_rate = NEUTTS_SAMPLE_RATE;
constexpr size_t ring_frames = sample_rate * 4;
constexpr auto space_timeout = std::chrono::seconds(10);
constexpr auto connect_timeout = std::chrono::seconds(3);
constexpr auto drain_margin = std::chrono::seconds(5);
constexpr const char *target_node_name = "thinksmart.aec.sink";

} // namespace

struct Playback::Impl {
    Impl(float input_gain, int input_prebuffer_ms, const std::atomic<bool> &stop_token,
         const std::atomic<bool> *input_deadline_token)
        : gain(input_gain), stop(stop_token), deadline_token(input_deadline_token), ring(ring_frames) {
        const int clamped_prebuffer_ms = std::clamp(input_prebuffer_ms, 0, 4000);
        prebuffer_frames = static_cast<size_t>(clamped_prebuffer_ms) * sample_rate / 1000;
    }

    float gain;
    size_t prebuffer_frames = 0;
    const std::atomic<bool> &stop;
    const std::atomic<bool> *deadline_token = nullptr;

    pw_thread_loop *loop = nullptr;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    pw_stream *stream = nullptr;
    pw_registry *registry = nullptr;
    spa_hook stream_listener{};
    spa_hook registry_listener{};
    uint32_t stream_node_id = PW_ID_ANY;
    uint32_t target_node_id = PW_ID_ANY;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> links;

    std::mutex ring_mutex;
    std::condition_variable space_available;
    std::vector<float> ring;
    size_t read_pos = 0;
    size_t write_pos = 0;
    size_t ring_size = 0;
    bool input_finished = false;
    size_t frames_pushed = 0;
    std::atomic<size_t> frames_popped{0};
    std::atomic<size_t> underruns{0};

    std::mutex state_mutex;
    std::condition_variable state_changed_cv;
    bool done = false;
    PlaybackState final_state = PlaybackState::error;
    std::string final_message;

    std::atomic<bool> linked{false};
    const std::chrono::steady_clock::time_point link_deadline = std::chrono::steady_clock::now() + connect_timeout;
    bool link_timed_out() const {
        return !linked && std::chrono::steady_clock::now() >= link_deadline;
    }
    bool stream_ready = false;
    bool started = false;
    bool draining = false;
    std::string init_error;

    size_t space_locked() const { return ring.size() - ring_size; }

    void ring_push_locked(const float *data, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            ring[write_pos] = data[i];
            write_pos = (write_pos + 1) % ring.size();
        }
        ring_size += n;
        frames_pushed += n;
    }

    size_t ring_pop_locked(float *out, size_t n) {
        const size_t count = std::min(n, ring_size);
        for (size_t i = 0; i < count; ++i) {
            out[i] = apply_linear_gain(ring[read_pos], gain);
            read_pos = (read_pos + 1) % ring.size();
        }
        ring_size -= count;
        frames_popped.fetch_add(count, std::memory_order_relaxed);
        return count;
    }

    bool has_failure() {
        std::lock_guard lock(state_mutex);
        return done && final_state == PlaybackState::error;
    }

    bool deadline_stopped() const {
        return deadline_token && deadline_token->load(std::memory_order_relaxed);
    }

    PlaybackState stopped_state() const {
        return deadline_stopped() ? PlaybackState::deadline_exceeded : PlaybackState::cancelled;
    }

    void finish_with(PlaybackState state, std::string message) {
        {
            std::lock_guard lock(state_mutex);
            if (done)
                return;
            done = true;
            final_state = state;
            final_message = std::move(message);
        }
        state_changed_cv.notify_all();
    }

    bool should_start_locked() {
        std::lock_guard lock(ring_mutex);
        return !started && stream_ready && linked && (input_finished || ring_size >= prebuffer_frames);
    }

    void update_target_link() {
        bool found = stream_node_id != PW_ID_ANY && target_node_id != PW_ID_ANY;
        if (found) {
            found = false;
            for (const auto &[id, endpoints] : links) {
                (void)id;
                if (endpoints.first == stream_node_id && endpoints.second == target_node_id) {
                    found = true;
                    break;
                }
            }
        }
        const bool was_linked = linked;
        linked = found;
        if (linked && should_start_locked())
            started = true;
        if (was_linked && !linked && started && !draining)
            finish_with(PlaybackState::error, "PipeWire link to thinksmart.aec.sink disconnected");
    }

    void maybe_start() {
        if (!loop || !stream)
            return;
        pw_thread_loop_lock(loop);
        if (!started && should_start_locked())
            started = true;
        pw_thread_loop_unlock(loop);
    }
};

namespace {

void stream_state_changed(void *data, enum pw_stream_state, enum pw_stream_state state, const char *error) {
    auto &impl = *static_cast<Playback::Impl *>(data);
    if (state == PW_STREAM_STATE_ERROR) {
        impl.finish_with(PlaybackState::error, error && *error ? error : "PipeWire stream error");
        return;
    }
    if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
        impl.stream_ready = true;
        impl.stream_node_id = pw_stream_get_node_id(impl.stream);
        impl.update_target_link();
        if (impl.should_start_locked())
            impl.started = true;
        return;
    }
    if (state == PW_STREAM_STATE_UNCONNECTED && impl.stream_ready && !impl.draining)
        impl.finish_with(PlaybackState::error, "PipeWire stream disconnected");
}

void stream_process(void *data) {
    auto &impl = *static_cast<Playback::Impl *>(data);
    if (impl.stop.load(std::memory_order_acquire)) {
        pw_stream_flush(impl.stream, false);
        const PlaybackState state = impl.stopped_state();
        impl.finish_with(state, state == PlaybackState::deadline_exceeded ? "deadline_exceeded" : "cancelled");
        return;
    }

    pw_buffer *buffer = pw_stream_dequeue_buffer(impl.stream);
    if (!buffer || !buffer->buffer || !buffer->buffer->datas || !buffer->buffer->datas[0].data)
        return;
    if (impl.draining) {
        pw_stream_return_buffer(impl.stream, buffer);
        return;
    }

    spa_data &area = buffer->buffer->datas[0];
    const size_t capacity = area.maxsize / sizeof(float);
    if (!capacity) {
        pw_stream_return_buffer(impl.stream, buffer);
        return;
    }
    size_t frames = capacity;
    if (buffer->requested)
        frames = std::min(frames, static_cast<size_t>(buffer->requested));
    frames = std::max<size_t>(frames, 1);

    auto *dst = static_cast<float *>(area.data);
    size_t count = 0;
    bool input_finished = false;
    bool empty_after = false;
    bool output_underrun = false;
    const char *state_error = nullptr;
    const bool actually_streaming = impl.started && impl.linked &&
        pw_stream_get_state(impl.stream, &state_error) == PW_STREAM_STATE_STREAMING;
    if (actually_streaming) {
        std::lock_guard lock(impl.ring_mutex);
        count = impl.ring_pop_locked(dst, frames);
        input_finished = impl.input_finished;
        empty_after = impl.ring_size == 0;
        output_underrun = !input_finished && count < frames;
    } else {
        input_finished = false;
    }
    if (output_underrun)
        impl.underruns.fetch_add(1, std::memory_order_relaxed);
    impl.space_available.notify_all();

    if (!count && input_finished) {
        impl.draining = true;
        pw_stream_flush(impl.stream, true);
        pw_stream_return_buffer(impl.stream, buffer);
        return;
    }

    if (!count) {
        std::fill_n(dst, frames, 0.0f);
        count = frames;
    } else if (count < frames && !input_finished) {
        std::fill_n(dst + count, frames - count, 0.0f);
        count = frames;
    }

    area.chunk->offset = 0;
    area.chunk->stride = sizeof(float);
    area.chunk->size = count * sizeof(float);
    buffer->size = count;
    pw_stream_queue_buffer(impl.stream, buffer);

    if (input_finished && empty_after) {
        impl.draining = true;
        pw_stream_flush(impl.stream, true);
    }
}

void stream_drained(void *data) {
    auto &impl = *static_cast<Playback::Impl *>(data);
    impl.finish_with(PlaybackState::ok, {});
}

uint32_t parse_node_id(const spa_dict *props, const char *key) {
    const char *value = props ? spa_dict_lookup(props, key) : nullptr;
    if (!value)
        return PW_ID_ANY;
    return static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
}

void registry_global(void *data, uint32_t id, uint32_t, const char *type, uint32_t,
                     const struct spa_dict *props) {
    auto &impl = *static_cast<Playback::Impl *>(data);
    if (!type)
        return;
    if (!std::strcmp(type, PW_TYPE_INTERFACE_Node)) {
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        if (name && !std::strcmp(name, target_node_name))
            impl.target_node_id = id;
    } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Link)) {
        impl.links[id] = {parse_node_id(props, "link.output.node"),
                          parse_node_id(props, "link.input.node")};
    }
    impl.update_target_link();
}

void registry_global_remove(void *data, uint32_t id) {
    auto &impl = *static_cast<Playback::Impl *>(data);
    impl.links.erase(id);
    if (impl.target_node_id == id)
        impl.target_node_id = PW_ID_ANY;
    impl.update_target_link();
}

const pw_registry_events registry_events = {
    .version = PW_VERSION_REGISTRY_EVENTS,
    .global = registry_global,
    .global_remove = registry_global_remove,
};

const pw_stream_events stream_events = {
    .version = PW_VERSION_STREAM_EVENTS,
    .destroy = nullptr,
    .state_changed = stream_state_changed,
    .control_info = nullptr,
    .io_changed = nullptr,
    .param_changed = nullptr,
    .add_buffer = nullptr,
    .remove_buffer = nullptr,
    .process = stream_process,
    .drained = stream_drained,
    .command = nullptr,
    .trigger_done = nullptr,
};

bool initialize(Playback::Impl &impl) {
    static std::once_flag pipewire_once;
    std::call_once(pipewire_once, [] { pw_init(nullptr, nullptr); });

    impl.loop = pw_thread_loop_new("thinksmart-tts-playback", nullptr);
    if (!impl.loop) {
        impl.init_error = "pw_thread_loop_new failed";
        return false;
    }
    if (pw_thread_loop_start(impl.loop) < 0) {
        impl.init_error = "pw_thread_loop_start failed";
        return false;
    }

    pw_thread_loop_lock(impl.loop);
    impl.context = pw_context_new(pw_thread_loop_get_loop(impl.loop), nullptr, 0);
    if (!impl.context) {
        pw_thread_loop_unlock(impl.loop);
        impl.init_error = "pw_context_new failed";
        return false;
    }
    impl.core = pw_context_connect(impl.context, nullptr, 0);
    if (!impl.core) {
        const int error_number = errno;
        pw_thread_loop_unlock(impl.loop);
        impl.init_error = std::string("pw_context_connect: ") + strerror(error_number);
        return false;
    }
    impl.registry = pw_core_get_registry(impl.core, PW_VERSION_REGISTRY, 0);
    if (!impl.registry) {
        pw_thread_loop_unlock(impl.loop);
        impl.init_error = "pw_core_get_registry failed";
        return false;
    }
    pw_registry_add_listener(impl.registry, &impl.registry_listener, &registry_events, &impl);

    pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Playback",
        PW_KEY_MEDIA_ROLE, "Speech",
        PW_KEY_MEDIA_NAME, "ThinkSmart TTS test",
        PW_KEY_APP_NAME, "thinksmart-tts-demo",
        PW_KEY_TARGET_OBJECT, target_node_name,
        "node.dont-fallback", "true",
        nullptr);
    impl.stream = pw_stream_new(impl.core, "thinksmart-tts-demo", props);
    if (!impl.stream) {
        pw_thread_loop_unlock(impl.loop);
        impl.init_error = "pw_stream_new failed";
        return false;
    }
    pw_stream_add_listener(impl.stream, &impl.stream_listener, &stream_events, &impl);

    uint8_t param_buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(param_buffer, sizeof(param_buffer));
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = sample_rate;
    info.channels = 1;
    info.position[0] = SPA_AUDIO_CHANNEL_MONO;
    const spa_pod *params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    const auto flags = static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT |
                                                    PW_STREAM_FLAG_MAP_BUFFERS |
                                                    PW_STREAM_FLAG_DONT_RECONNECT);
    const int rc = pw_stream_connect(impl.stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, params, 1);
    if (rc >= 0)
        impl.stream_node_id = pw_stream_get_node_id(impl.stream);
    pw_thread_loop_unlock(impl.loop);
    if (rc < 0) {
        impl.init_error = std::string("pw_stream_connect: ") + strerror(-rc);
        return false;
    }
    return true;
}

void destroy_pipewire(Playback::Impl &impl) {
    if (!impl.loop)
        return;
    pw_thread_loop_lock(impl.loop);
    if (impl.stream) {
        pw_stream_flush(impl.stream, false);
        pw_stream_disconnect(impl.stream);
        pw_stream_destroy(impl.stream);
        impl.stream = nullptr;
    }
    if (impl.registry) {
        pw_proxy_destroy(reinterpret_cast<pw_proxy *>(impl.registry));
        impl.registry = nullptr;
    }
    if (impl.core) {
        pw_core_disconnect(impl.core);
        impl.core = nullptr;
    }
    if (impl.context) {
        pw_context_destroy(impl.context);
        impl.context = nullptr;
    }
    pw_thread_loop_unlock(impl.loop);
    pw_thread_loop_stop(impl.loop);
    pw_thread_loop_destroy(impl.loop);
    impl.loop = nullptr;
}
} // namespace

Playback::Playback(float gain, int prebuffer_ms, const std::atomic<bool> &stop_token,
                   const std::atomic<bool> *deadline_token)
    : impl_(std::make_unique<Impl>(gain, prebuffer_ms, stop_token, deadline_token)) {
    initialize(*impl_);
}

Playback::~Playback() {
    if (impl_)
        destroy_pipewire(*impl_);
}

bool Playback::push(std::span<const float> samples) {
    auto &impl = *impl_;
    if (!impl.init_error.empty() || impl.has_failure())
        return false;

    size_t offset = 0;
    while (offset < samples.size()) {
        size_t copied = 0;
        {
            std::unique_lock lock(impl.ring_mutex);
            auto full_since = std::chrono::steady_clock::time_point{};
            while (!impl.space_locked()) {
                if (impl.stop.load(std::memory_order_acquire) || impl.input_finished || impl.has_failure())
                    return false;
                const auto now = std::chrono::steady_clock::now();
                if (full_since == std::chrono::steady_clock::time_point{})
                    full_since = now;
                if (impl.link_timed_out()) {
                    impl.finish_with(PlaybackState::error, "timeout linking PipeWire stream to thinksmart.aec.sink");
                    return false;
                }
                if (now - full_since >= space_timeout) {
                    impl.finish_with(PlaybackState::error, "timeout waiting for playback queue space");
                    return false;
                }
                impl.space_available.wait_for(lock, std::chrono::milliseconds(20));
            }
            copied = std::min(impl.space_locked(), samples.size() - offset);
            impl.ring_push_locked(samples.data() + offset, copied);
        }
        offset += copied;
        impl.space_available.notify_all();
        impl.maybe_start();
        if (impl.stop.load(std::memory_order_acquire))
            return false;
    }
    return true;
}

PlaybackResult Playback::finish() {
    auto &impl = *impl_;
    PlaybackResult result;
    if (!impl.init_error.empty()) {
        result.message = impl.init_error;
        return result;
    }

    {
        std::lock_guard lock(impl.ring_mutex);
        impl.input_finished = true;
    }
    impl.space_available.notify_all();
    impl.maybe_start();

    const auto audio_time = std::chrono::milliseconds(impl.frames_pushed * 1000 / sample_rate);
    const auto timeout = connect_timeout + drain_margin +
                         std::chrono::duration_cast<std::chrono::steady_clock::duration>(audio_time);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock lock(impl.state_mutex);
    while (!impl.done && !impl.stop.load(std::memory_order_acquire) &&
           !impl.link_timed_out() && std::chrono::steady_clock::now() < deadline)
        impl.state_changed_cv.wait_for(lock, std::chrono::milliseconds(20));
    const bool completed = impl.done || impl.stop.load(std::memory_order_acquire);
    if (!completed) {
        result.message = impl.linked ? "timeout draining PipeWire stream"
                                     : "timeout linking PipeWire stream to thinksmart.aec.sink";
    } else if (!impl.done && impl.stop.load(std::memory_order_acquire)) {
        result.state = impl.stopped_state();
        result.message = result.state == PlaybackState::deadline_exceeded ? "deadline_exceeded" : "cancelled";
    } else {
        result.state = impl.final_state;
        result.message = impl.final_message;
    }
    result.frames_written = impl.frames_popped.load(std::memory_order_relaxed);
    result.underruns = impl.underruns.load(std::memory_order_relaxed);
    return result;
}

} // namespace tts

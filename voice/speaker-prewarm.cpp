// SPDX-License-Identifier: GPL-3.0-or-later
// Speaker prewarm helper: keeps a silent stream linked to thinksmart.aec.sink, activates it when an
// application stream appears so the amplifier path is already running, and reports through the default
// PipeWire metadata whether the hardware PCM has been continuously RUNNING for one second. WirePlumber
// (thinksmart-voice.lua) holds back the first cold stream until then. Idle: after 60 seconds without a
// running application stream the silent stream is paused again and the normal suspend policy closes the PCM.
#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/param/audio/raw-utils.h>
#include <spa/utils/dict.h>

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <csignal>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>

#include <fcntl.h>
#include <unistd.h>

namespace {
constexpr const char *target_sink_name = "thinksmart.aec.sink";
constexpr const char *prewarm_node_name = "thinksmart.speaker.prewarm";
constexpr const char *alsa_status_path = "/proc/asound/cd18781y/pcm0p/sub0/status";
constexpr uint64_t warm_threshold_us = 1'000'000;
constexpr uint64_t idle_release_us = 60'000'000;
constexpr uint64_t pending_stream_us = 8'000'000;
constexpr uint64_t stream_stall_us = 2'000'000;
constexpr uint64_t active_tick_us = 20'000;
constexpr uint64_t settle_tick_us = 100'000;
constexpr uint64_t metadata_publish_us = 100'000;

uint64_t monotonic_us() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1'000'000 + static_cast<uint64_t>(ts.tv_nsec) / 1000;
}

void log_line(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stdout, fmt, args);
    std::fputc('\n', stdout);
    std::fflush(stdout);
    va_end(args);
}

bool read_alsa_running() {
    char buffer[4096];
    const int fd = open(alsa_status_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const ssize_t count = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if (count <= 0)
        return false;
    buffer[count] = '\0';
    return std::strstr(buffer, "state: RUNNING") != nullptr;
}

std::string string_property(const spa_dict *props, const char *key) {
    const char *value = props ? spa_dict_lookup(props, key) : nullptr;
    return value ? value : "";
}

void remove_hook(spa_hook &hook) {
    if (hook.link.next && hook.link.prev) {
        spa_hook_remove(&hook);
        hook = {};
    }
}

struct Helper;

struct NodeWatch {
    Helper *helper = nullptr;
    uint32_t id = 0;
    pw_proxy *proxy = nullptr;
    spa_hook listener{};
};

struct NodeInfo {
    std::string name;
    std::string media_class;
    std::string target_object;
    std::string node_target;
    uint64_t created_us = 0;
    bool has_state = false;
    pw_node_state state = PW_NODE_STATE_CREATING;
};

struct Helper {
    pw_thread_loop *thread_loop = nullptr;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    spa_hook core_listener{};
    bool connection_lost = false;
    pw_registry *registry = nullptr;
    spa_hook registry_listener{};
    spa_source *timer = nullptr;
    pw_metadata *metadata = nullptr;
    uint32_t metadata_id = 0;
    bool metadata_warm = false;
    bool metadata_synced = false;
    uint64_t next_metadata_publish_us = 0;

    std::map<uint32_t, NodeInfo> nodes;
    std::map<uint32_t, NodeWatch> watchers;

    uint32_t target_sink_id = PW_ID_ANY;
    std::string target_sink_serial;

    pw_stream *prewarm_stream = nullptr;
    spa_hook stream_listener{};
    uint32_t prewarm_node_id = PW_ID_ANY;
    pw_stream_state prewarm_state = PW_STREAM_STATE_UNCONNECTED;
    bool stream_error = false;
    uint64_t next_stream_retry_us = 0;
    bool prewarm_active = false;
    uint64_t prewarm_active_since_us = 0;
    bool alsa_running = false;
    uint64_t running_since_us = 0;
    uint64_t continuous_running_us = 0;
    uint64_t last_app_running_us = 0;
    bool timer_armed = false;
    uint64_t timer_interval_us = 0;

    static Helper &from(void *data) { return *static_cast<Helper *>(data); }

    static bool internal_or_helper(const NodeInfo &node) {
        static const std::set<std::string> internal = {
            "thinksmart.hw.spk",
            "thinksmart.hw.mic",
            "thinksmart.aec.sink",
            "thinksmart.aec.source",
            "thinksmart.aec.capture",
            "thinksmart.aec.reference",
            "thinksmart.aec.playback",
            "thinksmart.speaker.prewarm",
        };
        return internal.count(node.name) != 0;
    }

    bool targets_aec_sink(const std::string &target) const {
        if (target.empty() || target == target_sink_name || target == "thinksmart.hw.spk" ||
            target == "@DEFAULT_AUDIO_SINK@")
            return true;
        if (target_sink_id != PW_ID_ANY && target == std::to_string(target_sink_id))
            return true;
        if (!target_sink_serial.empty() && target == target_sink_serial)
            return true;
        return false;
    }

    bool relevant_application(const NodeInfo &node) const {
        if (node.media_class != "Stream/Output/Audio" || internal_or_helper(node))
            return false;
        return targets_aec_sink(node.target_object) && targets_aec_sink(node.node_target);
    }

    void wake() {
        // registry and node events arrive on the thread loop; re-evaluate immediately instead of
        // waiting for the next timer tick, then let evaluate() re-arm the timer as needed
        evaluate();
    }

    void watch_node(uint32_t id) {
        if (watchers.count(id) || !registry)
            return;
        auto *node = static_cast<pw_node *>(pw_registry_bind(registry, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
        if (!node)
            return;
        static const pw_node_events node_events = {
            .version = PW_VERSION_NODE_EVENTS,
            .info = [](void *data, const pw_node_info *info) {
                auto &watch = *static_cast<NodeWatch *>(data);
                auto &helper = *watch.helper;
                auto it = helper.nodes.find(watch.id);
                if (it == helper.nodes.end() || !info)
                    return;
                if (info->change_mask & PW_NODE_CHANGE_MASK_PROPS && info->props) {
                    it->second.name = string_property(info->props, PW_KEY_NODE_NAME);
                    it->second.media_class = string_property(info->props, PW_KEY_MEDIA_CLASS);
                    it->second.target_object = string_property(info->props, PW_KEY_TARGET_OBJECT);
                    it->second.node_target = string_property(info->props, "node.target");
                }
                if (info->change_mask & (PW_NODE_CHANGE_MASK_STATE | PW_NODE_CHANGE_MASK_PROPS)) {
                    if (info->change_mask & PW_NODE_CHANGE_MASK_STATE) {
                        it->second.state = info->state;
                        it->second.has_state = true;
                    }
                    helper.wake();
                }
            },
            .param = nullptr,
        };
        auto [it, inserted] = watchers.emplace(id, NodeWatch{});
        if (!inserted) {
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(node));
            return;
        }
        NodeWatch &watch = it->second;
        watch.helper = this;
        watch.id = id;
        watch.proxy = reinterpret_cast<pw_proxy *>(node);
        pw_node_add_listener(node, &watch.listener, &node_events, &watch);
    }

    void registry_global(uint32_t id, const char *type, const spa_dict *props) {
        if (!type)
            return;
        if (!std::strcmp(type, PW_TYPE_INTERFACE_Metadata) &&
            string_property(props, PW_KEY_METADATA_NAME) == "default" && !metadata) {
            auto *bound = pw_registry_bind(registry, id, PW_TYPE_INTERFACE_Metadata,
                                           PW_VERSION_METADATA, 0);
            metadata = reinterpret_cast<pw_metadata *>(bound);
            metadata_id = metadata ? id : 0;
            metadata_synced = false;
            log_line("metadata bound (id %u)", id);
            return;
        }
        if (!std::strcmp(type, PW_TYPE_INTERFACE_Node)) {
            NodeInfo node;
            const auto existing = nodes.find(id);
            if (existing != nodes.end())
                node = existing->second;
            node.name = string_property(props, PW_KEY_NODE_NAME);
            node.media_class = string_property(props, PW_KEY_MEDIA_CLASS);
            node.target_object = string_property(props, PW_KEY_TARGET_OBJECT);
            node.node_target = string_property(props, "node.target");
            if (node.name == target_sink_name) {
                target_sink_id = id;
                target_sink_serial = string_property(props, PW_KEY_OBJECT_SERIAL);
            }
            if (!node.created_us)
                node.created_us = monotonic_us();
            nodes[id] = node;
            if (relevant_application(node)) {
                log_line("application stream appeared node=%u name=%s", id, node.name.c_str());
                watch_node(id);
                wake();
            }
            return;
        }
    }

    void registry_global_remove(uint32_t id) {
        if (metadata && id == metadata_id) {
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(metadata));
            metadata = nullptr;
            metadata_id = 0;
            metadata_synced = false;
        }
        if (id == target_sink_id) {
            target_sink_id = PW_ID_ANY;
            target_sink_serial.clear();
        }
        const auto watch = watchers.find(id);
        if (watch != watchers.end()) {
            remove_hook(watch->second.listener);
            pw_proxy_destroy(watch->second.proxy);
            watchers.erase(watch);
        }
        const bool relevant = nodes.count(id) && relevant_application(nodes.at(id));
        nodes.erase(id);
        if (relevant)
            wake();
    }

    static void stream_state_changed(void *data, pw_stream_state, pw_stream_state state, const char *error) {
        auto &helper = from(data);
        helper.prewarm_state = state;
        helper.prewarm_node_id = pw_stream_get_node_id(helper.prewarm_stream);
        if (state != PW_STREAM_STATE_ERROR)
            log_line("prewarm stream %s node=%u", pw_stream_state_as_string(state), helper.prewarm_node_id);
        if (state == PW_STREAM_STATE_ERROR) {
            // do not tear the stream down inside its own callback; the timer evaluates in a
            // clean context even when the helper would otherwise be idle
            helper.stream_error = true;
            log_line("prewarm stream error: %s", error ? error : "unknown");
            helper.arm_timer(settle_tick_us);
        }
    }

    static void stream_process(void *data) {
        auto &helper = from(data);
        pw_buffer *buffer = pw_stream_dequeue_buffer(helper.prewarm_stream);
        if (!buffer)
            return;
        if (!buffer->buffer || buffer->buffer->n_datas == 0 || !buffer->buffer->datas ||
            !buffer->buffer->datas[0].data || !buffer->buffer->datas[0].chunk) {
            pw_stream_return_buffer(helper.prewarm_stream, buffer);
            return;
        }
        spa_data &area = buffer->buffer->datas[0];
        size_t frames = area.maxsize / (2 * sizeof(int16_t));
        if (buffer->requested)
            frames = std::min(frames, static_cast<size_t>(buffer->requested));
        if (!frames) {
            pw_stream_return_buffer(helper.prewarm_stream, buffer);
            return;
        }
        std::memset(area.data, 0, frames * 2 * sizeof(int16_t));
        area.chunk->offset = 0;
        area.chunk->stride = 2 * sizeof(int16_t);
        area.chunk->size = frames * 2 * sizeof(int16_t);
        buffer->size = frames;
        pw_stream_queue_buffer(helper.prewarm_stream, buffer);
    }

    bool ensure_stream(uint64_t now) {
        if (prewarm_stream)
            return true;
        if (now < next_stream_retry_us)
            return false;
        static const pw_stream_events stream_events = {
            .version = PW_VERSION_STREAM_EVENTS,
            .destroy = nullptr,
            .state_changed = stream_state_changed,
            .control_info = nullptr,
            .io_changed = nullptr,
            .param_changed = nullptr,
            .add_buffer = nullptr,
            .remove_buffer = nullptr,
            .process = stream_process,
            .drained = nullptr,
            .command = nullptr,
            .trigger_done = nullptr,
        };

        pw_properties *props = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Audio",
            PW_KEY_MEDIA_CATEGORY, "Playback",
            PW_KEY_MEDIA_ROLE, "Speech",
            PW_KEY_MEDIA_NAME, "ThinkSmart speaker prewarm silence",
            PW_KEY_APP_NAME, "thinksmart-speaker-prewarm",
            PW_KEY_NODE_NAME, prewarm_node_name,
            PW_KEY_NODE_DESCRIPTION, "ThinkSmart speaker prewarm silence",
            PW_KEY_TARGET_OBJECT, target_sink_name,
            "node.dont-fallback", "true",
            nullptr);
        // linked to the AEC sink like any output stream, but started inactive: nothing is
        // played and the hardware stays closed until an application stream shows up
        prewarm_stream = pw_stream_new(core, prewarm_node_name, props);
        if (!prewarm_stream) {
            next_stream_retry_us = now + 1'000'000;
            return false;
        }
        pw_stream_add_listener(prewarm_stream, &stream_listener, &stream_events, this);

        uint8_t param_buffer[1024];
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(param_buffer, sizeof(param_buffer));
        spa_audio_info_raw info{};
        info.format = SPA_AUDIO_FORMAT_S16;
        info.rate = 48000;
        info.channels = 2;
        info.position[0] = SPA_AUDIO_CHANNEL_FL;
        info.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod *params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
        const auto flags = static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_INACTIVE |
                                                        PW_STREAM_FLAG_MAP_BUFFERS);
        const int rc = pw_stream_connect(prewarm_stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, params, 1);
        if (rc < 0) {
            log_line("prewarm stream connect failed: %s", strerror(-rc));
            pw_stream_destroy(prewarm_stream);
            prewarm_stream = nullptr;
            next_stream_retry_us = now + 1'000'000;
            return false;
        }
        stream_error = false;
        prewarm_node_id = pw_stream_get_node_id(prewarm_stream);
        log_line("prewarm stream connected (inactive)");
        return true;
    }

    void set_prewarm_active(bool active, uint64_t now) {
        if (!prewarm_stream || prewarm_active == active)
            return;
        const int rc = pw_stream_set_active(prewarm_stream, active);
        if (rc >= 0) {
            prewarm_active = active;
            prewarm_active_since_us = active ? now : 0;
            log_line("prewarm %s", active ? "active" : "paused (idle)");
        }
    }

    void write_warm(bool warm) {
        if (!metadata)
            return;
        const int rc = pw_metadata_set_property(metadata, 0, "speaker-warm",
            "text/plain", warm ? "true" : "false");
        if (rc >= 0) {
            metadata_warm = warm;
            metadata_synced = true;
        }
    }

    void publish_metadata(uint64_t now, bool engaged) {
        if (!metadata)
            return;
        // a stale warm=true must never survive disengagement or a rebind: the next timestamp
        // refresh would otherwise present a cold output path as warm
        const bool warm = engaged && continuous_running_us >= warm_threshold_us;
        if (!metadata_synced || warm != metadata_warm)
            write_warm(warm);
        if (!engaged)
            return;
        // WirePlumber treats a stamp older than 700 ms as cold, so refresh only while engaged;
        // a fully idle helper writes nothing and the stale stamp correctly reads as cold
        if (now >= next_metadata_publish_us) {
            char stamp[32];
            std::snprintf(stamp, sizeof(stamp), "%" PRIu64, now);
            pw_metadata_set_property(metadata, 0, "speaker-warm-updated-usec", "text/plain", stamp);
            next_metadata_publish_us = now + metadata_publish_us;
        }
    }

    void arm_timer(uint64_t interval_us) {
        if (!timer || (timer_armed && timer_interval_us == interval_us))
            return;
        timespec value{};
        timespec interval{};
        value.tv_sec = static_cast<time_t>(interval_us / 1'000'000);
        value.tv_nsec = static_cast<long>(interval_us % 1'000'000) * 1000;
        interval = value;
        pw_loop_update_timer(pw_thread_loop_get_loop(thread_loop), timer, &value, &interval, false);
        timer_armed = true;
        timer_interval_us = interval_us;
    }

    void disarm_timer() {
        if (!timer || !timer_armed)
            return;
        pw_loop_update_timer(pw_thread_loop_get_loop(thread_loop), timer, nullptr, nullptr, false);
        timer_armed = false;
        timer_interval_us = 0;
    }

    void evaluate() {
        const uint64_t now = monotonic_us();

        const bool running = read_alsa_running();
        if (running) {
            if (!running_since_us)
                running_since_us = now;
            continuous_running_us = running_since_us ? now - running_since_us : 0;
        } else {
            running_since_us = 0;
            continuous_running_us = 0;
        }
        alsa_running = running;

        size_t running_applications = 0;
        uint64_t newest_created_us = 0;
        for (const auto &[id, node] : nodes) {
            (void)id;
            if (!relevant_application(node))
                continue;
            newest_created_us = std::max(newest_created_us, node.created_us);
            if (node.has_state && node.state == PW_NODE_STATE_RUNNING)
                ++running_applications;
        }
        if (running_applications)
            last_app_running_us = now;

        if (prewarm_stream && prewarm_active && prewarm_state != PW_STREAM_STATE_STREAMING &&
            prewarm_active_since_us && now - prewarm_active_since_us >= stream_stall_us) {
            log_line("prewarm stream stalled in state %s; recreating", pw_stream_state_as_string(prewarm_state));
            stream_error = true;
        }
        if (stream_error && prewarm_stream) {
            remove_hook(stream_listener);
            pw_stream_flush(prewarm_stream, false);
            pw_stream_disconnect(prewarm_stream);
            pw_stream_destroy(prewarm_stream);
            prewarm_stream = nullptr;
            prewarm_node_id = PW_ID_ANY;
            prewarm_state = PW_STREAM_STATE_UNCONNECTED;
            stream_error = false;
            prewarm_active = false;
            prewarm_active_since_us = 0;
            next_stream_retry_us = now + 1'000'000;
        }
        ensure_stream(now);

        const bool pending_application = newest_created_us && now - newest_created_us < pending_stream_us;
        const bool retain_after_running = last_app_running_us && now - last_app_running_us < idle_release_us;
        const bool want_prewarm = running_applications || pending_application || retain_after_running;
        set_prewarm_active(want_prewarm, now);

        // timer policy: fast while an application stream is present (accurate one-second measurement),
        // slow while the PCM is still settling or kept running by someone else (warm/cold tracking),
        // disarmed when fully idle; registry and node events wake the helper out of the idle state
        const bool measuring = running_applications || pending_application;
        const bool engaged = measuring || prewarm_active || alsa_running;
        publish_metadata(now, engaged);
        if (measuring)
            arm_timer(active_tick_us);
        else if (!prewarm_stream || prewarm_active || alsa_running)
            // a missing stream is retried once per second even while idle
            arm_timer(settle_tick_us);
        else
            disarm_timer();
    }

    bool initialize() {
        pw_init(nullptr, nullptr);
        thread_loop = pw_thread_loop_new("thinksmart-speaker-prewarm", nullptr);
        if (!thread_loop)
            return false;
        if (pw_thread_loop_start(thread_loop) < 0) {
            pw_thread_loop_destroy(thread_loop);
            thread_loop = nullptr;
            return false;
        }
        pw_thread_loop_lock(thread_loop);
        context = pw_context_new(pw_thread_loop_get_loop(thread_loop), nullptr, 0);
        core = context ? pw_context_connect(context, nullptr, 0) : nullptr;
        registry = core ? pw_core_get_registry(core, PW_VERSION_REGISTRY, 0) : nullptr;
        if (!registry) {
            pw_thread_loop_unlock(thread_loop);
            log_line("connect to PipeWire failed");
            shutdown();
            return false;
        }
        static const pw_core_events core_events = {
            .version = PW_VERSION_CORE_EVENTS,
            .info = nullptr,
            .done = nullptr,
            .ping = nullptr,
            .error = [](void *data, uint32_t id, int seq, int res, const char *message) {
                auto &helper = from(data);
                log_line("pipewire error id=%u seq=%d res=%d (%s): %s",
                         id, seq, res, res < 0 ? strerror(-res) : "ok", message ? message : "unknown");
                if (id == PW_ID_CORE || res == -EPIPE) {
                    helper.connection_lost = true;
                    // SIGTERM is blocked in every thread, so this is caught by sigwait in main
                    kill(getpid(), SIGTERM);
                }
            },
            .remove_id = nullptr,
            .bound_id = nullptr,
            .add_mem = nullptr,
            .remove_mem = nullptr,
            .bound_props = nullptr,
        };
        pw_core_add_listener(core, &core_listener, &core_events, this);
        static const pw_registry_events registry_events = {
            .version = PW_VERSION_REGISTRY_EVENTS,
            .global = [](void *data, uint32_t id, uint32_t, const char *type, uint32_t, const spa_dict *props) {
                from(data).registry_global(id, type, props);
            },
            .global_remove = [](void *data, uint32_t id) {
                from(data).registry_global_remove(id);
            },
        };
        pw_registry_add_listener(registry, &registry_listener, &registry_events, this);

        timer = pw_loop_add_timer(pw_thread_loop_get_loop(thread_loop),
                                  [](void *data, uint64_t) { from(data).evaluate(); }, this);
        ensure_stream(monotonic_us());
        evaluate();
        pw_thread_loop_unlock(thread_loop);
        log_line("started");
        return true;
    }

    void shutdown() {
        if (!thread_loop)
            return;
        pw_thread_loop_lock(thread_loop);
        if (prewarm_stream) {
            remove_hook(stream_listener);
            pw_stream_flush(prewarm_stream, false);
            pw_stream_disconnect(prewarm_stream);
            pw_stream_destroy(prewarm_stream);
            prewarm_stream = nullptr;
        }
        if (timer) {
            pw_loop_destroy_source(pw_thread_loop_get_loop(thread_loop), timer);
            timer = nullptr;
        }
        for (auto &[id, watch] : watchers) {
            (void)id;
            remove_hook(watch.listener);
            if (watch.proxy)
                pw_proxy_destroy(watch.proxy);
        }
        watchers.clear();
        if (metadata) {
            if (metadata_warm)
                write_warm(false);
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(metadata));
            metadata = nullptr;
            metadata_id = 0;
            metadata_synced = false;
        }
        if (registry) {
            remove_hook(registry_listener);
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(registry));
            registry = nullptr;
        }
        if (core) {
            remove_hook(core_listener);
            pw_core_disconnect(core);
            core = nullptr;
        }
        if (context) {
            pw_context_destroy(context);
            context = nullptr;
        }
        pw_thread_loop_unlock(thread_loop);
        pw_thread_loop_stop(thread_loop);
        pw_thread_loop_destroy(thread_loop);
        thread_loop = nullptr;
    }
};

} // namespace

int main() {
    // block the termination signals before any thread starts and wait for them
    // synchronously: no polling loop, the process sleeps in sigwait until systemd
    // stops it or the PipeWire connection error handler raises SIGTERM
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    Helper helper;
    if (!helper.initialize())
        return 1;
    int received = 0;
    sigwait(&signals, &received);
    helper.shutdown();
    return helper.connection_lost ? 1 : 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_capture.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

namespace wake {
namespace {

constexpr const char *kAudioName = "org.thinksmart.Audio1";
constexpr const char *kAudioPath = "/org/thinksmart/Audio1";
constexpr const char *kAudioInterface = "org.thinksmart.Audio1";
constexpr const char *kAudioTarget = "thinksmart.aec.source";
constexpr const char *kStreamName = "thinksmart.wake.capture";
constexpr int kStatusTimeoutMs = 1500;
constexpr int64_t kReconnectMinMs = 200;
constexpr int64_t kReconnectMaxMs = 2000;
constexpr int kWatchdogMs = 100;
constexpr int64_t kStallMs = 1500;

bool lookupBool(GVariant *dict, const char *key, bool &out) {
    GVariant *value = g_variant_lookup_value(dict, key, G_VARIANT_TYPE_BOOLEAN);
    if (!value) return false;
    out = g_variant_get_boolean(value);
    g_variant_unref(value);
    return true;
}

GVariant *dictOf(GVariant *status) {
    if (!status) return nullptr;
    if (g_variant_is_of_type(status, G_VARIANT_TYPE("a{sv}"))) return g_variant_ref(status);
    if (g_variant_is_of_type(status, G_VARIANT_TYPE_TUPLE) && g_variant_n_children(status) == 1) {
        GVariant *child = g_variant_get_child_value(status, 0);
        if (g_variant_is_of_type(child, G_VARIANT_TYPE("a{sv}"))) return child;
        g_variant_unref(child);
    }
    return nullptr;
}

}  // namespace

bool parseAudioHealth(GVariant *status, AudioHealth &health) {
    GVariant *dict = dictOf(status);
    if (!dict) return false;
    AudioHealth next;
    const bool complete = lookupBool(dict, "Healthy", next.healthy) &&
                          lookupBool(dict, "EnhancementEnabled", next.enhancementEnabled) &&
                          lookupBool(dict, "AecEnabled", next.aecEnabled) &&
                          lookupBool(dict, "CaptureActive", next.captureActive) &&
                          lookupBool(dict, "EnhancementActive", next.enhancementActive);
    g_variant_unref(dict);
    if (!complete) return false;
    health = next;
    return true;
}

CaptureCore::CaptureCore(Consume consume, size_t capacity)
    : consume_(std::move(consume)), capacity_(capacity ? capacity : kCaptureCapacity), ring_(capacity_),
      tags_(capacity_), staging_(kCaptureBlock) {}

CaptureCore::~CaptureCore() = default;

bool CaptureCore::runningLocked() const {
    return enabled_ && health_.healthy && health_.enhancementEnabled && health_.aecEnabled;
}

void CaptureCore::bumpLocked() {
    uint64_t old = epoch_.load();
    while (!epoch_.compare_exchange_weak(old, ((old >> 1) + 1) * 2 + listening_)) {}
}

void CaptureCore::reconcileLocked() {
    const bool listen = runningLocked() && health_.captureActive && health_.enhancementActive &&
                        streamValid_ && sourceValid_;
    if (listen != listening_) {
        listening_ = listen;
        bumpLocked();
    }
}

void CaptureCore::setEnabled(bool on) {
    std::lock_guard<std::mutex> delivery(delivery_);
    std::lock_guard<std::mutex> lock(state_);
    if (enabled_ == on) return;
    enabled_ = on;
    error_.clear();
    connected_ = listening_ = false;
    streamValid_ = sourceValid_ = false;
    bumpLocked();
}

CaptureCore::Action CaptureCore::update(const AudioHealth &health) {
    std::lock_guard<std::mutex> lock(state_);
    health_ = health;
    const bool wasConnected = connected_;
    connected_ = runningLocked();
    reconcileLocked();
    if (!connected_) {
        if (wasConnected) bumpLocked();
        return Action::Disconnect;
    }
    return wasConnected ? Action::None : Action::Connect;
}

void CaptureCore::setStream(bool valid, std::string error) {
    std::lock_guard<std::mutex> lock(state_);
    if (streamValid_ == valid && (valid || error_ == error)) return;
    streamValid_ = valid;
    error_ = std::move(error);
    reconcileLocked();
}

void CaptureCore::setSource(bool valid, std::string error) {
    std::lock_guard<std::mutex> lock(state_);
    if (sourceValid_ == valid && (valid || error_ == error)) return;
    sourceValid_ = valid;
    error_ = std::move(error);
    reconcileLocked();
}

CaptureCore::Action CaptureCore::streamLost(std::string error) {
    std::lock_guard<std::mutex> lock(state_);
    error_ = std::move(error);
    streamValid_ = false;
    sourceValid_ = false;
    connected_ = false;
    listening_ = false;
    bumpLocked();
    return runningLocked() ? Action::Connect : Action::Disconnect;
}

void CaptureCore::push(const Sample *pcm, size_t count) {
    if (!pcm || count == 0) return;
    const uint64_t permit = epoch_.load(std::memory_order_acquire);
    if (!(permit & 1)) return;
    const size_t write = write_.load(std::memory_order_relaxed);
    const size_t read = read_.load(std::memory_order_acquire);
    if (count > capacity_ - (write - read)) {
        markDiscontinuity(Discontinuity::RingOverflow);
        return;
    }
    size_t offset = 0;
    while (offset < count) {
        const size_t slot = (write + offset) % capacity_;
        const size_t chunk = std::min(count - offset, capacity_ - slot);
        std::memcpy(ring_.data() + slot, pcm + offset, chunk * sizeof(Sample));
        std::fill_n(tags_.begin() + static_cast<std::ptrdiff_t>(slot), chunk, permit);
        offset += chunk;
    }
    write_.store(write + count, std::memory_order_release);
    sampledEpoch_.store(permit, std::memory_order_release);
    samples_.fetch_add(count, std::memory_order_relaxed);
}

void CaptureCore::markDiscontinuity(Discontinuity reason) {
    auto active = epoch_.load();
    if (!(active & 1) || !epoch_.compare_exchange_strong(active, active + 2)) return;
    if (reason == Discontinuity::RingOverflow)
        ++ringOverflows_;
    else
        ++upstreamDiscontinuities_;
}

bool CaptureCore::drain() {
    if (!consume_) return false;
    bool delivered = false;
    const size_t write = write_.load(std::memory_order_acquire);
    size_t read = read_.load(std::memory_order_relaxed);
    while (read != write) {
        const auto current = epoch_.load();
        while (read != write && tags_[read % capacity_] != current) ++read;
        read_.store(read, std::memory_order_release);
        if (write - read < kCaptureBlock) break;
        const size_t slot = read % capacity_;
        const size_t first = std::min(capacity_ - slot, kCaptureBlock);
        std::copy_n(ring_.data() + slot, first, staging_.data());
        std::copy_n(ring_.data(), kCaptureBlock - first, staging_.data() + first);
        read += kCaptureBlock;
        read_.store(read, std::memory_order_release);
        std::lock_guard<std::mutex> delivery(delivery_);
        if (epoch_.load() != current) continue;
        consume_(current >> 1, staging_.data(), kCaptureBlock);
        delivered = true;
    }
    return delivered;
}

CaptureStatus CaptureCore::status() const {
    std::lock_guard<std::mutex> lock(state_);
    CaptureStatus out;
    out.audioHealthy = health_.healthy;
    out.connected = connected_;
    const auto current = epoch_.load();
    out.listening = listening_ && sampledEpoch_.load() == current;
    out.generation = current >> 1;
    out.upstreamDiscontinuities = upstreamDiscontinuities_.load();
    out.ringOverflows = ringOverflows_.load();
    out.dropped = out.upstreamDiscontinuities + out.ringOverflows;
    out.samples = samples_.load();
    out.error = error_;
    return out;
}

struct AudioCapture::Impl : std::enable_shared_from_this<AudioCapture::Impl> {
    struct LinkInfo {
        uint32_t input = PW_ID_ANY;
        uint32_t output = PW_ID_ANY;
        bool active = false;
        spa_hook hook{};
        pw_link *link = nullptr;
    };

    struct Session {
        Impl *owner = nullptr;
        pw_thread_loop *loop = nullptr;
        pw_context *context = nullptr;
        pw_core *core = nullptr;
        pw_stream *stream = nullptr;
        pw_registry *registry = nullptr;
        spa_hook coreHook{};
        spa_hook registryHook{};
        spa_hook streamHook{};
        pw_core_events coreEvents{};
        pw_registry_events registryEvents{};
        pw_stream_events streamEvents{};
        std::map<uint32_t, LinkInfo> links;
        std::map<uint32_t, uint32_t> nodes;
        uint32_t targetNode = PW_ID_ANY;
        uint32_t targetCount = 0;
        uint32_t streamNode = PW_ID_ANY;
        std::atomic<bool> failed{false};
        bool started = false;
        ~Session() { stop(); }

        static void onGlobal(void *data, uint32_t id, uint32_t, const char *type, uint32_t, const spa_dict *props);
        static void onRemove(void *data, uint32_t id);
        static void onStreamState(void *data, pw_stream_state, pw_stream_state state, const char *message);
        static void onProcess(void *data);
        static void onCoreError(void *data, uint32_t id, int, int res, const char *message);
        static void onLinkInfo(void *data, const pw_link_info *info);

        void evaluate();
        bool start();
        void stop();
        void drop(uint32_t id);
        void markFailed(const char *reason);
    };

    GDBusConnection *bus = nullptr;
    std::unique_ptr<CaptureCore> core;
    std::unique_ptr<Session> session;

    int efd = -1;
    std::atomic<bool> pending{false};
    std::atomic<bool> quitting{false};
    std::thread worker;

    bool enabled = false;
    bool owner = false;
    AudioHealth health;
    bool haveHealth = false;
    guint watchdog = 0;
    guint ownerSub = 0;
    guint signalSub = 0;
    std::string subscriptionSender;
    uint64_t sequence = 0;
    struct Query { std::weak_ptr<Impl> instance; uint64_t serial; };
    gint64 refreshAt = 0;
    int64_t backoffMs = 0;
    gint64 retryAt = 0;
    uint64_t lastSamples = 0;
    uint64_t lastDropped = 0;
    int overflowTicks = 0;
    gint64 lastSampleAt = 0;

    void wake();

    bool viable() const { return enabled && owner && haveHealth && health.healthy && health.enhancementEnabled && health.aecEnabled; }

    void teardown() {
        session.reset();
        core->setStream(false, {});
        core->setSource(false, {});
    }

    void failed(int64_t now, const char *reason) {
        teardown();
        core->streamLost(reason);
        haveHealth = false;
        backoffMs = backoffMs ? std::min<int64_t>(backoffMs * 2, kReconnectMaxMs) : kReconnectMinMs;
        retryAt = now + backoffMs * 1000;
        refreshAt = retryAt;
    }

    void watchdogTick() {
        const int64_t now = g_get_monotonic_time();
        if (refreshAt && now >= refreshAt) requestStatus();
        if (!viable()) return;
        const CaptureStatus snapshot = core->status();
        if (!session) {
            if (now < retryAt) return;
            session = std::make_unique<Session>();
            session->owner = this;
            if (!session->start()) {
                failed(now, "Cannot connect to PipeWire");
                return;
            }
            lastSamples = snapshot.samples;
            lastDropped = snapshot.ringOverflows;
            overflowTicks = 0;
            lastSampleAt = now;
            return;
        }
        if (session->failed) {
            failed(now, "PipeWire disconnected");
            return;
        }
        if (snapshot.samples != lastSamples) {
            lastSamples = snapshot.samples;
            lastSampleAt = now;
            backoffMs = 0;
        }
        overflowTicks = snapshot.ringOverflows != lastDropped ? overflowTicks + 1 : 0;
        lastDropped = snapshot.ringOverflows;
        if (overflowTicks >= 2 || now - lastSampleAt > kStallMs * 1000)
            failed(now, overflowTicks >= 2 ? "Repeated capture gaps" : "Capture stalled");
    }

    void subscribeOwner(const char *uniqueName);
    void unsubscribeOwner();
    void dispatch(uint64_t serial, GVariant *status);
    void requestStatus();

    static void onAppeared(GDBusConnection *, const gchar *, const gchar *name, gpointer data);
    static void onVanished(GDBusConnection *, const gchar *name, gpointer data);
    static void onSignal(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *, GVariant *,
                         gpointer data);
    static void onReply(GObject *source, GAsyncResult *result, gpointer data);
};

void AudioCapture::Impl::wake() {
    if (pending.exchange(true, std::memory_order_acq_rel)) return;
    const uint64_t one = 1;
    const ssize_t ignored = write(efd, &one, sizeof(one));
    (void)ignored;
}

void AudioCapture::Impl::Session::evaluate() {
    if (failed) return;
    std::string error;
    if (targetNode == PW_ID_ANY || targetCount != 1) {
        error = targetCount > 1 ? "ambiguous source node" : "missing source node";
    } else if (streamNode == PW_ID_ANY) {
        error = "missing stream node";
    } else {
        size_t matched = 0;
        bool active = false;
        bool wrong = false;
        for (const auto &entry : links) {
            const LinkInfo &link = entry.second;
            if (link.input != streamNode) continue;
            ++matched;
            if (link.output != targetNode) wrong = true;
            if (link.active) active = true;
        }
        if (matched == 0) error = "link not established";
        else if (wrong) error = "wrong link source";
        else if (!active) error = "link inactive";
    }
    owner->core->setSource(error.empty(), error);
}

void AudioCapture::Impl::Session::markFailed(const char *reason) {
    failed = true;
    owner->core->setSource(false, reason);
    owner->core->streamLost(reason);
    owner->core->setStream(false, reason);
}

void AudioCapture::Impl::Session::onGlobal(void *data, uint32_t id, uint32_t, const char *type, uint32_t,
                                           const spa_dict *props) {
    auto *self = static_cast<Session *>(data);
    if (!props || !type || self->failed) return;
    if (!std::strcmp(type, PW_TYPE_INTERFACE_Node)) {
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        if (!name) return;
        if (!std::strcmp(name, kAudioTarget)) {
            self->nodes[id] = id;
            ++self->targetCount;
            self->targetNode = self->targetCount == 1 ? id : PW_ID_ANY;
        }
        self->evaluate();
        return;
    }
    if (!std::strcmp(type, PW_TYPE_INTERFACE_Link)) {
        LinkInfo &slot = self->links[id];
        const char *value = spa_dict_lookup(props, PW_KEY_LINK_OUTPUT_NODE);
        slot.output = value ? static_cast<uint32_t>(g_ascii_strtoull(value, nullptr, 10)) : PW_ID_ANY;
        value = spa_dict_lookup(props, PW_KEY_LINK_INPUT_NODE);
        slot.input = value ? static_cast<uint32_t>(g_ascii_strtoull(value, nullptr, 10)) : PW_ID_ANY;
        slot.link = static_cast<pw_link *>(pw_registry_bind(self->registry, id, PW_TYPE_INTERFACE_Link,
                                                            PW_VERSION_LINK, 0));
        if (slot.link) {
            static const pw_link_events events = [] {
                pw_link_events created{};
                created.version = PW_VERSION_LINK_EVENTS;
                created.info = onLinkInfo;
                return created;
            }();
            pw_link_add_listener(slot.link, &slot.hook, &events, self);
        }
        self->evaluate();
    }
}

void AudioCapture::Impl::Session::onLinkInfo(void *data, const pw_link_info *info) {
    auto *self = static_cast<Session *>(data);
    if (!info || self->failed) return;
    auto it = self->links.find(info->id);
    if (it == self->links.end()) return;
    it->second.input = info->input_node_id;
    it->second.output = info->output_node_id;
    it->second.active = info->state == PW_LINK_STATE_ACTIVE;
    self->evaluate();
}

void AudioCapture::Impl::Session::drop(uint32_t id) {
    auto it = links.find(id);
    if (it == links.end()) return;
    if (it->second.link) {
        spa_hook_remove(&it->second.hook);
        pw_proxy_destroy(reinterpret_cast<pw_proxy *>(it->second.link));
    }
    links.erase(it);
}

void AudioCapture::Impl::Session::onRemove(void *data, uint32_t id) {
    auto *self = static_cast<Session *>(data);
    if (self->failed) return;
    self->drop(id);
    if (self->nodes.erase(id)) {
        if (self->targetCount) --self->targetCount;
        self->targetNode = self->targetCount == 1 ? self->nodes.begin()->first : PW_ID_ANY;
        if (self->targetCount != 1) self->targetNode = PW_ID_ANY;
    }
    self->evaluate();
}

void AudioCapture::Impl::Session::onStreamState(void *data, pw_stream_state, pw_stream_state state,
                                                 const char *message) {
    auto *self = static_cast<Session *>(data);
    if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
        self->streamNode = pw_stream_get_node_id(self->stream);
        self->owner->core->setStream(state == PW_STREAM_STATE_STREAMING, {});
        self->evaluate();
        return;
    }
    if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
        self->markFailed(message ? message : "stream disconnected");
}

void AudioCapture::Impl::Session::onCoreError(void *data, uint32_t id, int, int res, const char *message) {
    auto *self = static_cast<Session *>(data);
    if (id != PW_ID_CORE) return;
    (void)res;
    self->markFailed(message ? message : "pipewire core error");
}

void AudioCapture::Impl::Session::onProcess(void *data) {
    auto *self = static_cast<Session *>(data);
    if (self->failed || !self->stream) return;
    pw_buffer *buffer = pw_stream_dequeue_buffer(self->stream);
    if (!buffer) return;
    spa_buffer *spa = buffer->buffer;
    bool usable = false;
    if (spa && spa->n_datas) {
        spa_data &chunk = spa->datas[0];
        const uint32_t offset = chunk.chunk ? chunk.chunk->offset : 0;
        const uint32_t size = chunk.chunk ? chunk.chunk->size : 0;
        const int32_t stride = chunk.chunk && chunk.chunk->stride ? chunk.chunk->stride
                                                                 : static_cast<int32_t>(sizeof(Sample));
        bool header = false;
        if (spa->n_metas) {
            void *meta = spa_buffer_find_meta_data(spa, SPA_META_Header, sizeof(spa_meta_header));
            if (meta) {
                const auto *info = static_cast<const spa_meta_header *>(meta);
                header = info->flags & (SPA_META_HEADER_FLAG_CORRUPTED | SPA_META_HEADER_FLAG_GAP);
            }
        }
        const bool corrupted = chunk.chunk && (chunk.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED);
        const bool empty = chunk.chunk && (chunk.chunk->flags & SPA_CHUNK_FLAG_EMPTY);
        if ((!size || empty) && chunk.chunk && !header && !corrupted) {
            pw_stream_queue_buffer(self->stream, buffer);
            return;
        }
        if (size && !header && !corrupted && !empty &&
            chunk.data && (offset % sizeof(Sample)) == 0 &&
                   (size % sizeof(Sample)) == 0 && offset <= chunk.maxsize && size <= chunk.maxsize - offset &&
                   stride == sizeof(Sample)) {
            const auto *pcm = reinterpret_cast<const Sample *>(static_cast<const uint8_t *>(chunk.data) + offset);
            self->owner->core->push(pcm, size / sizeof(Sample));
            usable = true;
        }
    }
    pw_stream_queue_buffer(self->stream, buffer);
    if (!usable) self->owner->core->markDiscontinuity(CaptureCore::Discontinuity::Upstream);
    self->owner->wake();
}

bool AudioCapture::Impl::Session::start() {
    loop = pw_thread_loop_new("thinksmart-wake-capture", nullptr);
    if (!loop) return false;
    context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
    if (!context) return false;
    core = pw_context_connect(context, nullptr, 0);
    if (!core) return false;
    coreEvents.version = PW_VERSION_CORE_EVENTS;
    coreEvents.error = onCoreError;
    pw_core_add_listener(core, &coreHook, &coreEvents, this);
    registryEvents.version = PW_VERSION_REGISTRY_EVENTS;
    registryEvents.global = onGlobal;
    registryEvents.global_remove = onRemove;
    registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
    if (!registry) return false;
    pw_registry_add_listener(registry, &registryHook, &registryEvents, this);
    if (pw_thread_loop_start(loop) < 0) return false;
    started = true;

    pw_properties *props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                                             PW_KEY_MEDIA_ROLE, "Communication", PW_KEY_NODE_NAME, kStreamName,
                                             PW_KEY_APP_NAME, "ThinkSmart Wake", nullptr);
    pw_properties_set(props, PW_KEY_TARGET_OBJECT, kAudioTarget);
    pw_properties_set(props, "node.dont-fallback", "true");
    pw_properties_set(props, "node.dont-move", "true");
    pw_properties_set(props, "node.pause-on-idle", "true");
    pw_thread_loop_lock(loop);
    stream = pw_stream_new(core, kStreamName, props);
    if (!stream) {
        pw_thread_loop_unlock(loop);
        return false;
    }
    streamEvents.version = PW_VERSION_STREAM_EVENTS;
    streamEvents.state_changed = onStreamState;
    streamEvents.process = onProcess;
    pw_stream_add_listener(stream, &streamHook, &streamEvents, this);
    uint8_t bytes[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(bytes, sizeof(bytes));
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_S16_LE;
    info.rate = 16000;
    info.channels = 1;
    info.position[0] = SPA_AUDIO_CHANNEL_MONO;
    const spa_pod *params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    const int result =
        pw_stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                          pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);
    pw_thread_loop_unlock(loop);
    return result >= 0;
}

void AudioCapture::Impl::Session::stop() {
    if (started) pw_thread_loop_stop(loop);
    for (auto &entry : links) {
        if (!entry.second.link) continue;
        spa_hook_remove(&entry.second.hook);
        pw_proxy_destroy(reinterpret_cast<pw_proxy *>(entry.second.link));
    }
    links.clear();
    nodes.clear();
    if (stream) {
        spa_hook_remove(&streamHook);
        pw_stream_destroy(stream);
        stream = nullptr;
    }
    if (registry) {
        spa_hook_remove(&registryHook);
        pw_proxy_destroy(reinterpret_cast<pw_proxy *>(registry));
        registry = nullptr;
    }
    if (core) {
        spa_hook_remove(&coreHook);
        pw_core_disconnect(core);
        core = nullptr;
    }
    if (context) {
        pw_context_destroy(context);
        context = nullptr;
    }
    if (loop) {
        pw_thread_loop_destroy(loop);
        loop = nullptr;
    }
}

void AudioCapture::Impl::subscribeOwner(const char *uniqueName) {
    unsubscribeOwner();
    if (!uniqueName || !*uniqueName) return;
    subscriptionSender = uniqueName;
    signalSub = g_dbus_connection_signal_subscribe(bus, subscriptionSender.c_str(), kAudioInterface, "StatusChanged",
                                                    kAudioPath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, onSignal, this,
                                                    nullptr);
}

void AudioCapture::Impl::unsubscribeOwner() {
    if (signalSub) {
        g_dbus_connection_signal_unsubscribe(bus, signalSub);
        signalSub = 0;
    }
    subscriptionSender.clear();
}

void AudioCapture::Impl::onAppeared(GDBusConnection *, const gchar *, const gchar *unique, gpointer data) {
    auto *self = static_cast<Impl *>(data);
    self->owner = true;
    self->haveHealth = false;
    self->core->update({});
    self->teardown();
    self->subscribeOwner(unique);
    self->requestStatus();
}

void AudioCapture::Impl::onVanished(GDBusConnection *, const gchar *, gpointer data) {
    auto *self = static_cast<Impl *>(data);
    self->owner = false;
    self->haveHealth = false;
    self->health = AudioHealth();
    self->sequence += 1;
    self->unsubscribeOwner();
    self->core->update(AudioHealth());
    self->teardown();
}

void AudioCapture::Impl::onSignal(GDBusConnection *, const gchar *sender, const gchar *, const gchar *, const gchar *,
                                  GVariant *parameters, gpointer data) {
    auto *self = static_cast<Impl *>(data);
    if (sender && self->subscriptionSender == sender) self->dispatch(++self->sequence, parameters);
}

void AudioCapture::Impl::dispatch(uint64_t serial, GVariant *status) {
    if (!owner || serial != sequence) return;
    health = {};
    haveHealth = parseAudioHealth(status, health);
    refreshAt = haveHealth ? 0 : g_get_monotonic_time() + 500000;
    if (core->update(health) == CaptureCore::Action::Disconnect) teardown();
}

void AudioCapture::Impl::onReply(GObject *source, GAsyncResult *result, gpointer data) {
    std::unique_ptr<Query> query(static_cast<Query *>(data));
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
    if (auto self = query->instance.lock()) self->dispatch(query->serial, reply);
    if (reply) g_variant_unref(reply);
}

void AudioCapture::Impl::requestStatus() {
    refreshAt = 0;
    if (!owner || subscriptionSender.empty()) return;
    g_dbus_connection_call(bus, subscriptionSender.c_str(), kAudioPath, kAudioInterface, "GetStatus", nullptr,
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, kStatusTimeoutMs, nullptr,
                           onReply, new Query{weak_from_this(), ++sequence});
}

AudioCapture::AudioCapture(GDBusConnection *session, Consume consume) {
    auto impl = std::make_shared<Impl>();
    impl->bus = session;
    impl->core = std::make_unique<CaptureCore>(std::move(consume));
    impl->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (impl->efd < 0) throw std::runtime_error("capture unavailable");
    Impl *raw = impl.get();
    impl->worker = std::thread([raw] {
        while (!raw->quitting.load(std::memory_order_acquire)) {
            raw->core->drain();
            pollfd fd{raw->efd, POLLIN, 0};
            const int ready = poll(&fd, 1, -1);
            if (ready <= 0) continue;
            uint64_t value = 0;
            const ssize_t ignored = read(raw->efd, &value, sizeof(value));
            (void)ignored;
            raw->pending.store(false, std::memory_order_release);
        }
    });
    impl->watchdog = g_timeout_add(kWatchdogMs, [](gpointer data) -> gboolean {
        auto *self = static_cast<Impl *>(data);
        if (self->quitting.load(std::memory_order_acquire)) return G_SOURCE_REMOVE;
        self->watchdogTick();
        return G_SOURCE_CONTINUE;
    }, impl.get());
    if (session)
        impl->ownerSub = g_bus_watch_name_on_connection(session, kAudioName, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                        Impl::onAppeared, Impl::onVanished, impl.get(), nullptr);
    impl_ = impl;
}

AudioCapture::~AudioCapture() {
    if (!impl_) return;
    Impl *raw = impl_.get();
    raw->quitting.store(true, std::memory_order_release);
    if (raw->watchdog) {
        g_source_remove(raw->watchdog);
        raw->watchdog = 0;
    }
    if (raw->ownerSub) {
        g_bus_unwatch_name(raw->ownerSub);
        raw->ownerSub = 0;
    }
    raw->unsubscribeOwner();
    raw->teardown();
    raw->wake();
    if (raw->worker.joinable()) raw->worker.join();
    if (raw->efd >= 0) {
        close(raw->efd);
        raw->efd = -1;
    }
    impl_.reset();
}

void AudioCapture::setEnabled(bool on) {
    Impl *raw = impl_.get();
    if (raw->enabled == on) return;
    raw->enabled = on;
    raw->core->setEnabled(on);
    raw->haveHealth = false;
    if (!on) {
        raw->teardown();
        raw->backoffMs = 0;
        raw->retryAt = 0;
    } else {
        raw->requestStatus();
    }
    raw->wake();
}

CaptureStatus AudioCapture::status() const { return impl_->core->status(); }

}  // namespace wake

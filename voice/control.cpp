// SPDX-License-Identifier: GPL-3.0-or-later
#include "bus.hpp"
#include "processor.hpp"
#include <pipewire/pipewire.h>
#include <pipewire/thread-loop.h>
#include <spa/param/audio/format-utils.h>
#include <glib-unix.h>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <unistd.h>

static constexpr char xml[] = R"(<node><interface name="org.thinksmart.Audio1">
<method name="GetStatus"><arg type="a{sv}" direction="out"/></method>
<method name="SetEnabled"><arg type="a{sb}" direction="in"/><arg type="a{sv}" direction="out"/></method>
<signal name="StatusChanged"><arg type="a{sv}"/></signal></interface></node>)";

static std::string serialize(Settings s) {
    return std::string("{\"AecEnabled\":") + (s.aec ? "true" : "false") +
           ",\"EnhancementEnabled\":" + (s.enhancement ? "true" : "false") + "}\n";
}

static Settings parse(const char *data, size_t length) {
    if (memchr(data, '\0', length)) throw std::runtime_error("Invalid audio-control.json");
    std::string value(data, length);
    static const char *pattern =
        "\\A\\s*\\{\\s*\"(AecEnabled|EnhancementEnabled)\"\\s*:\\s*(true|false)\\s*,"
        "\\s*\"(AecEnabled|EnhancementEnabled)\"\\s*:\\s*(true|false)\\s*\\}\\s*\\z";
    GError *err = nullptr;
    GRegex *re = g_regex_new(pattern, GRegexCompileFlags(G_REGEX_OPTIMIZE), GRegexMatchFlags(0), &err);
    if (!re) {
        std::string msg = err ? err->message : "regex";
        if (err) g_error_free(err);
        throw std::runtime_error(msg);
    }
    GMatchInfo *match = nullptr;
    gboolean ok = g_regex_match(re, value.c_str(), GRegexMatchFlags(0), &match);
    Settings s;
    bool good = false;
    if (ok) {
        gchar *k1 = g_match_info_fetch(match, 1);
        gchar *v1 = g_match_info_fetch(match, 2);
        gchar *k2 = g_match_info_fetch(match, 3);
        gchar *v2 = g_match_info_fetch(match, 4);
        if (strcmp(k1, k2) != 0) {
            good = true;
            auto key = [&](const char *k, bool v) {
                if (!strcmp(k, aecKey)) s.aec = v;
                else if (!strcmp(k, enhancementKey)) s.enhancement = v;
                else good = false;
            };
            key(k1, !strcmp(v1, "true"));
            key(k2, !strcmp(v2, "true"));
        }
        g_free(k1); g_free(v1); g_free(k2); g_free(v2);
    }
    if (match) g_match_info_free(match);
    g_regex_unref(re);
    if (!good) throw std::runtime_error("Invalid audio-control.json");
    return s;
}

static Settings load(const char *file) {
    gchar *data = nullptr;
    gsize length;
    GError *error = nullptr;
    if (!g_file_get_contents(file, &data, &length, &error)) {
        bool noent = g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT);
        if (error) g_error_free(error);
        if (noent) return {};
        throw std::runtime_error("Cannot read audio-control.json");
    }
    Settings s;
    try {
        s = parse(data, length);
    } catch (...) {
        g_free(data);
        throw;
    }
    g_free(data);
    return s;
}

struct Lock {
    pw_thread_loop *loop;
    explicit Lock(pw_thread_loop *l) : loop(l) { pw_thread_loop_lock(loop); }
    ~Lock() { pw_thread_loop_unlock(loop); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
};

struct Snapshot {
    Settings settings;
    bool reference = false, capturing = false;
    bool aecActive = false, enhancementActive = false;
    bool healthy = false;
    std::string lastError;
};

struct Audio {
    const char *file;
    std::unique_ptr<Processor> dsp;
    GDBusConnection *bus = session();
    pw_thread_loop *tloop = pw_thread_loop_new("thinksmart-audio", nullptr);
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    spa_hook coreListener{};
    pw_core_events coreEvents{};
    struct StreamCtx { Audio *audio; int index; };
    StreamCtx ctx[3] = {{this, 0}, {this, 1}, {this, 2}};
    pw_stream *streams[3] = {nullptr, nullptr, nullptr};
    pw_stream *&mic = streams[0];
    pw_stream *&monitor = streams[1];
    pw_stream *&source = streams[2];
    spa_hook listeners[3]{}, registryListener{};
    pw_stream_events events[3]{};
    pw_registry_events registryEvents{};
    uint32_t nodes[3] = {PW_ID_ANY, PW_ID_ANY, PW_ID_ANY};
    const char *targets[3] = {"thinksmart.hw.mic", "thinksmart.hw.spk", "thinksmart.aec.sink"};
    const char *names[3] = {"thinksmart.aec.capture", "thinksmart.aec.reference", "thinksmart.aec.source"};
    bool streamFailed[3] = {false, false, false};
    gint64 streamFailedAt[3] = {0, 0, 0};
    std::string configError, dspFailure;
    bool gateFailed = false, recoveringCapture = false;
    gint64 lastRender = 0, lastCapture = 0, requested = 0;
    GVariant *previous = nullptr;
    std::set<uint32_t> consumers;
    bool active(pw_stream *s) const { return s && pw_stream_get_state(s,nullptr) == PW_STREAM_STATE_STREAMING; }
    bool reference() const { return lastRender && g_get_monotonic_time() - lastRender < 100000; }
    bool capturing() const { return lastCapture && g_get_monotonic_time() - lastCapture < 150000; }
    std::string dspError() const {
        if (!dspFailure.empty()) return dspFailure;
        if (gateFailed) return "Cannot switch microphone";
        for (int i=0;i<3;i++) {
            if (streamFailed[i]) return std::string("Stream disconnected: ")+(i==0?"capture":i==1?"reference":"source");
            if (nodes[i]==PW_ID_ANY) return std::string("Missing ")+targets[i];
        }
        if (requested && (recoveringCapture || g_get_monotonic_time() - std::max(requested, lastCapture) > 500000)) return "Microphone stalled";
        if (dsp->settings.aec && pw_stream_get_state(monitor,nullptr) < PW_STREAM_STATE_PAUSED) return "Reference unavailable";
        return {};
    }
    Snapshot snapshot() {
        Lock lock(tloop);
        Snapshot s;
        s.settings = dsp->settings;
        auto dspErr = dspError();
        s.reference = reference();
        s.capturing = capturing();
        s.aecActive = s.reference && s.capturing && dspErr.empty();
        s.enhancementActive = dsp->settings.enhancement && s.capturing && dspErr.empty();
        s.healthy = dspErr.empty() && configError.empty();
        s.lastError = dspErr.empty() ? configError : dspErr;
        return s;
    }
    GVariant *format(const Snapshot &s) {
        GVariantBuilder b;
        g_variant_builder_init(&b,G_VARIANT_TYPE("a{sv}"));
        auto add = [&](const char *key, bool value){g_variant_builder_add(&b,"{sv}",key,g_variant_new_boolean(value));};
        add(aecKey,s.settings.aec);
        add(enhancementKey,s.settings.enhancement);
        add("ReferenceActive",s.reference);
        add("CaptureActive",s.capturing);
        add("AecActive",s.aecActive);
        add("EnhancementActive",s.enhancementActive);
        add("Healthy",s.healthy);
        g_variant_builder_add(&b,"{sv}","LastError",g_variant_new_string(s.lastError.c_str()));
        return g_variant_new("(a{sv})",&b);
    }
    GVariant *status() { return format(snapshot()); }
    void notify() {
        auto now = g_variant_ref_sink(status());
        bool changed = !previous || !g_variant_equal(previous,now);
        if (changed) {
            if (previous) g_variant_unref(previous);
            previous = g_variant_ref(now);
        }
        if (changed) g_dbus_connection_emit_signal(bus,nullptr,path,name,"StatusChanged",now,nullptr);
        g_variant_unref(now);
    }
    static bool authorized(GDBusConnection *conn, GDBusMethodInvocation *inv) {
        const char *sender = g_dbus_method_invocation_get_sender(inv);
        if (!sender) return false;
#ifdef VOICE_TEST_ALLOW_EUID
        guint32 allowed = geteuid();
#else
        guint32 allowed = 0;
#endif
        GError *err = nullptr;
        auto r = g_dbus_connection_call_sync(conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
            "GetConnectionUnixUser", g_variant_new("(s)", sender), G_VARIANT_TYPE("(u)"),
            G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &err);
        if (!r) { if (err) g_error_free(err); return false; }
        guint32 uid = G_MAXUINT32;
        g_variant_get(r, "(u)", &uid);
        g_variant_unref(r);
        return uid == allowed;
    }
    void method(GDBusConnection *conn, const char *method, GVariant *args, GDBusMethodInvocation *reply) {
        if (!authorized(conn, reply)) {
            g_dbus_method_invocation_return_error_literal(reply, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED, "AccessDenied");
            return;
        }
        if (!strcmp(method,"SetEnabled")) {
            Settings next;
            {
                Lock lock(tloop);
                next = dsp->settings;
            }
            GVariantIter *it;
            g_variant_get(args,"(a{sb})",&it);
            const char *key;
            gboolean value;
            bool a=false,e=false;
            while (g_variant_iter_next(it,"{&sb}",&key,&value)) {
                if (!strcmp(key,aecKey) && !a) {next.aec=value; a=true;}
                else if (!strcmp(key,enhancementKey) && !e) {next.enhancement=value; e=true;}
                else {
                    g_variant_iter_free(it);
                    g_dbus_method_invocation_return_error_literal(reply,G_DBUS_ERROR,G_DBUS_ERROR_INVALID_ARGS,"Unknown or duplicate setting");
                    return;
                }
            }
            g_variant_iter_free(it);
            Settings current;
            {
                Lock lock(tloop);
                current = dsp->settings;
            }
            if (next == current) {
                g_dbus_method_invocation_return_value(reply,status());
                return;
            }
            std::unique_ptr<Processor> candidate;
            std::string data = serialize(next);
            std::string err;
            try {
                candidate = std::make_unique<Processor>(next);
                GError *gerr = nullptr;
                if (!g_file_set_contents_full(file,data.data(),data.size(),GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT|G_FILE_SET_CONTENTS_DURABLE),0600,&gerr)) {
                    err = gerr ? gerr->message : "Cannot write config";
                    if (gerr) g_error_free(gerr);
                }
            } catch (const std::exception &ex) {
                err = ex.what();
            }
            if (err.empty()) {
                Lock lock(tloop);
                dsp.swap(candidate);
                configError.clear();
                lastRender = lastCapture = 0;
            } else {
                Lock lock(tloop);
                configError = err;
            }
            if (!err.empty()) {
                notify();
                g_dbus_method_invocation_return_error_literal(reply,G_DBUS_ERROR,G_DBUS_ERROR_FAILED,err.c_str());
                return;
            }
            notify();
        }
        g_dbus_method_invocation_return_value(reply,status());
    }
    void process(int index) {
        pw_stream *stream = streams[index];
        if (!stream) return;
        auto buffer = pw_stream_dequeue_buffer(stream);
        if (!buffer) return;
        auto &d=buffer->buffer->datas[0];
        auto chunk=d.chunk;
        auto p=static_cast<int16_t *>(d.data);
        if (p && stream==source) {
            size_t n=std::min<uint64_t>(buffer->requested ? buffer->requested : 480,d.maxsize/2);
            if (dspError().empty() && capturing()) dsp->read(p,n);
            else { std::fill_n(p,n,0); dsp->clear(); }
            chunk->offset=0;
            chunk->size=n*2;
            chunk->stride=2;
            buffer->size=n;
        } else if (p && chunk->offset<=d.maxsize && chunk->size<=d.maxsize-chunk->offset && !(chunk->flags & SPA_CHUNK_FLAG_EMPTY)) {
            p+=chunk->offset/2;
            size_t n=chunk->size/2;
            if (stream==monitor && dsp->settings.aec) {
                if (std::any_of(p,p+n,[](auto x){return x!=0;})) lastRender=g_get_monotonic_time();
                if (requested && reference()) {
                    if (!dsp->reference(p,n)) {
                        dspFailure="WebRTC processing failed";
                        dsp->clear();
                    }
                }
            } else if (stream==mic && requested && n) {
                recoveringCapture = false;
                lastCapture=g_get_monotonic_time();
                if (!dsp->record(p,n,delay(mic)+delay(monitor))) {
                    dspFailure="WebRTC processing failed";
                    dsp->clear();
                }
            }
        }
        pw_stream_queue_buffer(stream,buffer);
    }
    static int delay(pw_stream *s) {
        pw_time t{};
        if (!s || pw_stream_get_time_n(s,&t,sizeof(t))<0 || !t.rate.denom) return 0;
        return std::clamp<int64_t>(1000*t.delay*t.rate.num/t.rate.denom,0,250);
    }
    void syncCapture() {
        bool want = !consumers.empty() && active(source);
        if (!want) recoveringCapture = false;
        if (mic && (gateFailed || want != bool(requested))) gate(want);
    }
    void gate(bool on) {
        if (!mic) return;
        if (pw_stream_set_active(mic,on)<0) {
            gateFailed = true;
            return;
        }
        gateFailed = false;
        requested=on ? g_get_monotonic_time() : 0;
        lastCapture=0;
        dsp->clear();
    }
    void connect(int i) {
        auto node=names[i];
        auto props=pw_properties_new(PW_KEY_NODE_NAME,node,PW_KEY_MEDIA_TYPE,"Audio",PW_KEY_MEDIA_CATEGORY,"Filter",nullptr);
        int flags=PW_STREAM_FLAG_MAP_BUFFERS;
        pw_properties_set(props,"node.latency","480/48000");
        if (i==2) {
            pw_properties_set(props,PW_KEY_MEDIA_CLASS,"Audio/Source");
            pw_properties_set(props,"node.virtual","true");
            pw_properties_set(props,"node.pause-on-idle","true");
            pw_properties_set(props,"session.suspend-timeout-seconds","1");
            pw_properties_set(props,"priority.session","2100");
            pw_properties_set(props,"node.description","ThinkSmart Voice");
        } else {
            pw_properties_set(props,"target.object",targets[i==0?0:2]);
            pw_properties_set(props,"node.dont-fallback","true");
            pw_properties_set(props,"node.linger","true");
            pw_properties_set(props,"node.dont-move","true");
            flags|=PW_STREAM_FLAG_AUTOCONNECT;
            if (i==0) flags|=PW_STREAM_FLAG_INACTIVE;
            else {
                pw_properties_set(props,"stream.capture.sink","true");
                pw_properties_set(props,"node.passive","true");
            }
        }
        pw_stream *s=pw_stream_new(core,node,props);
        if (!s) throw std::runtime_error(node);
        streams[i]=s;
        auto &ev=events[i];
        ev.version=PW_VERSION_STREAM_EVENTS;
        ev.state_changed=[](void *data,pw_stream_state,pw_stream_state state,const char *msg){
            auto *c = static_cast<StreamCtx *>(data);
            auto &a = *c->audio;
            if (state==PW_STREAM_STATE_ERROR || state==PW_STREAM_STATE_UNCONNECTED) {
                fprintf(stderr,"PipeWire stream disconnected: %s\n",msg?msg:"stream removed");
                if (a.streams[c->index]) {
                    a.streamFailed[c->index] = true;
                    a.streamFailedAt[c->index] = g_get_monotonic_time();
                    a.dsp->clear();
                }
            }
            a.syncCapture();
        };
        ev.process=[](void *d){auto *c = static_cast<StreamCtx *>(d); c->audio->process(c->index);};
        pw_stream_add_listener(s,&listeners[i],&ev,&ctx[i]);
        uint8_t bytes[1024];
        spa_pod_builder b=SPA_POD_BUILDER_INIT(bytes,sizeof(bytes));
        spa_audio_info_raw info{};
        info.format=SPA_AUDIO_FORMAT_S16_LE;
        info.rate=48000;
        info.channels=1;
        info.position[0]=SPA_AUDIO_CHANNEL_MONO;
        const spa_pod *params[]={spa_format_audio_raw_build(&b,SPA_PARAM_EnumFormat,&info)};
        if (pw_stream_connect(s,i==2?PW_DIRECTION_OUTPUT:PW_DIRECTION_INPUT,PW_ID_ANY,pw_stream_flags(flags),params,1)<0) {
            spa_hook_remove(&listeners[i]);
            memset(&listeners[i], 0, sizeof(listeners[i]));
            pw_stream_destroy(s);
            streams[i]=nullptr;
            throw std::runtime_error(node);
        }
    }
    void rebuild(int i) {
        if (streams[i]) {
            spa_hook_remove(&listeners[i]); memset(&listeners[i], 0, sizeof(listeners[i]));
            pw_stream_destroy(streams[i]);
            streams[i] = nullptr;
        }
        if (i==2) consumers.clear();
        if (i==0) { requested = 0; lastCapture = 0; }
        try {
            connect(i);
            streamFailed[i] = false;
        } catch (...) {
            streamFailed[i] = true;
            streams[i] = nullptr;
            memset(&listeners[i], 0, sizeof(listeners[i]));
            return;
        }
        if (i != 1) syncCapture();
    }
    void retry() {
        Settings settings;
        bool needDsp = false;
        {
            Lock lock(tloop);
            needDsp = !dspFailure.empty();
            if (needDsp) settings = dsp->settings;
        }
        std::unique_ptr<Processor> replacement;
        if (needDsp) {
            try { replacement = std::make_unique<Processor>(settings); } catch (const std::exception &) { replacement.reset(); }
        }
        std::unique_ptr<Processor> old;
        {
            Lock lock(tloop);
            if (replacement) {
                old.swap(dsp);
                dsp.swap(replacement);
                dspFailure.clear();
                lastRender = lastCapture = 0;
            }
            syncCapture();
            if (requested && !gateFailed && !streamFailed[0] && nodes[0] != PW_ID_ANY &&
                g_get_monotonic_time() - std::max(requested, lastCapture) > 1000000) {
                recoveringCapture = true;
                rebuild(0);
            }
            for (int i=0;i<3;i++) {
                if (streamFailed[i] && g_get_monotonic_time() - streamFailedAt[i] >= 500000) rebuild(i);
            }
            syncCapture();
        }
    }
    explicit Audio(const char *config) : file(config),dsp(std::make_unique<Processor>(load(config))) {
        if (!tloop) throw std::runtime_error("PipeWire unavailable");
        context = pw_context_new(pw_thread_loop_get_loop(tloop), nullptr, 0);
        if (!context) throw std::runtime_error("PipeWire context unavailable");
        core = pw_context_connect(context, nullptr, 0);
        if (!core) throw std::runtime_error("PipeWire unavailable");
        coreEvents.version = PW_VERSION_CORE_EVENTS;
        coreEvents.error = [](void *, uint32_t id, int, int res, const char *message) {
            if (id == PW_ID_CORE && res == -EPIPE) {
                fprintf(stderr, "PipeWire core disconnected: %s\n", message ? message : "EPIPE");
                exit(1);
            }
        };
        pw_core_add_listener(core, &coreListener, &coreEvents, this);
        registryEvents.version=PW_VERSION_REGISTRY_EVENTS;
        registryEvents.global=[](void *data,uint32_t id,uint32_t,const char *type,uint32_t,const spa_dict *props){
            if (!props) return;
            auto &a=*static_cast<Audio *>(data);
            if (!strcmp(type,PW_TYPE_INTERFACE_Link)) {
                auto output=spa_dict_lookup(props,PW_KEY_LINK_OUTPUT_NODE);
                if (a.source && output && g_ascii_strtoull(output,nullptr,10)==pw_stream_get_node_id(a.source)) {
                    a.consumers.insert(id);
                    a.syncCapture();
                }
                return;
            }
            if (strcmp(type,PW_TYPE_INTERFACE_Node)) return;
            auto node=spa_dict_lookup(props,PW_KEY_NODE_NAME);
            if (node) for (int i=0;i<3;i++) if (!strcmp(node,a.targets[i])) a.nodes[i]=id;
        };
        registryEvents.global_remove=[](void *data,uint32_t id){
            auto &a=*static_cast<Audio *>(data);
            if (a.consumers.erase(id)) a.syncCapture();
            for (auto &node:a.nodes) if(node==id) {node=PW_ID_ANY; a.dsp->clear();}
        };
        auto reg=pw_core_get_registry(core,PW_VERSION_REGISTRY,0);
        pw_registry_add_listener(reg,&registryListener,&registryEvents,this);
        for (int i=0;i<3;i++) {
            try {
                connect(i);
            } catch (const std::exception &) {
                streams[i] = nullptr;
                memset(&listeners[i], 0, sizeof(listeners[i]));
                streamFailed[i] = true;
                streamFailedAt[i] = g_get_monotonic_time();
            }
        }
        if (pw_thread_loop_start(tloop) < 0) throw std::runtime_error("PipeWire loop start failed");
        g_timeout_add(50,[](void *data)->gboolean{
            auto &a=*static_cast<Audio *>(data);
            a.notify();
            return G_SOURCE_CONTINUE;
        },this);
        g_timeout_add(500,[](void *data)->gboolean{
            auto &a=*static_cast<Audio *>(data);
            a.retry();
            return G_SOURCE_CONTINUE;
        },this);
        static GDBusInterfaceVTable table{};
        table.method_call=[](GDBusConnection *conn,auto,auto,auto,const char *method,GVariant *args,GDBusMethodInvocation *reply,void *data){
            static_cast<Audio *>(data)->method(conn,method,args,reply);
        };
        auto info=g_dbus_node_info_new_for_xml(xml,nullptr);
        if (!g_dbus_connection_register_object(bus,path,info->interfaces[0],&table,this,nullptr,nullptr))
            throw std::runtime_error("D-Bus registration failed");
        g_dbus_node_info_unref(info);
        g_bus_own_name_on_connection(bus,name,G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,nullptr,
            [](auto,auto,void *){exit(1);},nullptr,nullptr);
    }
    ~Audio() {
        if (tloop) {
            pw_thread_loop_stop(tloop);
            pw_thread_loop_destroy(tloop);
        }
    }
};

int main(int argc,char **argv) try {
    pw_init(&argc,&argv);
    Audio audio(argc==2 ? argv[1] : "/var/lib/thinksmart/audio-control.json");
    g_main_loop_run(g_main_loop_new(nullptr,false));
    return 0;
} catch(const std::exception &e) {
    fprintf(stderr,"%s\n",e.what());
    return 1;
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_capture.hpp"
#include "bus.hpp"
#include "config.hpp"
#include "keyword_store.hpp"
#include "models.hpp"
#include "package.hpp"
#include "pipeline.hpp"
#include "settings.hpp"
#include "speaker_store.hpp"
#include "speaker_worker.hpp"

#include <glib-unix.h>
#include <pipewire/pipewire.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <mutex>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace wake;
namespace fs = std::filesystem;

std::string speakerVersion(const Package &source) {
    constexpr char legacy[] = "4ea853f704d8c99798481f711c9235c8e7b478bc05345724697c1e10a3403061";
    return "campplus-v1.0.0-" + (source.speakerSha == legacy ? source.speakerSha.substr(0, 12) : source.speakerSha);
}
constexpr uint32_t kSpeakerFeatureVersion = 1;

bool calibrationMatches(const Package &pkg, const Config &cfg) {
    if (cfg.keyword != KeywordStore::kBuiltinId) return false;
    if (!pkg.calibrated) return false;
    if (std::abs(cfg.threshold - pkg.threshold) > 1e-9) return false;
    return cfg.confirmMs == pkg.confirmMs && cfg.dedupMs == pkg.dedupMs;
}

std::string calibrationHint(const Package &pkg) {
    char buffer[160];
    g_snprintf(buffer, sizeof(buffer), "speaker calibration requires threshold=%.2f, confirm_ms=%lld, dedup_ms=%lld",
               pkg.threshold, static_cast<long long>(pkg.confirmMs), static_cast<long long>(pkg.dedupMs));
    return buffer;
}

constexpr size_t kSpeakerDimensions = 192;

struct Dict {
    GVariantBuilder builder;
    Dict() { g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT); }
    void add(const char *key, GVariant *value) { g_variant_builder_add(&builder, "{sv}", key, value); }
    void text(const char *key, const std::string &value) { add(key, g_variant_new_string(value.c_str())); }
    void flag(const char *key, bool value) { add(key, g_variant_new_boolean(value)); }
    void count(const char *key, uint64_t value) { add(key, g_variant_new_uint64(value)); }
    void u32(const char *key, uint32_t value) { add(key, g_variant_new_uint32(value)); }
    GVariant *finish() { return g_variant_new("(a{sv})", &builder); }
};

bool safePath(const std::string &path, bool directory) {
    struct stat st{};
    if (lstat(path.c_str(), &st) < 0) {
        if (errno == ENOENT) return false;
        throw std::runtime_error("Cannot inspect wake configuration");
    }
    if (st.st_uid != geteuid() || (st.st_mode & 07777) != (directory ? 0700 : 0600) ||
        !(directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode) && st.st_nlink == 1))
        throw std::runtime_error("Unsafe wake configuration type, owner or permissions");
    return true;
}

SpeakerConfig speakerConfigOf(const Config &config) {
    SpeakerConfig result;
    result.absoluteThreshold = config.speakerThreshold;
    result.ambiguityGap = config.ambiguityGap;
    return result;
}

bool sameExceptEnabled(const Config &a, const Config &b) {
    return a.keyword == b.keyword && a.vadMode == b.vadMode && a.speakerMode == b.speakerMode &&
           a.rejectUnknownWake == b.rejectUnknownWake && a.speakerPreload == b.speakerPreload &&
           a.threshold == b.threshold && a.confirmMs == b.confirmMs && a.dedupMs == b.dedupMs &&
           a.gateThresholdDbfs == b.gateThresholdDbfs && a.preRollMs == b.preRollMs &&
           a.holdMs == b.holdMs && a.speakerThreshold == b.speakerThreshold &&
           a.ambiguityGap == b.ambiguityGap && a.minKeywordMs == b.minKeywordMs &&
           a.maxKeywordMs == b.maxKeywordMs && a.minVoicedMs == b.minVoicedMs;
}

bool hasKeywordTemplate(const SpeakerStore *store, const std::string &keyword) {
    if (!store) return false;
    for (const auto &info : store->speakers())
        for (const auto &word : info.keywords)
            if (word == keyword) return true;
    return false;
}

struct PreparedSpeaker {
    std::unique_ptr<SpeakerStore> store;
    std::shared_ptr<SpeakerEngine> preloaded;
};

struct Daemon {
    GDBusConnection *bus;
    ConfigStore store;
    Config config;
    Package package;
    std::string modelsDirectory;
    std::string speakerDirectory;
    std::string configError, modelError, reloadError, speakerError, keywordError;
    std::string keywordDirectory;
    std::unique_ptr<KeywordStore> keywords;
    std::unique_ptr<SpeakerStore> speakers;
    std::shared_ptr<SpeakerEngine> preloaded;
    bool speakerBackendReady = false;
    std::unique_ptr<SpeakerWorker> worker;
    SpeakerWorker::Factory jobFactory;
    std::mutex mutex;
    std::unique_ptr<Pipeline> pipeline;
    uint64_t generation = 0;
    SampleIndex position = 0;
    std::string previous;
    std::unique_ptr<AudioCapture> capture;
    struct Event {
        uint64_t generation;
        const char *signal;
        GVariant *payload;
    };
    std::vector<Event> pending;
    guint idle = 0;
    GSource *workerSource = nullptr;
    int64_t workerDeadlineUs = 0;
    guint promptId = 0;
    bool workerPending = false;
    std::string pendingEventId;
    bool enrollingActive = false;
    bool enrollingFull = false;
    std::string promptReason;
    bool promptPending = false;
    struct Enrollment {
        bool active = false;
        std::string owner;
        std::string id;
        std::string name;
        std::string keyword;
        bool append = false;
        uint32_t required = 0;
        uint32_t accepted = 0;
        uint64_t generation = 0;
        guint watchId = 0;
        int64_t startedMs = 0;
        int64_t lastHitMs = 0;
        int64_t lastNoKeywordMs = 0;
    };
    Enrollment enroll;

    Daemon(GDBusConnection *connection, const std::string &file, const std::string &models)
        : bus(connection), store(file), modelsDirectory(models) {
        const auto absoluteConfig = fs::absolute(file);
        speakerDirectory = absoluteConfig.parent_path().string();
        keywordDirectory = speakerDirectory + "/keywords";
        Config raw;
        bool rawOk = true;
        try {
            const auto dir = absoluteConfig.parent_path().string();
            if (!safePath(dir, true) && (g_mkdir_with_parents(dir.c_str(), 0700) || !safePath(dir, true)))
                throw std::runtime_error("Cannot create private wake directory");
            const bool exists = safePath(file, false);
            std::string error;
            bool missing = false;
            if (!exists && !store.save(Config{}, &error)) throw std::runtime_error(error);
            if (!safePath(file, false) || !store.load(raw, &error, &missing) || missing)
                throw std::runtime_error(error.empty() ? "Wake config disappeared" : error);
        } catch (const std::exception &ex) {
            configError = ex.what();
            raw = {};
            rawOk = false;
        }
        bool packageLoaded = false;
        try {
            package = loadPackage(models);
            packageLoaded = true;
        } catch (const std::exception &ex) {
            modelError = ex.what();
        }
        if (packageLoaded) {
            try {
                std::vector<uint8_t> param;
                if (!readParam(package.directory + "/kws.param", param)) throw std::runtime_error(
                    "cannot read the built-in keyword graph");
                keywords = std::make_unique<KeywordStore>(keywordDirectory, param, package.kwsSha);
                if (!keywords->error().empty()) {
                    keywordError = keywords->error();
                    keywords.reset();
                } else {
                    keywords->rescan();
                }
            } catch (const std::exception &ex) {
                keywordError = ex.what();
                keywords.reset();
            }
        }
        if (packageLoaded && package.speaker) {
            try {
                PreparedSpeaker prepared =
                    prepareSpeaker(package, raw, raw.speakerPreload && calibrationMatches(package, raw), true);
                speakers = std::move(prepared.store);
                preloaded = std::move(prepared.preloaded);
                speakerBackendReady = true;
                speakerError.clear();
            } catch (const std::exception &ex) {
                speakerError = ex.what();
                speakerBackendReady = false;
                speakers.reset();
                preloaded.reset();
            }
        }
        if (rawOk) {
            if (raw.keyword.size() == 27 && raw.keyword.compare(0, 3, "kw-") == 0 &&
                raw.keyword.find_first_not_of("0123456789abcdef", 3) == std::string::npos)
                config.keyword = raw.keyword;
            GVariantBuilder emptyBuilder;
            g_variant_builder_init(&emptyBuilder, G_VARIANT_TYPE_VARDICT);
            GVariant *empty = g_variant_ref_sink(g_variant_new("(a{sv})", &emptyBuilder));
            GVariant *bare = g_variant_get_child_value(empty, 0);
            try {
                config = patchedConfig(raw, bare, true, true, allowedKeywords());
            } catch (const std::exception &ex) {
                configError = ex.what();
                config = {};
            }
            g_variant_unref(bare);
            g_variant_unref(empty);
        }
        if (packageLoaded) {
            try {
                pipeline = makePipeline(package, effectiveConfig(config));
            } catch (const std::exception &ex) {
                pipeline.reset();
                modelError = ex.what();
            }
        }
        worker = std::make_unique<SpeakerWorker>([this] {
            std::lock_guard<std::mutex> lock(mutex);
            if (workerSource) g_source_set_ready_time(workerSource, 0);
        });
        {
            std::lock_guard<std::mutex> lock(mutex);
            applyFactoryLocked();
        }
        capture = std::make_unique<AudioCapture>(bus, [this](uint64_t epoch, const Sample *pcm, size_t size) {
            std::lock_guard<std::mutex> guard(mutex);
            if (epoch != generation) {
                if (pipeline) pipeline->breakStream();
                generation = epoch;
                position = 0;
                clearJobsLocked();
            }
            if (!pipeline || !pipeline->modelAvailable()) return;
            pipeline->feed({position, pcm, size});
            position += static_cast<SampleIndex>(size);
        });
        capture->setEnabled(readyToListen());
    }

    ~Daemon() {
        capture.reset();
        worker.reset();
        clearWorkerSourceLocked();
        if (promptId) g_source_remove(promptId);
        if (idle) g_source_remove(idle);
        if (enroll.watchId) g_bus_unwatch_name(enroll.watchId);
        for (auto &event : pending) g_variant_unref(event.payload);
    }

    static bool readParam(const std::string &path, std::vector<uint8_t> &out) {
        struct stat st{};
        if (lstat(path.c_str(), &st) < 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0 ||
            st.st_size > 262144)
            return false;
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        out.assign(static_cast<size_t>(st.st_size), 0);
        in.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size()));
        return in.gcount() == static_cast<std::streamsize>(out.size());
    }

    std::string keywordVersion() const {
        if (config.keyword == KeywordStore::kBuiltinId) return package.version;
        const auto *entry = keywords ? keywords->find(config.keyword) : nullptr;
        return entry ? entry->version : std::string();
    }

    bool calibrated(const Config &cfg) const {
        return calibrationMatches(package, cfg);
    }

    bool speakerAvailable(const Config &cfg) const {
        return speakerBackendReady && calibrated(cfg);
    }

    std::string strictBlocked(const Config &cfg) const {
        if (!cfg.rejectUnknownWake) return {};
        if (!speakerAvailable(cfg)) return "speaker model unavailable";
        if (!hasKeywordTemplate(speakers.get(), cfg.keyword))
            return "reject_unknown_wake requires an enrolled speaker";
        return {};
    }

    std::string speakerReport(const Config &cfg) const {
        if (cfg.speakerMode != "on") return {};
        if (speakerAvailable(cfg)) return {};
        return "speaker model unavailable";
    }

    bool readyToListen() const {
        return config.enabled && pipeline && modelError.empty() && configError.empty() &&
               strictBlocked(config).empty();
    }

    Config effectiveConfig(const Config &base) const {
        Config result = base;
        const bool hasTemplate = hasKeywordTemplate(speakers.get(), base.keyword);
        if (!(speakerAvailable(base) && base.speakerMode == "on" && hasTemplate)) result.speakerMode = "off";
        return result;
    }

    static std::shared_ptr<SpeakerEngine> loadSpeakerEngine(const Package &source) {
        auto engine = std::make_shared<CampPlus>(source.directory, false, speakerVersion(source));
        if (!engine->available())
            throw std::runtime_error(engine->lastError().empty() ? "speaker model unavailable" : engine->lastError());
        if (engine->featureVersion() != kSpeakerFeatureVersion || engine->dimensions() != kSpeakerDimensions)
            throw std::runtime_error("incompatible speaker model");
        return engine;
    }

    PreparedSpeaker prepareSpeaker(const Package &source, const Config &cfg, bool wantPreload,
                                   bool quarantine = false) const {
        PreparedSpeaker result;
        auto engine = loadSpeakerEngine(source);
        auto loaded = std::make_unique<SpeakerStore>(speakerDirectory, speakerConfigOf(cfg));
        loaded->setEngine(engine.get());
        std::string error;
        const bool ok = loaded->load(engine->featureVersion(), engine->version(), &error, quarantine);
        loaded->setEngine(nullptr);
        if (!ok) throw std::runtime_error(error.empty() ? "cannot load speaker templates" : error);
        if (wantPreload) result.preloaded = engine;
        result.store = std::move(loaded);
        return result;
    }

    void applyFactoryLocked() {
        if (!speakerBackendReady) {
            jobFactory = nullptr;
            return;
        }
        jobFactory = [source = package, cached = preloaded]() -> std::shared_ptr<SpeakerEngine> {
            if (cached) return cached;
            try {
                return loadSpeakerEngine(source);
            } catch (...) {
                return nullptr;
            }
        };
    }

    void clearPendingLocked() {
        for (auto &event : pending) g_variant_unref(event.payload);
        pending.clear();
    }

    void clearJobsLocked() {
        if (worker) worker->invalidate();
        workerPending = false;
        workerDeadlineUs = 0;
        pendingEventId.clear();
        promptPending = false;
        promptReason.clear();
        clearWorkerSourceLocked();
        clearPendingLocked();
    }

    void clearWorkerSourceLocked() {
        if (!workerSource) return;
        g_source_destroy(workerSource);
        g_source_unref(workerSource);
        workerSource = nullptr;
    }

    void armWorkerSourceLocked() {
        workerSource = g_timeout_source_new(0);
        g_source_set_callback(workerSource, [](gpointer data) -> gboolean {
            return static_cast<Daemon *>(data)->pollWorker();
        }, this, nullptr);
        g_source_set_ready_time(workerSource, workerDeadlineUs);
        g_source_attach(workerSource, nullptr);
    }

    void emit(const char *signal, GVariant *args) {
        g_dbus_connection_emit_signal(bus, nullptr, kWakePath, kWakeInterface, signal, args, nullptr);
    }

    template<class T> void enqueue(const char *signal, const T &event) {
        Dict fields;
        fields.text("event_id", event.eventId);
        fields.text("keyword", event.keyword);
        fields.add("keyword_score", g_variant_new_double(event.keywordScore));
        fields.add("ts_ms", g_variant_new_int64(event.timestampMs));
        fields.count("stream_generation", generation);
        if (event.hasKeywordEnd) fields.add("keyword_end_sample", g_variant_new_int64(event.keywordEndSample));
        if constexpr (std::is_same_v<T, WakeDetected>) {
            fields.text("status", event.status);
            fields.flag("accepted", event.accepted);
            if (event.status == "matched") {
                fields.text("speaker_id", event.speakerId);
                fields.text("speaker_name", event.speakerName);
            }
            if (event.hasSpeakerScores) {
                fields.add("speaker_score", g_variant_new_double(event.speakerScore));
                fields.add("second_score", g_variant_new_double(event.secondScore));
            }
        }
        pending.push_back({generation, signal, g_variant_ref_sink(fields.finish())});
        if (!idle) idle = g_idle_add([](gpointer data) -> gboolean {
            auto &self = *static_cast<Daemon *>(data);
            std::vector<Event> events;
            {
                std::lock_guard<std::mutex> guard(self.mutex);
                events.swap(self.pending);
                self.idle = 0;
            }
            for (auto &item : events) {
                const auto current = self.capture->status();
                if (current.listening && item.generation == current.generation) self.emit(item.signal, item.payload);
                g_variant_unref(item.payload);
            }
            return G_SOURCE_REMOVE;
        }, this);
    }

    GVariant *status(bool counters = true) {
        const auto current = capture->status();
        Dict result;
        const bool ready = pipeline && modelError.empty();
        result.flag("Enabled", config.enabled);
        result.flag("Healthy", configError.empty() && ready && (!config.enabled || current.listening));
        result.flag("AudioHealthy", current.audioHealthy);
        result.flag("Connected", current.connected);
        result.flag("Listening", current.listening && ready);
        result.flag("ModelAvailable", ready);
        result.flag("Calibrated", calibrated(config));
        result.text("ModelVersion", keywordVersion());
        const char *words[] = {config.keyword.c_str(), nullptr};
        result.add("ActiveKeywords", g_variant_new_strv(words, ready ? 1 : 0));
        result.text("VadMode", config.vadMode);
        result.text("EffectiveVadMode", "off");
        result.flag("SpeakerAvailable", speakerAvailable(config));
        result.flag("SpeakerReenrollRequired",
                    speakers && speakers->quarantined() && speakers->speakerCount() == 0);
        result.count("SpeakerCount", speakers ? speakers->speakerCount() : 0);
        result.flag("Enrolling", enroll.active);
        result.count("EnrollAccepted", enroll.active ? enroll.accepted : 0);
        result.flag("SpeakerPreload", config.speakerPreload);
        result.text("SpeakerError", speakerError.empty() ? speakerReport(config) : speakerError);
        result.text("ConfigError", configError);
        result.text("ModelError", modelError);
        result.text("ReloadError", reloadError);
        std::string error = configError.empty() ? (modelError.empty() ? reloadError : modelError) : configError;
        const std::string blocked = strictBlocked(config);
        if (error.empty()) error = blocked;
        if (error.empty()) error = speakerError;
        if (error.empty()) error = keywordError;
        if (error.empty() && config.enabled && !current.listening)
            error = current.error.empty() ? "Waiting for Audio1 and enhanced capture" : current.error;
        result.text("LastError", error);
        result.count("StreamGeneration", current.generation);
        if (counters) {
            std::lock_guard<std::mutex> guard(mutex);
            const auto stats = pipeline ? pipeline->stats() : PipelineStats{};
            const KwsStats kws = pipeline ? pipeline->kwsStats() : KwsStats{};
            result.count("Samples", current.samples);
            result.count("Blocks", stats.blocks);
            result.count("Dropped", current.dropped);
            result.count("UpstreamDiscontinuities", current.upstreamDiscontinuities);
            result.count("RingOverflows", current.ringOverflows);
            result.count("GateOpened", stats.gateOpened);
            result.count("Candidates", stats.candidates);
            result.count("Detected", stats.detected);
            result.count("SpeakerCalls", worker ? worker->calls() : 0);
            result.count("KwsSamples", stats.kwsSamples);
            result.count("KwsShortRuns", kws.shortRuns);
            result.count("KwsThreeFrameRuns", kws.threeFrameRuns);
            result.count("Deduplicated", stats.deduplicated);
        }
        return result.finish();
    }

    void notify() {
        bool failed;
        {
            std::lock_guard<std::mutex> guard(mutex);
            failed = pipeline && modelError.empty() && !pipeline->modelAvailable();
        }
        if (failed) {
            modelError = "KWS inference failed";
            capture->setEnabled(false);
        }
        auto *info = g_variant_ref_sink(status(false));
        auto *text = g_variant_print(info, FALSE);
        if (previous != text) {
            previous = text;
            emit("StatusChanged", status());
        }
        g_free(text);
        g_variant_unref(info);
    }

    std::unique_ptr<Pipeline> makePipeline(const Package &source, const Config &values,
                                           const KeywordStore *catalog = nullptr) {
        const auto &id = values.keyword;
        std::string directory = source.directory;
        auto offset = calibrationMatches(source, values) ? source.offsetMs : 0;
        if (id != KeywordStore::kBuiltinId) {
            if (!catalog) catalog = keywords.get();
            if (!catalog) throw std::runtime_error("keyword packages unavailable");
            std::string error;
            if (!catalog->verify(id, &error)) throw std::runtime_error(error);
            directory = catalog->find(id)->directory;
            offset = 0;
        }
        const auto &version = id == KeywordStore::kBuiltinId ? source.version : catalog->find(id)->version;
        auto spotter = std::make_shared<WakeSpotter>(directory, values.threshold, values.confirmMs, offset, false, id,
                                                     version);
        if (!spotter->available()) throw std::runtime_error(spotter->lastError());
        Pipeline::Callbacks callbacks;
        callbacks.onCandidate = [this](const WakeCandidate &event) { enqueue("WakeCandidate", event); };
        callbacks.onDetected = [this](const WakeDetected &event) { enqueue("WakeDetected", event); };
        callbacks.onJob = [this](const SpeakerJob &job) -> bool {
            if (workerPending) return false;
            if (job.enrollment) {
                if (!enrollingActive) return false;
                if (enrollingFull) return true;
            }
            if (!worker || !jobFactory) return false;
            if (!worker->submit(job, generation, jobFactory)) return false;
            workerPending = true;
            pendingEventId = job.candidate.eventId;
            workerDeadlineUs = (job.candidate.timestampMs + SpeakerWorker::kTimeoutMs) * 1000;
            armWorkerSourceLocked();
            return true;
        };
        callbacks.onRejected = [this](const std::string &reason) {
            if (!enrollingActive || reason == "config_changed") return;
            promptReason = reason == "wrong_keyword" ? "no_keyword" : reason;
            promptPending = true;
            if (!promptId) {
                promptId = g_idle_add([](gpointer data) -> gboolean {
                    auto *self = static_cast<Daemon *>(data);
                    std::string prompt;
                    {
                        std::lock_guard<std::mutex> lock(self->mutex);
                        self->promptId = 0;
                        if (self->promptPending) {
                            prompt = self->promptReason;
                            self->promptPending = false;
                            self->promptReason.clear();
                        }
                    }
                    if (!prompt.empty() && self->enroll.active)
                        self->emitProgress(self->enroll.owner, prompt, self->enroll.accepted,
                                           self->enroll.required, true);
                    return G_SOURCE_REMOVE;
                }, this);
            }
        };
        return std::make_unique<Pipeline>(std::static_pointer_cast<KeywordSpotter>(spotter), std::move(callbacks),
                                          values);
    }

    void emitProgress(const std::string &owner, const std::string &reason, uint32_t accepted,
                      uint32_t required, bool active) {
        GVariant *payload = g_variant_ref_sink(progressVariant(reason, accepted, required, active));
        g_dbus_connection_emit_signal(bus, owner.c_str(), kWakePath, kWakeInterface, "EnrollProgress", payload,
                                      nullptr);
        g_variant_unref(payload);
    }

    GVariant *progressVariant(const std::string &reason, uint32_t accepted, uint32_t required, bool active) {
        Dict fields;
        fields.text("reason", reason);
        fields.u32("accepted", accepted);
        fields.u32("required", required);
        fields.flag("active", active);
        return fields.finish();
    }

    void finishEnrollment(const std::string &reason, bool announce) {
        if (!enroll.active) return;
        const std::string owner = enroll.owner;
        const uint32_t accepted = enroll.accepted;
        const uint32_t required = enroll.required;
        if (enroll.watchId) {
            g_bus_unwatch_name(enroll.watchId);
            enroll.watchId = 0;
        }
        if (speakers) speakers->cancel();
        {
            std::lock_guard<std::mutex> lock(mutex);
            enrollingActive = false;
            enrollingFull = false;
            if (pipeline) {
                pipeline->setEnrolling(false);
                pipeline->breakStream();
            }
            clearJobsLocked();
        }
        enroll = Enrollment{};
        if (announce && !owner.empty()) emitProgress(owner, reason, accepted, required, false);
    }

    void cancelEnrollment(const std::string &reason) {
        if (!enroll.active) return;
        finishEnrollment(reason, true);
        notify();
    }

    void connectionLost(const std::string &name) {
        if (!enroll.active || name != enroll.owner) return;
        finishEnrollment("disconnected", false);
        notify();
    }

    void refreshSpeakerPipeline() {
        const Config effective = effectiveConfig(config);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (pipeline) {
                pipeline->setConfig(effective);
                pipeline->breakStream();
            }
            clearJobsLocked();
        }
        notify();
    }

    void handleEnrollResult(const SpeakerResult &result) {
        if (!enroll.active) return;
        const CaptureStatus current = capture->status();
        if (!current.listening || current.generation != enroll.generation) {
            cancelEnrollment("generation");
            return;
        }
        bool currentJob = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            currentJob = pipeline && pipeline->isCurrent(result.job);
        }
        if (!currentJob) return;
        const int64_t now = monotonicMs();
        enroll.lastHitMs = now;
        enroll.lastNoKeywordMs = now;
        if (!result.error.empty()) {
            emitProgress(enroll.owner, result.error, enroll.accepted, enroll.required, true);
            return;
        }
        if (enroll.accepted >= enroll.required || !speakers) return;
        std::string error;
        if (!speakers->enroll(result.embedding, &error)) {
            emitProgress(enroll.owner, error.empty() ? "rejected" : error, enroll.accepted, enroll.required, true);
            return;
        }
        enroll.accepted = speakers->pendingSamples();
        if (enroll.accepted >= enroll.required) {
            std::lock_guard<std::mutex> lock(mutex);
            enrollingFull = true;
        }
        emitProgress(enroll.owner, "accepted", enroll.accepted, enroll.required, true);
    }

    void handleWorkerResult(const SpeakerResult &result) {
        if (result.job.enrollment) {
            handleEnrollResult(result);
            return;
        }
        const CaptureStatus current = capture->status();
        if (!current.listening || result.generation != current.generation) return;
        if (result.error.empty()) {
            bool currentJob = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                currentJob = pipeline && pipeline->isCurrent(result.job);
            }
            if (!currentJob || !speakers) return;
            MatchResult match = speakers->match(result.job.candidate.keyword, result.embedding);
            std::lock_guard<std::mutex> lock(mutex);
            if (pipeline) pipeline->complete(result.job, match.statusName(), &match);
        } else {
            std::lock_guard<std::mutex> lock(mutex);
            if (pipeline) pipeline->complete(result.job, result.error, nullptr);
        }
    }

    gboolean pollWorker() {
        std::optional<SpeakerResult> result;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!workerSource || g_main_current_source() != workerSource) return G_SOURCE_REMOVE;
            g_source_unref(workerSource);
            workerSource = nullptr;
            if (!workerPending || !worker) return G_SOURCE_REMOVE;
            result = worker->poll(monotonicMs());
            if (!result) {
                armWorkerSourceLocked();
                return G_SOURCE_REMOVE;
            }
        }
        const std::string eventId = result->job.candidate.eventId;
        handleWorkerResult(*result);
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (pendingEventId == eventId) {
                pendingEventId.clear();
                workerPending = false;
            }
        }
        return G_SOURCE_REMOVE;
    }

    void checkEnrollment() {
        if (!enroll.active) return;
        const CaptureStatus current = capture->status();
        if (!current.listening || current.generation != enroll.generation) {
            cancelEnrollment("cancelled");
            return;
        }
        if (!config.enabled) {
            cancelEnrollment("disabled");
            return;
        }
        const int64_t now = monotonicMs();
        if (now - enroll.startedMs >= 120000) {
            cancelEnrollment("timeout");
            return;
        }
        if (enroll.accepted < enroll.required && now - enroll.lastHitMs >= 5000 &&
            now - enroll.lastNoKeywordMs >= 5000) {
            enroll.lastNoKeywordMs = now;
            emitProgress(enroll.owner, "no_keyword", enroll.accepted, enroll.required, true);
        }
    }

    void applyPrepared(const Config &next, std::unique_ptr<Pipeline> prepared, bool decode, bool captureChange,
                       const std::shared_ptr<SpeakerEngine> &nextPreloaded) {
        const Config effective = effectiveConfig(next);
        if (captureChange) capture->setEnabled(false);
        if (speakers) speakers->setConfig(speakerConfigOf(next));
        preloaded = nextPreloaded;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (prepared) pipeline = std::move(prepared);
            else if (pipeline) pipeline->setConfig(effective);
            if (pipeline && (captureChange || decode)) pipeline->breakStream();
            applyFactoryLocked();
            clearJobsLocked();
        }
        config = next;
        if (captureChange) capture->setEnabled(readyToListen());
        emit("ConfigChanged", settings(config));
        notify();
    }

    void transaction(GVariant *patch) {
        if (!configError.empty()) throw std::runtime_error(configError);
        const Config next = patchedConfig(config, patch, true, true, allowedKeywords());
        const bool onlyDisable = !next.enabled && sameExceptEnabled(config, next);
        const bool hasTemplate = hasKeywordTemplate(speakers.get(), next.keyword);
        if (!onlyDisable) {
            const bool needsSpeaker = next.speakerMode == "on" || next.rejectUnknownWake;
            if (needsSpeaker && !speakerAvailable(next)) {
                if (package.calibrated && !calibrationMatches(package, next))
                    throw std::runtime_error(calibrationHint(package));
                throw std::runtime_error("speaker model unavailable");
            }
            if (next.rejectUnknownWake && !hasTemplate)
                throw std::runtime_error("reject_unknown_wake requires an enrolled speaker");
        }
        const bool decode = config.threshold != next.threshold || config.confirmMs != next.confirmMs ||
                            config.dedupMs != next.dedupMs;
        const bool keywordChange = config.keyword != next.keyword;
        const bool blockedChange = strictBlocked(config) != strictBlocked(next);
        const bool captureChange = decode || keywordChange || blockedChange || config.enabled != next.enabled ||
                                   config.gateThresholdDbfs != next.gateThresholdDbfs ||
                                   config.preRollMs != next.preRollMs || config.holdMs != next.holdMs ||
                                   config.minKeywordMs != next.minKeywordMs ||
                                   config.maxKeywordMs != next.maxKeywordMs ||
                                   config.minVoicedMs != next.minVoicedMs;
        const bool anyChange = captureChange || config.keyword != next.keyword || config.vadMode != next.vadMode ||
                               config.speakerMode != next.speakerMode ||
                               config.speakerPreload != next.speakerPreload ||
                               config.rejectUnknownWake != next.rejectUnknownWake ||
                               config.dedupMs != next.dedupMs || config.speakerThreshold != next.speakerThreshold ||
                               config.ambiguityGap != next.ambiguityGap;
        if (!anyChange) return;
        if (enroll.active && !(config.enabled && onlyDisable))
            throw std::runtime_error("enrollment in progress");
        if (next.enabled && !keywordChange && (!pipeline || !modelError.empty()))
            throw std::runtime_error("KWS unavailable");

        std::unique_ptr<Pipeline> prepared;
        if (keywordChange || (decode && pipeline)) {
            auto verified = loadPackage(package.directory);
            if (verified.version != package.version) throw std::runtime_error("Active model changed");
            prepared = makePipeline(verified, effectiveConfig(next));
        }
        std::shared_ptr<SpeakerEngine> nextPreloaded = preloaded;
        if (speakerBackendReady && !onlyDisable) {
            if (next.speakerPreload && speakerAvailable(next) && !nextPreloaded)
                nextPreloaded = loadSpeakerEngine(package);
            if (!next.speakerPreload || !speakerAvailable(next)) nextPreloaded.reset();
        }
        std::string error;
        if (!safePath(speakerDirectory, true) || !safePath(store.path(), false))
            throw std::runtime_error("Missing configuration");
        if (!store.save(next, &error)) throw std::runtime_error(error.empty() ? "Missing configuration" : error);

        if (prepared) modelError.clear();
        if (enroll.active && !next.enabled) finishEnrollment("disabled", true);
        applyPrepared(next, std::move(prepared), decode || keywordChange, captureChange, nextPreloaded);
    }

    void reload() {
        Package next;
        PreparedSpeaker preparedSpeaker;
        std::unique_ptr<Pipeline> prepared;
        std::shared_ptr<SpeakerEngine> nextPreloaded;
        std::unique_ptr<KeywordStore> rebuilt;
        try {
            next = loadPackage(modelsDirectory);
            bool backend = false;
            if (next.speaker) {
                preparedSpeaker =
                    prepareSpeaker(next, config, config.speakerPreload && calibrationMatches(next, config));
                backend = true;
            }
            const bool calibratedNext = calibrationMatches(next, config) && backend;
            const bool needsSpeaker = config.speakerMode == "on" || config.rejectUnknownWake;
            if (needsSpeaker && !calibratedNext) throw std::runtime_error("speaker model unavailable");
            if (config.rejectUnknownWake &&
                !hasKeywordTemplate(preparedSpeaker.store.get(), config.keyword))
                throw std::runtime_error("reject_unknown_wake requires an enrolled speaker");
            {
                std::vector<uint8_t> param;
                if (!readParam(next.directory + "/kws.param", param))
                    throw std::runtime_error("cannot read the built-in keyword graph");
                rebuilt = std::make_unique<KeywordStore>(keywordDirectory, param, next.kwsSha);
                if (!rebuilt->error().empty()) throw std::runtime_error(rebuilt->error());
                rebuilt->rescan();
                if (!rebuilt->usable(config.keyword))
                    throw std::runtime_error("Active keyword package is unusable: " + config.keyword);
            }
            Config effective = config;
            const bool hasTemplate = hasKeywordTemplate(preparedSpeaker.store.get(), config.keyword);
            if (!(calibratedNext && config.speakerMode == "on" && hasTemplate)) effective.speakerMode = "off";
            prepared = makePipeline(next, effective, rebuilt.get());
            if (config.speakerPreload && calibratedNext) nextPreloaded = preparedSpeaker.preloaded;
        } catch (const std::exception &ex) {
            reloadError = ex.what();
            throw;
        }
        if (enroll.active) finishEnrollment("reloaded", true);
        capture->setEnabled(false);
        package = next;
        keywords = std::move(rebuilt);
        keywordError.clear();
        if (preparedSpeaker.store) {
            speakers = std::move(preparedSpeaker.store);
            speakerBackendReady = true;
            speakerError.clear();
        } else {
            speakers.reset();
            speakerBackendReady = false;
            speakerError.clear();
        }
        preloaded = nextPreloaded;
        modelError.clear();
        reloadError.clear();
        {
            std::lock_guard<std::mutex> lock(mutex);
            pipeline = std::move(prepared);
            pipeline->breakStream();
            applyFactoryLocked();
            clearJobsLocked();
        }
        capture->setEnabled(readyToListen());
        emit("ConfigChanged", settings(config));
        notify();
    }

    GVariant *importKeyword(GVariant *args) {
        if (!keywords || !keywords->error().empty())
            throw std::runtime_error(keywords ? keywords->error() : "keyword packages unavailable");
        GVariant *raw = g_variant_get_child_value(args, 0);
        gsize size = 0;
        const auto *data = static_cast<const uint8_t *>(g_variant_get_fixed_array(raw, &size, 1));
        if (size == 0 || size > KeywordStore::kMaxBytes) {
            g_variant_unref(raw);
            throw std::runtime_error("keyword package is empty or too large");
        }
        std::vector<uint8_t> bytes(data, data + size);
        g_variant_unref(raw);
        KeywordPackage imported;
        std::string error;
        if (!keywords->import(bytes, imported, &error))
            throw std::runtime_error(error.empty() ? "cannot import the keyword package" : error);
        Dict values;
        values.add("Keyword", g_variant_new_string(imported.id.c_str()));
        values.add("Label", g_variant_new_string(imported.label.c_str()));
        return values.finish();
    }

    std::vector<std::string> allowedKeywords() const {
        auto result = keywords ? keywords->ids() : std::vector<std::string>{KeywordStore::kBuiltinId};
        if (config.keyword != KeywordStore::kBuiltinId && (!keywords || !keywords->find(config.keyword)))
            result.push_back(config.keyword);
        return result;
    }

    std::vector<std::pair<std::string, std::string>> keywordLabels() const {
        std::vector<std::pair<std::string, std::string>> result;
        result.emplace_back(KeywordStore::kBuiltinId, KeywordStore::kBuiltinLabel);
        if (keywords)
            for (const auto &entry : keywords->packages()) result.emplace_back(entry.id, entry.label);
        return result;
    }

    GVariant *capabilitiesOf() const {
        const bool builtin = config.keyword == KeywordStore::kBuiltinId;
        Package advertised = package;
        advertised.speaker = builtin && speakerAvailable(config);
        advertised.calibrated = calibrated(config);
        if (!builtin && !keywordVersion().empty()) advertised.version = keywordVersion();
        return capabilities(advertised, allowedKeywords(), keywordLabels(),
                            keywords && keywords->error().empty());
    }

    GVariant *startEnroll(const std::string &sender, const std::string &id, const std::string &name,
                          const std::string &keyword, uint32_t samples, bool append) {
        if (sender.empty()) throw std::runtime_error("missing enrollment owner");
        const CaptureStatus current = capture->status();
        if (!config.enabled || !current.listening) throw std::runtime_error("capture is not listening");
        if (!speakerAvailable(config) || !speakers)
            throw std::runtime_error(speakerError.empty() ? "speaker model unavailable" : speakerError);
        if (keyword != config.keyword) throw std::runtime_error("keyword does not match active keyword");
        if (config.keyword != KeywordStore::kBuiltinId)
            throw std::runtime_error("enrollment needs the built-in keyword");
        if (samples < 5 || samples > 8) throw std::runtime_error("samples must be between 5 and 8");
        if (enroll.active || speakers->pending()) throw std::runtime_error("enrollment already active");
        std::string error;
        if (!speakers->beginEnroll(id, name, keyword, append, &error))
            throw std::runtime_error(error.empty() ? "cannot begin enrollment" : error);
        enroll = Enrollment{};
        enroll.active = true;
        enroll.owner = sender;
        enroll.id = id;
        enroll.name = name;
        enroll.keyword = keyword;
        enroll.append = append;
        enroll.required = samples;
        enroll.generation = current.generation;
        const int64_t now = monotonicMs();
        enroll.startedMs = now;
        enroll.lastHitMs = now;
        enroll.lastNoKeywordMs = now;
        {
            std::lock_guard<std::mutex> lock(mutex);
            enrollingActive = true;
            enrollingFull = false;
            if (pipeline) {
                pipeline->setEnrolling(true);
                pipeline->breakStream();
            }
            clearJobsLocked();
        }
        enroll.watchId = g_bus_watch_name_on_connection(bus, sender.c_str(), G_BUS_NAME_WATCHER_FLAGS_NONE,
            nullptr, [](GDBusConnection *, const gchar *ownerName, gpointer data) {
                static_cast<Daemon *>(data)->connectionLost(ownerName ? ownerName : "");
            }, this, nullptr);
        return progressVariant("started", 0, samples, true);
    }

    GVariant *commitEnroll(const std::string &sender) {
        if (!enroll.active) throw std::runtime_error("no active enrollment owner");
        if (sender != enroll.owner) throw std::runtime_error("enrollment owner mismatch");
        if (!speakers || enroll.accepted < enroll.required)
            throw std::runtime_error("not enough enrollment samples");
        const CaptureStatus current = capture->status();
        if (!current.listening || current.generation != enroll.generation)
            throw std::runtime_error("enrollment stream changed");
        if (monotonicMs() - enroll.startedMs >= 120000)
            throw std::runtime_error("enrollment timed out");
        std::string error;
        if (speakers->commit(&error) != SaveResult::Ok)
            throw std::runtime_error(error.empty() ? "cannot save speakers" : error);
        const uint32_t accepted = enroll.accepted;
        const uint32_t required = enroll.required;
        finishEnrollment("committed", true);
        refreshSpeakerPipeline();
        return progressVariant("committed", accepted, required, false);
    }

    GVariant *cancelEnroll(const std::string &sender) {
        if (!enroll.active) throw std::runtime_error("no active enrollment owner");
        if (sender != enroll.owner) throw std::runtime_error("enrollment owner mismatch");
        const uint32_t accepted = enroll.accepted;
        const uint32_t required = enroll.required;
        finishEnrollment("cancelled", true);
        notify();
        return progressVariant("cancelled", accepted, required, false);
    }

    GVariant *listSpeakers() const {
        GVariantBuilder list;
        g_variant_builder_init(&list, G_VARIANT_TYPE("aa{sv}"));
        if (speakers) {
            for (const auto &info : speakers->speakers()) {
                GVariantBuilder fields;
                g_variant_builder_init(&fields, G_VARIANT_TYPE_VARDICT);
                g_variant_builder_add(&fields, "{sv}", "speaker_id", g_variant_new_string(info.speakerId.c_str()));
                g_variant_builder_add(&fields, "{sv}", "speaker_name", g_variant_new_string(info.speakerName.c_str()));
                GVariantBuilder words;
                g_variant_builder_init(&words, G_VARIANT_TYPE("as"));
                for (const auto &word : info.keywords) g_variant_builder_add(&words, "s", word.c_str());
                g_variant_builder_add(&fields, "{sv}", "keywords", g_variant_builder_end(&words));
                g_variant_builder_add(&fields, "{sv}", "samples", g_variant_new_uint32(info.samples));
                g_variant_builder_add(&list, "a{sv}", &fields);
            }
        }
        GVariantBuilder reply;
        g_variant_builder_init(&reply, G_VARIANT_TYPE("(aa{sv})"));
        g_variant_builder_add_value(&reply, g_variant_builder_end(&list));
        return g_variant_builder_end(&reply);
    }

    GVariant *deleteSpeaker(const std::string &id) {
        if (enroll.active || !speakers) return g_variant_new("(b)", FALSE);
        if (config.rejectUnknownWake && speakers->hasTemplate(id, config.keyword)) {
            bool other = false;
            for (const auto &info : speakers->speakers())
                if (info.speakerId != id && speakers->hasTemplate(info.speakerId, config.keyword)) {
                    other = true;
                    break;
                }
            if (!other) return g_variant_new("(b)", FALSE);
        }
        if (!speakers->removeSpeaker(id)) return g_variant_new("(b)", FALSE);
        refreshSpeakerPipeline();
        return g_variant_new("(b)", TRUE);
    }

    GVariant *call(const std::string &sender, const char *method, GVariant *args) {
        if (!strcmp(method, "GetStatus")) return status();
        if (!strcmp(method, "GetConfig")) return settings(config);
        if (!strcmp(method, "GetCapabilities")) return capabilitiesOf();
        if (!strcmp(method, "ReloadModels")) {
            reload();
            return status();
        }
        if (!strcmp(method, "StartEnroll")) {
            const char *id = nullptr;
            const char *name = nullptr;
            const char *keyword = nullptr;
            guint32 samples = 0;
            gboolean append = FALSE;
            g_variant_get(args, "(&s&s&sub)", &id, &name, &keyword, &samples, &append);
            return startEnroll(sender, id ? id : "", name ? name : "", keyword ? keyword : "", samples, append);
        }
        if (!strcmp(method, "CommitEnroll")) return commitEnroll(sender);
        if (!strcmp(method, "CancelEnroll")) return cancelEnroll(sender);
        if (!strcmp(method, "ListSpeakers")) return listSpeakers();
        if (!strcmp(method, "ImportKeyword")) return importKeyword(args);
        if (!strcmp(method, "DeleteSpeaker")) {
            const char *id = nullptr;
            g_variant_get(args, "(&s)", &id);
            return deleteSpeaker(id ? id : "");
        }
        const bool setConfig = !strcmp(method, "SetConfig");
        if (!setConfig && strcmp(method, "SetEnabled")) throw std::runtime_error("Unknown method");
        std::unique_ptr<GVariant, decltype(&g_variant_unref)> patch(nullptr, g_variant_unref);
        if (setConfig) patch.reset(g_variant_get_child_value(args, 0));
        else {
            gboolean enable = FALSE;
            g_variant_get(args, "(b)", &enable);
            patch.reset(g_variant_ref_sink(g_variant_new_parsed("{'enabled': <%b>}", enable)));
        }
        transaction(patch.get());
        return setConfig ? settings(config) : status();
    }
};

void methodCall(GDBusConnection *connection, const char *sender, const char *, const char *, const char *method,
                GVariant *args, GDBusMethodInvocation *reply, gpointer data) {
    if (!wakeAuthorized(connection, reply)) {
        g_dbus_method_invocation_return_error_literal(reply, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED, "Access denied");
        return;
    }
    try {
        g_dbus_method_invocation_return_value(reply,
            static_cast<Daemon *>(data)->call(sender ? sender : "", method, args));
    } catch (const std::exception &ex) {
        g_dbus_method_invocation_return_error_literal(reply, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, ex.what());
    }
}
}

int main(int argc, char **argv) try {
    if (argc > 3) throw std::runtime_error("Usage: thinksmart-wakeword [CONFIG [MODEL_DIR]]");
#ifndef WAKE_TEST_ALLOW_EUID
    if (geteuid() != 0) throw std::runtime_error("Wake1 requires UID 0");
#endif
    if (argc > 1 && !strcmp(argv[1], "--print-defaults")) {
        if (argc > 2) throw std::runtime_error("Usage: thinksmart-wakeword --print-defaults");
        printf("%s\n", serializeConfig(Config{}).c_str());
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--verify-package")) {
        if (argc != 3) throw std::runtime_error("Usage: thinksmart-wakeword --verify-package MODEL_DIR");
#ifdef WAKE_TEST_ALLOW_EUID
        throw std::runtime_error("--verify-package is not available in the test build");
#else
        printf("%s\n", loadPackage(argv[2]).version.c_str());
        return 0;
#endif
    }
    umask(0077);
    pw_init(nullptr, nullptr);
    auto *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) throw std::runtime_error("Session bus unavailable");
    auto *loop = g_main_loop_new(nullptr, FALSE);
    auto *xml = g_dbus_node_info_new_for_xml(kStatusXml, nullptr);
    if (!xml) throw std::runtime_error("Invalid Wake1 interface");
    int code = 0;
    {
        Daemon daemon(bus, argc > 1 ? argv[1] : defaultConfigPath(),
                      argc > 2 ? argv[2] : "/usr/local/share/thinksmart/wakeword/current");
        GDBusInterfaceVTable table{};
        table.method_call = methodCall;
        const guint object = g_dbus_connection_register_object(bus, kWakePath, xml->interfaces[0], &table, &daemon, nullptr, nullptr);
        if (!object) throw std::runtime_error("Cannot register Wake1");
        struct State { GMainLoop *loop; int *code; } state{loop, &code};
        const guint owner = g_bus_own_name_on_connection(bus, kWakeName, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, nullptr,
            [](GDBusConnection *, const char *, gpointer data) {
                auto *s = static_cast<State *>(data);
                *s->code = 1;
                g_main_loop_quit(s->loop);
            }, &state, nullptr);
        auto quit = [](gpointer data) -> gboolean { g_main_loop_quit(static_cast<GMainLoop *>(data)); return G_SOURCE_CONTINUE; };
        const guint term = g_unix_signal_add(SIGTERM, quit, loop);
        const guint interrupt = g_unix_signal_add(SIGINT, quit, loop);
        const guint hangup = g_unix_signal_add(SIGHUP, [](gpointer data) -> gboolean {
            try {
                static_cast<Daemon *>(data)->reload();
            } catch (const std::exception &) {
            }
            return G_SOURCE_CONTINUE;
        }, &daemon);
        const guint timer = g_timeout_add(250, [](gpointer data) -> gboolean {
            auto *self = static_cast<Daemon *>(data);
            self->checkEnrollment();
            self->notify();
            return G_SOURCE_CONTINUE;
        }, &daemon);
        g_main_loop_run(loop);
        for (guint id : {term, interrupt, hangup, timer}) g_source_remove(id);
        g_bus_unown_name(owner);
        g_dbus_connection_unregister_object(bus, object);
    }
    g_dbus_node_info_unref(xml);
    g_main_loop_unref(loop);
    g_object_unref(bus);
    pw_deinit();
    return code;
} catch (const std::exception &ex) {
    fprintf(stderr, "%s\n", ex.what());
    return 1;
}

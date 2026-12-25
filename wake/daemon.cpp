// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_capture.hpp"
#include "bus.hpp"
#include "config.hpp"
#include "debug_recorder.hpp"
#include "keyword_store.hpp"
#include "models.hpp"
#include "package.hpp"
#include "pipeline.hpp"
#include "settings.hpp"
#include "sherpa_spotter.hpp"
#include "speaker_store.hpp"
#include "speaker_worker.hpp"

#include <glib-unix.h>
#include <pipewire/pipewire.h>
#include <atomic>
#include <cerrno>
#include <cmath>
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

constexpr char kSherpaModelVersion[] = "sherpa-zipformer-kws-3.3M";

std::string ensureWakeChimeWav() {
    const char *dir = g_get_user_runtime_dir();
    std::string path = (dir && *dir ? std::string(dir) : std::string("/tmp")) + "/thinksmart-wake-chime-48k.wav";
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0 && st.st_size > 44)
        return path;
    constexpr uint32_t sampleRate = 48000;
    constexpr uint32_t channels = 2;
    constexpr uint32_t tone1 = 4080;  // 85 ms @ 660 Hz
    constexpr uint32_t tone2 = 4560;  // 95 ms @ 880 Hz
    constexpr uint32_t total = tone1 + tone2;
    constexpr uint32_t dataBytes = total * channels * 2;
    std::vector<int16_t> pcm(total * channels, 0);
    constexpr double pi = 3.14159265358979323846;
    auto renderTone = [&](uint32_t start, uint32_t count, double freq) {
        const uint32_t fadeIn = 480;
        const uint32_t fadeOut = 960;
        for (uint32_t i = 0; i < count; ++i) {
            double env = 1.0;
            if (i < fadeIn) env = 0.5 * (1.0 - std::cos(pi * i / fadeIn));
            else if (i + fadeOut > count) env = 0.5 * (1.0 - std::cos(pi * (count - i) / fadeOut));
            double s = 0.35 * env * std::sin(2.0 * pi * freq * i / sampleRate);
            const auto sample = static_cast<int16_t>(std::lround(s * 32767.0));
            const size_t idx = static_cast<size_t>(start + i) * channels;
            pcm[idx] = sample;
            pcm[idx + 1] = sample;
        }
    };
    renderTone(0, tone1, 660.0);
    renderTone(tone1, tone2, 880.0);
    std::string tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return {};
    auto write32 = [&](uint32_t v) { char b[4] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)}; out.write(b, 4); };
    auto write16 = [&](uint16_t v) { char b[2] = {char(v), char(v >> 8)}; out.write(b, 2); };
    out.write("RIFF", 4); write32(36 + dataBytes);
    out.write("WAVEfmt ", 8); write32(16); write16(1); write16(channels);
    write32(sampleRate); write32(sampleRate * channels * 2); write16(channels * 2); write16(16);
    out.write("data", 4); write32(dataBytes);
    out.write(reinterpret_cast<const char *>(pcm.data()), static_cast<std::streamsize>(dataBytes));
    out.close();
    if (!out) return {};
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return {};
    }
    return path;
}

void playWakeChime() {
    const std::string path = ensureWakeChimeWav();
    if (path.empty()) return;
    char *argv[] = {const_cast<char *>("pw-play"), const_cast<char *>(path.c_str()), nullptr};
    g_spawn_async(nullptr, argv, nullptr,
                  static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                  nullptr, nullptr, nullptr, nullptr);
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
    return a.keyword == b.keyword && a.vadMode == b.vadMode &&
           a.speakerMode == b.speakerMode && a.rejectUnknownWake == b.rejectUnknownWake &&
           a.speakerPreload == b.speakerPreload && a.wakeSound == b.wakeSound && a.debugWake == b.debugWake &&
           a.sherpaKeywordsScore == b.sherpaKeywordsScore &&
           a.sherpaKeywordsThreshold == b.sherpaKeywordsThreshold &&
           a.dedupMs == b.dedupMs && a.gateThresholdDbfs == b.gateThresholdDbfs && a.preRollMs == b.preRollMs &&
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
    std::string keywordFile;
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
    std::unique_ptr<DebugRecorder> debugRecorder = std::make_unique<DebugRecorder>();
    std::unique_ptr<AudioCapture> capture;
    struct Event {
        uint64_t generation;
        const char *signal;
        GVariant *payload;
        bool chime = false;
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
    bool missingKeywordConfig = false;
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
        keywordFile = speakerDirectory + "/keywords.json";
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
        try {
            keywords = std::make_unique<KeywordStore>(keywordFile);
            keywords->load();
            if (!keywords->error().empty()) keywordError = keywords->error();
        } catch (const std::exception &ex) {
            keywordError = ex.what();
            keywords.reset();
        }
        bool packageLoaded = false;
        try {
            package = loadPackage(models);
            packageLoaded = true;
        } catch (const std::exception &ex) {
            speakerError = ex.what();
        }
        if (packageLoaded && package.speaker) {
            try {
                PreparedSpeaker prepared = prepareSpeaker(package, raw, raw.speakerPreload, true);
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
            if (keywords && !keywords->find(raw.keyword)) {
                config = raw;
                missingKeywordConfig = true;
                if (raw.keyword.rfind("kw-", 0) == 0) {
                    configError = "Legacy wake word '" + raw.keyword +
                                  "' is missing from keywords.json; please re-add or select a wake word in Voice settings";
                } else {
                    configError = "Configured wake word '" + raw.keyword +
                                  "' is missing from keywords.json; please select a valid wake word";
                }
            } else {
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
        }
        if (!missingKeywordConfig) {
            try {
                pipeline = makePipeline(effectiveConfig(config));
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
        if (config.debugWake && debugRecorder) debugRecorder->ensureDir();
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

    std::string keywordVersion() const {
        return kSherpaModelVersion;
    }

    bool calibrated(const Config &) const {
        return true;
    }

    bool speakerAvailable(const Config &) const {
        return speakerBackendReady;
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
        fields.flag("keyword_score_available", event.hasKeywordScore);
        if (event.hasKeywordScore) fields.add("keyword_score", g_variant_new_double(event.keywordScore));
        fields.add("ts_ms", g_variant_new_int64(event.timestampMs));
        fields.count("stream_generation", generation);
        if (event.hasKeywordEnd) fields.add("keyword_end_sample", g_variant_new_int64(event.keywordEndSample));
        bool chime = false;
        if constexpr (std::is_same_v<T, WakeDetected>) {
            fields.text("status", event.status);
            fields.flag("accepted", event.accepted);
            chime = event.accepted;
            if (event.status == "matched") {
                fields.text("speaker_id", event.speakerId);
                fields.text("speaker_name", event.speakerName);
            }
            if (event.hasSpeakerScores) {
                fields.add("speaker_score", g_variant_new_double(event.speakerScore));
                fields.add("second_score", g_variant_new_double(event.secondScore));
            }
        }
        pending.push_back({generation, signal, g_variant_ref_sink(fields.finish()), chime});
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
                if (current.listening && item.generation == current.generation) {
                    self.emit(item.signal, item.payload);
                    if (item.chime && self.config.wakeSound) playWakeChime();
                }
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
        result.flag("Calibrated", true);
        result.text("KwsEngine", "sherpa");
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

    std::unique_ptr<Pipeline> makePipeline(const Config &values, const KeywordStore *catalog = nullptr,
                                           const std::string *overrideTokens = nullptr) {
        const KeywordStore *cat = catalog ? catalog : keywords.get();
        const std::string tokens = overrideTokens
                                       ? *overrideTokens
                                       : (cat ? cat->tokens(values.keyword) : std::string(KeywordStore::kDefaultTokens));
        auto spotter = std::make_shared<SherpaSpotter>(defaultSherpaModelDir(), values.sherpaKeywordsScore,
                                                       values.sherpaKeywordsThreshold, values.keyword, tokens);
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
        callbacks.onDebugSegment = [this](DebugSegment &&segment) {
            if (debugRecorder) debugRecorder->enqueue(std::move(segment));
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
        if (config.debugWake && debugRecorder) debugRecorder->ensureDir();
        if (captureChange) capture->setEnabled(readyToListen());
        emit("ConfigChanged", settings(config));
        notify();
    }

    void transaction(GVariant *patch) {
        if (!configError.empty() && !missingKeywordConfig) throw std::runtime_error(configError);
        const Config next = patchedConfig(config, patch, true, true, allowedKeywords());
        const bool onlyDisable = !next.enabled && sameExceptEnabled(config, next);
        const bool hasTemplate = hasKeywordTemplate(speakers.get(), next.keyword);
        if (!onlyDisable) {
            const bool needsSpeaker = next.speakerMode == "on" || next.rejectUnknownWake;
            if (needsSpeaker && !speakerAvailable(next))
                throw std::runtime_error("speaker model unavailable");
            if (next.rejectUnknownWake && !hasTemplate)
                throw std::runtime_error("reject_unknown_wake requires an enrolled speaker");
        }
        const bool sherpaDecode = config.sherpaKeywordsScore != next.sherpaKeywordsScore ||
                                  config.sherpaKeywordsThreshold != next.sherpaKeywordsThreshold;
        const bool decode = config.dedupMs != next.dedupMs || sherpaDecode;
        const bool keywordChange = config.keyword != next.keyword;
        const bool recoveringKeyword = missingKeywordConfig;
        const bool blockedChange = strictBlocked(config) != strictBlocked(next);
        const bool captureChange = decode || keywordChange || recoveringKeyword || blockedChange ||
                                   config.enabled != next.enabled ||
                                   config.gateThresholdDbfs != next.gateThresholdDbfs ||
                                   config.preRollMs != next.preRollMs || config.holdMs != next.holdMs ||
                                   config.minKeywordMs != next.minKeywordMs ||
                                   config.maxKeywordMs != next.maxKeywordMs ||
                                   config.minVoicedMs != next.minVoicedMs;
        const bool anyChange = captureChange || config.keyword != next.keyword || config.vadMode != next.vadMode ||
                               config.speakerMode != next.speakerMode ||
                               config.speakerPreload != next.speakerPreload ||
                               config.wakeSound != next.wakeSound ||
                               config.debugWake != next.debugWake ||
                               config.rejectUnknownWake != next.rejectUnknownWake ||
                               config.dedupMs != next.dedupMs || config.speakerThreshold != next.speakerThreshold ||
                               config.ambiguityGap != next.ambiguityGap;
        if (!anyChange) return;
        if (enroll.active && !(config.enabled && onlyDisable))
            throw std::runtime_error("enrollment in progress");
        if (next.enabled && !keywordChange && !recoveringKeyword && (!pipeline || !modelError.empty()))
            throw std::runtime_error("KWS unavailable");

        std::unique_ptr<Pipeline> prepared;
        if (keywordChange || recoveringKeyword || (decode && pipeline)) {
            prepared = makePipeline(effectiveConfig(next));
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

        if (recoveringKeyword) {
            missingKeywordConfig = false;
            configError.clear();
        }
        if (prepared) modelError.clear();
        if (enroll.active && !next.enabled) finishEnrollment("disabled", true);
        applyPrepared(next, std::move(prepared), decode || keywordChange || recoveringKeyword, captureChange,
                      nextPreloaded);
    }

    void reload() {
        Package next;
        PreparedSpeaker preparedSpeaker;
        std::unique_ptr<Pipeline> prepared;
        std::shared_ptr<SpeakerEngine> nextPreloaded;
        std::unique_ptr<KeywordStore> rebuilt;
        std::string nextSpeakerError;
        bool backend = false;
        try {
            rebuilt = std::make_unique<KeywordStore>(keywordFile);
            rebuilt->load();
            if (!rebuilt->error().empty()) throw std::runtime_error(rebuilt->error());
            if (!rebuilt->find(config.keyword))
                throw std::runtime_error("active wake word '" + config.keyword + "' not found in keywords.json");
            try {
                next = loadPackage(modelsDirectory);
                if (next.speaker) {
                    preparedSpeaker = prepareSpeaker(next, config, config.speakerPreload);
                    backend = true;
                }
            } catch (const std::exception &ex) {
                nextSpeakerError = ex.what();
            }
            const bool needsSpeaker = config.speakerMode == "on" || config.rejectUnknownWake;
            if (needsSpeaker && !backend) throw std::runtime_error("speaker model unavailable");
            if (config.rejectUnknownWake &&
                !hasKeywordTemplate(preparedSpeaker.store.get(), config.keyword))
                throw std::runtime_error("reject_unknown_wake requires an enrolled speaker");
            Config effective = config;
            const bool hasTemplate = hasKeywordTemplate(preparedSpeaker.store.get(), effective.keyword);
            if (!(backend && config.speakerMode == "on" && hasTemplate)) effective.speakerMode = "off";
            prepared = makePipeline(effective, rebuilt.get());
            if (config.speakerPreload && backend) nextPreloaded = preparedSpeaker.preloaded;
        } catch (const std::exception &ex) {
            reloadError = ex.what();
            throw;
        }
        if (enroll.active) finishEnrollment("reloaded", true);
        capture->setEnabled(false);
        package = next;
        keywords = std::move(rebuilt);
        keywordError.clear();
        if (missingKeywordConfig) {
            missingKeywordConfig = false;
            configError.clear();
        }
        if (preparedSpeaker.store) {
            speakers = std::move(preparedSpeaker.store);
            speakerBackendReady = true;
            speakerError.clear();
        } else {
            speakers.reset();
            speakerBackendReady = false;
            speakerError = nextSpeakerError;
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

    GVariant *listKeywords() const {
        GVariantBuilder list;
        g_variant_builder_init(&list, G_VARIANT_TYPE("aa{sv}"));
        if (keywords) {
            for (const auto &entry : keywords->entries()) {
                GVariantBuilder fields;
                g_variant_builder_init(&fields, G_VARIANT_TYPE_VARDICT);
                g_variant_builder_add(&fields, "{sv}", "Id", g_variant_new_string(entry.id.c_str()));
                g_variant_builder_add(&fields, "{sv}", "Label", g_variant_new_string(entry.label.c_str()));
                g_variant_builder_add(&fields, "{sv}", "Tokens", g_variant_new_string(entry.tokens.c_str()));
                g_variant_builder_add(&list, "a{sv}", &fields);
            }
        }
        GVariantBuilder reply;
        g_variant_builder_init(&reply, G_VARIANT_TYPE("(aa{sv})"));
        g_variant_builder_add_value(&reply, g_variant_builder_end(&list));
        return g_variant_builder_end(&reply);
    }

    GVariant *saveKeyword(const std::string &id, const std::string &label, const std::string &rawTokens) {
        if (enroll.active) throw std::runtime_error("enrollment in progress");
        if (!keywords) throw std::runtime_error("keyword store unavailable");
        std::vector<KeywordEntry> nextEntries;
        KeywordEntry saved;
        std::string error;
        if (!keywords->prepareSave(id, label, rawTokens, nextEntries, saved, &error))
            throw std::runtime_error(error.empty() ? "cannot save wake word" : error);
        std::unique_ptr<Pipeline> prepared;
        if (saved.id == config.keyword) {
            prepared = makePipeline(effectiveConfig(config), nullptr, &saved.tokens);
        }
        if (!keywords->commit(std::move(nextEntries), &error))
            throw std::runtime_error(error.empty() ? "cannot save wake word" : error);
        keywordError.clear();
        if (prepared) {
            capture->setEnabled(false);
            {
                std::lock_guard<std::mutex> lock(mutex);
                pipeline = std::move(prepared);
                pipeline->breakStream();
                clearJobsLocked();
            }
            modelError.clear();
            capture->setEnabled(readyToListen());
        }
        notify();
        Dict values;
        values.text("Id", saved.id);
        values.text("Label", saved.label);
        values.text("Tokens", saved.tokens);
        return values.finish();
    }

    GVariant *deleteKeyword(const std::string &id) {
        if (enroll.active) throw std::runtime_error("enrollment in progress");
        if (!keywords) throw std::runtime_error("keyword store unavailable");
        std::vector<KeywordEntry> nextEntries;
        std::string error;
        if (!keywords->prepareDelete(id, nextEntries, &error))
            throw std::runtime_error(error.empty() ? "cannot delete wake word" : error);
        if (id == config.keyword) {
            Config next = config;
            next.keyword = nextEntries.front().id;
            if (next.rejectUnknownWake && !hasKeywordTemplate(speakers.get(), next.keyword))
                throw std::runtime_error(
                    "cannot delete active wake word while reject_unknown_wake is enabled; "
                    "switch to an enrolled wake word or disable reject_unknown_wake first");
            auto prepared = makePipeline(effectiveConfig(next), nullptr, &nextEntries.front().tokens);
            const auto previousEntries = keywords->entries();
            if (!keywords->commit(std::move(nextEntries), &error))
                throw std::runtime_error(error.empty() ? "cannot delete wake word" : error);
            std::string saveErr;
            if (!store.save(next, &saveErr)) {
                std::string rollbackErr;
                keywords->commit(previousEntries, &rollbackErr);
                throw std::runtime_error(saveErr.empty() ? "cannot save configuration" : saveErr);
            }
            keywordError.clear();
            applyPrepared(next, std::move(prepared), true, true, preloaded);
        } else {
            if (!keywords->commit(std::move(nextEntries), &error))
                throw std::runtime_error(error.empty() ? "cannot delete wake word" : error);
            keywordError.clear();
            notify();
        }
        return g_variant_new("(b)", TRUE);
    }

    std::vector<std::string> allowedKeywords() const {
        auto result = keywords ? keywords->ids() : std::vector<std::string>{KeywordStore::kDefaultId};
        if (result.empty()) result.push_back(KeywordStore::kDefaultId);
        return result;
    }

    std::vector<std::pair<std::string, std::string>> keywordLabels() const {
        if (keywords) return keywords->labels();
        return {{KeywordStore::kDefaultId, KeywordStore::kDefaultLabel}};
    }

    GVariant *capabilitiesOf() const {
        Package advertised = package;
        advertised.speaker = speakerAvailable(config);
        advertised.calibrated = true;
        advertised.version = keywordVersion();
        return capabilities(advertised, allowedKeywords(), keywordLabels());
    }

    GVariant *startEnroll(const std::string &sender, const std::string &id, const std::string &name,
                          const std::string &keyword, uint32_t samples, bool append) {
        if (sender.empty()) throw std::runtime_error("missing enrollment owner");
        const CaptureStatus current = capture->status();
        if (!config.enabled || !current.listening) throw std::runtime_error("capture is not listening");
        if (!speakerAvailable(config) || !speakers)
            throw std::runtime_error(speakerError.empty() ? "speaker model unavailable" : speakerError);
        if (keyword != config.keyword) throw std::runtime_error("keyword does not match active keyword");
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
        if (!strcmp(method, "ListKeywords")) return listKeywords();
        if (!strcmp(method, "SaveKeyword")) {
            const char *id = nullptr;
            const char *label = nullptr;
            const char *tokens = nullptr;
            g_variant_get(args, "(&s&s&s)", &id, &label, &tokens);
            return saveKeyword(id ? id : "", label ? label : "", tokens ? tokens : "");
        }
        if (!strcmp(method, "DeleteKeyword")) {
            const char *id = nullptr;
            g_variant_get(args, "(&s)", &id);
            return deleteKeyword(id ? id : "");
        }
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
        const auto pkg = loadPackage(argv[2]);
        const Config defaults{};
        SherpaSpotter spotter(defaultSherpaModelDir(), defaults.sherpaKeywordsScore,
                              defaults.sherpaKeywordsThreshold, KeywordStore::kDefaultId,
                              KeywordStore::kDefaultTokens);
        if (!spotter.available())
            throw std::runtime_error("Sherpa KWS verification failed: " + spotter.lastError());
        printf("%s\n", pkg.version.c_str());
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

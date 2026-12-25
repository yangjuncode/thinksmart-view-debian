// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <glib.h>
#include <map>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace wake {
namespace {

constexpr char kDefaultDirectory[] = "/var/lib/thinksmart/wakeword";
constexpr char kDefaultFileName[] = "wakeword.json";
constexpr size_t kMaxConfigBytes = 64 * 1024;

enum class Kind { Str, Bool, Num };

struct KeyInfo {
    const char *name;
    Kind kind;
};

const KeyInfo kKeys[] = {
    {"enabled", Kind::Bool}, {"keyword", Kind::Str}, {"vad_mode", Kind::Str}, {"speaker_mode", Kind::Str},
    {"reject_unknown_wake", Kind::Bool}, {"speaker_preload", Kind::Bool}, {"wake_sound", Kind::Bool}, {"debug_wake", Kind::Bool},
    {"sherpa_keywords_score", Kind::Num}, {"sherpa_keywords_threshold", Kind::Num},
    {"dedup_ms", Kind::Num}, {"gate_threshold_dbfs", Kind::Num},
    {"pre_roll_ms", Kind::Num}, {"hold_ms", Kind::Num}, {"speaker_threshold", Kind::Num},
    {"ambiguity_gap", Kind::Num}, {"min_keyword_ms", Kind::Num}, {"max_keyword_ms", Kind::Num},
    {"min_voiced_ms", Kind::Num},
};
constexpr size_t kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);

struct JsonValue {
    std::string text;
    bool quoted = false;
};

[[noreturn]] void fail(const std::string &message) { throw std::runtime_error(message); }

std::string number(double value, int digits) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.*f", digits, value);
    std::string text = buffer;
    if (text.find('.') != std::string::npos) {
        while (text.back() == '0') text.pop_back();
        if (text.back() == '.') text.pop_back();
    }
    return text;
}

double parseNumber(const std::string &key, const std::string &value) {
    char *end = nullptr;
    errno = 0;
    double result = std::strtod(value.c_str(), &end);
    if (end == value.c_str() || *end != '\0' || errno == ERANGE || !std::isfinite(result))
        fail("invalid value for " + key + ": " + value);
    return result;
}

void requireRange(const std::string &key, double value, double minimum, double maximum) {
    if (value < minimum || value > maximum) fail(key + " out of range: " + number(value, 4));
}

void requireMode(const std::string &key, const std::string &value, std::initializer_list<const char *> modes) {
    for (const char *mode : modes)
        if (value == mode) return;
    fail("invalid " + key + ": " + value);
}

std::string escape(const std::string &value) {
    std::string out;
    for (char c : value) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(c));
            out += buffer;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::map<std::string, JsonValue> parseObject(const std::string &text) {
    std::map<std::string, JsonValue> values;
    size_t i = 0;
    auto skip = [&] { while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i; };
    auto expect = [&](char c) {
        skip();
        if (i >= text.size() || text[i] != c) fail(std::string("expected '") + c + "'");
        ++i;
    };
    auto string = [&] {
        expect('"');
        std::string out;
        while (i < text.size() && text[i] != '"') {
            char c = text[i++];
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (i >= text.size()) fail("truncated escape");
            char e = text[i++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                default: fail("invalid escape");
            }
        }
        expect('"');
        return out;
    };
    skip();
    expect('{');
    skip();
    if (i < text.size() && text[i] == '}') {
        ++i;
    } else {
        for (;;) {
            skip();
            std::string key = string();
            expect(':');
            skip();
            JsonValue value;
            if (i < text.size() && text[i] == '"') {
                value.text = string();
                value.quoted = true;
            } else {
                size_t start = i;
                while (i < text.size() && text[i] != ',' && text[i] != '}' &&
                       !std::isspace(static_cast<unsigned char>(text[i])))
                    ++i;
                value.text = text.substr(start, i - start);
                if (value.text.empty()) fail("missing value for " + key);
            }
            if (values.count(key)) fail("duplicate key " + key);
            values[key] = value;
            skip();
            if (i < text.size() && text[i] == ',') {
                ++i;
                continue;
            }
            break;
        }
        expect('}');
    }
    skip();
    if (i != text.size()) fail("trailing data");
    return values;
}

std::string directoryOf(const std::string &path) {
    size_t slash = path.rfind('/');
    if (slash == std::string::npos) return ".";
    return slash == 0 ? std::string("/") : path.substr(0, slash);
}

}  // namespace

const std::vector<ConfigKey> &configKeys() {
    static const std::vector<ConfigKey> keys = {
        ConfigKey::Enabled, ConfigKey::Keyword, ConfigKey::VadMode, ConfigKey::SpeakerMode,
        ConfigKey::RejectUnknownWake, ConfigKey::SpeakerPreload, ConfigKey::WakeSound, ConfigKey::DebugWake,
        ConfigKey::SherpaKeywordsScore, ConfigKey::SherpaKeywordsThreshold,
        ConfigKey::DedupMs, ConfigKey::GateThresholdDbfs, ConfigKey::PreRollMs,
        ConfigKey::HoldMs, ConfigKey::SpeakerThreshold, ConfigKey::AmbiguityGap, ConfigKey::MinKeywordMs,
        ConfigKey::MaxKeywordMs, ConfigKey::MinVoicedMs,
    };
    return keys;
}

const char *configKeyName(ConfigKey key) { return kKeys[static_cast<size_t>(key)].name; }

bool configKeyLookup(const std::string &name, ConfigKey &key) {
    for (size_t i = 0; i < kKeyCount; ++i) {
        if (name == kKeys[i].name) {
            key = static_cast<ConfigKey>(i);
            return true;
        }
    }
    return false;
}

std::string configValue(const Config &config, ConfigKey key) {
    switch (key) {
        case ConfigKey::Enabled: return config.enabled ? "true" : "false";
        case ConfigKey::Keyword: return config.keyword;
        case ConfigKey::VadMode: return config.vadMode;
        case ConfigKey::SpeakerMode: return config.speakerMode;
        case ConfigKey::RejectUnknownWake: return config.rejectUnknownWake ? "true" : "false";
        case ConfigKey::SpeakerPreload: return config.speakerPreload ? "true" : "false";
        case ConfigKey::WakeSound: return config.wakeSound ? "true" : "false";
        case ConfigKey::DebugWake: return config.debugWake ? "true" : "false";
        case ConfigKey::SherpaKeywordsScore: return number(config.sherpaKeywordsScore, 2);
        case ConfigKey::SherpaKeywordsThreshold: return number(config.sherpaKeywordsThreshold, 2);
        case ConfigKey::DedupMs: return std::to_string(config.dedupMs);
        case ConfigKey::GateThresholdDbfs: return std::to_string(config.gateThresholdDbfs);
        case ConfigKey::PreRollMs: return std::to_string(config.preRollMs);
        case ConfigKey::HoldMs: return std::to_string(config.holdMs);
        case ConfigKey::SpeakerThreshold: return number(config.speakerThreshold, 2);
        case ConfigKey::AmbiguityGap: return number(config.ambiguityGap, 2);
        case ConfigKey::MinKeywordMs: return std::to_string(config.minKeywordMs);
        case ConfigKey::MaxKeywordMs: return std::to_string(config.maxKeywordMs);
        case ConfigKey::MinVoicedMs: return std::to_string(config.minVoicedMs);
    }
    return {};
}

void applyConfigValue(Config &config, ConfigKey key, const std::string &value) {
    const std::string name = configKeyName(key);
    auto boolean = [&] {
        if (value == "true") return true;
        if (value == "false") return false;
        fail("invalid boolean for " + name + ": " + value);
    };
    auto integer = [&](int64_t minimum, int64_t maximum) {
        const double parsed = parseNumber(name, value);
        requireRange(name, parsed, static_cast<double>(minimum), static_cast<double>(maximum));
        return static_cast<int64_t>(std::llround(parsed));
    };
    switch (key) {
        case ConfigKey::Enabled: config.enabled = boolean(); break;
        case ConfigKey::Keyword:
            if (value.empty() || value.size() > 64) fail("invalid keyword: " + value);
            for (char c : value)
                if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.')
                    fail("invalid keyword: " + value);
            config.keyword = value;
            break;
        case ConfigKey::VadMode:
            requireMode(name, value, {"off"});
            config.vadMode = value;
            break;
        case ConfigKey::SpeakerMode: requireMode(name, value, {"off", "on"}); config.speakerMode = value; break;
        case ConfigKey::RejectUnknownWake: config.rejectUnknownWake = boolean(); break;
        case ConfigKey::SpeakerPreload: config.speakerPreload = boolean(); break;
        case ConfigKey::WakeSound: config.wakeSound = boolean(); break;
        case ConfigKey::DebugWake: config.debugWake = boolean(); break;
        case ConfigKey::SherpaKeywordsScore:
            requireRange(name, parseNumber(name, value), 0.1, 5.0);
            config.sherpaKeywordsScore = std::round(parseNumber(name, value) * 100.0) / 100.0;
            break;
        case ConfigKey::SherpaKeywordsThreshold:
            requireRange(name, parseNumber(name, value), 0.05, 0.99);
            config.sherpaKeywordsThreshold = std::round(parseNumber(name, value) * 100.0) / 100.0;
            break;
        case ConfigKey::DedupMs: config.dedupMs = integer(0, 30000); break;
        case ConfigKey::GateThresholdDbfs: config.gateThresholdDbfs = integer(-96, 0); break;
        case ConfigKey::PreRollMs: config.preRollMs = integer(0, 1000); break;
        case ConfigKey::HoldMs: config.holdMs = integer(0, 5000); break;
        case ConfigKey::SpeakerThreshold:
            requireRange(name, parseNumber(name, value), 0.1, 0.99);
            config.speakerThreshold = std::round(parseNumber(name, value) * 100.0) / 100.0;
            break;
        case ConfigKey::AmbiguityGap:
            requireRange(name, parseNumber(name, value), 0.0, 0.5);
            config.ambiguityGap = std::round(parseNumber(name, value) * 100.0) / 100.0;
            break;
        case ConfigKey::MinKeywordMs: config.minKeywordMs = integer(200, 3000); break;
        case ConfigKey::MaxKeywordMs: config.maxKeywordMs = integer(200, 3000); break;
        case ConfigKey::MinVoicedMs: config.minVoicedMs = integer(100, 3000); break;
    }
}

Config parseConfig(const std::string &json) {
    if (json.size() > kMaxConfigBytes) fail("wakeword.json too large");
    Config config;
    for (const auto &item : parseObject(json)) {
        if (item.first == "kws_engine" || item.first == "threshold" || item.first == "confirm_ms") continue;
        ConfigKey key;
        if (!configKeyLookup(item.first, key)) fail("unknown setting " + item.first);
        const KeyInfo &info = kKeys[static_cast<size_t>(key)];
        if (info.kind == Kind::Str && !item.second.quoted) fail("setting " + item.first + " must be a string");
        if (info.kind != Kind::Str && item.second.quoted)
            fail("setting " + item.first + " must not be a string");
        applyConfigValue(config, key, item.second.text);
    }
    if (config.minKeywordMs > config.maxKeywordMs) fail("min_keyword_ms exceeds max_keyword_ms");
    return config;
}

std::string serializeConfig(const Config &config) {
    std::string out = "{\n";
    const auto &keys = configKeys();
    for (size_t i = 0; i < keys.size(); ++i) {
        const std::string name = configKeyName(keys[i]);
        const std::string value = configValue(config, keys[i]);
        const bool quote = kKeys[static_cast<size_t>(keys[i])].kind == Kind::Str;
        out += "    \"";
        out += name;
        out += "\": ";
        if (quote) out += "\"" + escape(value) + "\"";
        else out += value;
        out += i + 1 == keys.size() ? "\n" : ",\n";
    }
    out += "}\n";
    return out;
}

ConfigStore::ConfigStore(std::string path) : path_(std::move(path)) {}

std::string defaultConfigPath() { return std::string(kDefaultDirectory) + "/" + kDefaultFileName; }

bool ConfigStore::load(Config &out, std::string *error, bool *missing) const {
    if (missing) *missing = false;
    gchar *data = nullptr;
    gsize length = 0;
    GError *gerror = nullptr;
    if (!g_file_get_contents(path_.c_str(), &data, &length, &gerror)) {
        const bool absent = g_error_matches(gerror, G_FILE_ERROR, G_FILE_ERROR_NOENT);
        if (gerror) g_error_free(gerror);
        if (absent) {
            if (missing) *missing = true;
            out = Config();
            return true;
        }
        if (error) *error = std::string("cannot read ") + path_;
        return false;
    }
    std::string text(data, length);
    g_free(data);
    try {
        out = parseConfig(text);
    } catch (const std::exception &e) {
        if (error) *error = std::string("invalid ") + path_ + ": " + e.what();
        return false;
    }
    return true;
}

bool ConfigStore::save(const Config &config, std::string *error) const {
    GError *gerror = nullptr;
    const std::string body = serializeConfig(config);
    const std::string directory = directoryOf(path_);
    if (!g_file_test(directory.c_str(), G_FILE_TEST_IS_DIR) && g_mkdir_with_parents(directory.c_str(), 0700) != 0) {
        if (error) *error = std::string("cannot create ") + directory;
        return false;
    }
    if (!g_file_set_contents_full(path_.c_str(), body.data(), static_cast<gssize>(body.size()),
                                  GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT |
                                                        G_FILE_SET_CONTENTS_DURABLE),
                                  0600, &gerror)) {
        if (error) *error = gerror ? gerror->message : "cannot write config";
        if (gerror) g_error_free(gerror);
        return false;
    }
    return true;
}

}  // namespace wake

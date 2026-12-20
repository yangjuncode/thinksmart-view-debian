// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace wake {
namespace {

struct Dict {
    GVariantBuilder builder;
    Dict() { g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT); }
    void add(const char *key, GVariant *value) { g_variant_builder_add(&builder, "{sv}", key, value); }
    GVariant *finish() { return g_variant_new("(a{sv})", &builder); }
};

std::string decode(const char *key, const char *type, GVariant *value) {
    char buffer[64];
    switch (type[0]) {
        case 'b':
            if (!g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN))
                throw std::runtime_error(std::string("expected boolean for ") + key);
            return g_variant_get_boolean(value) ? "true" : "false";
        case 'd':
            if (!g_variant_is_of_type(value, G_VARIANT_TYPE_DOUBLE))
                throw std::runtime_error(std::string("expected double for ") + key);
            if (!std::isfinite(g_variant_get_double(value)))
                throw std::runtime_error(std::string("non-finite value for ") + key);
            g_ascii_dtostr(buffer, sizeof(buffer), g_variant_get_double(value));
            return buffer;
        case 'x':
            if (!g_variant_is_of_type(value, G_VARIANT_TYPE_INT64))
                throw std::runtime_error(std::string("expected int64 for ") + key);
            return std::to_string(g_variant_get_int64(value));
        default:
            if (!g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
                throw std::runtime_error(std::string("expected string for ") + key);
            return g_variant_get_string(value, nullptr);
    }
}

struct Range {
    const char *type;
    double minimum;
    double maximum;
    double step;
};

Range rangeOf(const char *key) {
    if (!std::strcmp(key, "threshold")) return {"d", 0.1, 0.99, 0.01};
    if (!std::strcmp(key, "speaker_threshold")) return {"d", 0.1, 0.99, 0.01};
    if (!std::strcmp(key, "ambiguity_gap")) return {"d", 0.0, 0.5, 0.01};
    if (!std::strcmp(key, "confirm_ms")) return {"x", 0.0, 500.0, 1.0};
    if (!std::strcmp(key, "dedup_ms")) return {"x", 0.0, 30000.0, 1.0};
    if (!std::strcmp(key, "gate_threshold_dbfs")) return {"x", -96.0, 0.0, 1.0};
    if (!std::strcmp(key, "pre_roll_ms")) return {"x", 0.0, 1000.0, 1.0};
    if (!std::strcmp(key, "hold_ms")) return {"x", 0.0, 5000.0, 1.0};
    if (!std::strcmp(key, "min_keyword_ms")) return {"x", 200.0, 3000.0, 1.0};
    if (!std::strcmp(key, "max_keyword_ms")) return {"x", 200.0, 3000.0, 1.0};
    if (!std::strcmp(key, "min_voiced_ms")) return {"x", 100.0, 3000.0, 1.0};
    if (!std::strcmp(key, "enabled")) return {"b", 0.0, 0.0, 0.0};
    if (!std::strcmp(key, "speaker_preload")) return {"b", 0.0, 0.0, 0.0};
    if (!std::strcmp(key, "reject_unknown_wake")) return {"b", 0.0, 0.0, 0.0};
    return {"s", 0.0, 0.0, 0.0};
}


void validate(const Config &config, bool speakerAvailable, bool enrolled,
              const std::vector<std::string> &keywords) {
    if (std::find(keywords.begin(), keywords.end(), config.keyword) == keywords.end())
        throw std::runtime_error("unsupported keyword: " + config.keyword);
    if (config.vadMode != "off") throw std::runtime_error("unsupported vad_mode: " + config.vadMode);
    if (config.speakerMode != "off" && config.speakerMode != "on")
        throw std::runtime_error("unsupported speaker_mode: " + config.speakerMode);
    if ((config.speakerMode == "on" || config.speakerPreload) && !speakerAvailable)
        throw std::runtime_error("speaker model unavailable");
    if (config.rejectUnknownWake) {
        if (config.speakerMode != "on") throw std::runtime_error("reject_unknown_wake requires speaker_mode=on");
        if (!enrolled) throw std::runtime_error("reject_unknown_wake requires an enrolled speaker");
    }
    if (config.minKeywordMs > config.maxKeywordMs)
        throw std::runtime_error("min_keyword_ms must not exceed max_keyword_ms");
    if (config.minVoicedMs + 80 > config.maxKeywordMs)
        throw std::runtime_error("min_voiced_ms leaves too little room within max_keyword_ms");
}

}  // namespace

GVariant *settings(const Config &config) {
    Dict values;
    for (auto key : configKeys()) {
        const char *name = configKeyName(key);
        const auto value = configValue(config, key);
        switch (rangeOf(name).type[0]) {
            case 'b': values.add(name, g_variant_new_boolean(value == "true")); break;
            case 'd': values.add(name, g_variant_new_double(g_ascii_strtod(value.c_str(), nullptr))); break;
            case 'x': values.add(name, g_variant_new_int64(std::stoll(value))); break;
            default: values.add(name, g_variant_new_string(value.c_str())); break;
        }
    }
    return values.finish();
}

Config patchedConfig(const Config &base, GVariant *patch, bool speakerAvailable, bool enrolled,
                     const std::vector<std::string> &keywords) {
    if (!patch || !g_variant_is_of_type(patch, G_VARIANT_TYPE_VARDICT))
        throw std::runtime_error("configuration patch must be a{sv}");
    Config next = base;
    std::vector<std::string> seen;
    GVariantIter iterator;
    g_variant_iter_init(&iterator, patch);
    const char *name = nullptr;
    GVariant *value = nullptr;
    while (g_variant_iter_next(&iterator, "{&sv}", &name, &value)) {
        bool duplicate = false;
        for (const auto &previous : seen) duplicate = duplicate || previous == name;
        if (duplicate) {
            g_variant_unref(value);
            throw std::runtime_error(std::string("duplicate key: ") + name);
        }
        seen.emplace_back(name);
        ConfigKey key;
        if (!configKeyLookup(name, key)) {
            g_variant_unref(value);
            throw std::runtime_error(std::string("unknown key: ") + name);
        }
        std::string encoded;
        try {
            encoded = decode(name, rangeOf(name).type, value);
            applyConfigValue(next, key, encoded);
        } catch (...) {
            g_variant_unref(value);
            throw;
        }
        g_variant_unref(value);
    }
    validate(next, speakerAvailable, enrolled, keywords);
    return next;
}

GVariant *capabilities(const Package &package, const std::vector<std::string> &keywords,
                       const std::vector<std::pair<std::string, std::string>> &labels, bool canImport) {
    Dict values;
    GVariantBuilder keywordsBuilder;
    g_variant_builder_init(&keywordsBuilder, G_VARIANT_TYPE("as"));
    if (!package.version.empty())
        for (const auto &keyword : keywords) g_variant_builder_add(&keywordsBuilder, "s", keyword.c_str());
    values.add("Keywords", g_variant_builder_end(&keywordsBuilder));
    GVariantBuilder labelsBuilder;
    g_variant_builder_init(&labelsBuilder, G_VARIANT_TYPE("a{ss}"));
    if (!package.version.empty())
        for (const auto &entry : labels)
            g_variant_builder_add(&labelsBuilder, "{ss}", entry.first.c_str(), entry.second.c_str());
    values.add("KeywordLabels", g_variant_builder_end(&labelsBuilder));
    values.add("CanImportKeyword", g_variant_new_boolean(canImport));
    GVariantBuilder modes;
    g_variant_builder_init(&modes, G_VARIANT_TYPE("as"));
    g_variant_builder_add(&modes, "s", "off");
    values.add("VadModes", g_variant_builder_end(&modes));
    values.add("SpeakerAvailable", g_variant_new_boolean(package.speaker));
    values.add("Calibrated", g_variant_new_boolean(package.calibrated));
    values.add("ModelVersion", g_variant_new_string(package.version.c_str()));
    GVariant *defaults = settings(Config());
    GVariant *dict = g_variant_get_child_value(defaults, 0);
    values.add("Defaults", dict);
    g_variant_unref(dict);
    g_variant_unref(defaults);

    GVariantBuilder parameters;
    g_variant_builder_init(&parameters, G_VARIANT_TYPE("a{sa{sv}}"));
    for (auto key : configKeys()) {
        const char *name = configKeyName(key);
        const Range range = rangeOf(name);
        GVariantBuilder entry;
        g_variant_builder_init(&entry, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&entry, "{sv}", "Type", g_variant_new_string(range.type));
        if (range.type[0] == 'd' || range.type[0] == 'x') {
            g_variant_builder_add(&entry, "{sv}", "Min", g_variant_new_double(range.minimum));
            g_variant_builder_add(&entry, "{sv}", "Max", g_variant_new_double(range.maximum));
            g_variant_builder_add(&entry, "{sv}", "Step", g_variant_new_double(range.step));
        }
        g_variant_builder_add(&parameters, "{sa{sv}}", name, &entry);
    }
    values.add("Parameters", g_variant_builder_end(&parameters));
    return values.finish();
}

}  // namespace wake

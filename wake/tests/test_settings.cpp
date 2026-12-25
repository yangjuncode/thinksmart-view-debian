// SPDX-License-Identifier: GPL-3.0-or-later
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include <glib.h>

#include "settings.hpp"

namespace {

int failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);        \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

struct Variant {
    GVariant *value = nullptr;
    explicit Variant(GVariant *v) : value(v) {}
    explicit Variant(const char *text) : value(g_variant_parse(G_VARIANT_TYPE_VARDICT, text, nullptr, nullptr, nullptr)) {}
    ~Variant() {
        if (value) g_variant_unref(value);
    }
    Variant(const Variant &) = delete;
    Variant &operator=(const Variant &) = delete;
    operator bool() const { return value != nullptr; }
    bool flag() const { return g_variant_get_boolean(value); }
    double real() const { return g_variant_get_double(value); }
    int64_t integer() const { return g_variant_get_int64(value); }
    const char *text() const { return g_variant_get_string(value, nullptr); }
    bool is(const GVariantType *type) const { return value && g_variant_is_of_type(value, type); }
};

GVariant *member(GVariant *container, const char *key) { return g_variant_lookup_value(container, key, nullptr); }

bool applies(const char *text, bool speakerAvailable = true, bool enrolled = true) {
    Variant patch(text);
    CHECK(patch);
    if (!patch) return false;
    try {
        wake::patchedConfig(wake::Config(), patch.value, speakerAvailable, enrolled);
    } catch (const std::runtime_error &) {
        return false;
    }
    return true;
}

void testSettings() {
    wake::Config config;
    config.enabled = true;
    config.threshold = 0.72;
    config.confirmMs = 55;
    Variant values(wake::settings(config));
    CHECK(values && g_variant_is_of_type(values.value, G_VARIANT_TYPE("(a{sv})")));
    if (!values) return;
    GVariant *dict = g_variant_get_child_value(values.value, 0);
    CHECK(g_variant_n_children(dict) == wake::configKeys().size());
    Variant enabled(member(dict, "enabled"));
    Variant threshold(member(dict, "threshold"));
    Variant confirm(member(dict, "confirm_ms"));
    Variant keyword(member(dict, "keyword"));
    CHECK(enabled.is(G_VARIANT_TYPE_BOOLEAN) && enabled.flag());
    CHECK(threshold.is(G_VARIANT_TYPE_DOUBLE) && std::fabs(threshold.real() - 0.72) < 1e-9);
    CHECK(confirm.is(G_VARIANT_TYPE_INT64) && confirm.integer() == 55);
    CHECK(keyword.is(G_VARIANT_TYPE_STRING) && !std::strcmp(keyword.text(), "xiaohong"));
    g_variant_unref(dict);
}

void testPatch() {
    wake::Config base;
    base.dedupMs = 2500;
    Variant patch("{'gate_threshold_dbfs': <int64 -52>, 'confirm_ms': <int64 30>, "
                  "'threshold': <0.6>, 'hold_ms': <int64 700>}");
    CHECK(patch);
    if (!patch) return;
    const wake::Config next = wake::patchedConfig(base, patch.value, true, true);
    CHECK(next.gateThresholdDbfs == -52 && next.confirmMs == 30 && next.holdMs == 700);
    CHECK(std::fabs(next.threshold - 0.6) < 1e-9 && next.dedupMs == 2500);
    CHECK(base.gateThresholdDbfs == -48 && base.confirmMs == 40 && base.holdMs == 800);
    CHECK(std::fabs(base.threshold - 0.65) < 1e-9);
}

void testTypes() {
    CHECK(!applies("{'confirm_ms': <'40'>}"));
    CHECK(!applies("{'enabled': <int64 1>}"));
    CHECK(!applies("{'threshold': <'0.6'>}"));
    CHECK(!applies("{'threshold': <int64 1>}"));
    CHECK(!applies("{'hold_ms': <40.0>}"));
    CHECK(!applies("{'ambiguity_gap': <int64 0>}"));
    CHECK(!applies("{'keyword': <int64 1>}"));
    CHECK(!applies("{'vad_mode': <int64 1>}"));
    CHECK(!applies("{'speaker_mode': <true>}"));
    CHECK(applies("{'gate_threshold_dbfs': <int64 -48>}"));
    CHECK(!applies("{'gate_threshold_dbfs': <double -48.0>}"));
    CHECK(!applies("{'gate_threshold_dbfs': <int64 -200>}"));
    CHECK(!applies("{'not_a_key': <int64 1>}"));
    CHECK(!applies("{'hold_ms': <int64 700>, 'hold_ms': <int64 800>}"));
    CHECK(!applies("{'threshold': <double nan>}"));
    CHECK(!applies("{'speaker_threshold': <double inf>}"));
}

void testValues() {
    CHECK(!applies("{'keyword': <'xiaohong2'>}"));
    CHECK(!applies("{'keyword': <''>}"));
    CHECK(!applies("{'vad_mode': <'shadow'>}"));
    CHECK(applies("{'keyword': <'xiaohong'>}"));
    CHECK(applies("{'vad_mode': <'off'>}"));
}

void testSpeaker() {
    CHECK(!applies("{'speaker_mode': <'on'>}", false, false));
    CHECK(applies("{'speaker_preload': <true>}", false, false));
    CHECK(applies("{'speaker_preload': <false>}", false, false));
    CHECK(!applies("{'speaker_mode': <'on'>, 'reject_unknown_wake': <true>}", true, false));
    CHECK(applies("{'speaker_mode': <'on'>, 'reject_unknown_wake': <true>}", true, true));
    CHECK(!applies("{'reject_unknown_wake': <true>}", true, false));
    CHECK(!applies("{'speaker_mode': <'strict'>}"));
    CHECK(applies("{'speaker_mode': <'off'>}", false, false));
}

void testCrossField() {
    CHECK(!applies("{'min_keyword_ms': <int64 1400>, 'max_keyword_ms': <int64 700>}"));
    CHECK(!applies("{'min_keyword_ms': <int64 700>, 'max_keyword_ms': <int64 760>, 'min_voiced_ms': <int64 700>}"));
    CHECK(!applies("{'min_voiced_ms': <int64 2000>}"));
    CHECK(applies("{'min_keyword_ms': <int64 650>, 'max_keyword_ms': <int64 730>, 'min_voiced_ms': <int64 650>}"));
}

void testCapabilities() {
    wake::Package package;
    package.version = "v1-abc";
    package.calibrated = true;
    Variant caps(wake::capabilities(package));
    CHECK(caps && g_variant_is_of_type(caps.value, G_VARIANT_TYPE("(a{sv})")));
    if (!caps) return;
    GVariant *dict = g_variant_get_child_value(caps.value, 0);
    Variant keywords(member(dict, "Keywords"));
    Variant modes(member(dict, "VadModes"));
    Variant speaker(member(dict, "SpeakerAvailable"));
    Variant calibrated(member(dict, "Calibrated"));
    Variant version(member(dict, "ModelVersion"));
    Variant defaults(member(dict, "Defaults"));
    Variant parameters(member(dict, "Parameters"));
    CHECK(keywords.is(G_VARIANT_TYPE("as")) && g_variant_n_children(keywords.value) == 1);
    CHECK(modes.is(G_VARIANT_TYPE("as")) && g_variant_n_children(modes.value) == 1);
    if (modes) {
        const char *mode = nullptr;
        g_variant_get_child(modes.value, 0, "&s", &mode);
        CHECK(mode && !std::strcmp(mode, "off"));
    }
    CHECK(speaker.is(G_VARIANT_TYPE_BOOLEAN) && !speaker.flag());
    CHECK(calibrated.is(G_VARIANT_TYPE_BOOLEAN) && calibrated.flag());
    CHECK(version.is(G_VARIANT_TYPE_STRING) && !std::strcmp(version.text(), "v1-abc"));
    CHECK(defaults.is(G_VARIANT_TYPE("a{sv}")) && g_variant_n_children(defaults.value) == wake::configKeys().size());
    CHECK(parameters.is(G_VARIANT_TYPE("a{sa{sv}}")));
    CHECK(parameters && g_variant_n_children(parameters.value) == wake::configKeys().size());
    g_variant_unref(dict);

    const char *names[] = {"threshold", "confirm_ms", "enabled", "keyword"};
    const char *types[] = {"d", "x", "b", "s"};
    const double minimums[] = {0.1, 0.0, 0.0, 0.0};
    const double maximums[] = {0.99, 500.0, 0.0, 0.0};
    const double steps[] = {0.01, 1.0, 0.0, 0.0};
    for (size_t i = 0; i < 4; ++i) {
        Variant entry(parameters ? g_variant_lookup_value(parameters.value, names[i], G_VARIANT_TYPE("a{sv}"))
                                 : nullptr);
        CHECK(entry);
        if (!entry) continue;
        Variant type(member(entry.value, "Type"));
        CHECK(type.is(G_VARIANT_TYPE_STRING) && !std::strcmp(type.text(), types[i]));
        if (types[i][0] == 'b' || types[i][0] == 's') continue;
        Variant minimum(member(entry.value, "Min"));
        Variant maximum(member(entry.value, "Max"));
        Variant step(member(entry.value, "Step"));
        CHECK(minimum && std::fabs(minimum.real() - minimums[i]) < 1e-9);
        CHECK(maximum && std::fabs(maximum.real() - maximums[i]) < 1e-9);
        CHECK(step && std::fabs(step.real() - steps[i]) < 1e-9);
    }

    wake::Package absent;
    Variant empty(wake::capabilities(absent));
    CHECK(empty);
    if (!empty) return;
    GVariant *bare = g_variant_get_child_value(empty.value, 0);
    Variant keywordsNone(member(bare, "Keywords"));
    CHECK(keywordsNone.is(G_VARIANT_TYPE("as")) && g_variant_n_children(keywordsNone.value) == 0);
    g_variant_unref(bare);
}

}  // namespace

int main() {
    testSettings();
    testPatch();
    testTypes();
    testValues();
    testSpeaker();
    testCrossField();
    testCapabilities();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("all settings checks passed\n");
    return 0;
}

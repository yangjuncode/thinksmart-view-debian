// SPDX-License-Identifier: GPL-3.0-or-later
#include "bus.hpp"
#include "settings.hpp"
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <glib-unix.h>
#include <string>
#include <vector>

namespace {
using namespace wake;

constexpr int kTimeoutMs = 5000;
constexpr char kUsage[] =
    "Usage: thinksmart-wakectl status|config|capabilities|reload|enable|disable|set key=value...|monitor|"
    "speakers list|speakers delete ID|enroll ID NAME [--keyword xiaohong] [--samples 6] [--append]|"
    "keywords list|keywords save ID|- LABEL [TOKENS]|keywords delete ID\n";

void printValue(GVariant *args) {
    auto *value = g_variant_get_child_value(args, 0);
    auto *text = g_variant_print(value, TRUE);
    puts(text);
    fflush(stdout);
    g_free(text);
    g_variant_unref(value);
}

void printError(GError *error) {
    fprintf(stderr, "%s\n", error->message);
    g_error_free(error);
}

GVariant *callWakeTo(GDBusConnection *bus, const std::string &name, const char *method, GVariant *args,
                     const GVariantType *replyType, GError **error) {
    return g_dbus_connection_call_sync(bus, name.c_str(), kWakePath, kWakeInterface, method, args, replyType,
        G_DBUS_CALL_FLAGS_NONE, kTimeoutMs, nullptr, error);
}

GVariant *callWake(GDBusConnection *bus, const char *method, GVariant *args, const GVariantType *replyType,
                   GError **error) {
    return callWakeTo(bus, kWakeName, method, args, replyType, error);
}

bool nameOwner(GDBusConnection *bus, std::string *owner, GError **error) {
    GVariant *reply = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "GetNameOwner", g_variant_new("(s)", kWakeName), G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NONE, kTimeoutMs, nullptr, error);
    if (!reply) return false;
    const char *unique = nullptr;
    g_variant_get(reply, "(&s)", &unique);
    if (owner) *owner = unique ? unique : "";
    g_variant_unref(reply);
    return true;
}

bool buildPatch(int argc, char **argv, GVariant **patch) {
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    GVariant *values = settings(Config());
    GVariant *dict = g_variant_get_child_value(values, 0);
    bool ok = true;
    for (int i = 2; i < argc; ++i) {
        const char *text = argv[i];
        const char *split = std::strchr(text, '=');
        const std::string key = split ? std::string(text, static_cast<size_t>(split - text)) : std::string();
        const char *value = split ? split + 1 : "";
        GVariant *existing = split ? g_variant_lookup_value(dict, key.c_str(), nullptr) : nullptr;
        if (!existing) {
            ok = false;
        } else if (g_variant_is_of_type(existing, G_VARIANT_TYPE_BOOLEAN)) {
            if (std::strcmp(value, "true") && std::strcmp(value, "false"))
                ok = false;
            else
                g_variant_builder_add(&builder, "{sv}", key.c_str(), g_variant_new_boolean(!std::strcmp(value, "true")));
            g_variant_unref(existing);
        } else if (g_variant_is_of_type(existing, G_VARIANT_TYPE_STRING)) {
            g_variant_builder_add(&builder, "{sv}", key.c_str(), g_variant_new_string(value));
            g_variant_unref(existing);
        } else {
            GError *error = nullptr;
            GVariant *parsed = g_variant_parse(g_variant_get_type(existing), value, nullptr, nullptr, &error);
            if (error) g_error_free(error);
            if (parsed) {
                g_variant_builder_add(&builder, "{sv}", key.c_str(), parsed);
                g_variant_unref(parsed);
            } else ok = false;
            g_variant_unref(existing);
        }
        if (!ok) break;
    }
    g_variant_unref(dict);
    g_variant_unref(values);
    if (!ok) {
        g_variant_builder_clear(&builder);
        return false;
    }
    *patch = g_variant_new("(a{sv})", &builder);
    return true;
}

struct EnrollOptions {
    std::string id;
    std::string name;
    std::string keyword = "xiaohong";
    guint32 samples = 6;
    bool append = false;
};

bool parseEnroll(int argc, char **argv, EnrollOptions &out) {
    int positionals = 0;
    bool seenKeyword = false;
    bool seenSamples = false;
    bool seenAppend = false;
    for (int i = 2; i < argc; ++i) {
        const char *arg = argv[i];
        if (!std::strcmp(arg, "--keyword")) {
            if (seenKeyword || i + 1 >= argc || !argv[i + 1][0]) return false;
            out.keyword = argv[++i];
            seenKeyword = true;
        } else if (!std::strcmp(arg, "--samples")) {
            if (seenSamples || i + 1 >= argc) return false;
            const char *value = argv[++i];
            if (!value[0]) return false;
            for (const char *p = value; *p; ++p) {
                if (*p < '0' || *p > '9') return false;
            }
            const gint64 parsed = g_ascii_strtoll(value, nullptr, 10);
            if (parsed < 5 || parsed > 8) return false;
            out.samples = static_cast<guint32>(parsed);
            seenSamples = true;
        } else if (!std::strcmp(arg, "--append")) {
            if (seenAppend) return false;
            out.append = true;
            seenAppend = true;
        } else if (arg[0] == '-' || !arg[0]) {
            return false;
        } else if (++positionals == 1) {
            out.id = arg;
        } else if (positionals == 2) {
            out.name = arg;
        } else {
            return false;
        }
    }
    return positionals == 2;
}

struct EnrollState {
    GDBusConnection *bus = nullptr;
    std::string owner;
    GMainLoop *loop = nullptr;
    int status = 0;
    bool done = false;
    bool interrupted = false;
};

void finishEnroll(EnrollState *state, int status) {
    state->status = status;
    state->done = true;
    if (state->loop) g_main_loop_quit(state->loop);
}

void onEnrollProgress(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *,
                      GVariant *parameters, gpointer userData) {
    auto *state = static_cast<EnrollState *>(userData);
    if (state->done) return;
    GVariant *dict = g_variant_get_child_value(parameters, 0);
    const char *raw = nullptr;
    guint32 accepted = 0;
    guint32 required = 0;
    gboolean active = FALSE;
    g_variant_lookup(dict, "reason", "&s", &raw);
    g_variant_lookup(dict, "accepted", "u", &accepted);
    g_variant_lookup(dict, "required", "u", &required);
    g_variant_lookup(dict, "active", "b", &active);
    const std::string reason = raw ? raw : "";
    g_variant_unref(dict);
    std::printf("%s accepted=%u required=%u active=%s\n", reason.c_str(), accepted, required,
        active ? "true" : "false");
    std::fflush(stdout);
    if (!active) {
        fputs("enrollment is no longer active\n", stderr);
        finishEnroll(state, 1);
        return;
    }
    if (required < 5 || required > 8) {
        fputs("invalid enrollment required sample count\n", stderr);
        finishEnroll(state, 1);
        return;
    }
    if (reason == "no_keyword" || reason == "rejected") return;
    if (accepted < required) return;
    GError *error = nullptr;
    GVariant *reply = callWakeTo(state->bus, state->owner, "CommitEnroll", nullptr, G_VARIANT_TYPE("(a{sv})"), &error);
    if (!reply) {
        printError(error);
        finishEnroll(state, 1);
        return;
    }
    printValue(reply);
    g_variant_unref(reply);
    finishEnroll(state, 0);
}

void onNameOwnerChanged(GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *,
                        GVariant *parameters, gpointer userData) {
    auto *state = static_cast<EnrollState *>(userData);
    if (state->done) return;
    const char *name = nullptr;
    const char *oldOwner = nullptr;
    const char *newOwner = nullptr;
    g_variant_get(parameters, "(&s&s&s)", &name, &oldOwner, &newOwner);
    if (std::strcmp(name, kWakeName)) return;
    fputs("wake service owner changed\n", stderr);
    finishEnroll(state, 1);
}

gboolean onInterrupt(gpointer userData) {
    auto *state = static_cast<EnrollState *>(userData);
    state->interrupted = true;
    state->status = 130;
    state->done = true;
    if (state->loop) g_main_loop_quit(state->loop);
    return G_SOURCE_REMOVE;
}

int runEnroll(int argc, char **argv) {
    EnrollOptions options;
    if (!parseEnroll(argc, argv, options)) {
        fputs(kUsage, stderr);
        return 2;
    }
    GError *error = nullptr;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        printError(error);
        return 1;
    }
    std::string owner;
    if (!nameOwner(bus, &owner, &error)) {
        printError(error);
        g_object_unref(bus);
        return 1;
    }
    GMainLoop *loop = g_main_loop_new(nullptr, FALSE);
    EnrollState state;
    state.bus = bus;
    state.owner = owner;
    state.loop = loop;
    guint ownerId = g_dbus_connection_signal_subscribe(bus, "org.freedesktop.DBus", "org.freedesktop.DBus",
        "NameOwnerChanged", "/org/freedesktop/DBus", kWakeName, G_DBUS_SIGNAL_FLAGS_NONE,
        onNameOwnerChanged, &state, nullptr);
    std::string current;
    if (!nameOwner(bus, &current, &error) || current != owner) {
        if (error) printError(error);
        else fputs("wake service owner changed\n", stderr);
        g_dbus_connection_signal_unsubscribe(bus, ownerId);
        g_main_loop_unref(loop);
        g_object_unref(bus);
        return 1;
    }
    guint progressId = g_dbus_connection_signal_subscribe(bus, owner.c_str(), kWakeInterface, "EnrollProgress",
        kWakePath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE, onEnrollProgress, &state, nullptr);
    guint interruptId = g_unix_signal_add(SIGINT, onInterrupt, &state);
    GVariant *start = callWakeTo(bus, owner, "StartEnroll",
        g_variant_new("(sssub)", options.id.c_str(), options.name.c_str(), options.keyword.c_str(),
            options.samples, options.append),
        G_VARIANT_TYPE("(a{sv})"), &error);
    if (!start) {
        printError(error);
        g_source_remove(interruptId);
        g_dbus_connection_signal_unsubscribe(bus, progressId);
        g_dbus_connection_signal_unsubscribe(bus, ownerId);
        g_main_loop_unref(loop);
        g_object_unref(bus);
        return 1;
    }
    printValue(start);
    g_variant_unref(start);
    g_main_loop_run(loop);
    if (!state.interrupted) g_source_remove(interruptId);
    g_dbus_connection_signal_unsubscribe(bus, progressId);
    g_dbus_connection_signal_unsubscribe(bus, ownerId);
    g_main_loop_unref(loop);
    g_object_unref(bus);
    return state.status;
}

int runSpeakers(int argc, char **argv) {
    if (argc < 3) {
        fputs(kUsage, stderr);
        return 2;
    }
    const bool list = !std::strcmp(argv[2], "list");
    const bool remove = !std::strcmp(argv[2], "delete");
    if ((list && argc != 3) || (remove && (argc != 4 || !argv[3][0])) || (!list && !remove)) {
        fputs(kUsage, stderr);
        return 2;
    }
    GError *error = nullptr;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        printError(error);
        return 1;
    }
    GVariant *reply = callWake(bus, list ? "ListSpeakers" : "DeleteSpeaker",
        list ? nullptr : g_variant_new("(s)", argv[3]),
        list ? G_VARIANT_TYPE("(aa{sv})") : G_VARIANT_TYPE("(b)"), &error);
    int status = 0;
    if (reply) {
        printValue(reply);
        if (!list) {
            gboolean deleted = FALSE;
            g_variant_get(reply, "(b)", &deleted);
            if (!deleted) status = 1;
        }
        g_variant_unref(reply);
    } else {
        printError(error);
        status = 1;
    }
    g_object_unref(bus);
    return status;
}
}

int runKeywords(int argc, char **argv) {
    if (argc < 3) {
        fputs(kUsage, stderr);
        return 2;
    }
    const bool list = !std::strcmp(argv[2], "list");
    const bool save = !std::strcmp(argv[2], "save");
    const bool remove = !std::strcmp(argv[2], "delete");
    if ((list && argc != 3) || (save && (argc < 5 || argc > 6)) || (remove && (argc != 4 || !argv[3][0])) ||
        (!list && !save && !remove)) {
        fputs(kUsage, stderr);
        return 2;
    }
    GError *error = nullptr;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        if (error) printError(error);
        return 1;
    }
    GVariant *reply = nullptr;
    if (list) {
        reply = callWake(bus, "ListKeywords", nullptr, G_VARIANT_TYPE("(aa{sv})"), &error);
    } else if (save) {
        const char *id = !std::strcmp(argv[3], "-") ? "" : argv[3];
        const char *label = argv[4];
        const char *tokens = argc == 6 ? argv[5] : "";
        reply = callWake(bus, "SaveKeyword", g_variant_new("(sss)", id, label, tokens),
                         G_VARIANT_TYPE("(a{sv})"), &error);
    } else {
        reply = callWake(bus, "DeleteKeyword", g_variant_new("(s)", argv[3]),
                         G_VARIANT_TYPE("(b)"), &error);
    }
    g_object_unref(bus);
    if (!reply) {
        if (error) printError(error);
        return 1;
    }
    printValue(reply);
    g_variant_unref(reply);
    return 0;
}

int main(int argc, char **argv) {
    const char *command = argc >= 2 ? argv[1] : "";
    if (!std::strcmp(command, "keywords")) return runKeywords(argc, argv);
    if (!std::strcmp(command, "enroll")) return runEnroll(argc, argv);
    if (!std::strcmp(command, "speakers")) return runSpeakers(argc, argv);
    const char *method = nullptr;
    GVariant *args = nullptr;
    GVariant *patch = nullptr;
    bool settable = false;
    if (!strcmp(command, "status")) method = "GetStatus";
    else if (!strcmp(command, "config")) method = "GetConfig";
    else if (!strcmp(command, "capabilities")) method = "GetCapabilities";
    else if (!strcmp(command, "reload")) method = "ReloadModels";
    else if (!strcmp(command, "enable") || !strcmp(command, "disable")) {
        method = "SetEnabled";
        args = g_variant_new("(b)", !strcmp(command, "enable"));
    } else if (!strcmp(command, "set") && argc > 2) {
        method = "SetConfig";
        settable = true;
    } else if (strcmp(command, "monitor")) {
        fputs(kUsage, stderr);
        return 2;
    }
    if (strcmp(command, "set") && argc > 2) {
        fputs(kUsage, stderr);
        return 2;
    }
    if (settable && !buildPatch(argc, argv, &patch)) {
        fputs("invalid configuration value\n", stderr);
        return 2;
    }
    GError *error = nullptr;
    auto *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (bus && method) {
        auto *reply = g_dbus_connection_call_sync(bus, kWakeName, kWakePath, kWakeInterface, method,
            patch ? patch : args, G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, kTimeoutMs, nullptr, &error);
        if (reply) {
            printValue(reply);
            g_variant_unref(reply);
        }
    } else if (bus) {
        auto *loop = g_main_loop_new(nullptr, FALSE);
        guint id = g_dbus_connection_signal_subscribe(bus, kWakeName, kWakeInterface, "WakeDetected", kWakePath,
            nullptr, G_DBUS_SIGNAL_FLAGS_NONE, [](GDBusConnection *, const char *, const char *, const char *,
                const char *, GVariant *payload, gpointer) { printValue(payload); }, nullptr, nullptr);
        g_main_loop_run(loop);
        g_dbus_connection_signal_unsubscribe(bus, id);
        g_main_loop_unref(loop);
    }
    if (bus) g_object_unref(bus);
    if (error) {
        fprintf(stderr, "%s\n", error->message);
        g_error_free(error);
        return 1;
    }
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "bus.hpp"
#include <cstring>

static void printStatus(GVariant *reply) {
    GVariantIter *iter;
    g_variant_get(reply, "(a{sv})", &iter);
    const char *key;
    GVariant *v;
    const char *prefix = "";
    putchar('{');
    while (g_variant_iter_next(iter, "{&sv}", &key, &v)) {
        printf("%s\"%s\":", prefix, key);
        prefix = ",";
        if (g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN)) {
            fputs(g_variant_get_boolean(v) ? "true" : "false", stdout);
        } else {
            putchar('"');
            for (auto p = g_variant_get_string(v, nullptr); *p; ++p) {
                if (*p == '"' || *p == '\\') putchar('\\');
                if ((unsigned char)*p < 32) printf("\\u%04x", *p);
                else putchar(*p);
            }
            putchar('"');
        }
        g_variant_unref(v);
    }
    g_variant_iter_free(iter);
    puts("}");
    fflush(stdout);
}

[[noreturn]] static void usage() {
    fputs("Usage: thinksmart-audioctl status [--json] | watch | set {aec|enhancement} {on|off} ...\n", stderr);
    exit(2);
}

int main(int argc, char **argv) {
    if (argc < 2) usage();
    GVariant *args = nullptr;
    const char *method = "GetStatus";
    if (!strcmp(argv[1], "watch") && argc == 2) {
        g_dbus_connection_signal_subscribe(session(), name, name, "StatusChanged", path, nullptr,
            G_DBUS_SIGNAL_FLAGS_NONE, [](auto, auto, auto, auto, auto, GVariant *v, void *) { printStatus(v); },
            nullptr, nullptr);
        g_main_loop_run(g_main_loop_new(nullptr, false));
        return 0;
    }
    if (!strcmp(argv[1], "set")) {
        if (argc != 4 && argc != 6) usage();
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sb}"));
        for (int i = 2; i < argc; i += 2) {
            const char *key = !strcmp(argv[i], "aec") ? aecKey :
                              !strcmp(argv[i], "enhancement") ? enhancementKey : nullptr;
            if (!key || (i > 2 && !strcmp(argv[i], argv[2]))) usage();
            bool on = !strcmp(argv[i+1], "on");
            if (!on && strcmp(argv[i+1], "off")) usage();
            g_variant_builder_add(&b, "{sb}", key, on);
        }
        method = "SetEnabled";
        args = g_variant_new("(a{sb})", &b);
    } else if (strcmp(argv[1], "status") || (argc != 2 && (argc != 3 || strcmp(argv[2], "--json")))) usage();
    GError *err = nullptr;
    auto reply = g_dbus_connection_call_sync(session(), name, path, name, method, args, G_VARIANT_TYPE("(a{sv})"),
                                              G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (!reply) {
        fprintf(stderr, "%s\n", err->message);
        return 1;
    }
    printStatus(reply);
    g_variant_unref(reply);
}

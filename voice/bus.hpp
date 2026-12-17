// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gio/gio.h>
#include <cstdio>
#include <cstdlib>

constexpr char name[] = "org.thinksmart.Audio1";
constexpr char path[] = "/org/thinksmart/Audio1";
constexpr char aecKey[] = "AecEnabled";
constexpr char enhancementKey[] = "EnhancementEnabled";

inline GDBusConnection *session() {
    GError *error = nullptr;
    auto bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        fprintf(stderr, "%s\n", error->message);
        exit(1);
    }
    return bus;
}

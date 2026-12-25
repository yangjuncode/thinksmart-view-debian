// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gio/gio.h>
#include <unistd.h>

#include "pcm.hpp"

namespace wake {

constexpr char kWakeName[] = "org.thinksmart.Wake1";
constexpr char kWakePath[] = "/org/thinksmart/Wake1";
constexpr char kWakeInterface[] = "org.thinksmart.Wake1";

constexpr char kStatusXml[] = R"(<node><interface name="org.thinksmart.Wake1">)"
                              R"(<method name="GetStatus"><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="SetEnabled"><arg type="b" direction="in"/>)"
                              R"(<arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="GetConfig"><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="SetConfig"><arg type="a{sv}" direction="in"/>)"
                              R"(<arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="GetCapabilities"><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="ReloadModels"><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="StartEnroll"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="u" direction="in"/><arg type="b" direction="in"/><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="CommitEnroll"><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="CancelEnroll"><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="ListSpeakers"><arg type="aa{sv}" direction="out"/></method>)"
                              R"(<method name="DeleteSpeaker"><arg type="s" direction="in"/><arg type="b" direction="out"/></method>)"
                              R"(<method name="ListKeywords"><arg type="aa{sv}" direction="out"/></method>)"
                              R"(<method name="SaveKeyword"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="out"/></method>)"
                              R"(<method name="DeleteKeyword"><arg type="s" direction="in"/><arg type="b" direction="out"/></method>)"
                              R"(<signal name="StatusChanged"><arg type="a{sv}"/></signal>)"
                              R"(<signal name="ConfigChanged"><arg type="a{sv}"/></signal>)"
                              R"(<signal name="WakeCandidate"><arg type="a{sv}"/></signal>)"
                              R"(<signal name="WakeDetected"><arg type="a{sv}"/></signal>)"
                              R"(<signal name="EnrollProgress"><arg type="a{sv}"/></signal>)"
                              R"(</interface></node>)";

inline bool wakeAuthorized(GDBusConnection *connection, GDBusMethodInvocation *invocation) {
    const char *sender = g_dbus_method_invocation_get_sender(invocation);
    if (!sender) return false;
#ifdef WAKE_TEST_ALLOW_EUID
    const guint32 allowed = geteuid();
#else
    const guint32 allowed = 0;
#endif
    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_sync(
        connection, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixUser",
        g_variant_new("(s)", sender), G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &error);
    if (!reply) {
        if (error) g_error_free(error);
        return false;
    }
    guint32 uid = G_MAXUINT32;
    g_variant_get(reply, "(u)", &uid);
    g_variant_unref(reply);
    return uid == allowed;
}

}  // namespace wake

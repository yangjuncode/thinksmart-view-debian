// SPDX-License-Identifier: GPL-3.0-or-later
#include "panel.h"
#define NM "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
enum { WIFI = 2, PREPARE = 40, ACTIVATED = 100 };

static const char *status(GDBusObjectManager *manager) {
    g_autoptr(GDBusInterface) root = g_dbus_object_manager_get_interface(manager, NM_PATH, NM);
    if (!root)
        return NULL;
    g_autoptr(GVariant) enabled = g_dbus_proxy_get_cached_property(G_DBUS_PROXY(root), "WirelessEnabled");
    g_autoptr(GVariant) hardware = g_dbus_proxy_get_cached_property(G_DBUS_PROXY(root), "WirelessHardwareEnabled");
    if (!enabled || !hardware)
        return NULL;
    if (!g_variant_get_boolean(enabled) || !g_variant_get_boolean(hardware))
        return "已禁用";
    g_autolist(GDBusObject) objects = g_dbus_object_manager_get_objects(manager);
    const char *label = NULL;
    for (GList *l = objects; l; l = l->next) {
        g_autoptr(GDBusInterface) dev = g_dbus_object_get_interface(l->data, NM ".Device");
        if (!dev)
            continue;
        g_autoptr(GVariant) type = g_dbus_proxy_get_cached_property(G_DBUS_PROXY(dev), "DeviceType");
        if (!type || g_variant_get_uint32(type) != WIFI)
            continue;
        g_autoptr(GVariant) state = g_dbus_proxy_get_cached_property(G_DBUS_PROXY(dev), "State");
        if (!state)
            continue;
        guint value = g_variant_get_uint32(state);
        if (value == ACTIVATED)
            return "Wi-Fi";
        if (value >= PREPARE && value < ACTIVATED)
            label = "连接中";
        else if (!label)
            label = "离线";
    }
    return label;
}

static void refresh(GtkButton *button) {
    const char *label = status(g_object_get_data(G_OBJECT(button), "nm"));
    gtk_button_set_label(button, label ? label : "Wi-Fi ?");
    gtk_widget_set_sensitive(GTK_WIDGET(button), label != NULL);
}

static void connected(GObject *source, GAsyncResult *result, gpointer data) {
    GWeakRef *ref = data;
    g_autoptr(GtkButton) button = g_weak_ref_get(ref);
    g_weak_ref_clear(ref);
    g_free(ref);
    g_autoptr(GDBusObjectManager) manager = g_dbus_object_manager_client_new_for_bus_finish(result, NULL);
    if (!button || !manager)
        return;
    g_object_set_data_full(G_OBJECT(button), "nm", g_object_ref(manager), g_object_unref);
    const char *events[] = {"interface-added", "interface-removed", "object-added", "object-removed",
                            "interface-proxy-properties-changed"};
    for (guint i = 0; i < G_N_ELEMENTS(events); i++)
        g_signal_connect_object(manager, events[i], G_CALLBACK(refresh), button, G_CONNECT_SWAPPED);
    refresh(button);
}

void wifi_watch(GtkWidget *button) {
    GWeakRef *ref = g_new(GWeakRef, 1);
    g_weak_ref_init(ref, button);
    gtk_widget_set_sensitive(button, FALSE);
    g_dbus_object_manager_client_new_for_bus(G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
                                             NM, "/org/freedesktop", NULL, NULL, NULL, NULL, connected, ref);
}

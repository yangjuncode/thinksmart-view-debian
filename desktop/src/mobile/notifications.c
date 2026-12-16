// SPDX-License-Identifier: GPL-3.0-or-later
#include "panel.h"
#define IFACE "org.freedesktop.Notifications"
#define PATH "/org/freedesktop/Notifications"
#define IN(t) "<arg type='" t "' direction='in'/>"
#define OUT(t) "<arg type='" t "' direction='out'/>"
// clang-format off
static const char xml[] =
    "<node><interface name='" IFACE "'>"
    "<method name='GetCapabilities'>" OUT("as") "</method>"
    "<method name='GetServerInformation'>" OUT("s") OUT("s") OUT("s") OUT("s") "</method>"
    "<method name='Notify'>" IN("s") IN("u") IN("s") IN("s") IN("s") IN("as") IN("a{sv}") IN("i") OUT("u") "</method>"
    "<method name='CloseNotification'>" IN("u") "</method>"
    "<signal name='NotificationClosed'>" OUT("u") OUT("u") "</signal>"
    "<signal name='ActionInvoked'>" OUT("u") OUT("s") "</signal></interface></node>";
// clang-format on
typedef struct {
    guint id, timer;
    char *summary, *body, **actions;
    gboolean expired;
} Note;
static GList *notes;
static GDBusConnection *connection;
static guint serial;
static gboolean silent;
static void close_note(Note *n, guint reason) {
    if (n->timer)
        g_source_remove(n->timer);
    n->timer = 0;
    if (!n->expired)
        g_dbus_connection_emit_signal(connection, NULL, PATH, IFACE, "NotificationClosed",
                                      g_variant_new("(uu)", n->id, reason), NULL);
    if (reason == 1) {
        n->expired = TRUE;
        return;
    }
    notes = g_list_remove(notes, n);
    g_free(n->summary);
    g_free(n->body);
    g_strfreev(n->actions);
    g_free(n);
}
static gboolean expire(gpointer data) {
    Note *n = data;
    n->timer = 0;
    close_note(n, 1);
    notification_changed(NULL);
    return G_SOURCE_REMOVE;
}
static Note *find(guint id) {
    for (GList *l = notes; l; l = l->next) {
        Note *n = l->data;
        if (n->id == id && !n->expired)
            return n;
    }
    return NULL;
}
static void method(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                   const char *name, GVariant *args, GDBusMethodInvocation *call, gpointer data) {
    GVariant *reply = NULL;
    if (!strcmp(name, "GetCapabilities"))
        reply = g_variant_new("(^as)", (const char *[]){"body", "actions", NULL});
    else if (!strcmp(name, "GetServerInformation"))
        reply = g_variant_new("(ssss)", "ThinkSmart Shell", "ThinkSmart", "1.0", "1.2");
    else if (!strcmp(name, "Notify")) {
        guint id;
        int delay;
        const char *app, *icon, *title, *body;
        char **actions;
        g_autoptr(GVariant) hints = NULL;
        if (g_variant_get_size(args) > 65536) {
            g_dbus_method_invocation_return_error(call, G_DBUS_ERROR, G_DBUS_ERROR_LIMITS_EXCEEDED,
                                                  "Notification too large");
            return;
        }
        g_variant_get(args, "(&su&s&s&s^as@a{sv}i)", &app, &id, &icon, &title, &body, &actions, &hints,
                      &delay);
        Note *n = find(id);
        if (n) {
            if (n->timer)
                g_source_remove(n->timer);
            n->timer = 0;
            g_free(n->summary);
            g_free(n->body);
            g_strfreev(n->actions);
            notes = g_list_remove(notes, n);
        } else {
            n = g_new0(Note, 1);
            n->id = ++serial;
        }
        n->summary = g_utf8_substring(title, 0, MIN(160, g_utf8_strlen(title, -1)));
        n->body = g_utf8_substring(body, 0, MIN(600, g_utf8_strlen(body, -1)));
        n->actions = actions;
        notes = g_list_prepend(notes, n);
        if (g_list_length(notes) > 30)
            close_note(g_list_last(notes)->data, 4);
        if (delay)
            n->timer = g_timeout_add(delay < 0 ? 6000 : delay, expire, n);
        reply = g_variant_new("(u)", n->id);
        notification_changed(silent ? NULL : n->summary);
    } else {
        guint id;
        g_variant_get(args, "(u)", &id);
        Note *n = find(id);
        if (n)
            close_note(n, 3);
        notification_changed(NULL);
    }
    g_dbus_method_invocation_return_value(call, reply);
}
void notifications_init(GDBusConnection *bus) {
    static const GDBusInterfaceVTable table = {.method_call = method};
    g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(xml, NULL);
    if (!bus || !info)
        return;
    connection = bus;
    if (g_dbus_connection_register_object(bus, PATH, info->interfaces[0], &table, NULL, NULL, NULL))
        g_bus_own_name_on_connection(bus, IFACE, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, NULL, NULL, NULL, NULL);
}
static void dismiss(GtkButton *b, Note *n) {
    const char *key = g_object_get_data(G_OBJECT(b), "key");
    if (key && !n->expired)
        g_dbus_connection_emit_signal(connection, NULL, PATH, IFACE, "ActionInvoked",
                                      g_variant_new("(us)", n->id, key), NULL);
    close_note(n, 2);
    notification_changed(NULL);
}
static void clear(GtkButton *b, gpointer data) {
    while (notes)
        close_note(notes->data, 2);
    notification_changed(NULL);
}
static void quiet(GtkCheckButton *b, gpointer data) { silent = gtk_check_button_get_active(b); }
void notifications_panel(GtkWidget *box) {
    GtkWidget *dnd = gtk_check_button_new_with_label("勿扰模式");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(dnd), silent);
    g_signal_connect(dnd, "toggled", G_CALLBACK(quiet), NULL);
    gtk_box_append(GTK_BOX(box), dnd);
    GtkWidget *b = gtk_button_new_with_label(notes ? "清除全部通知" : "暂无通知");
    g_signal_connect(b, "clicked", G_CALLBACK(clear), NULL);
    gtk_box_append(GTK_BOX(box), b);
    for (GList *l = notes; l; l = l->next) {
        Note *n = l->data;
        g_autofree char *text = g_strjoin("  ·  ", n->summary, n->body, NULL);
        GtkWidget *label = gtk_label_new(text);
        gtk_label_set_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_box_append(GTK_BOX(box), label);
        if (!n->expired)
            for (int i = 0; i < 8 && n->actions[i] && n->actions[i + 1]; i += 2) {
                b = gtk_button_new_with_label(n->actions[i + 1]);
                gtk_label_set_ellipsize(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b))), PANGO_ELLIPSIZE_END);
                g_object_set_data(G_OBJECT(b), "key", n->actions[i]);
                g_signal_connect(b, "clicked", G_CALLBACK(dismiss), n);
                gtk_box_append(GTK_BOX(box), b);
            }
        b = gtk_button_new_with_label("移除");
        g_signal_connect(b, "clicked", G_CALLBACK(dismiss), n);
        gtk_box_append(GTK_BOX(box), b);
    }
}

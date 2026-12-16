// SPDX-License-Identifier: GPL-3.0-or-later
#include <flutter_linux/flutter_linux.h>

static void back_done(GObject *source, GAsyncResult *result, gpointer data) {
    g_autoptr(GDBusMethodInvocation) call = data;
    g_autoptr(FlMethodResponse) response = fl_method_channel_invoke_method_finish(FL_METHOD_CHANNEL(source), result, NULL);
    FlValue *value = response ? fl_method_response_get_result(response, NULL) : NULL;
    const char *status = value && fl_value_get_type(value) == FL_VALUE_TYPE_STRING ? fl_value_get_string(value) : "unsupported";
    g_dbus_method_invocation_return_value(call, g_variant_new("(s)", status));
}

static void navigate(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                     const char *method, GVariant *parameters, GDBusMethodInvocation *call, gpointer data) {
    GtkWindow *window = gtk_application_get_active_window(GTK_APPLICATION(data));
    FlMethodChannel *channel = window ? g_object_get_data(G_OBJECT(window), "navigation") : NULL;
    if (!channel || !gtk_window_is_active(window)) {
        g_dbus_method_invocation_return_value(call, g_variant_new("(s)", "unsupported"));
        return;
    }
    fl_method_channel_invoke_method(channel, "Back", NULL, NULL, back_done, g_object_ref(call));
}

static void startup(GtkApplication *app, gpointer data) {
    static const GDBusInterfaceVTable table = {.method_call = navigate};
    g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(
        "<node><interface name='org.thinksmart.Navigation'><method name='Back'>"
        "<arg type='s' direction='out'/></method></interface></node>", NULL);
    GDBusConnection *bus = g_application_get_dbus_connection(G_APPLICATION(app));
    if (!bus || !g_dbus_connection_register_object(bus, "/org/thinksmart/Navigation", node->interfaces[0],
                                                  &table, app, NULL, NULL))
        g_error("Navigation registration failed");
}

static void activate(GtkApplication *app, gpointer data) {
    GtkWidget *window = gtk_application_window_new(app);
    gtk_window_set_default_size(GTK_WINDOW(window), 640, 480);
    g_autoptr(FlDartProject) project = fl_dart_project_new();
    FlView *view = fl_view_new(project);
    g_autoptr(FlStandardMethodCodec) codec = fl_standard_method_codec_new();
    FlMethodChannel *channel = fl_method_channel_new(fl_engine_get_binary_messenger(fl_view_get_engine(view)),
                                                    "org.thinksmart.Navigation", FL_METHOD_CODEC(codec));
    g_object_set_data_full(G_OBJECT(window), "navigation", channel, g_object_unref);
    gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(view));
    gtk_widget_show_all(window);
    gtk_widget_grab_focus(GTK_WIDGET(view));
}
// Match the Wayland app_id to the session bus name.
int main(int argc, char **argv) {
    g_set_prgname("org.thinksmart.FlutterProbe");
    g_autoptr(GtkApplication) app = gtk_application_new("org.thinksmart.FlutterProbe", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    return g_application_run(G_APPLICATION(app), argc, argv);
}

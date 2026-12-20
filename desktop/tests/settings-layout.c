// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtk/gtk.h>
#include <stdlib.h>

static gboolean no_command(const gchar *dir, gchar **argv, gchar **env, GSpawnFlags flags,
                           GSpawnChildSetupFunc setup, gpointer data, gchar **out, gchar **err,
                           gint *status, GError **error)
{
    (void)dir; (void)argv; (void)env; (void)flags; (void)setup; (void)data;
    (void)out; (void)err; (void)status; (void)error;
    return FALSE;
}

static GSubprocess *no_subprocess(GSubprocessLauncher *launcher, const gchar *const *argv, GError **error)
{
    (void)launcher; (void)argv; (void)error;
    return NULL;
}

static char *wifi_lc_all;

static void record_launcher_setenv(GSubprocessLauncher *launcher, const gchar *variable, const gchar *value,
                                   gboolean overwrite)
{
    if (!g_strcmp0(variable, "LC_ALL")) {
        g_free(wifi_lc_all);
        wifi_lc_all = g_strdup(value);
    }
    g_subprocess_launcher_setenv(launcher, variable, value, overwrite);
}

#include <libintl.h>
#define bindtextdomain(domain, dir) bindtextdomain(domain, g_getenv("TEST_LOCALE_DIR"))
#define main settings_main
#define g_spawn_sync no_command
#define g_subprocess_launcher_setenv record_launcher_setenv
#define g_subprocess_launcher_spawnv no_subprocess
#define SCREENCTL "/nonexistent/thinksmart-screen"
#define VOICE_WAKE_BIN (g_getenv("TEST_WAKE_BIN"))
#define gtk_window_maximize(w) gtk_window_set_default_size((w), width, height)
static int width, height;
#include "../src/thinksmart-settings.c"
#undef main

static GtkLabel *tab_label(GtkWidget *widget)
{
    if (GTK_IS_LABEL(widget))
        return GTK_LABEL(widget);
    for (GtkWidget *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) {
        GtkLabel *label = tab_label(child);
        if (label)
            return label;
    }
    return NULL;
}

static void back_done(GObject *object, GAsyncResult *result, gpointer data)
{
    GApplication *application = data;
    SettingsApp *app = g_object_get_data(G_OBJECT(application), "settings");
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(object), result, &error);
    g_assert_no_error(error);
    const char *status;
    g_variant_get(reply, "(&s)", &status);
    g_assert_cmpstr(status, ==, "handled");
    g_assert_cmpstr(gtk_stack_get_visible_child_name(app->stack), ==, "display");
    g_print("Back: handled\n");
    g_application_quit(application);
}

static gboolean inspect_window(gpointer data)
{
    (void)data;
    GApplication *application = g_application_get_default();
    SettingsApp *app = application ? g_object_get_data(G_OBJECT(application), "settings") : NULL;
    if (!app || !gtk_widget_get_mapped(GTK_WIDGET(app->window)))
        return G_SOURCE_CONTINUE;
    GtkWidget *outer = gtk_window_get_child(app->window);
    GtkWidget *tabs = gtk_widget_get_first_child(outer);
    if (!gtk_widget_get_width(tabs))
        return G_SOURCE_CONTINUE;
    const char *names[] = { "display", "wifi", "usb", "keyboard", "voice" };
    const char *titles[] = { _("Display"), _("Wi-Fi"), _("USB"), _("Keyboard"), _("Voice") };
    int count = g_file_test(VOICE_WAKE_BIN, G_FILE_TEST_IS_EXECUTABLE) ? 5 : 4;
    g_assert_cmpstr(gtk_stack_get_visible_child_name(app->stack), ==, "wifi");
    g_assert_cmpstr(titles[4], ==, g_str_has_prefix(g_getenv("LANGUAGE"), "zh") ? "语音" : "Voice");
    g_assert_cmpstr(wifi_lc_all, ==, "C.UTF-8");
    populate_wifi_list(app, "no:三只肥猫:70:WPA2\n");
    GtkListBoxRow *wifi_row = gtk_list_box_get_row_at_index(app->wifi_list, 0);
    g_assert_nonnull(wifi_row);
    GtkWidget *row_box = gtk_list_box_row_get_child(wifi_row);
    g_assert_nonnull(row_box);
    GtkWidget *ssid_label = gtk_widget_get_first_child(row_box);
    g_assert_true(GTK_IS_LABEL(ssid_label));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(ssid_label)), ==, "三只肥猫");
    int min;
    gtk_widget_measure(tabs, GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
    g_print("%s %dx%d usable=%d tabs_min=%d\n", g_getenv("LANGUAGE"), width, height, gtk_widget_get_width(outer), min);
    g_assert_cmpint(gtk_widget_get_width(outer), <=, width);
    g_assert_cmpint(min, <=, gtk_widget_get_width(outer));
    int n = 0;
    for (GtkWidget *w = gtk_widget_get_first_child(tabs); w; w = gtk_widget_get_next_sibling(w)) {
        g_assert_cmpint(n, <, count);
        GtkLabel *label = tab_label(w);
        g_assert_nonnull(label);
        g_assert_cmpstr(gtk_label_get_text(label), ==, titles[n]);
        gtk_widget_measure(w, GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
        PangoLayout *layout = gtk_label_get_layout(label);
        g_print(" %s min=%d allocated=%dx%d\n", titles[n], min, gtk_widget_get_width(w), gtk_widget_get_height(w));
        g_assert_false(pango_layout_is_ellipsized(layout));
        g_assert_cmpint(pango_layout_get_unknown_glyphs_count(layout), ==, 0);
        g_assert_cmpint(gtk_widget_get_height(w), >=, 48);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w), TRUE);
        g_assert_cmpstr(gtk_stack_get_visible_child_name(app->stack), ==, names[n]);
        n++;
    }
    g_assert_cmpint(n, ==, count);
    GDBusConnection *bus = g_application_get_dbus_connection(application);
    g_dbus_connection_call(bus, g_dbus_connection_get_unique_name(bus), "/org/thinksmart/Navigation",
                           "org.thinksmart.Navigation", "Back", NULL, G_VARIANT_TYPE("(s)"),
                           G_DBUS_CALL_FLAGS_NONE, 3000, NULL, back_done, application);
    return G_SOURCE_REMOVE;
}

int main(int argc, char **argv)
{
    g_assert_nonnull(g_getenv("TEST_WAKE_BIN"));
    g_assert_nonnull(g_getenv("LANGUAGE"));
    width = g_getenv("LANDSCAPE") ? 1280 : 800;
    height = width == 800 ? 1180 : 800;
    g_timeout_add(80, inspect_window, NULL);
    return settings_main(argc, argv);
}

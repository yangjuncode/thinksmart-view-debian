// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrea Mattera
// Small native GTK4 settings application for the ThinkSmart View touch desktop.
#include <locale.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <glib.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include "settings-voice.h"

#ifndef SCREENCTL
#define SCREENCTL "/usr/local/sbin/thinksmart-screen"
#endif
#ifndef KEYBOARD_BIN
#define KEYBOARD_BIN "/usr/local/bin/"
#endif
#ifndef VOICE_WAKE_BIN
#define VOICE_WAKE_BIN "/usr/local/bin/thinksmart-wakeword"
#endif
#define NMCLI "/usr/bin/nmcli"
#define SYSTEMCTL "/usr/bin/systemctl"
#define USBSETUP_SERVICE "thinksmart-usbsetup.service"
#define IP_BIN "/usr/sbin/ip"
#define SETUP_PORT "8080"
#ifndef LANGUAGE_PATH
#define LANGUAGE_PATH "/etc/thinksmart/language"
#endif

typedef struct {
    GtkWindow *window;
    GtkWindow *connect_dialog;
    GtkLabel *status_label;
    GtkDropDown *language_dropdown;
    GtkDropDown *timeout_dropdown;
    GtkDropDown *blank_mode_dropdown;
    GtkDropDown *up_action_dropdown;
    GtkDropDown *down_action_dropdown;
    GtkDropDown *both_action_dropdown;
    GtkDropDown *keyboard;
    GtkSwitch *suggestions;
    GtkLabel *keyboard_status;
    GApplication *gapp;
    int keyboard_install;
    bool keyboard_busy;
    bool keyboard_saved_touch;
    bool keyboard_saved_suggestions;
    GtkSwitch *proximity_switch;
    GtkScale *brightness_scale;
    GtkScale *volume_scale;
    GtkSpinButton *proximity_enter_spin;
    GtkSpinButton *proximity_exit_spin;
    GtkListBox *wifi_list;
    GtkLabel *wifi_status;
    GtkSpinner *wifi_spinner;
    GtkButton *scan_button;
    GtkLabel *usb_state_label;
    GtkLabel *usb_message_label;
    GtkSpinner *usb_spinner;
    GtkButton *usb_start_button;
    GtkButton *usb_stop_button;
    bool loading;
    bool usb_busy;
    GtkStack *stack;
    GCancellable *cancel;
    guint usb_source, scan_source;
    int refs;
    guint brightness_source;
    int pending_brightness;
    guint volume_source;
    guint volume_refresh_source;
    int pending_volume;
    bool volume_write_pending;
    GSubprocess *volume_write_process;
    GSubprocess *volume_read_process;
    GCancellable *volume_read_cancel;
    gint64 volume_ignore_external_until_us;
} SettingsApp;

typedef struct {
    SettingsApp *app;
    GSubprocess *process;
    bool backend;
    bool touch;
    bool suggestions;
} KeyboardTask;

typedef enum {
    WIFI_TASK_RESCAN,
    WIFI_TASK_SCAN,
    WIFI_TASK_CONNECT,
} WifiTaskType;

typedef struct {
    SettingsApp *app;
    WifiTaskType type;
    GSubprocess *process;
    char **argv;
    char *ssid;
} WifiTask;

typedef struct {
    SettingsApp *app;
    GtkWindow *dialog;
    GtkEntry *ssid_entry;
    GtkPasswordEntry *password_entry;
    char *ssid;
    bool secured;
} ConnectDialog;

typedef enum {
    USB_TASK_START,
    USB_TASK_STOP,
} UsbTaskType;

typedef struct {
    SettingsApp *app;
    UsbTaskType type;
    GSubprocess *process;
} UsbTask;

static void wifi_start_scan(SettingsApp *app);
static void wifi_scan_list(SettingsApp *app);
static void settings_free(void *data);
static void show_page(GtkApplication *gtk_app, const char *page);

static const char *language_file_path(void)
{
    const char *env = g_getenv("THINKSMART_LANG_FILE");
    return env && *env ? env : LANGUAGE_PATH;
}

static bool is_chinese_lang(const char *lang)
{
    return lang && g_str_has_prefix(lang, "zh");
}

static char *read_saved_language(void)
{
    char *contents = NULL;
    if (!g_file_get_contents(language_file_path(), &contents, NULL, NULL) || !contents)
        return NULL;
    g_strstrip(contents);
    if (!strcmp(contents, "zh_CN") || !strcmp(contents, "en_US"))
        return contents;
    g_free(contents);
    return NULL;
}

static bool write_saved_language(const char *lang)
{
    const char *path = language_file_path();
    g_autofree char *dir = g_path_get_dirname(path);
    g_autofree char *text = g_strdup_printf("%s\n", lang);
    if (dir && *dir)
        g_mkdir_with_parents(dir, 0755);
    return g_file_set_contents(path, text, -1, NULL);
}

static void apply_language_env(const char *lang)
{
    if (is_chinese_lang(lang)) {
        settings_i18n_set_zh(true);
        if (!setlocale(LC_MESSAGES, "zh_CN.UTF-8")) {
            const char *cur = setlocale(LC_MESSAGES, NULL);
            if (!g_strcmp0(cur, "C") || !g_strcmp0(cur, "POSIX"))
                setlocale(LC_MESSAGES, "C.UTF-8");
        }
        g_setenv("LANGUAGE", "zh_CN", TRUE);
    } else {
        settings_i18n_set_zh(false);
        if (!setlocale(LC_MESSAGES, "en_US.UTF-8"))
            setlocale(LC_MESSAGES, "C.UTF-8");
        g_setenv("LANGUAGE", "en_US", TRUE);
    }
#ifdef __GLIBC__
    extern int _nl_msg_cat_cntr;
    ++_nl_msg_cat_cntr;
#endif
    textdomain("thinksmart-settings");
}

static bool current_language_is_zh(void)
{
    return settings_i18n_is_zh();
}

static gboolean rebuild_window_idle(gpointer data)
{
    GtkApplication *gtk_app = GTK_APPLICATION(data);
    SettingsApp *app = g_object_get_data(G_OBJECT(gtk_app), "settings");
    if (app && app->window)
        gtk_window_destroy(app->window);
    show_page(gtk_app, "display");
    g_application_release(G_APPLICATION(gtk_app));
    g_object_unref(gtk_app);
    return G_SOURCE_REMOVE;
}

static void language_changed(GtkDropDown *dropdown, GParamSpec *pspec, void *data)
{
    (void)pspec;
    SettingsApp *app = data;
    const char *lang;
    if (app->loading)
        return;
    lang = gtk_drop_down_get_selected(dropdown) == 1 ? "zh_CN" : "en_US";
    if (is_chinese_lang(lang) == current_language_is_zh())
        return;
    if (!write_saved_language(lang)) {
        gtk_label_set_text(app->status_label, _("Could not save language setting."));
        return;
    }
    apply_language_env(lang);
    g_application_hold(app->gapp);
    g_idle_add(rebuild_window_idle, g_object_ref(app->gapp));
}

static bool read_screen_value(const char *key, char *buffer, size_t size)
{
    char *argv[] = { (char *)SCREENCTL, (char *)"--get", (char *)key, NULL };
    char *output = NULL;
    char *error_output = NULL;
    int status = 0;
    bool ok = false;

    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, &output, &error_output, &status, NULL))
        return false;
    if (g_spawn_check_wait_status(status, NULL) && output) {
        g_strchomp(output);
        snprintf(buffer, size, "%s", output);
        ok = true;
    }
    g_free(output);
    g_free(error_output);
    return ok;
}

static int read_screen_int(const char *key, int fallback)
{
    char buffer[256];
    if (!read_screen_value(key, buffer, sizeof(buffer)))
        return fallback;
    return (int)g_ascii_strtoll(buffer, NULL, 10);
}

static void screen_set_value(const char *key, const char *value)
{
    char *argv[] = { (char *)SCREENCTL, (char *)"--set", (char *)key, (char *)value, NULL };
    g_spawn_async(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL);
}

static void screen_set_int(const char *key, int value)
{
    char text[32];
    snprintf(text, sizeof(text), "%d", value);
    screen_set_value(key, text);
}

static bool usb_connected(void)
{
    FILE *file = fopen("/sys/class/net/usb0/carrier", "r");
    int carrier;
    if (!file)
        return false;
    carrier = fgetc(file);
    fclose(file);
    return carrier == '1';
}

static bool usb_service_active(void)
{
    char *argv[] = { (char *)SYSTEMCTL, (char *)"is-active", (char *)"--quiet", (char *)USBSETUP_SERVICE, NULL };
    int status = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, NULL))
        return false;
    return g_spawn_check_wait_status(status, NULL);
}

/* "http://IP:8080/" for every global IPv4 address, one per line, usb0 first; "" when there is none or ip is missing */
static char *usb_setup_urls(void)
{
    char *argv[] = { (char *)IP_BIN, (char *)"-o", (char *)"-4", (char *)"addr", (char *)"show",
                     (char *)"scope", (char *)"global", NULL };
    char *output = NULL;
    GString *urls = g_string_new(NULL);
    GPtrArray *entries = g_ptr_array_new();
    int status = 0;
    if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, &output, NULL, &status, NULL) &&
        g_spawn_check_wait_status(status, NULL) && output) {
        char **lines = g_strsplit(output, "\n", -1);
        for (char **line = lines; *line; line++) {
            /* "2: usb0    inet 172.16.42.1/24 brd ...": fields are index:, name, inet, address/prefix, ... */
            char *save = NULL;
            char *index = strtok_r(*line, " \t", &save);
            char *iface = strtok_r(NULL, " \t", &save);
            char *kind = strtok_r(NULL, " \t", &save);
            char *addr = strtok_r(NULL, " \t", &save);
            char *slash;
            if (!index || !iface || !kind || strcmp(kind, "inet") || !addr || !strcmp(iface, "lo"))
                continue;
            slash = strchr(addr, '/');
            if (slash)
                *slash = '\0';
            char *url = g_strdup_printf("%s\thttp://%s:%s/", iface, addr, SETUP_PORT);
            g_ptr_array_add(entries, url);
        }
        g_strfreev(lines);
    }
    g_free(output);
    /* usb0 first, then the rest in ip's order; entries are "iface<TAB>url" */
    for (guint pass = 0; pass < 2; pass++)
        for (guint i = 0; i < entries->len; i++) {
            char *entry = g_ptr_array_index(entries, i);
            char *tab = strchr(entry, '\t');
            bool is_usb = tab && (size_t)(tab - entry) == 4 && !strncmp(entry, "usb0", 4);
            if ((pass == 0) == is_usb) {
                g_string_append_len(urls, tab + 1, strlen(tab + 1));
                g_string_append_c(urls, '\n');
            }
        }
    g_ptr_array_set_free_func(entries, g_free);
    g_ptr_array_free(entries, TRUE);
    if (urls->len)
        g_string_truncate(urls, urls->len - 1);
    return g_string_free(urls, FALSE);
}

static const int timeout_values[] = { 120000, 300000, 600000, 1200000, 1800000, 3600000 };
#define BASE_ACTION_COUNT 6
static const char *const action_values[] = {
    "none", "home", "settings", "screen-toggle", "brightness-up", "brightness-down",
};

static int index_for_int(const int *values, size_t count, int value)
{
    for (size_t i = 0; i < count; i++) {
        if (values[i] == value)
            return (int)i;
    }
    return -1;
}

static int index_for_string(const char *const *values, size_t count, const char *value)
{
    for (size_t i = 0; i < count; i++) {
        if (!strcmp(values[i], value))
            return (int)i;
    }
    return 0;
}

static GtkWidget *string_dropdown(char **labels, size_t count)
{
    GtkStringList *list = gtk_string_list_new(NULL);
    for (size_t i = 0; i < count; i++)
        gtk_string_list_append(list, labels[i]);
    return gtk_drop_down_new(G_LIST_MODEL(list), NULL);
}

static gboolean brightness_write_timeout(void *data)
{
    SettingsApp *app = data;
    app->brightness_source = 0;
    screen_set_int("brightness_percent", app->pending_brightness);
    return G_SOURCE_REMOVE;
}

static void brightness_flush(SettingsApp *app)
{
    if (!app->brightness_source)
        return;
    g_clear_handle_id(&app->brightness_source, g_source_remove);
    screen_set_int("brightness_percent", app->pending_brightness);
}

static void brightness_changed(GtkRange *range, void *data)
{
    SettingsApp *app = data;
    if (app->loading)
        return;
    app->pending_brightness = (int)gtk_range_get_value(range);
    if (!app->brightness_source)
        app->brightness_source = g_timeout_add(450, brightness_write_timeout, app);
}

static void volume_write_maybe_start(SettingsApp *app);

static bool parse_volume_percent_text(const char *text, int *percent)
{
    char *end = NULL;
    gint64 value;
    if (!text || !g_ascii_isdigit(text[0]))
        return false;
    value = g_ascii_strtoll(text, &end, 10);
    if (end == text)
        return false;
    while (g_ascii_isspace(*end))
        end++;
    if (*end != '\0' || value < 0 || value > 100)
        return false;
    *percent = (int)value;
    return true;
}

static bool volume_write_busy(SettingsApp *app)
{
    return app->volume_source != 0 || app->volume_write_pending || app->volume_write_process != NULL ||
           g_get_monotonic_time() < app->volume_ignore_external_until_us;
}

static void volume_write_ready(GObject *source, GAsyncResult *result, void *data)
{
    SettingsApp *app = data;
    GError *error = NULL;
    bool ok = g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, &error);

    if (app->volume_write_process == G_SUBPROCESS(source))
        g_clear_object(&app->volume_write_process);
    if (ok)
        app->volume_ignore_external_until_us = g_get_monotonic_time() + 1200000;
    g_clear_error(&error);
    if (app->volume_write_pending && !app->volume_source)
        volume_write_maybe_start(app);
    if (app->gapp)
        g_application_release(app->gapp);
    settings_free(app);
}

static void volume_write_maybe_start(SettingsApp *app)
{
    int value;
    g_autofree char *text = NULL;
    const char *argv[5];
    GError *error = NULL;
    GSubprocess *process;

    if (!app->volume_write_pending || app->volume_source || app->volume_write_process)
        return;
    value = CLAMP(app->pending_volume, 0, 100);
    app->volume_write_pending = false;
    text = g_strdup_printf("%d", value);
    argv[0] = SCREENCTL;
    argv[1] = "--set";
    argv[2] = "volume_percent";
    argv[3] = text;
    argv[4] = NULL;
    process = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &error);
    if (!process) {
        g_warning("could not write volume: %s", error ? error->message : "could not start thinksmart-screen");
        g_clear_error(&error);
        app->volume_write_pending = true;
        return;
    }
    app->volume_write_process = process;
    app->refs++;
    if (app->gapp)
        g_application_hold(app->gapp);
    g_subprocess_wait_check_async(process, NULL, volume_write_ready, app);
}

static gboolean volume_write_timeout(void *data)
{
    SettingsApp *app = data;
    app->volume_source = 0;
    volume_write_maybe_start(app);
    return G_SOURCE_REMOVE;
}

static void volume_write_note_value(SettingsApp *app, int value)
{
    app->pending_volume = CLAMP(value, 0, 100);
    app->volume_write_pending = true;
    if (!app->volume_source)
        app->volume_source = g_timeout_add(450, volume_write_timeout, app);
}

static void volume_flush(SettingsApp *app)
{
    g_clear_handle_id(&app->volume_source, g_source_remove);
    volume_write_maybe_start(app);
}

static void volume_changed(GtkRange *range, void *data)
{
    SettingsApp *app = data;
    if (app->loading)
        return;
    volume_write_note_value(app, (int)gtk_range_get_value(range));
}

static void set_volume_scale_value(SettingsApp *app, int value)
{
    if ((int)gtk_range_get_value(GTK_RANGE(app->volume_scale)) == value)
        return;
    app->loading = true;
    gtk_range_set_value(GTK_RANGE(app->volume_scale), value);
    app->loading = false;
}

static bool volume_display_page_visible(SettingsApp *app)
{
    const char *page;
    if (!app->window || !app->stack)
        return false;
    page = gtk_stack_get_visible_child_name(app->stack);
    return page && !strcmp(page, "display");
}

static void volume_refresh_request(SettingsApp *app);

static void volume_read_ready(GObject *source, GAsyncResult *result, void *data)
{
    SettingsApp *app = data;
    char *output = NULL;
    char *error_output = NULL;
    GError *error = NULL;
    bool ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &output, &error_output, &error);
    bool cancelled = !ok && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    bool exited = ok && g_subprocess_get_if_exited(G_SUBPROCESS(source)) &&
                  g_subprocess_get_exit_status(G_SUBPROCESS(source)) == 0;
    int value = 0;
    bool valid = exited && parse_volume_percent_text(output, &value);

    if (app->volume_read_process == G_SUBPROCESS(source)) {
        g_clear_object(&app->volume_read_process);
        g_clear_object(&app->volume_read_cancel);
    }
    if (cancelled) {
        if (app->window && volume_display_page_visible(app))
            volume_refresh_request(app);
    } else if (app->window && volume_display_page_visible(app) && !volume_write_busy(app)) {
        if (valid) {
            gtk_widget_set_sensitive(GTK_WIDGET(app->volume_scale), true);
            set_volume_scale_value(app, value);
        } else {
            gtk_widget_set_sensitive(GTK_WIDGET(app->volume_scale), false);
        }
    }
    g_clear_error(&error);
    g_free(output);
    g_free(error_output);
    settings_free(app);
}

static bool volume_read_start(SettingsApp *app)
{
    const char *argv[] = { SCREENCTL, "--get", "volume_percent", NULL };
    GError *error = NULL;
    GSubprocess *process;

    if (app->volume_read_process)
        return true;
    process = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, &error);
    if (!process) {
        g_clear_error(&error);
        return false;
    }
    app->volume_read_process = process;
    app->volume_read_cancel = g_cancellable_new();
    app->refs++;
    g_subprocess_communicate_utf8_async(process, NULL, app->volume_read_cancel, volume_read_ready, app);
    return true;
}

static void volume_refresh_request(SettingsApp *app)
{
    if (volume_write_busy(app))
        return;
    if (!volume_read_start(app) && app->window && volume_display_page_visible(app))
        gtk_widget_set_sensitive(GTK_WIDGET(app->volume_scale), false);
}

static gboolean volume_refresh_timeout(void *data)
{
    volume_refresh_request(data);
    return G_SOURCE_CONTINUE;
}

static void volume_polling_set_page(SettingsApp *app, const char *page)
{
    if (page && !strcmp(page, "display")) {
        if (!app->volume_refresh_source)
            app->volume_refresh_source = g_timeout_add(1000, volume_refresh_timeout, app);
        volume_refresh_request(app);
        return;
    }
    g_clear_handle_id(&app->volume_refresh_source, g_source_remove);
    if (app->volume_read_cancel)
        g_cancellable_cancel(app->volume_read_cancel);
}

static void stack_visible_page_changed(GtkStack *stack, GParamSpec *pspec, void *data)
{
    (void)pspec;
    volume_polling_set_page(data, gtk_stack_get_visible_child_name(stack));
}

static void timeout_changed(GtkDropDown *dropdown, GParamSpec *pspec, void *data)
{
    (void)pspec;
    SettingsApp *app = data;
    guint selected = gtk_drop_down_get_selected(dropdown);
    if (app->loading || selected >= G_N_ELEMENTS(timeout_values))
        return;
    screen_set_int("idle_timeout_ms", timeout_values[selected]);
    GListModel *model = gtk_drop_down_get_model(dropdown);
    if (g_list_model_get_n_items(model) > G_N_ELEMENTS(timeout_values))
        gtk_string_list_remove(GTK_STRING_LIST(model), G_N_ELEMENTS(timeout_values));
}

static void blank_mode_changed(GtkDropDown *dropdown, GParamSpec *pspec, void *data)
{
    (void)pspec;
    SettingsApp *app = data;
    if (app->loading)
        return;
    screen_set_value("blank_mode", gtk_drop_down_get_selected(dropdown) == 1 ? "backlight" : "dpms");
}

static void proximity_changed(GtkSwitch *sw, GParamSpec *pspec, void *data)
{
    (void)pspec;
    SettingsApp *app = data;
    if (!app->loading)
        screen_set_int("proximity_enabled", gtk_switch_get_active(sw) ? 1 : 0);
}

static void proximity_enter_changed(GtkSpinButton *spin, void *data)
{
    SettingsApp *app = data;
    if (!app->loading)
        screen_set_int("proximity_enter_raw", gtk_spin_button_get_value_as_int(spin));
}

static void proximity_exit_changed(GtkSpinButton *spin, void *data)
{
    SettingsApp *app = data;
    if (!app->loading)
        screen_set_int("proximity_exit_raw", gtk_spin_button_get_value_as_int(spin));
}

static void action_changed(GtkDropDown *dropdown, GParamSpec *pspec, void *data)
{
    (void)pspec;
    const char *key = g_object_get_data(G_OBJECT(dropdown), "screen-key");
    guint selected = gtk_drop_down_get_selected(dropdown);
    SettingsApp *app = data;
    const char *action = NULL;
    if (app->loading || !key)
        return;
    if (selected < BASE_ACTION_COUNT)
        action = action_values[selected];
    else if (selected == BASE_ACTION_COUNT && !strcmp(key, "volume_up_action"))
        action = "volume-up";
    else if (selected == BASE_ACTION_COUNT && !strcmp(key, "volume_down_action"))
        action = "volume-down";
    if (action)
        screen_set_value(key, action);
}

static int action_selection_for_key(const char *key, const char *value)
{
    if (!strcmp(key, "volume_up_action") && !strcmp(value, "volume-up"))
        return BASE_ACTION_COUNT;
    if (!strcmp(key, "volume_down_action") && !strcmp(value, "volume-down"))
        return BASE_ACTION_COUNT;
    return index_for_string(action_values, BASE_ACTION_COUNT, value);
}

static GtkWidget *label_widget(const char *text, bool heading)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(label), true);
    if (heading) {
        PangoAttrList *attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        pango_attr_list_insert(attrs, pango_attr_scale_new(1.15));
        gtk_label_set_attributes(GTK_LABEL(label), attrs);
        pango_attr_list_unref(attrs);
    }
    return label;
}

static GtkWidget *row_box(const char *label_text, GtkWidget *control)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    GtkWidget *label = label_widget(label_text, false);
    gtk_widget_set_hexpand(label, true);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), label);
    gtk_box_append(GTK_BOX(box), control);
    return box;
}

static bool keyboard_file(const char *path, bool executable)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return false;
    return access(path, executable ? X_OK : R_OK) == 0;
}

static int keyboard_check_install(void)
{
    static const char *const programs[] = {
        KEYBOARD_BIN "thinksmart-ime",
        KEYBOARD_BIN "thinksmart-ime-control",
    };
    static const char *const files[] = {
        "/usr/local/lib/thinksmart-ime/libmsime_engine.so",
        "/usr/local/share/thinksmart-ime/msime-pinyin.db",
        "/usr/local/share/thinksmart-ime/msime-english.db",
        "/usr/local/share/thinksmart-ime/msime-bigram.bin",
        "/usr/local/share/thinksmart-ime/msime-trigram.bin",
    };
    bool program = true;
    for (size_t i = 0; i < G_N_ELEMENTS(programs); i++)
        if (!keyboard_file(programs[i], true))
            program = false;
    if (!program)
        return 0;
    for (size_t i = 0; i < G_N_ELEMENTS(files); i++)
        if (!keyboard_file(files[i], false))
            return 1;
    return 2;
}

static void keyboard_update(SettingsApp *app, const char *status)
{
    bool busy = app->keyboard_busy;
    int install = app->keyboard_install;
    gtk_widget_set_sensitive(GTK_WIDGET(app->keyboard), !busy && (install == 2 || app->keyboard_saved_touch));
    gtk_widget_set_sensitive(GTK_WIDGET(app->suggestions), !busy && install == 2 && app->keyboard_saved_touch);
    if (!status) {
        status = install == 0 ? _("Touch keyboard is not installed") :
            install == 1 ? _("Touch keyboard installation is incomplete") : "";
    }
    gtk_label_set_text(app->keyboard_status, status);
}

static void load_keyboard(SettingsApp *app)
{
    char value[32];
    app->loading = true;
    app->keyboard_saved_touch = read_screen_value("keyboard_backend", value, sizeof value) &&
                                !strcmp(value, "touch-ime");
    app->keyboard_saved_suggestions = read_screen_int("keyboard_suggestions", 1) != 0;
    gtk_drop_down_set_selected(app->keyboard, app->keyboard_saved_touch);
    gtk_switch_set_active(app->suggestions, app->keyboard_saved_suggestions);
    app->keyboard_install = keyboard_check_install();
    app->loading = false;
    keyboard_update(app, NULL);
}

static void keyboard_finish(KeyboardTask *task, const char *error, bool rollback)
{
    SettingsApp *app = task->app;
    if (task->process)
        g_object_unref(task->process);
    app->keyboard_busy = false;
    if (app->window) {
        if (rollback) {
            app->loading = true;
            gtk_drop_down_set_selected(app->keyboard, app->keyboard_saved_touch ? 1 : 0);
            gtk_switch_set_active(app->suggestions, app->keyboard_saved_suggestions);
            app->loading = false;
        }
        keyboard_update(app, error);
    }
    g_application_release(app->gapp);
    settings_free(app);
    g_free(task);
}

static GSubprocess *keyboard_spawn(char *const argv[])
{
    return g_subprocess_newv((const char *const *)argv,
        G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
}

static void keyboard_apply_ready(GObject *source, GAsyncResult *result, void *data)
{
    KeyboardTask *task = data;
    bool ok = g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, NULL);
    keyboard_finish(task, ok ? NULL : _("Could not apply keyboard settings"), false);
}

static void keyboard_apply_start(KeyboardTask *task)
{
    g_object_unref(task->process);
    task->process = NULL;
    char *argv[] = {KEYBOARD_BIN "thinksmart-keyboard", task->backend ? "switch" : "reload", NULL};
    task->process = keyboard_spawn(argv);
    if (!task->process) {
        keyboard_finish(task, _("Could not apply keyboard settings"), false);
        return;
    }
    g_subprocess_wait_check_async(task->process, NULL, keyboard_apply_ready, task);
}

static void keyboard_save_ready(GObject *source, GAsyncResult *result, void *data)
{
    KeyboardTask *task = data;
    if (!g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, NULL)) {
        keyboard_finish(task, _("Could not save keyboard settings"), true);
        return;
    }
    task->app->keyboard_saved_touch = task->touch;
    task->app->keyboard_saved_suggestions = task->suggestions;
    keyboard_apply_start(task);
}

static void keyboard_changed(GObject *object, GParamSpec *spec, gpointer data)
{
    (void)spec;
    SettingsApp *app = data;
    if (app->loading || app->keyboard_busy)
        return;
    bool backend = object == G_OBJECT(app->keyboard);
    bool touch = gtk_drop_down_get_selected(app->keyboard) == 1;
    bool suggestions = gtk_switch_get_active(app->suggestions);
    char *argv[] = {SCREENCTL, "--set", backend ? "keyboard_backend" : "keyboard_suggestions",
        backend ? (touch ? "touch-ime" : "stock") : (suggestions ? "1" : "0"), NULL};
    KeyboardTask *task = g_new0(KeyboardTask, 1);
    task->app = app;
    task->backend = backend;
    task->touch = touch;
    task->suggestions = suggestions;
    app->keyboard_busy = true;
    keyboard_update(app, NULL);
    g_application_hold(app->gapp);
    app->refs++;
    task->process = keyboard_spawn(argv);
    if (!task->process) {
        keyboard_finish(task, _("Could not save keyboard settings"), true);
        return;
    }
    g_subprocess_wait_check_async(task->process, NULL, keyboard_save_ready, task);
}

static GtkWidget *build_keyboard_page(SettingsApp *app)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 24);
    char *labels[] = {_("Stock keyboard (wvkbd)"), _("Touch keyboard (Pinyin / English)")};
    app->keyboard = GTK_DROP_DOWN(string_dropdown(labels, G_N_ELEMENTS(labels)));
    app->suggestions = GTK_SWITCH(gtk_switch_new());
    app->keyboard_status = GTK_LABEL(label_widget("", false));
    gtk_box_append(GTK_BOX(box), row_box(_("Input method"), GTK_WIDGET(app->keyboard)));
    gtk_box_append(GTK_BOX(box), row_box(_("Chinese and English suggestions"), GTK_WIDGET(app->suggestions)));
    gtk_box_append(GTK_BOX(box), label_widget(_("Turn off suggestions to type letters without Pinyin conversion or English completion."), false));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(app->keyboard_status));
    load_keyboard(app);
    g_signal_connect(app->keyboard, "notify::selected", G_CALLBACK(keyboard_changed), app);
    g_signal_connect(app->suggestions, "notify::active", G_CALLBACK(keyboard_changed), app);
    return box;
}

static GtkWidget *build_display_page(SettingsApp *app)
{
    GtkWidget *scrolled = gtk_scrolled_window_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 20);
    gtk_widget_set_margin_bottom(box, 24);

    gtk_box_append(GTK_BOX(box), label_widget(_("Display"), true));

    {
        char *labels[] = { "English", "简体中文" };
        app->language_dropdown = GTK_DROP_DOWN(string_dropdown(labels, G_N_ELEMENTS(labels)));
        gtk_box_append(GTK_BOX(box), row_box(_("Language"), GTK_WIDGET(app->language_dropdown)));
        g_signal_connect(app->language_dropdown, "notify::selected", G_CALLBACK(language_changed), app);
    }

    app->brightness_scale = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1));
    gtk_scale_set_draw_value(app->brightness_scale, true);
    gtk_widget_set_hexpand(GTK_WIDGET(app->brightness_scale), true);
    gtk_box_append(GTK_BOX(box), row_box(_("Brightness"), GTK_WIDGET(app->brightness_scale)));
    g_signal_connect(app->brightness_scale, "value-changed", G_CALLBACK(brightness_changed), app);

    {
        char *labels[] = { _("2 minutes"), _("5 minutes"), _("10 minutes"),
                           _("20 minutes"), _("30 minutes"), _("1 hour") };
        G_STATIC_ASSERT(G_N_ELEMENTS(labels) == G_N_ELEMENTS(timeout_values));
        app->timeout_dropdown = GTK_DROP_DOWN(string_dropdown(labels, G_N_ELEMENTS(labels)));
        gtk_box_append(GTK_BOX(box), row_box(_("Blank screen after"), GTK_WIDGET(app->timeout_dropdown)));
        g_signal_connect(app->timeout_dropdown, "notify::selected", G_CALLBACK(timeout_changed), app);
    }
    {
        char *labels[] = { _("Compositor DPMS first"), _("Backlight only") };
        app->blank_mode_dropdown = GTK_DROP_DOWN(string_dropdown(labels, G_N_ELEMENTS(labels)));
        gtk_box_append(GTK_BOX(box), row_box(_("Blanking method"), GTK_WIDGET(app->blank_mode_dropdown)));
        g_signal_connect(app->blank_mode_dropdown, "notify::selected", G_CALLBACK(blank_mode_changed), app);
    }

    app->proximity_switch = GTK_SWITCH(gtk_switch_new());
    gtk_box_append(GTK_BOX(box), row_box(_("Wake and hold while a person is near"), GTK_WIDGET(app->proximity_switch)));
    g_signal_connect(app->proximity_switch, "notify::active", G_CALLBACK(proximity_changed), app);

    app->proximity_enter_spin = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(1, 2000, 1));
    gtk_box_append(GTK_BOX(box), row_box(_("Proximity enter threshold"), GTK_WIDGET(app->proximity_enter_spin)));
    g_signal_connect(app->proximity_enter_spin, "value-changed", G_CALLBACK(proximity_enter_changed), app);

    app->proximity_exit_spin = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0, 2000, 1));
    gtk_box_append(GTK_BOX(box), row_box(_("Proximity exit threshold"), GTK_WIDGET(app->proximity_exit_spin)));
    g_signal_connect(app->proximity_exit_spin, "value-changed", G_CALLBACK(proximity_exit_changed), app);

    gtk_box_append(GTK_BOX(box), label_widget(_("Volume keys"), true));
    {
        char *up_labels[] = { _("None"), _("Home"), _("Settings"), _("Toggle screen"), _("Brightness up"), _("Brightness down"), _("Volume up") };
        char *down_labels[] = { _("None"), _("Home"), _("Settings"), _("Toggle screen"), _("Brightness up"), _("Brightness down"), _("Volume down") };
        char *both_labels[] = { _("None"), _("Home"), _("Settings"), _("Toggle screen"), _("Brightness up"), _("Brightness down") };
        app->up_action_dropdown = GTK_DROP_DOWN(string_dropdown(up_labels, G_N_ELEMENTS(up_labels)));
        g_object_set_data(G_OBJECT(app->up_action_dropdown), "screen-key", (void *)"volume_up_action");
        gtk_box_append(GTK_BOX(box), row_box(_("Volume Up"), GTK_WIDGET(app->up_action_dropdown)));
        g_signal_connect(app->up_action_dropdown, "notify::selected", G_CALLBACK(action_changed), app);

        app->down_action_dropdown = GTK_DROP_DOWN(string_dropdown(down_labels, G_N_ELEMENTS(down_labels)));
        g_object_set_data(G_OBJECT(app->down_action_dropdown), "screen-key", (void *)"volume_down_action");
        gtk_box_append(GTK_BOX(box), row_box(_("Volume Down"), GTK_WIDGET(app->down_action_dropdown)));
        g_signal_connect(app->down_action_dropdown, "notify::selected", G_CALLBACK(action_changed), app);

        app->both_action_dropdown = GTK_DROP_DOWN(string_dropdown(both_labels, G_N_ELEMENTS(both_labels)));
        g_object_set_data(G_OBJECT(app->both_action_dropdown), "screen-key", (void *)"volume_both_action");
        gtk_box_append(GTK_BOX(box), row_box(_("Both together"), GTK_WIDGET(app->both_action_dropdown)));
        g_signal_connect(app->both_action_dropdown, "notify::selected", G_CALLBACK(action_changed), app);
    }

    app->volume_scale = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1));
    gtk_scale_set_draw_value(app->volume_scale, true);
    gtk_widget_set_hexpand(GTK_WIDGET(app->volume_scale), true);
    gtk_box_append(GTK_BOX(box), row_box(_("System volume"), GTK_WIDGET(app->volume_scale)));
    g_signal_connect(app->volume_scale, "value-changed", G_CALLBACK(volume_changed), app);

    app->status_label = GTK_LABEL(label_widget("", false));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(app->status_label));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), box);
    return scrolled;
}

static void load_display_settings(SettingsApp *app)
{
    char buffer[256];
    app->loading = true;
    gtk_drop_down_set_selected(app->language_dropdown, current_language_is_zh() ? 1 : 0);
    gtk_range_set_value(GTK_RANGE(app->brightness_scale), read_screen_int("brightness_percent", 75));
    int timeout = read_screen_int("idle_timeout_ms", 120000);
    int selection = index_for_int(timeout_values, G_N_ELEMENTS(timeout_values), timeout);
    GListModel *model = gtk_drop_down_get_model(app->timeout_dropdown);
    if (g_list_model_get_n_items(model) > G_N_ELEMENTS(timeout_values))
        gtk_string_list_remove(GTK_STRING_LIST(model), G_N_ELEMENTS(timeout_values));
    if (selection < 0) {
        // Preserve older configurations without silently substituting a preset.
        g_autofree char *custom = g_strdup_printf(_("%d ms"), timeout);
        const char *label = timeout == 0 ? _("Never") : timeout == 30000 ? _("30 seconds") :
                            timeout == 60000 ? _("1 minute") : custom;
        gtk_string_list_append(GTK_STRING_LIST(model), label);
        selection = G_N_ELEMENTS(timeout_values);
    }
    gtk_drop_down_set_selected(app->timeout_dropdown, selection);
    if (read_screen_value("blank_mode", buffer, sizeof(buffer)))
        gtk_drop_down_set_selected(app->blank_mode_dropdown, !strcmp(buffer, "backlight") ? 1 : 0);
    gtk_switch_set_active(app->proximity_switch, read_screen_int("proximity_enabled", 1) != 0);
    gtk_spin_button_set_value(app->proximity_enter_spin, read_screen_int("proximity_enter_raw", 55));
    gtk_spin_button_set_value(app->proximity_exit_spin, read_screen_int("proximity_exit_raw", 42));
    if (read_screen_value("volume_up_action", buffer, sizeof(buffer)))
        gtk_drop_down_set_selected(app->up_action_dropdown,
            (guint)action_selection_for_key("volume_up_action", buffer));
    if (read_screen_value("volume_down_action", buffer, sizeof(buffer)))
        gtk_drop_down_set_selected(app->down_action_dropdown,
            (guint)action_selection_for_key("volume_down_action", buffer));
    if (read_screen_value("volume_both_action", buffer, sizeof(buffer)))
        gtk_drop_down_set_selected(app->both_action_dropdown,
            (guint)action_selection_for_key("volume_both_action", buffer));
    gtk_widget_set_sensitive(GTK_WIDGET(app->volume_scale), false);
    app->loading = false;
}

static gboolean usb_refresh(void *data)
{
    SettingsApp *app = data;
    bool connected = usb_connected();
    bool active = usb_service_active();
    bool can_control = !app->usb_busy;
    char *state;

    if (active) {
        char *urls = usb_setup_urls();
        state = *urls
            ? g_strdup_printf("%s\n%s", _("Setup server running. Open one of these addresses:"), urls)
            : g_strdup(_("Setup server running (no address yet)."));
        g_free(urls);
    } else if (connected) {
        state = g_strdup(_("USB connected. Server stopped."));
    } else {
        state = g_strdup(_("No USB host connected. The server can still be started for Wi-Fi or LAN access."));
    }
    gtk_label_set_text(app->usb_state_label, state);
    g_free(state);
    gtk_widget_set_sensitive(GTK_WIDGET(app->usb_start_button), can_control && !active);
    gtk_widget_set_sensitive(GTK_WIDGET(app->usb_stop_button), can_control && active);
    return G_SOURCE_CONTINUE;
}

static void settings_free(void *data)
{
    SettingsApp *app = data;
    if (--app->refs == 0) {
        g_object_unref(app->cancel);
        g_free(app);
    }
}

static void window_removed(GtkApplication *application, GtkWindow *window, void *data)
{
    (void)data;
    SettingsApp *app = g_object_get_data(G_OBJECT(application), "settings");
    if (!app || app->window != window)
        return;
    g_object_set_data(G_OBJECT(application), "settings", NULL);
    if (app->connect_dialog)
        g_object_remove_weak_pointer(G_OBJECT(app->connect_dialog), (gpointer *)&app->connect_dialog);
    app->window = NULL;
    brightness_flush(app);
    volume_flush(app);
    g_clear_handle_id(&app->volume_refresh_source, g_source_remove);
    if (app->volume_read_cancel)
        g_cancellable_cancel(app->volume_read_cancel);
    g_clear_handle_id(&app->usb_source, g_source_remove);
    g_clear_handle_id(&app->scan_source, g_source_remove);
    g_cancellable_cancel(app->cancel);
    settings_free(app);
}

static void usb_task_free(UsbTask *task)
{
    if (!task)
        return;
    if (task->process)
        g_object_unref(task->process);
    settings_free(task->app);
    g_free(task);
}

static void usb_task_ready(GObject *source, GAsyncResult *result, void *data)
{
    UsbTask *task = data;
    SettingsApp *app = task->app;
    char *output = NULL;
    char *error_output = NULL;
    GError *error = NULL;
    bool ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &output, &error_output, &error);
    bool exited;
    if (!app->window)
        goto done;
    exited = ok && g_subprocess_get_if_exited(G_SUBPROCESS(source)) && g_subprocess_get_exit_status(G_SUBPROCESS(source)) == 0;

    app->usb_busy = false;
    gtk_spinner_stop(app->usb_spinner);
    if (ok && exited) {
        gtk_label_set_text(app->usb_message_label,
            task->type == USB_TASK_START
                ? _("USB setup server started. Its addresses are listed above.")
                : _("USB setup server stopped."));
    } else {
        const char *fallback = task->type == USB_TASK_START
            ? _("Could not start the USB setup server.")
            : _("Could not stop the USB setup server.");
        gtk_label_set_text(app->usb_message_label,
            error_output && *error_output ? error_output : (error ? error->message : fallback));
    }
    usb_refresh(app);
done:
    g_clear_error(&error);
    g_free(output);
    g_free(error_output);
    usb_task_free(task);
}

static void usb_systemctl(SettingsApp *app, UsbTaskType type)
{
    const char *const argv[] = {
        SYSTEMCTL, type == USB_TASK_START ? "start" : "stop", USBSETUP_SERVICE, NULL,
    };
    GError *error = NULL;
    UsbTask *task = g_new0(UsbTask, 1);
    GSubprocessLauncher *launcher;

    app->refs++;
    task->app = app;
    task->type = type;
    launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
    g_subprocess_launcher_setenv(launcher, "LC_ALL", "C", TRUE);
    task->process = g_subprocess_launcher_spawnv(launcher, argv, &error);
    g_object_unref(launcher);
    if (!task->process) {
        gtk_label_set_text(app->usb_message_label, error ? error->message : _("Could not run systemctl."));
        if (error)
            g_error_free(error);
        usb_task_free(task);
        return;
    }
    app->usb_busy = true;
    gtk_spinner_start(app->usb_spinner);
    gtk_label_set_text(app->usb_message_label,
        type == USB_TASK_START ? _("Starting the USB setup server…") : _("Stopping the USB setup server…"));
    usb_refresh(app);
    g_subprocess_communicate_utf8_async(task->process, NULL, app->cancel, usb_task_ready, task);
}

static void usb_start_clicked(GtkButton *button, void *data)
{
    (void)button;
    usb_systemctl(data, USB_TASK_START);
}

static void usb_stop_clicked(GtkButton *button, void *data)
{
    (void)button;
    usb_systemctl(data, USB_TASK_STOP);
}

static GtkWidget *build_usb_page(SettingsApp *app)
{
    GtkWidget *scrolled = gtk_scrolled_window_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    GtkWidget *state_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GtkWidget *explanation;

    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 20);
    gtk_widget_set_margin_bottom(box, 24);
    gtk_box_append(GTK_BOX(box), label_widget(_("USB setup"), true));

    explanation = label_widget(
        _("Start a small HTTP server on every interface: the direct USB link, Wi-Fi and the LAN. Open one of the addresses shown above from a computer or phone to configure Wi-Fi, the root password and ssh public keys. Initial setup needs no password; after completion the root password is required."), false);
    gtk_label_set_wrap(GTK_LABEL(explanation), true);
    gtk_box_append(GTK_BOX(box), explanation);

    app->usb_state_label = GTK_LABEL(label_widget("", false));
    gtk_widget_set_hexpand(GTK_WIDGET(app->usb_state_label), true);
    app->usb_spinner = GTK_SPINNER(gtk_spinner_new());
    gtk_box_append(GTK_BOX(state_row), GTK_WIDGET(app->usb_state_label));
    gtk_box_append(GTK_BOX(state_row), GTK_WIDGET(app->usb_spinner));
    gtk_box_append(GTK_BOX(box), state_row);

    app->usb_start_button = GTK_BUTTON(gtk_button_new_with_label(_("Start USB setup server")));
    app->usb_stop_button = GTK_BUTTON(gtk_button_new_with_label(_("Stop USB setup server")));
    gtk_widget_add_css_class(GTK_WIDGET(app->usb_start_button), "suggested-action");
    gtk_widget_set_sensitive(GTK_WIDGET(app->usb_start_button), false);
    gtk_widget_set_sensitive(GTK_WIDGET(app->usb_stop_button), false);
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(app->usb_start_button));
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(app->usb_stop_button));
    gtk_box_append(GTK_BOX(box), buttons);
    g_signal_connect(app->usb_start_button, "clicked", G_CALLBACK(usb_start_clicked), app);
    g_signal_connect(app->usb_stop_button, "clicked", G_CALLBACK(usb_stop_clicked), app);

    app->usb_message_label = GTK_LABEL(label_widget("", false));
    gtk_label_set_wrap(app->usb_message_label, true);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(app->usb_message_label));

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), box);
    return scrolled;
}

static void wifi_task_free(WifiTask *task)
{
    if (!task)
        return;
    if (task->process)
        g_object_unref(task->process);
    if (task->argv)
        g_strfreev(task->argv);
    g_free(task->ssid);
    settings_free(task->app);
    g_free(task);
}

static char **copy_argv(const char *const *argv)
{
    size_t count = 0;
    char **copy;
    while (argv[count])
        count++;
    copy = g_new0(char *, count + 1);
    for (size_t i = 0; i < count; i++)
        copy[i] = g_strdup(argv[i]);
    return copy;
}

static void wifi_spawn(SettingsApp *app, WifiTaskType type, const char *const *argv, const char *ssid);

static void wifi_scan_list(SettingsApp *app)
{
    static const char *const argv[] = {
        NMCLI, "-t", "-f", "ACTIVE,SSID,SIGNAL,SECURITY", "device", "wifi", "list", NULL,
    };
    wifi_spawn(app, WIFI_TASK_SCAN, argv, NULL);
}

static void wifi_set_busy(SettingsApp *app, bool busy, const char *message)
{
    gtk_widget_set_sensitive(GTK_WIDGET(app->scan_button), !busy);
    if (busy)
        gtk_spinner_start(app->wifi_spinner);
    else
        gtk_spinner_stop(app->wifi_spinner);
    gtk_label_set_text(app->wifi_status, message ? message : "");
}

static char **split_nmcli_line(const char *line)
{
    GPtrArray *parts = g_ptr_array_new_with_free_func(g_free);
    GString *part = g_string_new(NULL);
    bool escaped = false;
    for (const char *p = line; *p; p++) {
        if (escaped) {
            g_string_append_c(part, *p);
            escaped = false;
        } else if (*p == '\\') {
            escaped = true;
        } else if (*p == ':') {
            g_ptr_array_add(parts, g_strdup(part->str));
            g_string_set_size(part, 0);
        } else {
            g_string_append_c(part, *p);
        }
    }
    g_ptr_array_add(parts, g_strdup(part->str));
    g_ptr_array_add(parts, NULL);
    g_string_free(part, true);
    return (char **)g_ptr_array_free(parts, false);
}

static void wifi_row_activated(GtkListBox *list, GtkListBoxRow *row, void *data);
static void connect_dialog_response(GtkButton *button, void *data);
static void connect_dialog_cancel(GtkButton *button, void *data);

static void clear_wifi_list(SettingsApp *app)
{
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(app->wifi_list, 0)) != NULL)
        gtk_list_box_remove(app->wifi_list, GTK_WIDGET(row));
}

static void populate_wifi_list(SettingsApp *app, const char *output)
{
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    bool have_active = false;
    clear_wifi_list(app);
    if (!output)
        output = "";
    char **lines = g_strsplit(output, "\n", -1);
    for (size_t i = 0; lines[i]; i++) {
        char **fields;
        const char *active;
        const char *ssid;
        const char *signal_text;
        const char *security;
        GtkWidget *row_box_widget;
        GtkWidget *title;
        GtkWidget *details;
        GtkWidget *row;
        char details_text[256];
        char *dup;

        if (!*lines[i])
            continue;
        fields = split_nmcli_line(lines[i]);
        if (g_strv_length(fields) < 4) {
            g_strfreev(fields);
            continue;
        }
        active = fields[0];
        ssid = fields[1];
        signal_text = fields[2];
        security = fields[3];
        if (!*ssid || g_hash_table_contains(seen, ssid)) {
            g_strfreev(fields);
            continue;
        }
        g_hash_table_insert(seen, g_strdup(ssid), NULL);

        row_box_widget = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_widget_set_margin_start(row_box_widget, 14);
        gtk_widget_set_margin_end(row_box_widget, 14);
        gtk_widget_set_margin_top(row_box_widget, 12);
        gtk_widget_set_margin_bottom(row_box_widget, 12);
        title = label_widget(ssid, false);
        gtk_widget_set_hexpand(title, true);
        gtk_widget_set_valign(title, GTK_ALIGN_CENTER);
        snprintf(details_text, sizeof(details_text), "%s%%  %s%s",
                 *signal_text ? signal_text : "0", *security ? security : _("open"),
                 !strcmp(active, "yes") ? _("  connected") : "");
        details = label_widget(details_text, false);
        gtk_widget_set_valign(details, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(row_box_widget), title);
        gtk_box_append(GTK_BOX(row_box_widget), details);
        row = gtk_list_box_row_new();
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), row_box_widget);
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), true);
        dup = g_strdup(ssid);
        g_object_set_data_full(G_OBJECT(row), "ssid", dup, g_free);
        g_object_set_data(G_OBJECT(row), "secured", GINT_TO_POINTER(*security != '\0'));
        gtk_list_box_append(app->wifi_list, row);
        if (!strcmp(active, "yes"))
            have_active = true;
        g_strfreev(fields);
    }
    g_strfreev(lines);
    g_hash_table_destroy(seen);
    wifi_set_busy(app, false, have_active ? _("Connected. Tap a network to change it.") : _("Tap a network to connect."));
    gtk_label_set_text(app->status_label, "");
}

static gboolean wifi_list_after_rescan(void *data)
{
    SettingsApp *app = data;
    app->scan_source = 0;
    if (!app->window)
        return G_SOURCE_REMOVE;
    wifi_scan_list(app);
    return G_SOURCE_REMOVE;
}

static void wifi_task_ready(GObject *source, GAsyncResult *result, void *data)
{
    WifiTask *task = data;
    SettingsApp *app = task->app;
    char *output = NULL;
    char *error_output = NULL;
    GError *error = NULL;
    bool ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &output, &error_output, &error);
    if (!app->window)
        goto done;
    bool exited = ok && g_subprocess_get_if_exited(G_SUBPROCESS(source)) && g_subprocess_get_exit_status(G_SUBPROCESS(source)) == 0;

    if (task->type == WIFI_TASK_RESCAN) {
        if (ok && exited) {
            g_clear_handle_id(&app->scan_source, g_source_remove);
            app->scan_source = g_timeout_add(1200, wifi_list_after_rescan, app);
        } else {
            wifi_set_busy(app, false, error_output && *error_output ? error_output : _("Wi-Fi rescan failed."));
        }
    } else if (task->type == WIFI_TASK_SCAN) {
        if (ok && exited)
            populate_wifi_list(app, output);
        else
            wifi_set_busy(app, false, error_output && *error_output ? error_output : _("Wi-Fi scan failed."));
    } else if (task->type == WIFI_TASK_CONNECT) {
        if (ok && exited) {
            wifi_set_busy(app, false, _("Connected."));
            wifi_start_scan(app);
        } else {
            wifi_set_busy(app, false, error_output && *error_output ? error_output : _("Connection failed."));
        }
    }
done:
    g_clear_error(&error);
    g_free(output);
    g_free(error_output);
    wifi_task_free(task);
}

static void wifi_spawn(SettingsApp *app, WifiTaskType type, const char *const *argv, const char *ssid)
{
    GError *error = NULL;
    WifiTask *task = g_new0(WifiTask, 1);
    app->refs++;
    task->app = app;
    task->type = type;
    task->argv = copy_argv(argv);
    if (ssid)
        task->ssid = g_strdup(ssid);
    {
        GSubprocessLauncher *launcher = g_subprocess_launcher_new(
            G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
        /* Keep nmcli's machine-readable fields stable without losing UTF-8 SSIDs. */
        g_subprocess_launcher_setenv(launcher, "LC_ALL", "C.UTF-8", TRUE);
        task->process = g_subprocess_launcher_spawnv(launcher, (const char *const *)task->argv, &error);
        g_object_unref(launcher);
    }
    if (!task->process) {
        wifi_set_busy(app, false, error ? error->message : _("Could not start NetworkManager."));
        if (error)
            g_error_free(error);
        wifi_task_free(task);
        return;
    }
    g_subprocess_communicate_utf8_async(task->process, NULL, app->cancel, wifi_task_ready, task);
}

static void wifi_start_scan(SettingsApp *app)
{
    static const char *const argv[] = { NMCLI, "device", "wifi", "rescan", NULL };
    g_clear_handle_id(&app->scan_source, g_source_remove);
    wifi_set_busy(app, true, _("Scanning Wi-Fi networks…"));
    wifi_spawn(app, WIFI_TASK_RESCAN, argv, NULL);
}

static void wifi_scan_clicked(GtkButton *button, void *data)
{
    (void)button;
    wifi_start_scan(data);
}

static void connect_dialog_free(void *data)
{
    ConnectDialog *dialog = data;
    g_free(dialog->ssid);
    g_free(dialog);
}

static void connect_dialog_close(ConnectDialog *dialog)
{
    if (dialog->app->connect_dialog == dialog->dialog) {
        g_object_remove_weak_pointer(G_OBJECT(dialog->dialog), (gpointer *)&dialog->app->connect_dialog);
        dialog->app->connect_dialog = NULL;
    }
    gtk_window_destroy(dialog->dialog);
}

static void connect_dialog_response(GtkButton *button, void *data)
{
    (void)button;
    ConnectDialog *dialog = data;
    SettingsApp *app = dialog->app;
    const char *ssid = gtk_editable_get_text(GTK_EDITABLE(dialog->ssid_entry));
    const char *password = gtk_editable_get_text(GTK_EDITABLE(dialog->password_entry));
    const char *argv[10];
    int i = 0;

    if (!*ssid) {
        gtk_label_set_text(app->wifi_status, _("Enter a network name."));
        return;
    }
    argv[i++] = NMCLI;
    argv[i++] = "device";
    argv[i++] = "wifi";
    argv[i++] = "connect";
    argv[i++] = ssid;
    if (*password) {
        argv[i++] = "password";
        argv[i++] = password;
    }
    argv[i] = NULL;
    wifi_set_busy(app, true, _("Connecting…"));
    wifi_spawn(app, WIFI_TASK_CONNECT, argv, ssid);
    connect_dialog_close(dialog);
}

static void connect_dialog_cancel(GtkButton *button, void *data)
{
    (void)button;
    connect_dialog_close(data);
}

static void wifi_row_activated(GtkListBox *list, GtkListBoxRow *row, void *data)
{
    (void)list;
    SettingsApp *app = data;
    const char *ssid = g_object_get_data(G_OBJECT(row), "ssid");
    bool secured = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "secured"));
    ConnectDialog *dialog;
    GtkWidget *window;
    GtkWidget *box;
    GtkWidget *buttons;
    GtkWidget *connect_button;
    GtkWidget *cancel_button;
    GtkWidget *password_label;

    if (!ssid || !*ssid)
        return;
    if (app->connect_dialog) {
        gtk_window_present(app->connect_dialog);
        return;
    }
    dialog = g_new0(ConnectDialog, 1);
    dialog->app = app;
    dialog->ssid = g_strdup(ssid);
    dialog->secured = secured;
    window = gtk_window_new();
    dialog->dialog = GTK_WINDOW(window);
    app->connect_dialog = GTK_WINDOW(window);
    g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&app->connect_dialog);
    g_object_set_data_full(G_OBJECT(window), "connect-dialog", dialog, connect_dialog_free);
    gtk_window_set_title(GTK_WINDOW(window), _("Connect to Wi-Fi"));
    gtk_window_set_transient_for(GTK_WINDOW(window), app->window);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(window), true);
    gtk_window_set_modal(GTK_WINDOW(window), true);
    gtk_window_set_default_size(GTK_WINDOW(window), 620, -1);

    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 24);
    gtk_widget_set_margin_bottom(box, 24);
    gtk_box_append(GTK_BOX(box), label_widget(_("Network"), false));
    dialog->ssid_entry = GTK_ENTRY(gtk_entry_new());
    gtk_editable_set_text(GTK_EDITABLE(dialog->ssid_entry), ssid);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(dialog->ssid_entry));
    password_label = label_widget(_("Password (leave empty for an open network)"), false);
    gtk_box_append(GTK_BOX(box), password_label);
    dialog->password_entry = GTK_PASSWORD_ENTRY(gtk_password_entry_new());
    gtk_password_entry_set_show_peek_icon(dialog->password_entry, true);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(dialog->password_entry));

    buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    cancel_button = gtk_button_new_with_label(_("Cancel"));
    connect_button = gtk_button_new_with_label(_("Connect"));
    gtk_widget_add_css_class(connect_button, "suggested-action");
    gtk_box_append(GTK_BOX(buttons), cancel_button);
    gtk_box_append(GTK_BOX(buttons), connect_button);
    gtk_box_append(GTK_BOX(box), buttons);
    gtk_window_set_child(GTK_WINDOW(window), box);
    g_signal_connect(connect_button, "clicked", G_CALLBACK(connect_dialog_response), dialog);
    g_signal_connect(cancel_button, "clicked", G_CALLBACK(connect_dialog_cancel), dialog);
    gtk_window_present(GTK_WINDOW(window));
    if (!secured)
        gtk_widget_grab_focus(GTK_WIDGET(dialog->ssid_entry));
    else
        gtk_widget_grab_focus(GTK_WIDGET(dialog->password_entry));
}

static GtkWidget *build_wifi_page(SettingsApp *app)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GtkWidget *frame;

    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 20);
    gtk_widget_set_margin_bottom(box, 24);
    gtk_box_append(GTK_BOX(box), label_widget(_("Wi-Fi"), true));

    app->scan_button = GTK_BUTTON(gtk_button_new_with_label(_("Scan")));
    app->wifi_spinner = GTK_SPINNER(gtk_spinner_new());
    app->wifi_status = GTK_LABEL(label_widget("", false));
    gtk_widget_set_hexpand(GTK_WIDGET(app->wifi_status), true);
    gtk_box_append(GTK_BOX(top), GTK_WIDGET(app->wifi_status));
    gtk_box_append(GTK_BOX(top), GTK_WIDGET(app->wifi_spinner));
    gtk_box_append(GTK_BOX(top), GTK_WIDGET(app->scan_button));
    gtk_box_append(GTK_BOX(box), top);
    g_signal_connect(app->scan_button, "clicked", G_CALLBACK(wifi_scan_clicked), app);

    frame = gtk_frame_new(NULL);
    gtk_widget_set_vexpand(frame, true);
    app->wifi_list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(app->wifi_list, GTK_SELECTION_NONE);
    {
        GtkWidget *scrolled = gtk_scrolled_window_new();
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(app->wifi_list));
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scrolled), 500);
        gtk_frame_set_child(GTK_FRAME(frame), scrolled);
    }
    gtk_box_append(GTK_BOX(box), frame);
    g_signal_connect(app->wifi_list, "row-activated", G_CALLBACK(wifi_row_activated), app);
    return box;
}

static void load_css(void)
{
    const char *css =
        "window { font-size: 18px; }"
        "button, entry, dropdown, spinbutton { min-height: 48px; }"
        "scale slider { min-width: 34px; min-height: 34px; }"
        "list row { min-height: 58px; }"
        "switch { min-width: 74px; min-height: 40px; }"
        ".wake-badge { padding: 4px 12px; border-radius: 999px; font-weight: 600; font-size: 15px; }"
        ".wake-badge-ok { background: rgba(46, 194, 126, 0.22); color: #26a269; }"
        ".wake-badge-warn { background: rgba(245, 194, 17, 0.22); color: #cd9309; }"
        ".wake-badge-pending { background: rgba(128, 128, 128, 0.20); }";
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(),
        GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static void show_page(GtkApplication *gtk_app, const char *page)
{
    SettingsApp *app = g_object_get_data(G_OBJECT(gtk_app), "settings");
    if (app) {
        gtk_stack_set_visible_child_name(app->stack, page);
        gtk_window_present(app->window);
        return;
    }
    app = g_new0(SettingsApp, 1);
    app->refs = 1;
    app->gapp = G_APPLICATION(gtk_app);
    app->cancel = g_cancellable_new();
    g_object_set_data(G_OBJECT(gtk_app), "settings", app);
    GtkWidget *window;
    GtkWidget *outer;
    GtkWidget *switcher;
    GtkWidget *stack;
    GtkWidget *display_page;
    GtkWidget *wifi_page;
    GtkWidget *usb_page;

    load_css();
    window = gtk_application_window_new(gtk_app);
    if (g_file_test("/usr/local/bin/thinksmart-shell", G_FILE_TEST_IS_EXECUTABLE))
        gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    app->window = GTK_WINDOW(window);
    gtk_window_set_title(GTK_WINDOW(window), _("ThinkSmart Settings"));
    gtk_window_set_default_size(GTK_WINDOW(window), 800, 1180);

    outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
    display_page = build_display_page(app);
    wifi_page = build_wifi_page(app);
    usb_page = build_usb_page(app);
    gtk_stack_add_titled(GTK_STACK(stack), display_page, "display", _("Display"));
    gtk_stack_add_titled(GTK_STACK(stack), wifi_page, "wifi", _("Wi-Fi"));
    gtk_stack_add_titled(GTK_STACK(stack), usb_page, "usb", _("USB"));
    gtk_stack_add_titled(GTK_STACK(stack), build_keyboard_page(app), "keyboard", _("Keyboard"));
    if (g_file_test(VOICE_WAKE_BIN, G_FILE_TEST_IS_EXECUTABLE))
        gtk_stack_add_titled(GTK_STACK(stack), build_voice_page(), "voice", _("Voice"));
    app->stack = GTK_STACK(stack);
    gtk_stack_set_visible_child_name(app->stack, page);
    g_signal_connect(app->stack, "notify::visible-child-name", G_CALLBACK(stack_visible_page_changed), app);
    switcher = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(stack));
    gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(switcher, 10);
    gtk_widget_set_margin_bottom(switcher, 4);
    gtk_box_append(GTK_BOX(outer), switcher);
    gtk_box_append(GTK_BOX(outer), stack);
    gtk_window_set_child(GTK_WINDOW(window), outer);

    load_display_settings(app);
    usb_refresh(app);
    volume_polling_set_page(app, page);
    app->usb_source = g_timeout_add(2000, usb_refresh, app);
    gtk_window_present(GTK_WINDOW(window));
    wifi_start_scan(app);
}

static void navigate(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                     const char *method, GVariant *parameters, GDBusMethodInvocation *call, gpointer data)
{
    (void)bus; (void)sender; (void)path; (void)interface; (void)method; (void)parameters;
    SettingsApp *app = g_object_get_data(G_OBJECT(data), "settings");
    const char *status = "unsupported";
    if (app && app->connect_dialog && gtk_window_is_active(app->connect_dialog)) {
        GtkWindow *dialog = app->connect_dialog;
        g_object_remove_weak_pointer(G_OBJECT(dialog), (gpointer *)&app->connect_dialog);
        app->connect_dialog = NULL;
        gtk_window_destroy(dialog);
        status = "handled";
    } else if (app && gtk_window_is_active(app->window)) {
        if (g_strcmp0(gtk_stack_get_visible_child_name(app->stack), "display")) {
            gtk_stack_set_visible_child_name(app->stack, "display");
            status = "handled";
        } else {
            status = "at-root";
        }
    }
    g_dbus_method_invocation_return_value(call, g_variant_new("(s)", status));
}

static void navigation_start(GApplication *application, gpointer data)
{
    (void)data;
    static const GDBusInterfaceVTable table = { .method_call = navigate };
    GDBusConnection *bus = g_application_get_dbus_connection(application);
    g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(
        "<node><interface name='org.thinksmart.Navigation'><method name='Back'>"
        "<arg type='s' direction='out'/></method></interface></node>", NULL);
    if (bus && node)
        g_dbus_connection_register_object(bus, "/org/thinksmart/Navigation", node->interfaces[0],
                                          &table, application, NULL, NULL);
}

static int command_line(GApplication *application, GApplicationCommandLine *command, void *data)
{
    (void)data;
    GVariantDict *options = g_application_command_line_get_options_dict(command);
    show_page(GTK_APPLICATION(application), g_variant_dict_contains(options, "keyboard") ? "keyboard" :
              g_variant_dict_contains(options, "usb") ? "usb" :
              g_variant_dict_contains(options, "wifi") ? "wifi" : "display");
    return 0;
}

int main(int argc, char **argv)
{
    GtkApplication *app;
    int status;
    setlocale(LC_ALL, "");
    const char *locale_dir = bindtextdomain("thinksmart-settings", "/usr/local/share/locale");
    settings_i18n_set_locale_dir(locale_dir);
    bind_textdomain_codeset("thinksmart-settings", "UTF-8");
    textdomain("thinksmart-settings");
    if (!g_getenv("LANGUAGE") && !g_getenv("LC_MESSAGES") && !g_getenv("LC_ALL")) {
        g_autofree char *saved = read_saved_language();
        if (saved)
            apply_language_env(saved);
        else if (g_file_test("/usr/local/bin/thinksmart-shell", G_FILE_TEST_IS_EXECUTABLE))
            apply_language_env("zh_CN");
        else
            apply_language_env("en_US");
    } else {
        const char *env_lang = g_getenv("LANGUAGE");
        bool want_zh = (env_lang && *env_lang) ? is_chinese_lang(env_lang)
                                               : is_chinese_lang(setlocale(LC_MESSAGES, NULL));
        apply_language_env(want_zh ? "zh_CN" : "en_US");
    }
    app = gtk_application_new("org.thinksmart.Settings", G_APPLICATION_HANDLES_COMMAND_LINE);
    g_application_add_main_option(G_APPLICATION(app), "wifi", 0, 0, G_OPTION_ARG_NONE, "Wi-Fi", NULL);
    g_application_add_main_option(G_APPLICATION(app), "usb", 0, 0, G_OPTION_ARG_NONE, "USB", NULL);
    g_application_add_main_option(G_APPLICATION(app), "keyboard", 0, 0, G_OPTION_ARG_NONE, "Keyboard", NULL);
    g_signal_connect(app, "startup", G_CALLBACK(navigation_start), NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(command_line), NULL);
    g_signal_connect(app, "window-removed", G_CALLBACK(window_removed), NULL);
    status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}

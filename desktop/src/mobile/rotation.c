// SPDX-License-Identifier: GPL-3.0-or-later
#include "rotation.h"
#include <gdk/gdk.h>
#define IIO "/sys/bus/iio/devices"
#define CONFIG "/etc/thinksmart/rotation.conf"
static const char *const policies[] = {"auto", "portrait", "landscape"};
static guint policy, timer;
static gboolean connected;
static gint64 retry_after;
static int candidate = -1, applied = -1, pending = -1;
static char *sensor;
static void apply(int angle);
static void finished(GObject *process, GAsyncResult *result, gpointer data) {
    g_autoptr(GError) error = NULL;
    if (g_subprocess_wait_check_finish(G_SUBPROCESS(process), result, &error))
        applied = pending;
    else {
        retry_after = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
        g_warning("Display rotation failed: %s", error->message);
    }
    pending = -1;
    if (policy && candidate >= 0 && candidate != GPOINTER_TO_INT(data))
        apply(candidate);
}
static void apply(int angle) {
    if (!connected || pending >= 0 || applied == angle ||
        (!policy && g_get_monotonic_time() < retry_after))
        return;
    g_autofree char *transform = angle ? g_strdup_printf("%d", angle) : g_strdup("normal");
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) process = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, "wlr-randr",
                                                      "--output", "DSI-1", "--transform", transform, NULL);
    if (!process) {
        retry_after = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
        g_warning("%s", error->message);
        return;
    }
    pending = angle;
    g_subprocess_wait_check_async(process, NULL, finished, GINT_TO_POINTER(angle));
}
static char *find_sensor(void) {
    g_autoptr(GDir) dir = g_dir_open(IIO, 0, NULL);
    const char *entry;
    while (dir && (entry = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(IIO, entry, "name", NULL);
        g_autofree char *name = NULL;
        if (g_file_get_contents(path, &name, NULL, NULL) && !strcmp(g_strstrip(name), "bma253"))
            return g_build_filename(IIO, entry, NULL);
    }
    return NULL;
}
static gboolean sample(gpointer data) {
    if (!sensor)
        sensor = find_sensor();
    if (!sensor)
        return G_SOURCE_CONTINUE;
    int xyz[3];
    for (int i = 0; i < 3; i++) {
        g_autofree char *path = g_strdup_printf("%s/in_accel_%c_raw", sensor, 'x' + i);
        g_autofree char *value = NULL;
        if (!g_file_get_contents(path, &value, NULL, NULL)) {
            g_clear_pointer(&sensor, g_free);
            candidate = -1;
            return G_SOURCE_CONTINUE;
        }
        xyz[i] = atoi(value);
    }
    int angle = orientation(xyz[0], xyz[1], xyz[2]);
    if (angle >= 0 && angle == candidate)
        apply(angle);
    candidate = angle;
    return G_SOURCE_CONTINUE;
}
static void configure(guint choice) {
    policy = choice;
    if (timer) {
        g_source_remove(timer);
        timer = 0;
    }
    if (!connected)
        return;
    if (!policy) {
        candidate = -1;
        sample(NULL);
        timer = g_timeout_add(400, sample, NULL);
    } else {
        candidate = policy == 1 ? 0 : 90;
        apply(candidate);
    }
}
static void monitors_changed(GListModel *monitors, guint pos, guint removed, guint added, gpointer data) {
    gboolean found = FALSE;
    for (guint i = 0; i < g_list_model_get_n_items(monitors); i++) {
        g_autoptr(GdkMonitor) monitor = g_list_model_get_item(monitors, i);
        if (!g_strcmp0(gdk_monitor_get_connector(monitor), "DSI-1")) {
            found = TRUE;
            break;
        }
    }
    if (connected != found) {
        connected = found;
        applied = -1;
        retry_after = 0;
        configure(policy);
    }
}
void rotation_init(void) {
    if (g_mkdir_with_parents("/etc/thinksmart", 0755) < 0)
        g_warning("Cannot create rotation settings directory");
    g_autofree char *value = NULL;
    if (g_file_get_contents(CONFIG, &value, NULL, NULL)) {
        g_strstrip(value);
        for (guint i = 0; i < G_N_ELEMENTS(policies); i++)
            if (g_str_has_prefix(value, "mode=") && !strcmp(value + 5, policies[i]))
                policy = i;
    }
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    g_signal_connect(monitors, "items-changed", G_CALLBACK(monitors_changed), NULL);
    monitors_changed(monitors, 0, 0, 0, NULL);
}
unsigned rotation_get(void) { return policy; }
void rotation_set(unsigned choice) {
    if (choice >= G_N_ELEMENTS(policies))
        return;
    g_autofree char *value = g_strdup_printf("mode=%s\n", policies[choice]);
    g_autoptr(GError) error = NULL;
    if (!g_file_set_contents(CONFIG, value, -1, &error)) {
        g_warning("%s", error->message);
        return;
    }
    configure(choice);
}

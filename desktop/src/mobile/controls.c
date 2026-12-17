// SPDX-License-Identifier: GPL-3.0-or-later
#include "panel.h"
#define SCREEN "/usr/local/sbin/thinksmart-screen"
static GtkRange *scales[2];
static int read_level(gboolean volume) {
    g_autofree char *out = NULL;
    int status;
    if (!g_spawn_command_line_sync(volume ? "amixer -c cd18781y sget 'Speaker Amp Master'"
                                          : SCREEN " --get brightness_percent",
                                   &out, NULL, &status, NULL) ||
        status)
        return -1;
    char *p = volume ? strchr(out, '[') : out;
    if (!p)
        return -1;
    return atoi(p + volume);
}
static gboolean save(gpointer data) {
    GtkRange *scale = data;
    gboolean volume = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(scale), "volume"));
    int value = gtk_range_get_value(scale), status;
    g_autofree char *cmd = volume ? g_strdup_printf("amixer -q -c cd18781y sset 'Speaker Amp Master' %d%%", value)
                                  : g_strdup_printf(SCREEN " --set brightness_percent %d", value);
    int actual =
        g_spawn_command_line_sync(cmd, NULL, NULL, &status, NULL) && !status ? read_level(volume) : -1;
    if (actual < 0)
        gtk_widget_set_sensitive(GTK_WIDGET(scale), FALSE);
    else
        gtk_range_set_value(scale, actual);
    g_object_set_data(G_OBJECT(scale), "timer", NULL);
    return G_SOURCE_REMOVE;
}
static void adjust(GtkRange *scale, gpointer data) {
    (void)data;
    if (!g_object_get_data(G_OBJECT(scale), "timer")) {
        guint id = g_timeout_add_full(G_PRIORITY_DEFAULT, 200, save, g_object_ref(scale), g_object_unref);
        g_object_set_data(G_OBJECT(scale), "timer", GUINT_TO_POINTER(id));
    }
}
void sliders_flush(void) {
    for (size_t i = 0; i < G_N_ELEMENTS(scales); i++) {
        GtkRange *scale = scales[i];
        if (!scale)
            continue;
        guint id = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(scale), "timer"));
        if (id) {
            g_source_remove(id);
            // Keep the flag set while save() adjusts the value to the hardware step.
            save(scale);
        }
        scales[i] = NULL;
    }
}
void sliders(GtkWidget *box) {
    for (int i = 0; i < 2; i++) {
        int value = read_level(i);
        GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, i ? 0 : 1, 100, 1);
        gtk_box_append(GTK_BOX(box), gtk_label_new(value < 0 ? (i ? "音量不可用" : "亮度不可用")
                                                             : (i ? "扬声器音量" : "屏幕亮度")));
        gtk_scale_set_draw_value(GTK_SCALE(scale), TRUE);
        gtk_range_set_value(GTK_RANGE(scale), MAX(value, 0));
        gtk_widget_set_sensitive(scale, value >= 0);
        gtk_widget_set_size_request(scale, -1, 56);
        g_object_set_data(G_OBJECT(scale), "volume", GINT_TO_POINTER(i));
        scales[i] = GTK_RANGE(scale);
        g_signal_connect(scale, "value-changed", G_CALLBACK(adjust), NULL);
        gtk_box_append(GTK_BOX(box), scale);
    }
}

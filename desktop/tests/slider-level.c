// SPDX-License-Identifier: GPL-3.0-or-later
// Link with src/mobile/controls.c. Invoked by slider-levels.sh on an idle board.
#include "../src/mobile/panel.h"

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4)
        return 2;
    gtk_init();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_object_ref_sink(box);
    sliders(box);
    GtkWidget *scale = gtk_widget_get_first_child(box);
    if (g_str_equal(argv[1], "brightness"))
        scale = gtk_widget_get_next_sibling(scale);
    else if (g_str_equal(argv[1], "volume"))
        scale = gtk_widget_get_last_child(box);
    else
        return 2;
    g_assert_true(GTK_IS_SCALE(scale));
    g_assert_true(gtk_widget_get_sensitive(scale));
    int value = atoi(argv[2]);
    // Queue several adjustments within the 200 ms debounce interval.
    gtk_range_set_value(GTK_RANGE(scale), 32);
    gtk_range_set_value(GTK_RANGE(scale), 33);
    gtk_range_set_value(GTK_RANGE(scale), value);
    if (argc == 4 && g_str_equal(argv[3], "flush"))
        sliders_flush();
    else
        while (g_object_get_data(G_OBJECT(scale), "timer"))
            g_main_context_iteration(NULL, TRUE);
    g_assert_true(gtk_widget_get_sensitive(scale));
    g_print("%d\n", (int)gtk_range_get_value(GTK_RANGE(scale)));
    g_object_unref(box);
    return 0;
}

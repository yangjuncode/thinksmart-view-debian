// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

static const char *const expected[5] = {"你好世界", "西安", "qAz10@", "你好", "1230"};
static GtkWidget *fields[5];

static gboolean check_final(gpointer data)
{
    const char *text = gtk_editable_get_text(GTK_EDITABLE(data));
    fprintf(stderr, "final-%s\n", !strcmp(text, "hello hel 你好") ? "pass" : "mismatch");
    return G_SOURCE_REMOVE;
}

static void on_changed(GtkEditable *editable, gpointer data)
{
    (void)data;
    if (GTK_WIDGET(editable) == fields[0] && g_getenv("IME_COMPLETION_TEST")) {
        static guint timer;
        if (timer && g_main_context_find_source_by_id(NULL, timer))
            g_source_remove(timer);
        timer = g_timeout_add_full(G_PRIORITY_DEFAULT, 500, check_final, g_object_ref(editable), g_object_unref);
    }
    for (int i = 0; i < 5; i++) {
        if (GTK_WIDGET(editable) != fields[i])
            continue;
        const char *text = gtk_editable_get_text(editable);
        if (g_strcmp0(text, expected[i]) == 0) {
            fprintf(stderr, "pass-%d\n", i);
            fflush(stderr);
        }
    }
}

static GtkWidget *field(GtkWidget *box, const char *label, GtkInputPurpose purpose,
                        GtkInputHints hints, gboolean password)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(row), gtk_label_new(label));
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_input_purpose(GTK_ENTRY(entry), purpose);
    gtk_entry_set_input_hints(GTK_ENTRY(entry), hints);
    if (password)
        gtk_entry_set_visibility(GTK_ENTRY(entry), FALSE);
    gtk_editable_set_text(GTK_EDITABLE(entry), "");
    gtk_widget_set_hexpand(entry, TRUE);
    g_signal_connect(entry, "changed", G_CALLBACK(on_changed), NULL);
    gtk_box_append(GTK_BOX(row), entry);
    gtk_box_append(GTK_BOX(box), row);
    return entry;
}

static void activate_signal(GtkApplication *app, gpointer data)
{
    (void)data;
    GtkWidget *win = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(win), "IME form");
    gtk_window_set_default_size(GTK_WINDOW(win), 800, 1100);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_widget_set_margin_bottom(box, 16);
    fields[0] = field(box, "Text", GTK_INPUT_PURPOSE_FREE_FORM, 0, FALSE);
    fields[1] = field(box, "Xian", GTK_INPUT_PURPOSE_FREE_FORM, 0, FALSE);
    fields[2] = field(box, "Password", GTK_INPUT_PURPOSE_PASSWORD, 0, TRUE);
    fields[3] = field(box, "Nihao", GTK_INPUT_PURPOSE_FREE_FORM, 0, FALSE);
    field(box, "Number", GTK_INPUT_PURPOSE_NUMBER, 0, FALSE);
    fields[4] = field(box, "PIN", GTK_INPUT_PURPOSE_PIN, 0, TRUE);
    GtkWidget *view = gtk_text_view_new();
    gtk_widget_set_size_request(view, -1, 120);
    gtk_box_append(GTK_BOX(box), view);
    gtk_window_set_child(GTK_WINDOW(win), box);
    gtk_window_present(GTK_WINDOW(win));
    gtk_widget_grab_focus(fields[0]);
}

int main(int argc, char **argv)
{
    GtkApplication *app = gtk_application_new(g_getenv("IME_COMPLETION_TEST") ?
        "org.thinksmart.completiontest" : "org.thinksmart.imeform", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate_signal), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}

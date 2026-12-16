// SPDX-License-Identifier: GPL-3.0-or-later
#include "gesture.h"
#include "panel.h"
#include "rotation.h"
#include "tasks.h"
#include <gio/gdesktopappinfo.h>
#include <glib-unix.h>
#include <gtk4-layer-shell.h>
static GtkWindow *win;
static GtkWidget *box, *current_icon, *current_title, *notification_list, *clock_label, *recent_tasks;
static guint clock_timer;

static enum Mode mode, origin;
static gboolean debug, ready;
static guint launch_timer, focus_timer;
static Task *requested;
static guint timer;
static void show(enum Mode m);
static const char *const modes[] = {"自动旋转", "固定竖屏", "固定横屏"};
static void cycle_rotation(GtkButton *button, gpointer data) {
    rotation_set((rotation_get() + 1) % G_N_ELEMENTS(modes));
    gtk_button_set_label(button, modes[rotation_get()]);
}
static void region(void) {
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(win));
    if (!s)
        return;
    int w = gdk_surface_get_width(s), h = gdk_surface_get_height(s);
    cairo_region_t *r = shell_input_region(mode, w, h);
    gdk_surface_set_input_region(s, r);
    cairo_region_destroy(r);
}
static GtkWidget *button(GtkWidget *b, const char *s, GCallback fn, gpointer p) {
    GtkWidget *x = gtk_button_new_with_label(s);
    gtk_box_append(GTK_BOX(b), x);
    g_signal_connect_swapped(x, "clicked", fn, p);
    return x;
}
static void hide(void) { show(tasks ? NONE : APPS); }
static gboolean refresh_clock(gpointer data) {
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autofree char *clock = g_date_time_format(now, "%H:%M");
    gtk_label_set_text(GTK_LABEL(clock_label), clock);
    clock_timer = g_timeout_add_seconds(60 - g_date_time_get_second(now), refresh_clock, NULL);
    return G_SOURCE_REMOVE;
}
void notification_changed(const char *summary) {
    if (mode == CONTROL) {
        // Keep the live sliders and their gesture controllers during notification updates.
        GtkWidget *child;
        while ((child = gtk_widget_get_first_child(notification_list)))
            gtk_box_remove(GTK_BOX(notification_list), child);
        notifications_panel(notification_list);
    } else if (summary && mode == NONE) {
        show(TOOLBAR);
        gtk_image_set_from_icon_name(GTK_IMAGE(current_icon), "dialog-information-symbolic");
        gtk_label_set_text(GTK_LABEL(current_title), summary);
    }
}

static void apps(void) { show(APPS); }
static void controls(void) { show(CONTROL); }
static void cancel_focus(void) {
    if (focus_timer)
        g_source_remove(focus_timer);
    focus_timer = 0;
    requested = NULL;
}
static gboolean focus_timeout(gpointer data) {
    focus_timer = 0;
    requested = NULL;
    if (mode == APPS)
        gtk_label_set_text(GTK_LABEL(current_title), "切换超时，请重试");
    return G_SOURCE_REMOVE;
}
static void activate(Task *t) {
    cancel_focus();
    if (t->active) {
        hide();
        return;
    }
    requested = t;
    focus_timer = g_timeout_add(1500, focus_timeout, NULL);
    focus_task(t);
}
static void close_one(Task *t) {
    zwlr_foreign_toplevel_handle_v1_close(t->handle);
    hide();
}
static gboolean launch_timeout(gpointer data) {
    launch_timer = 0;
    return G_SOURCE_REMOVE;
}
static void launched(void) {
    if (!tasks) {
        if (launch_timer)
            g_source_remove(launch_timer);
        launch_timer = g_timeout_add_seconds(8, launch_timeout, NULL);
    } else
        hide();
}
static void launch(GAppInfo *a) {
    if (g_app_info_launch(a, NULL, NULL, NULL))
        launched();
}
static void spawn(const char *cmd) {
    if (g_spawn_command_line_async(cmd, NULL))
        launched();
}
static gboolean timeout(void *p) {
    timer = 0;
    hide();
    return G_SOURCE_REMOVE;
}
static GtkWidget *label(GtkWidget *b, const char *s) {
    GtkWidget *l = gtk_label_new(s);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(l, TRUE);
    gtk_box_append(GTK_BOX(b), l);
    return l;
}
static GtkWidget *row(GtkWidget *b) {
    GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(b), r);
    return r;
}
static void update_header(const Task *task) {
    const char *id = task ? task->id : NULL;
    const char *title = task ? task->title : NULL;
    gtk_label_set_text(GTK_LABEL(current_title), title && *title ? title : "ThinkSmart");
    if (!g_strcmp0(id, "org.thinksmart.Settings"))
        id = "thinksmart-settings";
    // Gallery shares a generic app_id with unrelated GTK clients.
    if (!g_strcmp0(id, "GTK Application") && title && g_str_has_prefix(title, "NSGo") &&
        (strstr(title, "Gallery") || strstr(title, "画廊")))
        id = "nsgo-gallery";
    g_autoptr(GDesktopAppInfo) info = NULL;
    if (id && *id && !strchr(id, '/')) {
        g_autofree char *desktop = g_str_has_suffix(id, ".desktop") ? g_strdup(id) : g_strconcat(id, ".desktop", NULL);
        info = g_desktop_app_info_new(desktop);
    }
    GIcon *icon = info ? g_app_info_get_icon(G_APP_INFO(info)) : NULL;
    if (icon)
        gtk_image_set_from_gicon(GTK_IMAGE(current_icon), icon);
    else
        gtk_image_set_from_icon_name(GTK_IMAGE(current_icon), "application-x-executable");
}
static void refresh_recent_tasks(void);
static void list_apps(void) {
    label(box, "最近任务");
    recent_tasks = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(recent_tasks), GTK_SELECTION_NONE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(recent_tasks), 4);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(recent_tasks), 1);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(recent_tasks), 6);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(recent_tasks), 6);
    gtk_box_append(GTK_BOX(box), recent_tasks);
    refresh_recent_tasks();
    label(box, "全部应用");
    GtkWidget *g = gtk_grid_new();
    gtk_grid_set_column_homogeneous(GTK_GRID(g), TRUE);
    gtk_grid_set_row_spacing(GTK_GRID(g), 12);
    gtk_grid_set_column_spacing(GTK_GRID(g), 12);
    gtk_box_append(GTK_BOX(box), g);
    GList *all = g_app_info_get_all();
    int i = 0;
    for (GList *l = all; l; l = l->next) {
        GAppInfo *a = l->data;
        if (!g_app_info_should_show(a) || !g_strcmp0(g_app_info_get_id(a), "nm-connection-editor.desktop"))
            continue;
        GtkWidget *b = gtk_button_new(), *v = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        GIcon *ic = g_app_info_get_icon(a);
        GtkWidget *img =
            ic ? gtk_image_new_from_gicon(ic) : gtk_image_new_from_icon_name("application-x-executable");
        gtk_image_set_pixel_size(GTK_IMAGE(img), 56);
        gtk_box_append(GTK_BOX(v), img);
        label(v, g_app_info_get_display_name(a));
        gtk_button_set_child(GTK_BUTTON(b), v);
        gtk_grid_attach(GTK_GRID(g), b, i % 3, i / 3, 1, 1);
        i++;
        g_object_set_data_full(G_OBJECT(b), "app", g_object_ref(a), g_object_unref);
        g_signal_connect_swapped(b, "clicked", G_CALLBACK(launch), a);
    }
    g_list_free_full(all, g_object_unref);
}
static void refresh_recent_tasks(void) {
    if (!recent_tasks)
        return;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(recent_tasks)))
        gtk_flow_box_remove(GTK_FLOW_BOX(recent_tasks), child);
    for (GList *l = tasks; l; l = l->next) {
        Task *t = l->data;
        GtkWidget *r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_widget_set_size_request(r, 190, 56);
        GtkWidget *b = gtk_button_new();
        gtk_box_append(GTK_BOX(r), b);
        g_signal_connect_swapped(b, "clicked", G_CALLBACK(activate), t);
        GtkWidget *name = gtk_label_new(t->title ? t->title : t->id);
        gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
        gtk_button_set_child(GTK_BUTTON(b), name);
        gtk_widget_set_hexpand(b, TRUE);
        GtkWidget *close = gtk_button_new_with_label("×");
        gtk_widget_set_size_request(close, 48, -1);
        gtk_box_append(GTK_BOX(r), close);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(close_one), t);
        gtk_flow_box_insert(GTK_FLOW_BOX(recent_tasks), r, -1);
    }
}
static void show(enum Mode m) {
    if (!ready)
        return;
    if (m == NONE && !tasks)
        m = APPS;
    if (timer) {
        g_source_remove(timer);
        timer = 0;
    }
    if (m != APPS)
        cancel_focus();
    if (clock_timer) {
        g_source_remove(clock_timer);
        clock_timer = 0;
    }
    sliders_flush();
    clock_label = current_icon = current_title = notification_list = recent_tasks = NULL;
    mode = m;
    Task *t = tasks ? tasks->data : NULL;
    if (debug)
        g_message("panel=%d app=%s", m, t && t->id ? t->id : "-");
    gtk_window_set_child(win, NULL);
    if (m == NONE) {
        // A completely empty GTK window may never attach the first Wayland buffer.
        GtkWidget *edge = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_size_request(edge, -1, TOP_H);
        gtk_widget_set_valign(edge, GTK_ALIGN_START);
        gtk_widget_add_css_class(edge, "edge");
        gtk_window_set_child(win, edge);
    }
    box = NULL;
    if (m != NONE) {
        GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        gtk_widget_add_css_class(panel, "panel");
        gtk_window_set_child(win, panel);
        gtk_widget_set_valign(panel, m == TOOLBAR ? GTK_ALIGN_START : GTK_ALIGN_FILL);
        GtkWidget *r = row(panel);
        button(r, "返回", G_CALLBACK(hide), NULL);
        current_icon = gtk_image_new();
        gtk_image_set_pixel_size(GTK_IMAGE(current_icon), 28);
        gtk_box_append(GTK_BOX(r), current_icon);
        current_title = label(r, "");
        update_header(t);
        clock_label = label(r, "");
        refresh_clock(NULL);
        if (m != CONTROL)
            wifi_watch(button(r, "Wi-Fi ?", G_CALLBACK(spawn), "thinksmart-settings --wifi"));
        button(r, "键盘", G_CALLBACK(spawn), "thinksmart-keyboard");
        button(r, "应用", G_CALLBACK(apps), NULL);
        button(r, "更多", G_CALLBACK(controls), NULL);
        if (m == TOOLBAR)
            timer = g_timeout_add_seconds(5, timeout, NULL);
        else {
            GtkWidget *sc = gtk_scrolled_window_new();
            gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
            gtk_widget_set_vexpand(sc, TRUE);
            gtk_box_append(GTK_BOX(panel), sc);
            box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), box);
            if (m == APPS)
                list_apps();
            else {
                GtkWidget *quick = row(box);
                gtk_box_set_homogeneous(GTK_BOX(quick), TRUE);
                wifi_watch(button(quick, "Wi-Fi ?", G_CALLBACK(spawn), "thinksmart-settings --wifi"));
                button(quick, "设置", G_CALLBACK(spawn), "thinksmart-settings");
                GtkWidget *rotate = gtk_button_new_with_label(modes[rotation_get()]);
                gtk_box_append(GTK_BOX(quick), rotate);
                g_signal_connect(rotate, "clicked", G_CALLBACK(cycle_rotation), NULL);
                sliders(box);
                notification_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
                gtk_box_append(GTK_BOX(box), notification_list);
                notifications_panel(notification_list);
            }
        }
    }
    region();
}
void tasks_changed(void) {
    if (!ready)
        return;
    if (requested) {
        if (!g_list_find(tasks, requested))
            cancel_focus();
        else if (requested->active) {
            hide();
            return;
        }
    }
    if (launch_timer && tasks && ((Task *)tasks->data)->active) {
        g_source_remove(launch_timer);
        launch_timer = 0;
        hide();
    } else if (!tasks)
        apps();
    else if (mode == CONTROL || mode == TOOLBAR) {
        update_header(tasks->data);
    } else if (mode == APPS) {
        update_header(tasks->data);
        refresh_recent_tasks();
        if (debug) {
            Task *active = tasks->data;
            g_message("panel=%d app=%s", mode, active->id ? active->id : "-");
        }
    }
}
static gboolean supports_navigation(const char *id) {
    if (!id || !g_application_id_is_valid(id) || !g_dbus_is_name(id))
        return FALSE;
    if (g_str_equal(id, "org.thinksmart.Settings"))
        return TRUE;
    g_autofree char *desktop = g_strconcat(id, ".desktop", NULL);
    g_autoptr(GDesktopAppInfo) info = g_desktop_app_info_new(desktop);
    return info && !g_desktop_app_info_get_is_hidden(info) &&
           g_desktop_app_info_get_boolean(info, "X-ThinkSmart-Navigation");
}
static void navigation_result(GObject *source, GAsyncResult *result, gpointer data) {
    g_autoptr(GVariant) answer = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, NULL);
    const char *status = NULL;
    if (answer)
        g_variant_get(answer, "(&s)", &status);
    Task *current = tasks ? tasks->data : NULL;
    if (mode == NONE && current && current->active && current->handle == data && g_strcmp0(status, "handled"))
        apps();
}
static void back(void) {
    if (mode != NONE) {
        hide();
        return;
    }
    int status;
    if (g_spawn_command_line_sync("thinksmart-keyboard hide", NULL, NULL, &status, NULL) && status == 0)
        return;
    Task *t = tasks ? tasks->data : NULL;
    if (t && t->active && supports_navigation(t->id)) {
        GApplication *app = g_application_get_default();
        g_dbus_connection_call(g_application_get_dbus_connection(app), t->id, "/org/thinksmart/Navigation",
                               "org.thinksmart.Navigation", "Back", NULL, G_VARIANT_TYPE("(s)"),
                               G_DBUS_CALL_FLAGS_NO_AUTO_START, 300, NULL, navigation_result, t->handle);
        return;
    }
    if (t && t->active && (!g_strcmp0(t->id, "firefox") || !g_strcmp0(t->id, "firefox-esr") ||
                           !g_strcmp0(t->id, "chromium") || !g_strcmp0(t->id, "chromium-browser")) &&
        g_spawn_command_line_async("wtype -M alt -k Left -m alt", NULL))
        return;
    apps();
}
static void begin(GtkGestureDrag *d, double x, double y, gpointer p) {
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(win));
    origin = surface ? gesture_origin(x, y, gdk_surface_get_width(surface), gdk_surface_get_height(surface), mode)
                     : NONE;
    if (!origin)
        gtk_gesture_set_state(GTK_GESTURE(d), GTK_EVENT_SEQUENCE_DENIED);
}
static void cancel(GtkGesture *g, GdkEventSequence *s, gpointer p) { origin = NONE; }
static void end(GtkGestureDrag *d, double x, double y, gpointer p) {
    // GTK also ends a one-finger drag when another touch joins it.
    GdkEvent *event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(d));
    if (!event || (gdk_event_get_event_type(event) != GDK_TOUCH_END &&
                   gdk_event_get_event_type(event) != GDK_BUTTON_RELEASE)) {
        origin = NONE;
        return;
    }
    enum Mode a = swipe(origin, x, y);
    if (origin == HANDLE && y >= 100 && y > fabs(x) * 1.5)
        a = CONTROL;
    origin = NONE;
    if (debug)
        g_message("gesture=%d", a);
    if (a == BACK) {
        back();
    } else if (a == DISMISS)
        hide();
    else if (a)
        show(a);
}
static GtkApplication *application;
static gboolean stop(void *p) {
    g_application_quit(G_APPLICATION(application));
    return G_SOURCE_REMOVE;
}
// Reapply edge input after the first real layer configure, outside the layout callback.
static gboolean first_layout(gpointer data) {
    if (mode == NONE)
        show(NONE);
    return G_SOURCE_REMOVE;
}
static void resized(GdkSurface *surface, int width, int height, gpointer data) {
    static gboolean initialized;
    if (width < LEFT_W + RIGHT_W || height < TOP_H + BOTTOM_H)
        return;
    region();
    if (!initialized) {
        initialized = TRUE;
        g_idle_add(first_layout, NULL);
    }
}
static void start(GtkApplication *a, gpointer p) {
    if (win) {
        apps();
        return;
    }
    if (!gtk_layer_is_supported())
        g_error("Layer shell unavailable");
    win = GTK_WINDOW(gtk_application_window_new(a));
    gtk_layer_init_for_window(win);
    gtk_layer_set_namespace(win, "thinksmart-shell");
    gtk_layer_set_layer(win, GTK_LAYER_SHELL_LAYER_OVERLAY);
    gtk_layer_set_keyboard_mode(win, GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
    gtk_layer_set_exclusive_zone(win, -1);
    for (int i = 0; i < 4; i++)
        gtk_layer_set_anchor(win, i, TRUE);
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(
        css, ".edge{background:rgba(0,0,0,0.005);}window{background:transparent;color:#f1f5ff;font-size:22px;"
             "}.panel{background:#101c30;padding:"
             "16px;}button{background:#233954;color:white;border:none;border-radius:16px;min-height:48px;"
             "padding:6px 16px;}button:active{background:#146e83;}");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), 800);
    g_object_unref(css);
    GtkGesture *g = gtk_gesture_drag_new();
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(g), GTK_PHASE_CAPTURE);
    g_signal_connect(g, "drag-begin", G_CALLBACK(begin), NULL);
    g_signal_connect(g, "drag-end", G_CALLBACK(end), NULL);
    g_signal_connect(g, "cancel", G_CALLBACK(cancel), NULL);
    gtk_widget_add_controller(GTK_WIDGET(win), GTK_EVENT_CONTROLLER(g));
    rotation_init();
    tasks_init();
    notifications_init(g_application_get_dbus_connection(G_APPLICATION(a)));
    gtk_window_present(win);
    g_signal_connect(gtk_native_get_surface(GTK_NATIVE(win)), "layout", G_CALLBACK(resized), NULL);
    ready = TRUE;
    show(tasks ? NONE : APPS);
    g_unix_signal_add(SIGTERM, stop, NULL);
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        g_print("thinksmart-shell [show-apps|--diagnostics]");
        return 0;
    }
    debug = argc == 2 && !strcmp(argv[1], "--diagnostics");
    application = gtk_application_new("org.thinksmart.Shell", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(application, "activate", G_CALLBACK(start), NULL);
    int rc = g_application_run(G_APPLICATION(application), 1, argv);
    g_object_unref(application);
    return rc;
}

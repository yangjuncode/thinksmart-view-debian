// SPDX-License-Identifier: GPL-3.0-or-later
#include "tasks.h"
#include <gdk/wayland/gdkwayland.h>
typedef struct zwlr_foreign_toplevel_manager_v1 Manager;
GList *tasks;
static Manager *manager;
static struct wl_seat *seat;
static void title(void *p, Handle *h, const char *s) {
    Task *t = p;
    t->dirty |= g_set_str(&t->title, s);
}
static void app(void *p, Handle *h, const char *s) {
    Task *t = p;
    t->dirty |= g_set_str(&t->id, s);
}
static void enter(void *p, Handle *h, struct wl_output *o) { ((Task *)p)->outputs++; }
static void leave(void *p, Handle *h, struct wl_output *o) {
    Task *t = p;
    if (t->outputs)
        t->outputs--;
}
static void state(void *p, Handle *h, struct wl_array *a) {
    Task *t = p;
    uint32_t *v;
    gboolean active = FALSE;
    wl_array_for_each(v, a) if (*v == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) active = TRUE;
    t->dirty |= active != t->active;
    t->active = active;
}
static void done(void *p, Handle *h) {
    Task *t = p;
    if (!t->dirty)
        return;
    t->dirty = FALSE;
    if (t->active)
        tasks = g_list_prepend(g_list_remove(tasks, t), t);
    tasks_changed();
}
static void parent(void *p, Handle *h, Handle *q) { ((Task *)p)->parent = q; }
static void closed(void *p, Handle *h) {
    Task *t = p;
    tasks = g_list_remove(tasks, t);
    for (GList *l = tasks; l; l = l->next) {
        Task *u = l->data;
        if (u->parent == h)
            u->parent = NULL;
    }
    tasks_changed();
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    g_free(t->title);
    g_free(t->id);
    g_free(t);
}
static const struct zwlr_foreign_toplevel_handle_v1_listener listener = {title, app,  enter,  leave,
                                                                         state, done, closed, parent};
static void opened(void *p, Manager *m, Handle *h) {
    Task *t = g_new0(Task, 1);
    t->handle = h;
    t->dirty = TRUE;
    tasks = g_list_append(tasks, t);
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &listener, t);
}
static void finished(void *p, Manager *m) { g_error("Window manager disconnected"); }
static const struct zwlr_foreign_toplevel_manager_v1_listener events = {opened, finished};
static void bind_global(void *p, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
    if (!strcmp(i, zwlr_foreign_toplevel_manager_v1_interface.name)) {
        manager = wl_registry_bind(r, n, &zwlr_foreign_toplevel_manager_v1_interface, MIN(v, 3u));
        zwlr_foreign_toplevel_manager_v1_add_listener(manager, &events, NULL);
    }
}
static void removed(void *p, struct wl_registry *r, uint32_t n) {}
void tasks_init(void) {
    GdkDisplay *d = gdk_display_get_default();
    seat = gdk_wayland_seat_get_wl_seat(gdk_display_get_default_seat(d));
    struct wl_display *w = gdk_wayland_display_get_wl_display(d);
    struct wl_registry *r = wl_display_get_registry(w);
    static const struct wl_registry_listener reg = {bind_global, removed};
    wl_registry_add_listener(r, &reg, NULL);
    wl_display_roundtrip(w);
    wl_display_roundtrip(w);
    if (!manager || !seat)
        g_error("Missing task protocol or seat");
}
void focus_task(Task *t) {
    zwlr_foreign_toplevel_handle_v1_unset_minimized(t->handle);
    zwlr_foreign_toplevel_handle_v1_activate(t->handle, seat);
}

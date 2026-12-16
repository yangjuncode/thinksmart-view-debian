// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "wlr-foreign-toplevel-management-unstable-v1.h"
#include <gtk/gtk.h>
typedef struct zwlr_foreign_toplevel_handle_v1 Handle;
typedef struct {
    Handle *handle, *parent;
    char *title, *id;
    gboolean active, dirty;
    unsigned outputs;
} Task;
extern GList *tasks;
void tasks_init(void);
void tasks_changed(void);
void focus_task(Task *t);

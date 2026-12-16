// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gtk/gtk.h>
void sliders(GtkWidget *box);
void sliders_flush(void);
void notifications_init(GDBusConnection *bus);
void notifications_panel(GtkWidget *box);
void notification_changed(const char *summary);
void wifi_watch(GtkWidget *button);

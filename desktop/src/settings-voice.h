// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gtk/gtk.h>
GtkWidget *build_voice_page(void);
gboolean voice_import_file(GtkWidget *page, GFile *file);

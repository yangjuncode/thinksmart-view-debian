// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <gtk/gtk.h>
char *settings_translate(const char *msgid);
void settings_i18n_set_locale_dir(const char *dir);
void settings_i18n_set_zh(bool enabled);
bool settings_i18n_is_zh(void);
#ifdef _
#undef _
#endif
#define _(s) settings_translate(s)
GtkWidget *build_voice_page(void);
gboolean voice_import_file(GtkWidget *page, GFile *file);

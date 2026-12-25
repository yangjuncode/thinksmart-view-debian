// SPDX-License-Identifier: GPL-3.0-or-later
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gio/gio.h>
#include <glib.h>
#include <glib/gi18n.h>
#include <gtk/gtk.h>

#include "settings-voice.h"

typedef struct {
    char *locale_dir;
    gchar *data;
    gsize size;
    guint32 nstrings;
    guint32 orig_offset;
    guint32 trans_offset;
    bool swapped;
    bool loaded;
    bool active_zh;
} MoCatalog;

static MoCatalog mo_catalog;

static guint32 mo_u32(const guint8 *buf, gsize off, bool swapped)
{
    guint32 v;
    memcpy(&v, buf + off, sizeof(v));
    return swapped ? GUINT32_SWAP_LE_BE(v) : v;
}

static void mo_catalog_load(void)
{
    if (mo_catalog.loaded)
        return;
    mo_catalog.loaded = true;
    const char *dir = mo_catalog.locale_dir ? mo_catalog.locale_dir : "/usr/local/share/locale";
    g_autofree char *path = g_build_filename(dir, "zh_CN", "LC_MESSAGES", "thinksmart-settings.mo", NULL);
    gchar *data = NULL;
    gsize size = 0;
    if (!g_file_get_contents(path, &data, &size, NULL) || !data || size < 28) {
        g_free(data);
        return;
    }
    const guint8 *buf = (const guint8 *)data;
    guint32 magic;
    memcpy(&magic, buf, sizeof(magic));
    bool swapped = false;
    if (magic == 0x950412deU)
        swapped = false;
    else if (magic == 0xde120495U)
        swapped = true;
    else {
        g_free(data);
        return;
    }
    guint32 nstrings = mo_u32(buf, 8, swapped);
    guint32 orig_off = mo_u32(buf, 12, swapped);
    guint32 trans_off = mo_u32(buf, 16, swapped);
    if (orig_off > size || trans_off > size ||
        nstrings > (size - orig_off) / 8 || nstrings > (size - trans_off) / 8) {
        g_free(data);
        return;
    }
    mo_catalog.data = data;
    mo_catalog.size = size;
    mo_catalog.nstrings = nstrings;
    mo_catalog.orig_offset = orig_off;
    mo_catalog.trans_offset = trans_off;
    mo_catalog.swapped = swapped;
}

void settings_i18n_set_locale_dir(const char *dir)
{
    g_free(mo_catalog.locale_dir);
    mo_catalog.locale_dir = g_strdup(dir && *dir ? dir : "/usr/local/share/locale");
    g_clear_pointer(&mo_catalog.data, g_free);
    mo_catalog.size = 0;
    mo_catalog.loaded = false;
}

void settings_i18n_set_zh(bool enabled)
{
    mo_catalog.active_zh = enabled;
}

bool settings_i18n_is_zh(void)
{
    return mo_catalog.active_zh;
}

char *settings_translate(const char *msgid)
{
    if (!msgid || !*msgid || !mo_catalog.active_zh)
        return (char *)msgid;
    mo_catalog_load();
    if (mo_catalog.data) {
        const guint8 *buf = (const guint8 *)mo_catalog.data;
        guint32 lo = 0, hi = mo_catalog.nstrings;
        while (lo < hi) {
            guint32 mid = lo + (hi - lo) / 2;
            guint32 olen = mo_u32(buf, mo_catalog.orig_offset + (gsize)mid * 8, mo_catalog.swapped);
            guint32 ooff = mo_u32(buf, mo_catalog.orig_offset + (gsize)mid * 8 + 4, mo_catalog.swapped);
            if (ooff >= mo_catalog.size || olen >= mo_catalog.size - ooff || buf[ooff + olen] != '\0')
                break;
            int cmp = strcmp(msgid, (const char *)(buf + ooff));
            if (cmp == 0) {
                guint32 tlen = mo_u32(buf, mo_catalog.trans_offset + (gsize)mid * 8, mo_catalog.swapped);
                guint32 toff = mo_u32(buf, mo_catalog.trans_offset + (gsize)mid * 8 + 4, mo_catalog.swapped);
                if (toff < mo_catalog.size && tlen < mo_catalog.size - toff &&
                    buf[toff + tlen] == '\0' && tlen > 0)
                    return (char *)(buf + toff);
                return (char *)msgid;
            }
            if (cmp < 0)
                hi = mid;
            else
                lo = mid + 1;
        }
        return (char *)msgid;
    }
    return dgettext("thinksmart-settings", msgid);
}

#define WAKE_NAME "org.thinksmart.Wake1"
#define WAKE_PATH "/org/thinksmart/Wake1"
#define WAKE_IFACE "org.thinksmart.Wake1"
#define WAKE_TIMEOUT 5000

typedef struct {
    char *key;
    char type;
    double base;
    GtkSpinButton *spin;
    GtkWidget *row_widget;
} AdvRow;

typedef struct {
    char *id;
    char *label;
    char *tokens;
} KwItem;

typedef struct KwDialog KwDialog;

typedef struct {
    char *id;
    char *name;
    char **keywords;
    guint32 samples;
} Member;

typedef struct {
    int refs;
    GWeakRef page;
    GtkSwitch *enabled;
    GtkSwitch *sound;
    GtkSwitch *debug;
    GtkDropDown *keyword;
    GtkButton *manage_keywords;
    KwDialog *kw_dialog;
    GtkSpinButton *sherpa_threshold;
    GtkSpinButton *sherpa_score;
    GtkSwitch *speaker;
    GtkSwitch *guest;
    GtkSwitch *preload;
    GtkLabel *state;
    GtkLabel *gate;
    GtkLabel *note;
    GtkLabel *message;
    GtkLabel *wake_badge;
    GtkLabel *speaker_badge;
    GtkExpander *expander;
    GtkBox *advanced;
    GtkDropDown *member;
    GtkEntry *member_name;
    GtkEntry *member_id;
    GtkSpinButton *samples;
    GtkLabel *enroll_note;
    GtkButton *enroll_start;
    GtkButton *enroll_again;
    GtkButton *enroll_save;
    GtkButton *enroll_cancel;
    GtkButton *member_delete;
    GPtrArray *members;
    guint enroll_sub;
    guint accepted;
    guint required;
    bool enrolling;
    bool enroll_started;
    bool enroll_busy;
    bool members_listed;
    char *enroll_reason;
    GtkButton *restore;
    GPtrArray *rows;
    GCancellable *cancel;
    guint watcher;
    guint status_sub;
    guint config_sub;
    guint candidate_sub;
    guint detected_sub;
    guint wake_badge_timer;
    guint apply_timer;
    guint gen;
    char *owner;
    char *last_error;
    GDBusConnection *bus;
    GVariant *current;
    GVariant *defaults;
    GVariant *params;
    char **keywords;
    char **label_keys;
    char **label_values;
    bool loaded;
    bool enabled_on;
    bool speaker_ok;
    bool reenroll_required;
    bool calibrated;
    bool listening;
    bool busy;
    bool apply_pending;
    bool syncing;
    bool dirty;
    uint64_t speakers;
} Voice;

typedef struct {
    Voice *voice;
    guint gen;
    int stage;
} Read;

static void voice_unref(Voice *voice);
static void sensitivity(Voice *voice);
static void refresh_state(Voice *voice);
static void read_all(Voice *voice);
static void kw_dialog_open(Voice *voice);
static void kw_dialog_close(Voice *voice);
static void members_request(Voice *voice);
static Member *selected_member(Voice *voice);
static bool keyword_templated(Voice *voice, const Member *member, const char *keyword);
static guint template_count(Voice *voice, const char *keyword);
static const char *applied_keyword(Voice *voice);
static const char *chosen_keyword(Voice *voice);
static void members_refresh(Voice *voice);
static void refresh_enroll(Voice *voice);
static void finish_enroll_session(Voice *voice);
static void enroll_cancel_if_needed(Voice *voice);
static void delete_result(GObject *source, GAsyncResult *result, gpointer data);
static void delete_done(GObject *source, GAsyncResult *result, gpointer data);
static void on_appeared(GDBusConnection *bus, const char *name, const char *owner, gpointer data);
static void on_vanished(GDBusConnection *bus, const char *name, gpointer data);
static void voice_mapped(GtkWidget *widget, gpointer data);
static void voice_unmapped(GtkWidget *widget, gpointer data);
static void clear_apply_timer(Voice *voice);
static void send_apply(Voice *voice);
static void schedule_apply(Voice *voice, guint delay_ms);
static void spin_changed(GtkSpinButton *spin, gpointer data);

static Voice *voice_ref(Voice *voice)
{
    voice->refs++;
    return voice;
}

static void row_free(gpointer data)
{
    AdvRow *row = data;
    g_free(row->key);
    g_free(row);
}

static void voice_free(gpointer data)
{
    voice_unref(data);
}

static void voice_unref(Voice *voice)
{
    if (--voice->refs > 0)
        return;
    clear_apply_timer(voice);
    if (voice->watcher) {
        g_bus_unwatch_name(voice->watcher);
        voice->watcher = 0;
    }
    if (voice->bus) {
        if (voice->status_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->status_sub);
        if (voice->config_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->config_sub);
        if (voice->candidate_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->candidate_sub);
        if (voice->detected_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->detected_sub);
        if (voice->enroll_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->enroll_sub);
    }
    if (voice->cancel)
        g_cancellable_cancel(voice->cancel);
    g_clear_object(&voice->cancel);
    g_clear_object(&voice->bus);
    g_clear_pointer(&voice->current, g_variant_unref);
    g_clear_pointer(&voice->defaults, g_variant_unref);
    g_clear_pointer(&voice->params, g_variant_unref);
    g_clear_pointer(&voice->keywords, g_strfreev);
    g_clear_pointer(&voice->label_keys, g_strfreev);
    g_clear_pointer(&voice->label_values, g_strfreev);
    if (voice->rows)
        g_ptr_array_unref(voice->rows);
    if (voice->members)
        g_ptr_array_unref(voice->members);
    g_free(voice->enroll_reason);
    g_free(voice->owner);
    g_free(voice->last_error);
    g_weak_ref_clear(&voice->page);
    g_free(voice);
}

static GtkWidget *voice_label(const char *text, bool heading)
{
    GtkWidget *label = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(label), true);
    if (heading) {
        PangoAttrList *attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        pango_attr_list_insert(attrs, pango_attr_scale_new(1.15));
        gtk_label_set_attributes(GTK_LABEL(label), attrs);
        pango_attr_list_unref(attrs);
    }
    return label;
}

static GtkWidget *voice_row(const char *text, GtkWidget *control)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    GtkWidget *label = voice_label(text, false);
    gtk_widget_set_hexpand(label, true);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), label);
    gtk_box_append(GTK_BOX(box), control);
    return box;
}

static bool lookup_bool(GVariant *dict, const char *key, bool fallback)
{
    gboolean value = fallback;
    if (dict && g_variant_lookup(dict, key, "b", &value))
        return value;
    return fallback;
}

static const char *lookup_text(GVariant *dict, const char *key)
{
    const char *value = NULL;
    if (dict && g_variant_lookup(dict, key, "&s", &value) && value)
        return value;
    return "";
}

static double lookup_number(GVariant *dict, const char *key, char type)
{
    if (!dict)
        return 0;
    if (type == 'x') {
        int64_t value = 0;
        g_variant_lookup(dict, key, "x", &value);
        return (double)value;
    }
    double value = 0;
    g_variant_lookup(dict, key, "d", &value);
    return value;
}

static double range_of(Voice *voice, const char *key, const char *what, double fallback)
{
    GVariant *entry = voice->params ? g_variant_lookup_value(voice->params, key, G_VARIANT_TYPE_VARDICT) : NULL;
    double value = fallback;
    if (!entry)
        return fallback;
    if (!g_variant_lookup(entry, what, "d", &value))
        value = fallback;
    g_variant_unref(entry);
    return value;
}

static void message(Voice *voice, const char *text, bool error)
{
    gtk_label_set_text(voice->message, text && *text ? text : "");
    if (error)
        gtk_widget_add_css_class(GTK_WIDGET(voice->message), "error");
    else
        gtk_widget_remove_css_class(GTK_WIDGET(voice->message), "error");
}

static void badge_set(GtkLabel *label, const char *text, const char *style_class)
{
    if (!label)
        return;
    gtk_widget_remove_css_class(GTK_WIDGET(label), "wake-badge-ok");
    gtk_widget_remove_css_class(GTK_WIDGET(label), "wake-badge-warn");
    gtk_widget_remove_css_class(GTK_WIDGET(label), "wake-badge-pending");
    if (text && *text) {
        gtk_label_set_text(label, text);
        if (style_class)
            gtk_widget_add_css_class(GTK_WIDGET(label), style_class);
        gtk_widget_set_visible(GTK_WIDGET(label), TRUE);
    } else {
        gtk_label_set_text(label, "");
        gtk_widget_set_visible(GTK_WIDGET(label), FALSE);
    }
}

static void clear_wake_badge_timer(Voice *voice)
{
    if (voice->wake_badge_timer) {
        g_source_remove(voice->wake_badge_timer);
        voice->wake_badge_timer = 0;
    }
}

static gboolean on_wake_badge_timeout(gpointer data)
{
    Voice *voice = data;
    GObject *page = g_weak_ref_get(&voice->page);
    voice->wake_badge_timer = 0;
    if (page) {
        badge_set(voice->wake_badge, "", NULL);
        badge_set(voice->speaker_badge, "", NULL);
        g_object_unref(page);
    }
    return G_SOURCE_REMOVE;
}

static bool speaker_configured(Voice *voice)
{
    return voice->loaded && voice->speaker_ok &&
           !strcmp(lookup_text(voice->current, "speaker_mode"), "on") &&
           voice->speakers > 0;
}

static void refresh_state(Voice *voice)
{
    char *text;
    if (!voice->loaded) {
        text = g_strdup(_("Service not running"));
    } else {
        text = g_strdup_printf("%s · %s", voice->enabled_on ? _("On") : _("Off"),
                               voice->listening ? _("Listening now") : _("Not listening"));
    }
    if (voice->loaded && voice->last_error && *voice->last_error) {
        char *detail = g_strdup_printf("%s\n%s", text, voice->last_error);
        g_free(text);
        text = detail;
    }
    gtk_label_set_text(voice->state, text);
    g_free(text);
    if (!voice->loaded)
        gtk_label_set_text(voice->note, _("The wake word service is not running, so nothing can be changed."));
    else if (voice->reenroll_required)
        gtk_label_set_text(voice->note,
            _("Incompatible voiceprints were set aside. Enroll family voices again."));
    else if (lookup_bool(voice->current, "reject_unknown_wake", FALSE) && voice->speakers == 0)
        gtk_label_set_text(voice->note,
            _("Only enrolled family members can wake it. Allow guests first or enroll a family member."));
    else if (!voice->calibrated)
        gtk_label_set_text(voice->note,
            _("The installed model has no calibrated speaker boundaries, so family voiceprints are unavailable."));
    else if (!voice->speaker_ok)
        gtk_label_set_text(voice->note, _("The voiceprint model or database is unavailable."));
    else if (voice->speakers == 0)
        gtk_label_set_text(voice->note, _("No voiceprint is enrolled yet. Enroll one on the device first."));
    else
        gtk_label_set_text(voice->note, "");
    gtk_label_set_text(voice->gate, _("Only the energy gate is in use: no separate speech detector is installed."));
    if (!voice->loaded || !voice->enabled_on)
        badge_set(voice->wake_badge, "", NULL);
    if (!voice->loaded || !voice->enabled_on || !speaker_configured(voice))
        badge_set(voice->speaker_badge, "", NULL);
}

static void set_last_error(Voice *voice, const char *text)
{
    g_free(voice->last_error);
    voice->last_error = g_strdup(text ? text : "");
}

static void sensitivity(Voice *voice)
{
    bool ready = voice->loaded && !voice->busy;
    bool on = ready && gtk_switch_get_active(voice->speaker);
    gtk_widget_set_sensitive(GTK_WIDGET(voice->enabled), ready);
    gtk_widget_set_sensitive(GTK_WIDGET(voice->sound), ready);
    gtk_widget_set_sensitive(GTK_WIDGET(voice->debug), ready);
    gtk_widget_set_sensitive(GTK_WIDGET(voice->keyword), ready && !voice->enroll_started);
    if (voice->manage_keywords)
        gtk_widget_set_sensitive(GTK_WIDGET(voice->manage_keywords), ready && !voice->enroll_started && !voice->enroll_busy);
    if (voice->sherpa_threshold)
        gtk_widget_set_sensitive(GTK_WIDGET(voice->sherpa_threshold), ready);
    if (voice->sherpa_score)
        gtk_widget_set_sensitive(GTK_WIDGET(voice->sherpa_score), ready);
    gtk_widget_set_sensitive(GTK_WIDGET(voice->speaker), ready && (voice->speaker_ok || on));
    gtk_widget_set_sensitive(GTK_WIDGET(voice->preload), ready && (voice->speaker_ok || gtk_switch_get_active(voice->preload)));
    gtk_widget_set_sensitive(GTK_WIDGET(voice->guest),
                             on && voice->speaker_ok && (lookup_bool(voice->current, "reject_unknown_wake", FALSE) ||
                                                         template_count(voice, chosen_keyword(voice)) > 0));
    gtk_widget_set_sensitive(GTK_WIDGET(voice->expander), ready);
    gtk_widget_set_sensitive(GTK_WIDGET(voice->restore), ready && !voice->enroll_started);
    for (guint i = 0; voice->rows && i < voice->rows->len; i++) {
        AdvRow *row = g_ptr_array_index(voice->rows, i);
        gtk_widget_set_sensitive(GTK_WIDGET(row->spin), ready);
    }
    if (voice->member) {
        bool can_enroll = ready && voice->members_listed && voice->listening && voice->speaker_ok &&
                          !voice->enroll_busy;
        bool ready_to_save = voice->enroll_started && voice->required > 0 && voice->accepted >= voice->required &&
                             !voice->enroll_busy;
        gtk_widget_set_sensitive(GTK_WIDGET(voice->member), ready && voice->members_listed && !voice->enroll_started);
        bool creating = can_enroll && !voice->enroll_started && !selected_member(voice);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->member_name), creating);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->member_id), creating);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->samples), can_enroll && !voice->enroll_started);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->enroll_start), can_enroll && !voice->enroll_started);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->enroll_again),
                                 can_enroll && !voice->enroll_started &&
                                     keyword_templated(voice, selected_member(voice), chosen_keyword(voice)));
        gtk_widget_set_sensitive(GTK_WIDGET(voice->enroll_cancel), can_enroll && voice->enroll_started);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->enroll_save), ready_to_save);
        gtk_widget_set_sensitive(GTK_WIDGET(voice->member_delete),
                                 ready && voice->members_listed && selected_member(voice) != NULL &&
                                     !voice->enroll_started);
    }
}

static void clear_widgets(Voice *voice)
{
    GtkWidget *child;
    g_clear_pointer(&voice->current, g_variant_unref);
    g_clear_pointer(&voice->defaults, g_variant_unref);
    g_clear_pointer(&voice->params, g_variant_unref);
    g_clear_pointer(&voice->keywords, g_strfreev);
    g_clear_pointer(&voice->label_keys, g_strfreev);
    g_clear_pointer(&voice->label_values, g_strfreev);
    if (voice->members)
        g_ptr_array_set_size(voice->members, 0);
    if (voice->rows)
        g_ptr_array_set_size(voice->rows, 0);
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(voice->advanced))))
        gtk_box_remove(voice->advanced, child);
    if (voice->member) {
        gtk_drop_down_set_model(voice->member, NULL);
        gtk_editable_set_text(GTK_EDITABLE(voice->member_name), "");
        gtk_editable_set_text(GTK_EDITABLE(voice->member_id), "");
        gtk_editable_set_editable(GTK_EDITABLE(voice->member_name), TRUE);
        gtk_editable_set_editable(GTK_EDITABLE(voice->member_id), TRUE);
    }
    voice->enroll_busy = FALSE;
    voice->enroll_started = FALSE;
    voice->enrolling = FALSE;
    voice->accepted = 0;
    voice->required = 0;
    g_free(voice->enroll_reason);
    voice->enroll_reason = g_strdup("");
    if (voice->enroll_note)
        gtk_label_set_text(voice->enroll_note, "");
    voice->loaded = FALSE;
    voice->enabled_on = FALSE;
    voice->speaker_ok = FALSE;
    voice->reenroll_required = FALSE;
    voice->listening = FALSE;
    voice->speakers = 0;
    voice->busy = FALSE;
    voice->dirty = FALSE;
    voice->members_listed = FALSE;
    clear_apply_timer(voice);
    clear_wake_badge_timer(voice);
    badge_set(voice->wake_badge, "", NULL);
    badge_set(voice->speaker_badge, "", NULL);
    set_last_error(voice, "");
}

static void cancel_reads(Voice *voice)
{
    voice->gen++;
    if (voice->cancel)
        g_cancellable_cancel(voice->cancel);
    g_clear_object(&voice->cancel);
    voice->cancel = g_cancellable_new();
}

static void detach(Voice *voice)
{
    kw_dialog_close(voice);
    clear_apply_timer(voice);
    voice->dirty = FALSE;
    clear_wake_badge_timer(voice);
    enroll_cancel_if_needed(voice);
    cancel_reads(voice);
    if (voice->bus) {
        if (voice->status_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->status_sub);
        if (voice->config_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->config_sub);
        if (voice->candidate_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->candidate_sub);
        if (voice->detected_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->detected_sub);
        if (voice->enroll_sub)
            g_dbus_connection_signal_unsubscribe(voice->bus, voice->enroll_sub);
    }
    voice->status_sub = 0;
    voice->config_sub = 0;
    voice->candidate_sub = 0;
    voice->detected_sub = 0;
    voice->enroll_sub = 0;
    g_clear_object(&voice->bus);
    g_free(voice->owner);
    voice->owner = NULL;
    clear_widgets(voice);
    sensitivity(voice);
    refresh_state(voice);
}

static const char *parameter_label(const char *key)
{
    if (!strcmp(key, "confirm_ms"))
        return _("Confirmation window (ms)");
    if (!strcmp(key, "dedup_ms"))
        return _("Repeat suppression (ms)");
    if (!strcmp(key, "gate_threshold_dbfs"))
        return _("Energy gate level (dBFS)");
    if (!strcmp(key, "pre_roll_ms"))
        return _("Audio kept before speech (ms)");
    if (!strcmp(key, "hold_ms"))
        return _("Gate hold after speech (ms)");
    if (!strcmp(key, "speaker_threshold"))
        return _("Voice match threshold");
    if (!strcmp(key, "ambiguity_gap"))
        return _("Minimum gap between candidates");
    if (!strcmp(key, "min_keyword_ms"))
        return _("Shortest keyword (ms)");
    if (!strcmp(key, "max_keyword_ms"))
        return _("Longest keyword (ms)");
    if (!strcmp(key, "min_voiced_ms"))
        return _("Shortest voiced part (ms)");
    return key;
}

static bool shown_elsewhere(const char *key, const char *type)
{
    return !strcmp(key, "enabled") || !strcmp(key, "wake_sound") ||
           !strcmp(key, "debug_wake") || !strcmp(key, "keyword") || !strcmp(key, "vad_mode") ||
           !strcmp(key, "speaker_mode") || !strcmp(key, "reject_unknown_wake") ||
           !strcmp(key, "speaker_preload") || !strcmp(key, "sherpa_keywords_score") ||
           !strcmp(key, "sherpa_keywords_threshold") || !strcmp(type, "s") || !strcmp(type, "b");
}

static void populate_advanced(Voice *voice)
{
    GVariantIter iter;
    const char *name = NULL;
    GVariant *entry = NULL;
    GtkWidget *child;

    while ((child = gtk_widget_get_first_child(GTK_WIDGET(voice->advanced))))
        gtk_box_remove(voice->advanced, child);
    if (voice->rows)
        g_ptr_array_set_size(voice->rows, 0);
    if (!voice->params)
        return;
    g_variant_iter_init(&iter, voice->params);
    while (g_variant_iter_next(&iter, "{&s@a{sv}}", &name, &entry)) {
        const char *type = NULL;
        double min = 0, max = 0, step = 0;
        AdvRow *row;
        if (!g_variant_lookup(entry, "Type", "&s", &type) || !type) {
            g_variant_unref(entry);
            continue;
        }
        bool skip = shown_elsewhere(name, type);
        if (!skip) {
            g_variant_lookup(entry, "Min", "d", &min);
            g_variant_lookup(entry, "Max", "d", &max);
            g_variant_lookup(entry, "Step", "d", &step);
        }
        char kind = type[0];
        g_variant_unref(entry);
        if (skip || !(max > min) || (kind != 'x' && kind != 'd'))
            continue;
        if (!(step > 0))
            step = kind == 'x' ? 1 : 0.01;
        row = g_new0(AdvRow, 1);
        row->key = g_strdup(name);
        row->type = kind;
        row->base = lookup_number(voice->current, name, row->type);
        row->spin = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(min, max, step));
        gtk_spin_button_set_digits(row->spin, row->type == 'x' ? 0 : 2);
        gtk_spin_button_set_value(row->spin, row->base);
        g_signal_connect(row->spin, "value-changed", G_CALLBACK(spin_changed), voice);
        row->row_widget = voice_row(parameter_label(row->key), GTK_WIDGET(row->spin));
        gtk_box_append(voice->advanced, row->row_widget);
        g_ptr_array_add(voice->rows, row);
    }
}

static bool usable_label(const char *label)
{
    return label && *label && strncmp(label, "kw-", 3) != 0;
}

static const char *keyword_label(Voice *voice, const char *id)
{
    if (!id || !*id)
        return "";
    for (guint i = 0; voice->label_keys && voice->label_keys[i]; i++)
        if (!strcmp(voice->label_keys[i], id)) {
            const char *label = voice->label_values[i];
            if (usable_label(label))
                return label;
        }
    if (!strcmp(id, "xiaohong"))
        return "小红小红";
    return _("Wake word name unavailable");
}

static void populate_keywords(Voice *voice)
{
    GtkStringList *list = gtk_string_list_new(NULL);
    const char *want = lookup_text(voice->current, "keyword");
    guint selected = 0;
    guint count = 0;

    if (voice->keywords) {
        for (guint i = 0; voice->keywords[i]; i++) {
            gtk_string_list_append(list, keyword_label(voice, voice->keywords[i]));
            if (!strcmp(voice->keywords[i], want))
                selected = i;
            count++;
        }
    }
    gtk_drop_down_set_model(voice->keyword, G_LIST_MODEL(list));
    g_object_unref(list);
    if (count)
        gtk_drop_down_set_selected(voice->keyword, selected);
}

static void snapshot(Voice *voice)
{
    bool reject;
    double s_thresh_step = range_of(voice, "sherpa_keywords_threshold", "Step", 0.01);
    double s_score_step = range_of(voice, "sherpa_keywords_score", "Step", 0.1);
    voice->syncing = TRUE;
    gtk_switch_set_active(voice->enabled, lookup_bool(voice->current, "enabled", FALSE));
    gtk_switch_set_active(voice->sound, lookup_bool(voice->current, "wake_sound", FALSE));
    gtk_switch_set_active(voice->debug, lookup_bool(voice->current, "debug_wake", FALSE));
    populate_keywords(voice);
    if (voice->sherpa_threshold) {
        double val = lookup_number(voice->current, "sherpa_keywords_threshold", 'd');
        if (!(val > 0.0))
            val = 0.20;
        gtk_spin_button_set_increments(voice->sherpa_threshold, s_thresh_step, 10 * s_thresh_step);
        gtk_spin_button_set_range(voice->sherpa_threshold,
                                 range_of(voice, "sherpa_keywords_threshold", "Min", 0.05),
                                 range_of(voice, "sherpa_keywords_threshold", "Max", 0.99));
        gtk_spin_button_set_value(voice->sherpa_threshold, val);
    }
    if (voice->sherpa_score) {
        double val = lookup_number(voice->current, "sherpa_keywords_score", 'd');
        if (!(val > 0.0))
            val = 2.0;
        gtk_spin_button_set_increments(voice->sherpa_score, s_score_step, 5 * s_score_step);
        gtk_spin_button_set_range(voice->sherpa_score,
                                 range_of(voice, "sherpa_keywords_score", "Min", 0.1),
                                 range_of(voice, "sherpa_keywords_score", "Max", 5.0));
        gtk_spin_button_set_value(voice->sherpa_score, val);
    }
    reject = lookup_bool(voice->current, "reject_unknown_wake", FALSE);
    gtk_switch_set_active(voice->speaker, !strcmp(lookup_text(voice->current, "speaker_mode"), "on"));
    gtk_switch_set_active(voice->guest, !reject);
    gtk_switch_set_active(voice->preload, lookup_bool(voice->current, "speaker_preload", TRUE));
    populate_advanced(voice);
    voice->syncing = FALSE;
    sensitivity(voice);
    refresh_state(voice);
}

static void read_next(Read *op);

static void read_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    GVariant *dict = reply ? g_variant_get_child_value(reply, 0) : NULL;
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;

    if (reply)
        g_variant_unref(reply);
    if (!page) {
        if (dict)
            g_variant_unref(dict);
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_object_unref(page);
    if (!dict) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            message(voice, error ? error->message : _("Could not read the wake word service."), TRUE);
        g_clear_error(&error);
        clear_widgets(voice);
        sensitivity(voice);
        refresh_state(voice);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_clear_error(&error);
    if (op->stage == 0) {
        GVariant *defaults = NULL, *params = NULL, *words = NULL, *labels = NULL;
        g_variant_lookup(dict, "Defaults", "@a{sv}", &defaults);
        g_variant_lookup(dict, "Parameters", "@a{sa{sv}}", &params);
        g_variant_lookup(dict, "Keywords", "@as", &words);
        g_clear_pointer(&voice->defaults, g_variant_unref);
        g_clear_pointer(&voice->params, g_variant_unref);
        g_clear_pointer(&voice->keywords, g_strfreev);
        g_clear_pointer(&voice->label_keys, g_strfreev);
        g_clear_pointer(&voice->label_values, g_strfreev);
        voice->defaults = defaults;
        voice->params = params;
        if (words) {
            voice->keywords = g_variant_dup_strv(words, NULL);
            g_variant_unref(words);
        }
        if (g_variant_lookup(dict, "KeywordLabels", "@a{ss}", &labels)) {
            const gsize count = g_variant_n_children(labels);
            voice->label_keys = g_new0(char *, count + 1);
            voice->label_values = g_new0(char *, count + 1);
            for (gsize i = 0; i < count; i++) {
                const char *key = NULL, *value = NULL;
                g_variant_get_child(labels, i, "{&s&s}", &key, &value);
                voice->label_keys[i] = g_strdup(key);
                voice->label_values[i] = g_strdup(value ? value : "");
            }
            g_variant_unref(labels);
        }
        voice->calibrated = lookup_bool(dict, "Calibrated", TRUE);
        voice->speaker_ok = lookup_bool(dict, "SpeakerAvailable", FALSE);
        g_variant_unref(dict);
        op->stage = 1;
        read_next(op);
        return;
    }
    if (op->stage == 1) {
        g_clear_pointer(&voice->current, g_variant_unref);
        voice->current = dict;
        op->stage = 2;
        read_next(op);
        return;
    }
    voice->enabled_on = lookup_bool(dict, "Enabled", FALSE);
    voice->listening = lookup_bool(dict, "Listening", FALSE);
    voice->speakers = 0;
    g_variant_lookup(dict, "SpeakerCount", "t", &voice->speakers);
    voice->reenroll_required = lookup_bool(dict, "SpeakerReenrollRequired", FALSE);
    set_last_error(voice, lookup_text(dict, "LastError"));
    g_variant_unref(dict);
    voice->loaded = TRUE;
    voice->busy = FALSE;
    snapshot(voice);
    members_request(voice);
    voice_free(voice);
    g_free(op);
}

struct KwDialog {
    Voice *voice;
    GtkWindow *window;
    GtkListBox *list;
    GtkEntry *label_entry;
    GtkEntry *tokens_entry;
    GtkLabel *status;
    GtkButton *btn_new;
    GtkButton *btn_save;
    GtkButton *btn_delete;
    GPtrArray *items;
    char *editing_id;
    char *select_id;
    bool busy;
};

static void kw_item_free(gpointer data)
{
    KwItem *item = data;
    g_free(item->id);
    g_free(item->label);
    g_free(item->tokens);
    g_free(item);
}

static void kw_dialog_status(KwDialog *dlg, const char *text, bool error)
{
    if (!dlg || !dlg->status)
        return;
    gtk_label_set_text(dlg->status, text && *text ? text : "");
    if (error)
        gtk_widget_add_css_class(GTK_WIDGET(dlg->status), "error");
    else
        gtk_widget_remove_css_class(GTK_WIDGET(dlg->status), "error");
}

static void kw_dialog_update_buttons(KwDialog *dlg)
{
    if (!dlg)
        return;
    bool can_edit = !dlg->busy;
    bool has_id = dlg->editing_id && *dlg->editing_id;
    bool can_delete = can_edit && has_id && dlg->items && dlg->items->len > 1;
    gtk_widget_set_sensitive(GTK_WIDGET(dlg->btn_new), can_edit);
    gtk_widget_set_sensitive(GTK_WIDGET(dlg->btn_save), can_edit);
    gtk_widget_set_sensitive(GTK_WIDGET(dlg->btn_delete), can_delete);
    gtk_widget_set_sensitive(GTK_WIDGET(dlg->label_entry), can_edit);
    gtk_widget_set_sensitive(GTK_WIDGET(dlg->tokens_entry), can_edit);
}

static void kw_dialog_select_item(KwDialog *dlg, const KwItem *item)
{
    g_free(dlg->editing_id);
    dlg->editing_id = item ? g_strdup(item->id) : NULL;
    gtk_editable_set_text(GTK_EDITABLE(dlg->label_entry), item ? item->label : "");
    gtk_editable_set_text(GTK_EDITABLE(dlg->tokens_entry), item ? item->tokens : "");
    kw_dialog_update_buttons(dlg);
}

static void kw_list_row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    KwDialog *dlg = data;
    (void)box;
    if (!row || !dlg->items)
        return;
    int idx = gtk_list_box_row_get_index(row);
    if (idx >= 0 && (guint)idx < dlg->items->len) {
        kw_dialog_select_item(dlg, g_ptr_array_index(dlg->items, (guint)idx));
        kw_dialog_status(dlg, "", FALSE);
    }
}

static void kw_dialog_populate(KwDialog *dlg)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(GTK_WIDGET(dlg->list))))
        gtk_list_box_remove(dlg->list, child);
    const char *want = dlg->select_id && *dlg->select_id ? dlg->select_id : applied_keyword(dlg->voice);
    GtkListBoxRow *pick = NULL;
    for (guint i = 0; dlg->items && i < dlg->items->len; i++) {
        KwItem *item = g_ptr_array_index(dlg->items, i);
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        GtkWidget *lbl = gtk_label_new(item->label);
        GtkWidget *tok = gtk_label_new(item->tokens);
        PangoAttrList *attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        gtk_label_set_attributes(GTK_LABEL(lbl), attrs);
        pango_attr_list_unref(attrs);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_xalign(GTK_LABEL(tok), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(tok), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(tok, "dim-label");
        gtk_widget_set_margin_start(vbox, 10);
        gtk_widget_set_margin_end(vbox, 10);
        gtk_widget_set_margin_top(vbox, 8);
        gtk_widget_set_margin_bottom(vbox, 8);
        gtk_box_append(GTK_BOX(vbox), lbl);
        gtk_box_append(GTK_BOX(vbox), tok);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), vbox);
        gtk_list_box_append(dlg->list, row);
        if (!pick || (want && !strcmp(item->id, want)))
            pick = GTK_LIST_BOX_ROW(row);
    }
    g_clear_pointer(&dlg->select_id, g_free);
    if (pick)
        gtk_list_box_select_row(dlg->list, pick);
    else
        kw_dialog_select_item(dlg, NULL);
}

static void kw_list_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    KwDialog *dlg = (voice->gen == op->gen) ? voice->kw_dialog : NULL;

    if (!dlg) {
        g_clear_pointer(&reply, g_variant_unref);
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    dlg->busy = FALSE;
    if (!reply) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            kw_dialog_status(dlg, error ? error->message : _("Could not load wake words."), TRUE);
        g_clear_error(&error);
        kw_dialog_update_buttons(dlg);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_clear_error(&error);
    GVariant *list = g_variant_get_child_value(reply, 0);
    g_ptr_array_set_size(dlg->items, 0);
    GVariantIter iter;
    GVariant *entry = NULL;
    g_variant_iter_init(&iter, list);
    while (g_variant_iter_next(&iter, "@a{sv}", &entry)) {
        KwItem *item = g_new0(KwItem, 1);
        item->id = g_strdup(lookup_text(entry, "Id"));
        item->label = g_strdup(lookup_text(entry, "Label"));
        item->tokens = g_strdup(lookup_text(entry, "Tokens"));
        g_variant_unref(entry);
        if (*item->id)
            g_ptr_array_add(dlg->items, item);
        else
            kw_item_free(item);
    }
    g_variant_unref(list);
    g_variant_unref(reply);
    kw_dialog_populate(dlg);
    kw_dialog_update_buttons(dlg);
    voice_free(voice);
    g_free(op);
}

static void kw_dialog_refresh(KwDialog *dlg)
{
    if (!dlg || !dlg->voice->bus || !dlg->voice->owner)
        return;
    Read *op = g_new0(Read, 1);
    op->voice = voice_ref(dlg->voice);
    op->gen = dlg->voice->gen;
    dlg->busy = TRUE;
    kw_dialog_update_buttons(dlg);
    g_dbus_connection_call(dlg->voice->bus, dlg->voice->owner, WAKE_PATH, WAKE_IFACE, "ListKeywords", NULL,
                           G_VARIANT_TYPE("(aa{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT,
                           dlg->voice->cancel, kw_list_done, op);
}

static void kw_save_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    KwDialog *dlg = (voice->gen == op->gen) ? voice->kw_dialog : NULL;

    if (!dlg) {
        g_clear_pointer(&reply, g_variant_unref);
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    dlg->busy = FALSE;
    if (!reply) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            kw_dialog_status(dlg, error ? error->message : _("Could not save the wake word."), TRUE);
        g_clear_error(&error);
        kw_dialog_update_buttons(dlg);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_clear_error(&error);
    GVariant *dict = g_variant_get_child_value(reply, 0);
    g_free(dlg->select_id);
    dlg->select_id = g_strdup(lookup_text(dict, "Id"));
    g_variant_unref(dict);
    g_variant_unref(reply);
    kw_dialog_status(dlg, _("Saved."), FALSE);
    read_all(voice);
    kw_dialog_refresh(dlg);
    voice_free(voice);
    g_free(op);
}

static void kw_delete_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    KwDialog *dlg = (voice->gen == op->gen) ? voice->kw_dialog : NULL;

    if (!dlg) {
        g_clear_pointer(&reply, g_variant_unref);
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    dlg->busy = FALSE;
    if (!reply) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            kw_dialog_status(dlg, error ? error->message : _("Could not delete the wake word."), TRUE);
        g_clear_error(&error);
        kw_dialog_update_buttons(dlg);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_clear_error(&error);
    g_variant_unref(reply);
    g_clear_pointer(&dlg->select_id, g_free);
    kw_dialog_status(dlg, _("Deleted."), FALSE);
    read_all(voice);
    kw_dialog_refresh(dlg);
    voice_free(voice);
    g_free(op);
}

static void kw_new_clicked(GtkButton *button, gpointer data)
{
    KwDialog *dlg = data;
    (void)button;
    gtk_list_box_unselect_all(dlg->list);
    kw_dialog_select_item(dlg, NULL);
    kw_dialog_status(dlg, "", FALSE);
    gtk_widget_grab_focus(GTK_WIDGET(dlg->label_entry));
}

static void kw_save_clicked(GtkButton *button, gpointer data)
{
    KwDialog *dlg = data;
    (void)button;
    if (dlg->busy || !dlg->voice->bus || !dlg->voice->owner)
        return;
    const char *label = gtk_editable_get_text(GTK_EDITABLE(dlg->label_entry));
    const char *tokens = gtk_editable_get_text(GTK_EDITABLE(dlg->tokens_entry));
    if (!label || !*label) {
        kw_dialog_status(dlg, _("Enter a wake word first."), TRUE);
        return;
    }
    Read *op = g_new0(Read, 1);
    op->voice = voice_ref(dlg->voice);
    op->gen = dlg->voice->gen;
    dlg->busy = TRUE;
    kw_dialog_update_buttons(dlg);
    g_dbus_connection_call(dlg->voice->bus, dlg->voice->owner, WAKE_PATH, WAKE_IFACE, "SaveKeyword",
                           g_variant_new("(sss)", dlg->editing_id ? dlg->editing_id : "", label, tokens ? tokens : ""),
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT,
                           dlg->voice->cancel, kw_save_done, op);
}

static void kw_delete_clicked(GtkButton *button, gpointer data)
{
    KwDialog *dlg = data;
    (void)button;
    if (dlg->busy || !dlg->editing_id || !*dlg->editing_id || !dlg->voice->bus || !dlg->voice->owner)
        return;
    Read *op = g_new0(Read, 1);
    op->voice = voice_ref(dlg->voice);
    op->gen = dlg->voice->gen;
    dlg->busy = TRUE;
    kw_dialog_update_buttons(dlg);
    g_dbus_connection_call(dlg->voice->bus, dlg->voice->owner, WAKE_PATH, WAKE_IFACE, "DeleteKeyword",
                           g_variant_new("(s)", dlg->editing_id), G_VARIANT_TYPE("(b)"),
                           G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, dlg->voice->cancel, kw_delete_done, op);
}

static void kw_dialog_destroyed(GtkWidget *widget, gpointer data)
{
    KwDialog *dlg = data;
    (void)widget;
    if (dlg->voice->kw_dialog == dlg)
        dlg->voice->kw_dialog = NULL;
    if (dlg->items)
        g_ptr_array_unref(dlg->items);
    g_free(dlg->editing_id);
    g_free(dlg->select_id);
    voice_free(dlg->voice);
    g_free(dlg);
}

static void kw_dialog_close(Voice *voice)
{
    if (voice && voice->kw_dialog && voice->kw_dialog->window) {
        GtkWindow *win = voice->kw_dialog->window;
        voice->kw_dialog->window = NULL;
        gtk_window_destroy(win);
    }
}

static void kw_close_clicked(GtkButton *button, gpointer data)
{
    KwDialog *dlg = data;
    (void)button;
    if (dlg->window)
        gtk_window_close(dlg->window);
}

static void kw_dialog_open(Voice *voice)
{
    if (voice->kw_dialog && voice->kw_dialog->window) {
        gtk_window_present(voice->kw_dialog->window);
        return;
    }
    KwDialog *dlg = g_new0(KwDialog, 1);
    dlg->voice = voice_ref(voice);
    dlg->items = g_ptr_array_new_with_free_func(kw_item_free);
    voice->kw_dialog = dlg;

    GtkWidget *win = gtk_window_new();
    dlg->window = GTK_WINDOW(win);
    gtk_window_set_title(dlg->window, _("Manage wake words"));
    gtk_window_set_modal(dlg->window, TRUE);
    gtk_window_set_default_size(dlg->window, 720, 360);
    GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(voice->keyword));
    if (root && GTK_IS_WINDOW(root))
        gtk_window_set_transient_for(dlg->window, GTK_WINDOW(root));

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
    gtk_widget_set_margin_start(outer, 20);
    gtk_widget_set_margin_end(outer, 20);
    gtk_widget_set_margin_top(outer, 16);
    gtk_widget_set_margin_bottom(outer, 16);

    /* Left pane: wake word list + New button */
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_size_request(left, 250, -1);
    GtkWidget *scrolled = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scrolled, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    dlg->list = GTK_LIST_BOX(gtk_list_box_new());
    gtk_list_box_set_selection_mode(dlg->list, GTK_SELECTION_SINGLE);
    gtk_widget_add_css_class(GTK_WIDGET(dlg->list), "boxed-list");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), GTK_WIDGET(dlg->list));
    dlg->btn_new = GTK_BUTTON(gtk_button_new_with_label(_("New wake word")));
    gtk_box_append(GTK_BOX(left), scrolled);
    gtk_box_append(GTK_BOX(left), GTK_WIDGET(dlg->btn_new));

    /* Right pane: editor + action buttons */
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_hexpand(right, TRUE);
    dlg->label_entry = GTK_ENTRY(gtk_entry_new());
    gtk_entry_set_placeholder_text(dlg->label_entry, _("e.g. 小红小红"));
    dlg->tokens_entry = GTK_ENTRY(gtk_entry_new());
    gtk_entry_set_placeholder_text(dlg->tokens_entry, _("Leave empty to auto-generate"));
    GtkWidget *hint = voice_label(_("Supports Chinese auto-conversion or numbered pinyin (e.g. xiao3 hong2)."), false);
    gtk_widget_add_css_class(hint, "dim-label");
    dlg->status = GTK_LABEL(voice_label("", false));
    gtk_widget_set_vexpand(GTK_WIDGET(dlg->status), TRUE);
    gtk_widget_set_valign(GTK_WIDGET(dlg->status), GTK_ALIGN_START);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_halign(actions, GTK_ALIGN_END);
    dlg->btn_delete = GTK_BUTTON(gtk_button_new_with_label(_("Delete")));
    gtk_widget_add_css_class(GTK_WIDGET(dlg->btn_delete), "destructive-action");
    dlg->btn_save = GTK_BUTTON(gtk_button_new_with_label(_("Save")));
    gtk_widget_add_css_class(GTK_WIDGET(dlg->btn_save), "suggested-action");
    GtkWidget *btn_close = gtk_button_new_with_label(_("Close"));
    gtk_box_append(GTK_BOX(actions), GTK_WIDGET(dlg->btn_delete));
    gtk_box_append(GTK_BOX(actions), GTK_WIDGET(dlg->btn_save));
    gtk_box_append(GTK_BOX(actions), btn_close);

    gtk_box_append(GTK_BOX(right), voice_label(_("Wake word"), false));
    gtk_box_append(GTK_BOX(right), GTK_WIDGET(dlg->label_entry));
    gtk_box_append(GTK_BOX(right), voice_label(_("Pinyin (optional)"), false));
    gtk_box_append(GTK_BOX(right), GTK_WIDGET(dlg->tokens_entry));
    gtk_box_append(GTK_BOX(right), hint);
    gtk_box_append(GTK_BOX(right), GTK_WIDGET(dlg->status));
    gtk_box_append(GTK_BOX(right), actions);

    gtk_box_append(GTK_BOX(outer), left);
    gtk_box_append(GTK_BOX(outer), right);
    gtk_window_set_child(dlg->window, outer);

    g_signal_connect(dlg->list, "row-selected", G_CALLBACK(kw_list_row_selected), dlg);
    g_signal_connect(dlg->btn_new, "clicked", G_CALLBACK(kw_new_clicked), dlg);
    g_signal_connect(dlg->btn_save, "clicked", G_CALLBACK(kw_save_clicked), dlg);
    g_signal_connect(dlg->btn_delete, "clicked", G_CALLBACK(kw_delete_clicked), dlg);
    g_signal_connect(btn_close, "clicked", G_CALLBACK(kw_close_clicked), dlg);
    g_signal_connect(win, "destroy", G_CALLBACK(kw_dialog_destroyed), dlg);

    kw_dialog_refresh(dlg);
    gtk_window_present(dlg->window);
}

static void manage_keywords_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    kw_dialog_open(data);
}

static void read_next(Read *op)
{
    static const char *const methods[] = { "GetCapabilities", "GetConfig", "GetStatus" };
    Voice *voice = op->voice;
    g_dbus_connection_call(voice->bus, voice->owner, WAKE_PATH, WAKE_IFACE, methods[op->stage], NULL,
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, voice->cancel,
                           read_done, op);
}

static void read_all(Voice *voice)
{
    Read *op;
    if (!voice->bus || !voice->owner)
        return;
    cancel_reads(voice);
    voice->busy = TRUE;
    voice->apply_pending = FALSE;
    sensitivity(voice);
    op = g_new0(Read, 1);
    op->voice = voice_ref(voice);
    op->gen = voice->gen;
    read_next(op);
}

static void apply_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;

    if (!page) {
        if (reply)
            g_variant_unref(reply);
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_object_unref(page);
    voice->busy = FALSE;
    voice->apply_pending = FALSE;
    if (reply) {
        GVariant *dict = g_variant_get_child_value(reply, 0);
        g_clear_pointer(&voice->current, g_variant_unref);
        voice->current = dict;
        for (guint i = 0; voice->rows && i < voice->rows->len; i++) {
            AdvRow *row = g_ptr_array_index(voice->rows, i);
            row->base = lookup_number(voice->current, row->key, row->type);
        }
        g_variant_unref(reply);
        message(voice, _("Saved."), FALSE);
        if (voice->dirty) {
            voice->dirty = FALSE;
            send_apply(voice);
            if (voice->busy) {
                voice_free(voice);
                g_free(op);
                return;
            }
        }
        read_all(voice);
    } else {
        voice->dirty = FALSE;
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            message(voice, error ? error->message : _("The service rejected these settings."), TRUE);
            if (voice->current)
                snapshot(voice);
        }
        g_clear_error(&error);
    }
    sensitivity(voice);
    refresh_state(voice);
    voice_free(voice);
    g_free(op);
}

static void on_signal(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                      const char *signal, GVariant *params, gpointer data)
{
    Voice *voice = data;
    GVariant *dict;
    GObject *page = g_weak_ref_get(&voice->page);
    (void)bus; (void)sender; (void)path; (void)interface;
    if (!page)
        return;
    g_object_unref(page);
    if (!strcmp(signal, "ConfigChanged")) {
        if (!voice->apply_pending) {
            enroll_cancel_if_needed(voice);
            read_all(voice);
        }
        return;
    }
    if (!voice->loaded) {
        return;
    }
    dict = g_variant_get_child_value(params, 0);
    voice->enabled_on = lookup_bool(dict, "Enabled", FALSE);
    voice->listening = lookup_bool(dict, "Listening", FALSE);
    voice->calibrated = lookup_bool(dict, "Calibrated", voice->calibrated);
    voice->speaker_ok = lookup_bool(dict, "SpeakerAvailable", voice->speaker_ok);
    {
        uint64_t previous = voice->speakers;
        bool was_enrolling = voice->enrolling;
        voice->speakers = 0;
        g_variant_lookup(dict, "SpeakerCount", "t", &voice->speakers);
        voice->enrolling = lookup_bool(dict, "Enrolling", FALSE);
        if (voice->speakers != previous || voice->enrolling != was_enrolling)
            members_request(voice);
    }
    voice->reenroll_required = lookup_bool(dict, "SpeakerReenrollRequired", FALSE);
    set_last_error(voice, lookup_text(dict, "LastError"));
    g_variant_unref(dict);
    refresh_state(voice);
    sensitivity(voice);
}

static void on_wake_event(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                          const char *signal, GVariant *params, gpointer data)
{
    Voice *voice = data;
    GObject *page = g_weak_ref_get(&voice->page);
    GVariant *dict;
    const char *kw;
    const char *kw_name;
    g_autoptr(GDateTime) now = NULL;
    g_autofree char *now_str = NULL;
    (void)bus; (void)sender; (void)path; (void)interface;
    if (!page)
        return;
    g_object_unref(page);
    if (!voice->loaded || !voice->enabled_on)
        return;
    dict = g_variant_get_child_value(params, 0);
    kw = lookup_text(dict, "keyword");
    kw_name = keyword_label(voice, kw);
    now = g_date_time_new_now_local();
    now_str = now ? g_date_time_format(now, "%H:%M:%S") : g_strdup("");
    if (kw_name && *kw_name) {
        g_autofree char *text = g_strdup_printf(_("Detected: %s (%s)"), kw_name, now_str);
        badge_set(voice->wake_badge, text, "wake-badge-ok");
    }
    if (!strcmp(signal, "WakeCandidate")) {
        if (speaker_configured(voice))
            badge_set(voice->speaker_badge, _("Checking voiceprint…"), "wake-badge-pending");
        else
            badge_set(voice->speaker_badge, "", NULL);
    } else if (!strcmp(signal, "WakeDetected")) {
        const char *status = lookup_text(dict, "status");
        if (!speaker_configured(voice) || !strcmp(status, "disabled") || !strcmp(status, "unenrolled")) {
            badge_set(voice->speaker_badge, "", NULL);
        } else if (!strcmp(status, "matched")) {
            const char *name = lookup_text(dict, "speaker_name");
            double score = 0.0;
            g_autofree char *text = NULL;
            if (!name || !*name)
                name = lookup_text(dict, "speaker_id");
            if (g_variant_lookup(dict, "speaker_score", "d", &score))
                text = g_strdup_printf(_("Identified: %s (%.2f)"), name, score);
            else
                text = g_strdup_printf(_("Identified: %s"), name);
            badge_set(voice->speaker_badge, text, "wake-badge-ok");
        } else if (!strcmp(status, "ambiguous")) {
            badge_set(voice->speaker_badge, _("Voiceprint ambiguous"), "wake-badge-warn");
        } else {
            badge_set(voice->speaker_badge, _("Voiceprint not recognized"), "wake-badge-warn");
        }
    }
    clear_wake_badge_timer(voice);
    voice->wake_badge_timer = g_timeout_add_seconds_full(
        G_PRIORITY_DEFAULT, 10, on_wake_badge_timeout, voice_ref(voice), voice_free);
    g_variant_unref(dict);
}

static GVariant *collect(Voice *voice)
{
    GVariantBuilder builder;
    bool speaker_on = gtk_switch_get_active(voice->speaker);
    bool reject = speaker_on && !gtk_switch_get_active(voice->guest);
    bool changed = FALSE;
    const char *keyword = lookup_text(voice->current, "keyword");
    guint selected = gtk_drop_down_get_selected(voice->keyword);
    GListModel *model = gtk_drop_down_get_model(voice->keyword);

    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    gboolean enabled = gtk_switch_get_active(voice->enabled);
    if (enabled != lookup_bool(voice->current, "enabled", FALSE)) {
        g_variant_builder_add(&builder, "{sv}", "enabled", g_variant_new_boolean(enabled));
        changed = TRUE;
    }
    gboolean sound = gtk_switch_get_active(voice->sound);
    if (sound != lookup_bool(voice->current, "wake_sound", FALSE)) {
        g_variant_builder_add(&builder, "{sv}", "wake_sound", g_variant_new_boolean(sound));
        changed = TRUE;
    }
    gboolean debug = gtk_switch_get_active(voice->debug);
    if (debug != lookup_bool(voice->current, "debug_wake", FALSE)) {
        g_variant_builder_add(&builder, "{sv}", "debug_wake", g_variant_new_boolean(debug));
        changed = TRUE;
    }
    if (voice->sherpa_threshold) {
        GVariant *cur_st = g_variant_lookup_value(voice->current, "sherpa_keywords_threshold", NULL);
        if (cur_st) {
            g_variant_unref(cur_st);
            double st = gtk_spin_button_get_value(voice->sherpa_threshold);
            if (fabs(st - lookup_number(voice->current, "sherpa_keywords_threshold", 'd')) > 1e-9) {
                g_variant_builder_add(&builder, "{sv}", "sherpa_keywords_threshold", g_variant_new_double(st));
                changed = TRUE;
            }
        }
    }
    if (voice->sherpa_score) {
        GVariant *cur_ss = g_variant_lookup_value(voice->current, "sherpa_keywords_score", NULL);
        if (cur_ss) {
            g_variant_unref(cur_ss);
            double ss = gtk_spin_button_get_value(voice->sherpa_score);
            if (fabs(ss - lookup_number(voice->current, "sherpa_keywords_score", 'd')) > 1e-9) {
                g_variant_builder_add(&builder, "{sv}", "sherpa_keywords_score", g_variant_new_double(ss));
                changed = TRUE;
            }
        }
    }
    if (selected != GTK_INVALID_LIST_POSITION && model && g_list_model_get_n_items(model) > selected) {
        const char *chosen = chosen_keyword(voice);
        if (chosen && *chosen && strcmp(chosen, keyword)) {
            g_variant_builder_add(&builder, "{sv}", "keyword", g_variant_new_string(chosen));
            changed = TRUE;
        }
    }
    if (speaker_on != !strcmp(lookup_text(voice->current, "speaker_mode"), "on")) {
        g_variant_builder_add(&builder, "{sv}", "speaker_mode", g_variant_new_string(speaker_on ? "on" : "off"));
        changed = TRUE;
    }
    if (reject != lookup_bool(voice->current, "reject_unknown_wake", FALSE)) {
        g_variant_builder_add(&builder, "{sv}", "reject_unknown_wake", g_variant_new_boolean(reject));
        changed = TRUE;
    }
    if (gtk_switch_get_active(voice->preload) != lookup_bool(voice->current, "speaker_preload", TRUE)) {
        g_variant_builder_add(&builder, "{sv}", "speaker_preload",
                              g_variant_new_boolean(gtk_switch_get_active(voice->preload)));
        changed = TRUE;
    }
    for (guint i = 0; voice->rows && i < voice->rows->len; i++) {
        AdvRow *row = g_ptr_array_index(voice->rows, i);
        double value = gtk_spin_button_get_value(row->spin);
        if (value == row->base)
            continue;
        if (row->type == 'x')
            g_variant_builder_add(&builder, "{sv}", row->key, g_variant_new_int64((int64_t)llround(value)));
        else
            g_variant_builder_add(&builder, "{sv}", row->key, g_variant_new_double(value));
        changed = TRUE;
    }
    if (!changed) {
        g_variant_builder_clear(&builder);
        return NULL;
    }
    return g_variant_ref_sink(g_variant_new("(a{sv})", &builder));
}

static void clear_apply_timer(Voice *voice)
{
    if (voice->apply_timer) {
        g_source_remove(voice->apply_timer);
        voice->apply_timer = 0;
    }
}

static void send_apply(Voice *voice)
{
    GVariant *patch;
    Read *op;
    clear_apply_timer(voice);
    if (!voice->loaded || !voice->bus || !voice->owner || voice->busy || voice->enroll_started)
        return;
    patch = collect(voice);
    if (!patch)
        return;
    op = g_new0(Read, 1);
    op->voice = voice_ref(voice);
    op->gen = voice->gen;
    voice->busy = TRUE;
    voice->apply_pending = TRUE;
    sensitivity(voice);
    g_dbus_connection_call(voice->bus, voice->owner, WAKE_PATH, WAKE_IFACE, "SetConfig", patch,
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, voice->cancel,
                           apply_done, op);
    g_variant_unref(patch);
}

static gboolean on_apply_timeout(gpointer data)
{
    Voice *voice = data;
    GObject *page = g_weak_ref_get(&voice->page);
    voice->apply_timer = 0;
    if (page) {
        g_object_unref(page);
        if (voice->loaded && voice->bus && voice->owner && !voice->enroll_started) {
            if (voice->busy)
                voice->dirty = TRUE;
            else
                send_apply(voice);
        }
    }
    return G_SOURCE_REMOVE;
}

static void schedule_apply(Voice *voice, guint delay_ms)
{
    if (voice->syncing || !voice->loaded || !voice->bus || !voice->owner || voice->enroll_started)
        return;
    if (delay_ms == 0) {
        clear_apply_timer(voice);
        if (voice->busy) {
            voice->dirty = TRUE;
            return;
        }
        send_apply(voice);
        return;
    }
    clear_apply_timer(voice);
    voice->apply_timer = g_timeout_add_full(G_PRIORITY_DEFAULT, delay_ms, on_apply_timeout,
                                            voice_ref(voice), voice_free);
}

static void switch_changed(GtkSwitch *sw, GParamSpec *spec, gpointer data)
{
    Voice *voice = data;
    (void)sw; (void)spec;
    if (voice->syncing)
        return;
    sensitivity(voice);
    schedule_apply(voice, 0);
}

static void spin_changed(GtkSpinButton *spin, gpointer data)
{
    Voice *voice = data;
    (void)spin;
    if (voice->syncing)
        return;
    schedule_apply(voice, 350);
}

static void restore_done(GObject *source, GAsyncResult *result, gpointer data)
{
    GtkAlertDialog *dialog = GTK_ALERT_DIALOG(source);
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    int choice = gtk_alert_dialog_choose_finish(dialog, result, &error);
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;

    g_clear_error(&error);
    if (page) {
        g_object_unref(page);
        if (choice == 0 && voice->defaults) {
            voice->syncing = TRUE;
            if (voice->sherpa_threshold) {
                double v = lookup_number(voice->defaults, "sherpa_keywords_threshold", 'd');
                if (v > 0.0)
                    gtk_spin_button_set_value(voice->sherpa_threshold, v);
            }
            if (voice->sherpa_score) {
                double v = lookup_number(voice->defaults, "sherpa_keywords_score", 'd');
                if (v > 0.0)
                    gtk_spin_button_set_value(voice->sherpa_score, v);
            }
            for (guint i = 0; voice->rows && i < voice->rows->len; i++) {
                AdvRow *row = g_ptr_array_index(voice->rows, i);
                gtk_spin_button_set_value(row->spin, lookup_number(voice->defaults, row->key, row->type));
            }
            voice->syncing = FALSE;
            schedule_apply(voice, 0);
        }
    }
    g_object_unref(dialog);
    voice_free(voice);
    g_free(op);
}

static void restore_clicked(GtkButton *button, gpointer data)
{
    Voice *voice = data;
    GtkAlertDialog *dialog;
    const char *buttons[] = { _("Load"), _("Cancel"), NULL };
    Read *op;
    (void)button;
    if (!voice->defaults)
        return;
    dialog = gtk_alert_dialog_new("%s", _("Load recommended values?"));
    gtk_alert_dialog_set_detail(dialog,
        _("Thresholds and timing return to the model defaults. Enrolled voiceprints are kept."));
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 1);
    gtk_alert_dialog_set_default_button(dialog, 0);
    op = g_new0(Read, 1);
    op->voice = voice_ref(voice);
    op->gen = voice->gen;
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(voice->enabled))), voice->cancel,
                            restore_done, op);
}

static void keyword_changed(GtkDropDown *dropdown, GParamSpec *spec, gpointer data)
{
    Voice *voice = data;
    (void)dropdown; (void)spec;
    if (voice->syncing)
        return;
    sensitivity(voice);
    schedule_apply(voice, 0);
}

static void member_changed(GtkDropDown *dropdown, GParamSpec *spec, gpointer data)
{
    Voice *voice = data;
    Member *member;
    (void)dropdown; (void)spec;
    member = selected_member(voice);
    gtk_editable_set_text(GTK_EDITABLE(voice->member_name), member ? member->name : "");
    gtk_editable_set_text(GTK_EDITABLE(voice->member_id), member ? member->id : "");
    gtk_editable_set_editable(GTK_EDITABLE(voice->member_name), member == NULL);
    gtk_editable_set_editable(GTK_EDITABLE(voice->member_id), member == NULL);
    sensitivity(voice);
}

static void speaker_changed(GtkSwitch *sw, GParamSpec *spec, gpointer data)
{
    Voice *voice = data;
    (void)sw; (void)spec;
    if (voice->syncing)
        return;
    if (!gtk_switch_get_active(voice->speaker)) {
        voice->syncing = TRUE;
        gtk_switch_set_active(voice->guest, TRUE);
        voice->syncing = FALSE;
    }
    sensitivity(voice);
    schedule_apply(voice, 0);
}

static void on_appeared(GDBusConnection *bus, const char *name, const char *owner, gpointer data)
{
    Voice *voice = data;
    (void)name;
    if (voice->bus == bus && voice->owner && !strcmp(voice->owner, owner))
        return;
    detach(voice);
    voice->bus = g_object_ref(bus);
    voice->owner = g_strdup(owner);
    voice->status_sub = g_dbus_connection_signal_subscribe(bus, owner, WAKE_IFACE, "StatusChanged", WAKE_PATH,
                                                           NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_signal,
                                                           voice_ref(voice), voice_free);
    voice->config_sub = g_dbus_connection_signal_subscribe(bus, owner, WAKE_IFACE, "ConfigChanged", WAKE_PATH,
                                                           NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_signal,
                                                           voice_ref(voice), voice_free);
    voice->candidate_sub = g_dbus_connection_signal_subscribe(bus, owner, WAKE_IFACE, "WakeCandidate", WAKE_PATH,
                                                              NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_wake_event,
                                                              voice_ref(voice), voice_free);
    voice->detected_sub = g_dbus_connection_signal_subscribe(bus, owner, WAKE_IFACE, "WakeDetected", WAKE_PATH,
                                                             NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_wake_event,
                                                             voice_ref(voice), voice_free);
    read_all(voice);
}

static void on_vanished(GDBusConnection *bus, const char *name, gpointer data)
{
    Voice *voice = data;
    (void)bus; (void)name;
    detach(voice);
}


static void member_free(gpointer data)
{
    Member *member = data;
    g_free(member->id);
    g_free(member->name);
    g_strfreev(member->keywords);
    g_free(member);
}

static Member *selected_member(Voice *voice)
{
    guint index = gtk_drop_down_get_selected(voice->member);
    if (index == GTK_INVALID_LIST_POSITION || !voice->members || index >= voice->members->len)
        return NULL;
    return g_ptr_array_index(voice->members, index);
}

static bool keyword_templated(Voice *voice, const Member *member, const char *keyword)
{
    (void)voice;
    if (!member)
        return FALSE;
    for (guint i = 0; member->keywords && member->keywords[i]; i++)
        if (!strcmp(member->keywords[i], keyword))
            return TRUE;
    return FALSE;
}

static guint template_count(Voice *voice, const char *keyword)
{
    guint count = 0;
    for (guint i = 0; voice->members && i < voice->members->len; i++) {
        Member *member = g_ptr_array_index(voice->members, i);
        if (keyword_templated(voice, member, keyword))
            count++;
    }
    return count;
}

static const char *applied_keyword(Voice *voice)
{
    return lookup_text(voice->current, "keyword");
}

static const char *chosen_keyword(Voice *voice)
{
    guint index = gtk_drop_down_get_selected(voice->keyword);
    if (index == GTK_INVALID_LIST_POSITION || !voice->keywords)
        return "";
    for (guint i = 0; voice->keywords[i]; i++)
        if (i == index)
            return voice->keywords[i];
    return "";
}

static void members_refresh(Voice *voice);

static void list_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    GVariant *list = reply ? g_variant_get_child_value(reply, 0) : NULL;
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;

    if (reply)
        g_variant_unref(reply);
    if (!page) {
        if (list)
            g_variant_unref(list);
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_object_unref(page);
    if (!list) {
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    if (voice->members)
        g_ptr_array_set_size(voice->members, 0);
    {
        GVariantIter iter;
        GVariant *entry = NULL;
        g_variant_iter_init(&iter, list);
        while (g_variant_iter_next(&iter, "@a{sv}", &entry)) {
            Member *member = g_new0(Member, 1);
            const char *text = NULL;
            GVariant *words = NULL;
            g_variant_lookup(entry, "speaker_id", "&s", &text);
            member->id = g_strdup(text ? text : "");
            text = NULL;
            g_variant_lookup(entry, "speaker_name", "&s", &text);
            member->name = g_strdup(text ? text : "");
            if (g_variant_lookup(entry, "keywords", "@as", &words)) {
                member->keywords = g_variant_dup_strv(words, NULL);
                g_variant_unref(words);
            }
            g_variant_lookup(entry, "samples", "u", &member->samples);
            g_variant_unref(entry);
            if (*member->id)
                g_ptr_array_add(voice->members, member);
            else
                member_free(member);
        }
    }
    g_variant_unref(list);
    voice->members_listed = TRUE;
    voice->speakers = voice->members->len;
    members_refresh(voice);
    sensitivity(voice);
    voice_free(voice);
    g_free(op);
}

static void members_request(Voice *voice)
{
    Read *op;
    if (!voice->bus || !voice->owner)
        return;
    op = g_new0(Read, 1);
    op->voice = voice_ref(voice);
    op->gen = voice->gen;
    g_dbus_connection_call(voice->bus, voice->owner, WAKE_PATH, WAKE_IFACE, "ListSpeakers", NULL,
                           G_VARIANT_TYPE("(aa{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, voice->cancel,
                           list_done, op);
}

static void members_refresh(Voice *voice)
{
    GtkStringList *list = gtk_string_list_new(NULL);
    guint keep = gtk_drop_down_get_selected(voice->member);
    const char *applied = applied_keyword(voice);
    guint selected = 0;

    for (guint i = 0; voice->members && i < voice->members->len; i++) {
        Member *member = g_ptr_array_index(voice->members, i);
        g_autofree char *label = NULL;
        g_autofree char *words = member->keywords ? g_strjoinv(", ", member->keywords) : g_strdup("");
        label = g_strdup_printf("%s · %s · %u", *member->name ? member->name : member->id,
                                *words ? words : "-", member->samples);
        gtk_string_list_append(list, label);
        if (keyword_templated(voice, member, applied))
            selected = i;
    }
    gtk_string_list_append(list, _("New member…"));
    gtk_drop_down_set_model(voice->member, G_LIST_MODEL(list));
    g_object_unref(list);
    if (keep != GTK_INVALID_LIST_POSITION && keep < voice->members->len + 1)
        selected = keep;
    gtk_drop_down_set_selected(voice->member, selected);
    member_changed(voice->member, NULL, voice);
}

static void enroll_watch(Voice *voice);

static void enroll_progress(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                            const char *signal, GVariant *params, gpointer data)
{
    Voice *voice = data;
    GVariant *dict;
    const char *reason;
    GObject *page = g_weak_ref_get(&voice->page);
    (void)bus; (void)sender; (void)path; (void)interface; (void)signal;
    if (!page)
        return;
    g_object_unref(page);
    dict = g_variant_get_child_value(params, 0);
    voice->enrolling = lookup_bool(dict, "active", FALSE);
    g_variant_lookup(dict, "accepted", "u", &voice->accepted);
    g_variant_lookup(dict, "required", "u", &voice->required);
    reason = lookup_text(dict, "reason");
    if (!voice->enrolling) {
        finish_enroll_session(voice);
        message(voice, !strcmp(reason, "committed") ? _("Voiceprint saved.") : _("Enrollment ended."), FALSE);
    } else {
        g_free(voice->enroll_reason);
        voice->enroll_reason = g_strdup(reason);
        refresh_enroll(voice);
    }
    g_variant_unref(dict);
    sensitivity(voice);
}

static void refresh_enroll(Voice *voice)
{
    char *text;
    const char *reason = voice->enroll_reason ? voice->enroll_reason : "";
    if (!voice->enroll_started && !voice->enrolling && !*reason) {
        gtk_label_set_text(voice->enroll_note, "");
        return;
    }
    if (!strcmp(reason, "no_keyword"))
        text = g_strdup(_("No keyword was heard. Say the wake word again."));
    else if (*reason && strcmp(reason, "accepted") && strcmp(reason, "started"))
        text = g_strdup_printf(_("Enrollment rejected: %s"), reason);
    else
        text = g_strdup_printf(_("Samples %u of %u"), voice->accepted, voice->required);
    gtk_label_set_text(voice->enroll_note, text);
    g_free(text);
}

static void enroll_watch(Voice *voice)
{
    if (voice->enroll_sub || !voice->bus || !voice->owner)
        return;
    voice->enroll_sub = g_dbus_connection_signal_subscribe(voice->bus, voice->owner, WAKE_IFACE,
                                                           "EnrollProgress", WAKE_PATH, NULL,
                                                           G_DBUS_SIGNAL_FLAGS_NONE, enroll_progress,
                                                           voice_ref(voice), voice_free);
}

static void finish_enroll_session(Voice *voice)
{
    voice->enroll_started = FALSE;
    voice->enrolling = FALSE;
    voice->accepted = 0;
    voice->required = 0;
    g_free(voice->enroll_reason);
    voice->enroll_reason = g_strdup("");
    if (voice->enroll_sub && voice->bus) {
        g_dbus_connection_signal_unsubscribe(voice->bus, voice->enroll_sub);
        voice->enroll_sub = 0;
    }
    if (voice->enroll_note)
        gtk_label_set_text(voice->enroll_note, "");
}

static void enroll_done(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;

    if (reply)
        g_variant_unref(reply);
    if (!page) {
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_object_unref(page);
    voice->enroll_busy = FALSE;
    if (error) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            message(voice, error->message, TRUE);
        g_clear_error(&error);
        if (op->stage == 0)
            finish_enroll_session(voice);
        else
            refresh_enroll(voice);
    } else if (op->stage == 2 || op->stage == 1) {
        finish_enroll_session(voice);
        if (op->stage == 2)
            members_request(voice);
    }
    sensitivity(voice);
    voice_free(voice);
    g_free(op);
}

static void enroll_call(Voice *voice, const char *method, GVariant *args, int stage)
{
    Read *op;
    if (!voice->bus || !voice->owner)
        return;
    op = g_new0(Read, 1);
    op->voice = voice_ref(voice);
    op->gen = voice->gen;
    op->stage = stage;
    voice->enroll_busy = TRUE;
    sensitivity(voice);
    g_dbus_connection_call(voice->bus, voice->owner, WAKE_PATH, WAKE_IFACE, method, args,
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, voice->cancel,
                           enroll_done, op);
}

static void start_enroll(Voice *voice, bool replace)
{
    Member *member = selected_member(voice);
    const char *id = member ? member->id : gtk_editable_get_text(GTK_EDITABLE(voice->member_id));
    const char *name = member ? member->name : gtk_editable_get_text(GTK_EDITABLE(voice->member_name));
    guint32 samples = (guint32)gtk_spin_button_get_value_as_int(voice->samples);
    bool append = !replace && keyword_templated(voice, member, chosen_keyword(voice));
    if (voice->busy || voice->enroll_busy || !voice->members_listed || !voice->listening || !voice->speaker_ok)
        return;
    if (strcmp(chosen_keyword(voice), applied_keyword(voice))) {
        message(voice, _("Apply the selected keyword before enrolling with it."), TRUE);
        return;
    }
    if (!*id || !*name) {
        message(voice, _("Enter a name and an identifier first."), TRUE);
        return;
    }
    if (!member && replace) {
        message(voice, _("Select an existing member to enroll again."), TRUE);
        return;
    }
    if (!member) {
        for (guint i = 0; voice->members && i < voice->members->len; i++) {
            Member *other = g_ptr_array_index(voice->members, i);
            if (!strcmp(other->id, id)) {
                message(voice, _("This identifier is already used by another member."), TRUE);
                return;
            }
        }
    }
    g_free(voice->enroll_reason);
    voice->enroll_reason = g_strdup("");
    voice->accepted = 0;
    voice->required = samples;
    voice->enroll_started = TRUE;
    refresh_enroll(voice);
    message(voice, "", FALSE);
    enroll_watch(voice);
    enroll_call(voice, "StartEnroll",
                g_variant_new("(sssub)", id, name, chosen_keyword(voice), samples, append), 0);
}

static void enroll_start_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    start_enroll(data, FALSE);
}

static void enroll_again_clicked(GtkButton *button, gpointer data)
{
    (void)button;
    start_enroll(data, TRUE);
}

static void enroll_save_clicked(GtkButton *button, gpointer data)
{
    Voice *voice = data;
    (void)button;
    if (voice->busy || voice->enroll_busy || !voice->enroll_started || voice->accepted < voice->required)
        return;
    enroll_call(voice, "CommitEnroll", NULL, 2);
}

static void enroll_cancel_clicked(GtkButton *button, gpointer data)
{
    Voice *voice = data;
    (void)button;
    if (!voice->bus || !voice->owner || !voice->enroll_started || voice->enroll_busy)
        return;
    enroll_call(voice, "CancelEnroll", NULL, 1);
}

static void delete_done(GObject *source, GAsyncResult *result, gpointer data)
{
    GtkAlertDialog *dialog = GTK_ALERT_DIALOG(source);
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    int choice = gtk_alert_dialog_choose_finish(dialog, result, &error);
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;
    Member *member;

    g_clear_error(&error);
    if (!page) {
        g_object_unref(dialog);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_object_unref(page);
    member = selected_member(voice);
    if (choice == 0 && member && voice->bus && voice->owner) {
        const char *stored = g_object_get_data(G_OBJECT(dialog), "delete-id");
        Read *call;
        if (!stored || strcmp(stored, member->id)) {
            g_object_unref(dialog);
            voice_free(voice);
            g_free(op);
            return;
        }
        call = g_new0(Read, 1);
        call->voice = voice_ref(voice);
        call->gen = voice->gen;
        g_dbus_connection_call(voice->bus, voice->owner, WAKE_PATH, WAKE_IFACE, "DeleteSpeaker",
                               g_variant_new("(s)", member->id), G_VARIANT_TYPE("(b)"),
                               G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, voice->cancel, delete_result, call);
    }
    g_object_unref(dialog);
    voice_free(voice);
    g_free(op);
}

static void delete_result(GObject *source, GAsyncResult *result, gpointer data)
{
    Read *op = data;
    Voice *voice = op->voice;
    GError *error = NULL;
    GVariant *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    GObject *page = voice->gen == op->gen ? g_weak_ref_get(&voice->page) : NULL;
    gboolean removed = FALSE;

    if (reply)
        g_variant_get(reply, "(b)", &removed);
    if (reply)
        g_variant_unref(reply);
    if (!page) {
        g_clear_error(&error);
        voice_free(voice);
        g_free(op);
        return;
    }
    g_object_unref(page);
    if (error) {
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
            message(voice, error->message, TRUE);
        g_clear_error(&error);
    } else if (!removed) {
        message(voice, _("The service refused to delete this member."), TRUE);
    } else {
        members_request(voice);
    }
    voice_free(voice);
    g_free(op);
}

static void member_delete_clicked(GtkButton *button, gpointer data)
{
    Voice *voice = data;
    Member *member = selected_member(voice);
    GtkAlertDialog *dialog;
    Read *op;
    const char *buttons[] = { _("Delete"), _("Cancel"), NULL };
    (void)button;
    if (!member || !voice->bus || !voice->owner || voice->enroll_started)
        return;
    if (!strcmp(lookup_text(voice->current, "speaker_mode"), "on") &&
        lookup_bool(voice->current, "reject_unknown_wake", FALSE) &&
        template_count(voice, applied_keyword(voice)) <= 1 &&
        keyword_templated(voice, member, applied_keyword(voice))) {
        message(voice, _("This is the last template for the current keyword while members only wake it. "
                         "Allow guests first or enroll another member."), TRUE);
        return;
    }
    dialog = gtk_alert_dialog_new("%s", _("Delete this voiceprint?"));
    gtk_alert_dialog_set_detail(dialog, member->name);
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 1);
    gtk_alert_dialog_set_default_button(dialog, 1);
    op = g_new0(Read, 1);
    op->voice = voice_ref(voice);
    op->gen = voice->gen;
    g_object_set_data_full(G_OBJECT(dialog), "delete-id", g_strdup(member->id), g_free);
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(voice->member))), voice->cancel,
                            delete_done, op);
}

static void enroll_cancel_if_needed(Voice *voice)
{
    if (!voice->enroll_started || !voice->bus || !voice->owner)
        return;
    g_dbus_connection_call(voice->bus, voice->owner, WAKE_PATH, WAKE_IFACE, "CancelEnroll", NULL,
                           G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, WAKE_TIMEOUT, NULL, NULL, NULL);
    voice->enroll_busy = FALSE;
    finish_enroll_session(voice);
}

static void watch_start(Voice *voice)
{
    if (voice->watcher)
        return;
    voice->watcher = g_bus_watch_name(G_BUS_TYPE_SESSION, WAKE_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                      on_appeared, on_vanished, voice_ref(voice), voice_free);
}

static void voice_mapped(GtkWidget *widget, gpointer data)
{
    (void)widget;
    watch_start(data);
    read_all(data);
}

static void voice_unmapped(GtkWidget *widget, gpointer data)
{
    Voice *voice = data;
    (void)widget;
    enroll_cancel_if_needed(voice);
    if (voice->watcher) {
        g_bus_unwatch_name(voice->watcher);
        voice->watcher = 0;
    }
    detach(voice);
}

GtkWidget *build_voice_page(void)
{
    Voice *voice = g_new0(Voice, 1);
    GtkWidget *scrolled = gtk_scrolled_window_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GtkWidget *advanced = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);

    voice->refs = 1;
    voice->cancel = g_cancellable_new();
    voice->rows = g_ptr_array_new_with_free_func(row_free);
    voice->members = g_ptr_array_new_with_free_func(member_free);
    g_weak_ref_init(&voice->page, NULL);

    voice->keyword = GTK_DROP_DOWN(gtk_drop_down_new(NULL, NULL));
    voice->manage_keywords = GTK_BUTTON(gtk_button_new_with_label(_("Manage wake words")));
    voice->enabled = GTK_SWITCH(gtk_switch_new());
    voice->sound = GTK_SWITCH(gtk_switch_new());
    voice->debug = GTK_SWITCH(gtk_switch_new());
    voice->sherpa_threshold = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0.05, 0.99, 0.01));
    gtk_spin_button_set_digits(voice->sherpa_threshold, 2);
    gtk_spin_button_set_value(voice->sherpa_threshold, 0.20);
    voice->sherpa_score = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(0.1, 5.0, 0.1));
    gtk_spin_button_set_digits(voice->sherpa_score, 2);
    gtk_spin_button_set_value(voice->sherpa_score, 2.0);
    voice->speaker = GTK_SWITCH(gtk_switch_new());
    voice->guest = GTK_SWITCH(gtk_switch_new());
    voice->preload = GTK_SWITCH(gtk_switch_new());
    voice->state = GTK_LABEL(voice_label("", false));
    voice->gate = GTK_LABEL(voice_label("", false));
    voice->note = GTK_LABEL(voice_label("", false));
    voice->message = GTK_LABEL(voice_label("", false));

    gtk_widget_set_margin_start(box, 24);
    gtk_widget_set_margin_end(box, 24);
    gtk_widget_set_margin_top(box, 20);
    gtk_widget_set_margin_bottom(box, 24);
    {
        GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *title = voice_label(_("Voice"), true);
        gtk_widget_set_hexpand(title, true);
        voice->wake_badge = GTK_LABEL(gtk_label_new(""));
        gtk_label_set_xalign(voice->wake_badge, 1.0f);
        gtk_widget_set_valign(GTK_WIDGET(voice->wake_badge), GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(GTK_WIDGET(voice->wake_badge), "wake-badge");
        gtk_widget_set_visible(GTK_WIDGET(voice->wake_badge), FALSE);
        gtk_box_append(GTK_BOX(header), title);
        gtk_box_append(GTK_BOX(header), GTK_WIDGET(voice->wake_badge));
        gtk_box_append(GTK_BOX(box), header);
    }
    gtk_box_append(GTK_BOX(box), voice_row(_("Wake word"), GTK_WIDGET(voice->enabled)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Play sound when detected"), GTK_WIDGET(voice->sound)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Debug wake word"), GTK_WIDGET(voice->debug)));
    {
        GtkWidget *keyword_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_box_append(GTK_BOX(keyword_row), voice_row(_("Keyword"), GTK_WIDGET(voice->keyword)));
        gtk_widget_set_hexpand(GTK_WIDGET(voice->keyword), true);
        gtk_widget_set_valign(GTK_WIDGET(voice->manage_keywords), GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(keyword_row), GTK_WIDGET(voice->manage_keywords));
        gtk_box_append(GTK_BOX(box), keyword_row);
    }
    gtk_box_append(GTK_BOX(box), voice_row(_("Trigger threshold"), GTK_WIDGET(voice->sherpa_threshold)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Keyword boost score"), GTK_WIDGET(voice->sherpa_score)));
    gtk_box_append(GTK_BOX(box), voice_label(_("Lower threshold or higher boost score makes waking easier; adjust if false triggers occur."), false));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(voice->state));

    gtk_box_append(GTK_BOX(box), voice_label(_("Family voiceprints"), true));
    gtk_box_append(GTK_BOX(box), voice_row(_("Recognize family voices"), GTK_WIDGET(voice->speaker)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Allow guests to wake it"), GTK_WIDGET(voice->guest)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Keep the voice model in memory"), GTK_WIDGET(voice->preload)));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(voice->gate));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(voice->note));

    {
        GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *title = voice_label(_("Members"), true);
        gtk_widget_set_hexpand(title, true);
        voice->speaker_badge = GTK_LABEL(gtk_label_new(""));
        gtk_label_set_xalign(voice->speaker_badge, 1.0f);
        gtk_widget_set_valign(GTK_WIDGET(voice->speaker_badge), GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(GTK_WIDGET(voice->speaker_badge), "wake-badge");
        gtk_widget_set_visible(GTK_WIDGET(voice->speaker_badge), FALSE);
        gtk_box_append(GTK_BOX(header), title);
        gtk_box_append(GTK_BOX(header), GTK_WIDGET(voice->speaker_badge));
        gtk_box_append(GTK_BOX(box), header);
    }
    voice->member = GTK_DROP_DOWN(gtk_drop_down_new(NULL, NULL));
    voice->member_name = GTK_ENTRY(gtk_entry_new());
    voice->member_id = GTK_ENTRY(gtk_entry_new());
    gtk_entry_set_placeholder_text(voice->member_name, _("Name"));
    gtk_entry_set_placeholder_text(voice->member_id, _("Identifier"));
    voice->samples = GTK_SPIN_BUTTON(gtk_spin_button_new_with_range(5, 8, 1));
    gtk_spin_button_set_value(voice->samples, 6);
    voice->enroll_note = GTK_LABEL(voice_label("", false));
    voice->enroll_start = GTK_BUTTON(gtk_button_new_with_label(_("Enroll")));
    voice->enroll_save = GTK_BUTTON(gtk_button_new_with_label(_("Save voiceprint")));
    voice->enroll_again = GTK_BUTTON(gtk_button_new_with_label(_("Re-enroll")));
    gtk_widget_set_tooltip_text(GTK_WIDGET(voice->enroll_again),
                                _("Replace the template of the selected member for this keyword."));
    voice->enroll_cancel = GTK_BUTTON(gtk_button_new_with_label(_("Cancel enrollment")));
    voice->member_delete = GTK_BUTTON(gtk_button_new_with_label(_("Delete member")));
    gtk_box_append(GTK_BOX(box), voice_row(_("Member"), GTK_WIDGET(voice->member)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Name"), GTK_WIDGET(voice->member_name)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Identifier"), GTK_WIDGET(voice->member_id)));
    gtk_box_append(GTK_BOX(box), voice_row(_("Samples"), GTK_WIDGET(voice->samples)));
    {
        GtkWidget *enroll_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_widget_set_halign(enroll_buttons, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(enroll_buttons), GTK_WIDGET(voice->enroll_cancel));
        gtk_box_append(GTK_BOX(enroll_buttons), GTK_WIDGET(voice->enroll_start));
        gtk_box_append(GTK_BOX(enroll_buttons), GTK_WIDGET(voice->enroll_save));
        gtk_box_append(GTK_BOX(enroll_buttons), GTK_WIDGET(voice->member_delete));
        gtk_box_append(GTK_BOX(box), enroll_buttons);
    }
    {
        GtkWidget *again_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
        gtk_widget_set_halign(again_row, GTK_ALIGN_END);
        gtk_box_append(GTK_BOX(again_row), GTK_WIDGET(voice->enroll_again));
        gtk_box_append(GTK_BOX(box), again_row);
    }
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(voice->enroll_note));

    voice->expander = GTK_EXPANDER(gtk_expander_new(_("Advanced")));
    gtk_expander_set_child(voice->expander, advanced);
    voice->advanced = GTK_BOX(advanced);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(voice->expander));

    voice->restore = GTK_BUTTON(gtk_button_new_with_label(_("Recommended values")));
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(buttons), GTK_WIDGET(voice->restore));
    gtk_box_append(GTK_BOX(box), buttons);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(voice->message));

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), box);
    g_object_set_data_full(G_OBJECT(scrolled), "voice", voice, voice_free);
    g_weak_ref_set(&voice->page, scrolled);

    g_signal_connect(voice->enabled, "notify::active", G_CALLBACK(switch_changed), voice);
    g_signal_connect(voice->sound, "notify::active", G_CALLBACK(switch_changed), voice);
    g_signal_connect(voice->debug, "notify::active", G_CALLBACK(switch_changed), voice);
    g_signal_connect(voice->guest, "notify::active", G_CALLBACK(switch_changed), voice);
    g_signal_connect(voice->preload, "notify::active", G_CALLBACK(switch_changed), voice);
    g_signal_connect(voice->speaker, "notify::active", G_CALLBACK(speaker_changed), voice);
    g_signal_connect(voice->sherpa_threshold, "value-changed", G_CALLBACK(spin_changed), voice);
    g_signal_connect(voice->sherpa_score, "value-changed", G_CALLBACK(spin_changed), voice);
    g_signal_connect(voice->keyword, "notify::selected", G_CALLBACK(keyword_changed), voice);
    g_signal_connect(voice->manage_keywords, "clicked", G_CALLBACK(manage_keywords_clicked), voice);
    g_signal_connect(voice->member, "notify::selected", G_CALLBACK(member_changed), voice);
    g_signal_connect(voice->enroll_start, "clicked", G_CALLBACK(enroll_start_clicked), voice);
    g_signal_connect(voice->enroll_again, "clicked", G_CALLBACK(enroll_again_clicked), voice);
    g_signal_connect(voice->enroll_save, "clicked", G_CALLBACK(enroll_save_clicked), voice);
    g_signal_connect(voice->enroll_cancel, "clicked", G_CALLBACK(enroll_cancel_clicked), voice);
    g_signal_connect(voice->member_delete, "clicked", G_CALLBACK(member_delete_clicked), voice);
    g_signal_connect(voice->restore, "clicked", G_CALLBACK(restore_clicked), voice);
    g_signal_connect(scrolled, "map", G_CALLBACK(voice_mapped), voice);
    g_signal_connect(scrolled, "unmap", G_CALLBACK(voice_unmapped), voice);
    sensitivity(voice);
    refresh_state(voice);
    return scrolled;
}

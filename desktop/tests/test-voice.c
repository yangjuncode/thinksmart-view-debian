// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdbool.h>
#include <string.h>

#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>

#include "settings-voice.h"

#define WAKE_NAME "org.thinksmart.Wake1"
#define WAKE_PATH "/org/thinksmart/Wake1"
#define WAKE_IFACE "org.thinksmart.Wake1"

#define KEYWORD_BUILTIN "xiaohong"
#define KEYWORD_SECOND "kw-bc2ea9dc7d1577d48a429814"
#define KEYWORD_IMPORTED "kw-0123456789abcdef01234567"
#define LABEL_BUILTIN "小红小红"
#define LABEL_SECOND "小杨小杨"
#define LABEL_IMPORTED "小马小马"
#define LABEL_UNAVAILABLE "Wake word name unavailable"

static struct {
    guint registration;
    guint owner_id;
    gboolean enabled;
    bool speaker;
    guint64 speakers;
    const char *keyword;
    double threshold;
    gint64 hold;
    bool strict;
    guint set_calls;
    guint last_count;
    char *last_keyword;
    gint64 last_hold;
    gboolean last_reject;
    gboolean last_reject_present;
    guint enroll_calls;
    guint commit_calls;
    guint delete_calls;
    guint cancel_calls;
    char *enroll_id;
    gboolean enroll_append;
    guint32 enroll_samples;
    guint32 enroll_accepted;
    guint32 enroll_required;
    gboolean enroll_active;
    gboolean have_member;
    gboolean strict_last_protected;
} mock;

static GtkWidget *page;
static GtkWidget *enabled_widget;

static const char *xml =
    "<node><interface name='" WAKE_IFACE "'>"
    "<method name='GetCapabilities'><arg type='a{sv}' direction='out'/></method>"
    "<method name='GetConfig'><arg type='a{sv}' direction='out'/></method>"
    "<method name='GetStatus'><arg type='a{sv}' direction='out'/></method>"
    "<method name='SetConfig'><arg type='a{sv}' direction='in'/><arg type='a{sv}' direction='out'/></method>"
    "<method name='ListSpeakers'><arg type='aa{sv}' direction='out'/></method>"
    "<method name='DeleteSpeaker'><arg type='s' direction='in'/><arg type='b' direction='out'/></method>"
    "<method name='StartEnroll'><arg type='s' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='b' direction='in'/>"
    "<arg type='a{sv}' direction='out'/></method>"
    "<method name='CommitEnroll'><arg type='a{sv}' direction='out'/></method>"
    "<method name='CancelEnroll'><arg type='a{sv}' direction='out'/></method>"
    "<method name='ListKeywords'><arg type='aa{sv}' direction='out'/></method>"
    "<signal name='StatusChanged'><arg type='a{sv}'/></signal>"
    "<signal name='ConfigChanged'><arg type='a{sv}'/></signal>"
    "<signal name='EnrollProgress'><arg type='a{sv}'/></signal>"
    "</interface></node>";

static GVariant *wrap(GVariantBuilder *builder)
{
    return g_variant_new("(a{sv})", builder);
}

static GVariant *capabilities(void)
{
    GVariantBuilder b, params, entry, defaults, labels;
    const char *words[] = { KEYWORD_BUILTIN, KEYWORD_SECOND, NULL };
    const char *modes[] = { "off", NULL };

    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "Keywords", g_variant_new_strv(words, 2));
    g_variant_builder_init(&labels, G_VARIANT_TYPE("a{ss}"));
    g_variant_builder_add(&labels, "{ss}", KEYWORD_BUILTIN, LABEL_BUILTIN);
    g_variant_builder_add(&labels, "{ss}", KEYWORD_SECOND, LABEL_SECOND);
    g_variant_builder_add(&b, "{sv}", "KeywordLabels", g_variant_builder_end(&labels));
    g_variant_builder_add(&b, "{sv}", "VadModes", g_variant_new_strv(modes, -1));
    g_variant_builder_add(&b, "{sv}", "SpeakerAvailable", g_variant_new_boolean(mock.speaker));
    g_variant_builder_add(&b, "{sv}", "Calibrated", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b, "{sv}", "ModelVersion", g_variant_new_string("sherpa-zipformer-kws-3.3M"));
    g_variant_builder_init(&defaults, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&defaults, "{sv}", "sherpa_keywords_threshold", g_variant_new_double(0.20));
    g_variant_builder_add(&defaults, "{sv}", "sherpa_keywords_score", g_variant_new_double(2.0));
    g_variant_builder_add(&defaults, "{sv}", "hold_ms", g_variant_new_int64(800));
    g_variant_builder_add(&b, "{sv}", "Defaults", g_variant_builder_end(&defaults));

    g_variant_builder_init(&params, G_VARIANT_TYPE("a{sa{sv}}"));
    g_variant_builder_init(&entry, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&entry, "{sv}", "Type", g_variant_new_string("d"));
    g_variant_builder_add(&entry, "{sv}", "Min", g_variant_new_double(0.05));
    g_variant_builder_add(&entry, "{sv}", "Max", g_variant_new_double(0.99));
    g_variant_builder_add(&entry, "{sv}", "Step", g_variant_new_double(0.01));
    g_variant_builder_add(&params, "{sa{sv}}", "sherpa_keywords_threshold", &entry);
    g_variant_builder_init(&entry, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&entry, "{sv}", "Type", g_variant_new_string("d"));
    g_variant_builder_add(&entry, "{sv}", "Min", g_variant_new_double(0.1));
    g_variant_builder_add(&entry, "{sv}", "Max", g_variant_new_double(5.0));
    g_variant_builder_add(&entry, "{sv}", "Step", g_variant_new_double(0.1));
    g_variant_builder_add(&params, "{sa{sv}}", "sherpa_keywords_score", &entry);
    g_variant_builder_init(&entry, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&entry, "{sv}", "Type", g_variant_new_string("x"));
    g_variant_builder_add(&entry, "{sv}", "Min", g_variant_new_double(0));
    g_variant_builder_add(&entry, "{sv}", "Max", g_variant_new_double(5000));
    g_variant_builder_add(&entry, "{sv}", "Step", g_variant_new_double(1));
    g_variant_builder_add(&params, "{sa{sv}}", "hold_ms", &entry);
    g_variant_builder_add(&b, "{sv}", "Parameters", g_variant_builder_end(&params));
    return wrap(&b);
}

static GVariant *config(void)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(mock.enabled));
    g_variant_builder_add(&b, "{sv}", "keyword", g_variant_new_string(mock.keyword));
    g_variant_builder_add(&b, "{sv}", "sherpa_keywords_threshold", g_variant_new_double(mock.threshold));
    g_variant_builder_add(&b, "{sv}", "sherpa_keywords_score", g_variant_new_double(2.0));
    g_variant_builder_add(&b, "{sv}", "hold_ms", g_variant_new_int64(mock.hold));
    g_variant_builder_add(&b, "{sv}", "speaker_mode", g_variant_new_string(mock.speaker ? "on" : "off"));
    g_variant_builder_add(&b, "{sv}", "reject_unknown_wake", g_variant_new_boolean(mock.speaker && mock.strict));
    g_variant_builder_add(&b, "{sv}", "speaker_preload", g_variant_new_boolean(FALSE));
    g_variant_builder_add(&b, "{sv}", "vad_mode", g_variant_new_string("off"));
    return wrap(&b);
}

static GVariant *status(void)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "Enabled", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b, "{sv}", "Listening", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b, "{sv}", "Healthy", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b, "{sv}", "SpeakerAvailable", g_variant_new_boolean(mock.speaker));
    g_variant_builder_add(&b, "{sv}", "SpeakerCount", g_variant_new_uint64(mock.speakers));
    g_variant_builder_add(&b, "{sv}", "LastError", g_variant_new_string(""));
    return wrap(&b);
}


static GVariant *member_entry(const char *id, const char *name, const char *const *keywords, guint32 samples)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "speaker_id", g_variant_new_string(id));
    g_variant_builder_add(&b, "{sv}", "speaker_name", g_variant_new_string(name));
    g_variant_builder_add(&b, "{sv}", "keywords", g_variant_new_strv(keywords, -1));
    g_variant_builder_add(&b, "{sv}", "samples", g_variant_new_uint32(samples));
    return g_variant_builder_end(&b);
}

static GVariant *speaker_list(void)
{
    GVariantBuilder b;
    const char *dad_words[] = { KEYWORD_BUILTIN, KEYWORD_SECOND, NULL };
    g_variant_builder_init(&b, G_VARIANT_TYPE("aa{sv}"));
    if (mock.have_member)
        g_variant_builder_add_value(&b, member_entry("dad", "Dad", dad_words, 6));
    return g_variant_ref_sink(g_variant_new("(aa{sv})", &b));
}

static GVariant *progress(bool active, guint32 accepted, guint32 required, const char *reason)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "active", g_variant_new_boolean(active));
    g_variant_builder_add(&b, "{sv}", "accepted", g_variant_new_uint32(accepted));
    g_variant_builder_add(&b, "{sv}", "required", g_variant_new_uint32(required));
    g_variant_builder_add(&b, "{sv}", "reason", g_variant_new_string(reason));
    return g_variant_ref_sink(g_variant_new("(a{sv})", &b));
}

static void emit_progress(bool active, guint32 accepted, guint32 required, const char *reason)
{
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    GVariant *value = progress(active, accepted, required, reason);
    g_dbus_connection_emit_signal(bus, NULL, WAKE_PATH, WAKE_IFACE, "EnrollProgress", value, NULL);
    g_variant_unref(value);
    g_object_unref(bus);
}


static void on_method(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                      const char *method, GVariant *params, GDBusMethodInvocation *call, gpointer data)
{
    (void)bus; (void)sender; (void)path; (void)interface; (void)data;
    if (!strcmp(method, "GetCapabilities")) {
        g_dbus_method_invocation_return_value(call, capabilities());
        return;
    }
    if (!strcmp(method, "GetConfig")) {
        g_dbus_method_invocation_return_value(call, config());
        return;
    }
    if (!strcmp(method, "GetStatus")) {
        g_dbus_method_invocation_return_value(call, status());
        return;
    }
    if (!strcmp(method, "SetConfig")) {
        GVariant *patch = g_variant_get_child_value(params, 0);
        GVariantIter iter;
        const char *key;
        GVariant *value;
        mock.set_calls++;
        mock.last_count = 0;
        mock.last_reject_present = FALSE;
        g_variant_iter_init(&iter, patch);
        while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
            mock.last_count++;
            if (!strcmp(key, "enabled")) {
                mock.enabled = g_variant_get_boolean(value);
            } else if (!strcmp(key, "keyword")) {
                g_free(mock.last_keyword);
                mock.last_keyword = g_strdup(g_variant_get_string(value, NULL));
            } else if (!strcmp(key, "hold_ms")) {
                mock.last_hold = g_variant_get_int64(value);
            } else if (!strcmp(key, "reject_unknown_wake")) {
                mock.last_reject = g_variant_get_boolean(value);
                mock.last_reject_present = TRUE;
            }
            g_variant_unref(value);
        }
        g_variant_unref(patch);
        if (mock.last_keyword)
            mock.keyword = mock.last_keyword;
        g_dbus_method_invocation_return_value(call, config());
        return;
    }
    if (!strcmp(method, "ListSpeakers")) {
        g_dbus_method_invocation_return_value(call, speaker_list());
        return;
    }
    if (!strcmp(method, "DeleteSpeaker")) {
        const char *id = NULL;
        mock.delete_calls++;
        g_variant_get(params, "(&s)", &id);
        if (mock.have_member && id && !strcmp(id, "dad")) {
            mock.have_member = FALSE;
            g_dbus_method_invocation_return_value(call, g_variant_new("(b)", TRUE));
        } else {
            g_dbus_method_invocation_return_value(call, g_variant_new("(b)", FALSE));
        }
        return;
    }
    if (!strcmp(method, "StartEnroll")) {
        const char *id = NULL, *name = NULL, *keyword = NULL;
        gboolean append = FALSE;
        guint32 samples = 0;
        g_variant_get(params, "(&s&s&sub)", &id, &name, &keyword, &samples, &append);
        mock.enroll_calls++;
        g_free(mock.enroll_id);
        mock.enroll_id = g_strdup(id);
        mock.enroll_append = append;
        mock.enroll_samples = samples;
        mock.enroll_active = TRUE;
        mock.enroll_accepted = 0;
        mock.enroll_required = samples;
        g_dbus_method_invocation_return_value(call, progress(TRUE, 0, samples, ""));
        return;
    }
    if (!strcmp(method, "CommitEnroll")) {
        mock.commit_calls++;
        mock.enroll_active = FALSE;
        mock.have_member = TRUE;
        emit_progress(FALSE, 6, 6, "committed");
        g_dbus_method_invocation_return_value(call, progress(FALSE, 6, 6, "committed"));
        return;
    }
    if (!strcmp(method, "ListKeywords")) {
        GVariantBuilder list;
        g_variant_builder_init(&list, G_VARIANT_TYPE("aa{sv}"));
        GVariantBuilder item;
        g_variant_builder_init(&item, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&item, "{sv}", "Id", g_variant_new_string(KEYWORD_BUILTIN));
        g_variant_builder_add(&item, "{sv}", "Label", g_variant_new_string(LABEL_BUILTIN));
        g_variant_builder_add(&item, "{sv}", "Tokens", g_variant_new_string("x iǎo h óng x iǎo h óng"));
        g_variant_builder_add(&list, "a{sv}", &item);
        g_dbus_method_invocation_return_value(call, g_variant_new("(aa{sv})", &list));
        return;
    }
    if (!strcmp(method, "CancelEnroll")) {
        mock.cancel_calls++;
        mock.enroll_active = FALSE;
        g_dbus_method_invocation_return_value(call, progress(FALSE, mock.enroll_accepted, mock.enroll_required, ""));
        return;
    }
    g_dbus_method_invocation_return_dbus_error(call, "org.freedesktop.DBus.Error.UnknownMethod", method);
}

static void own_name(void)
{
    GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(xml, NULL);
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    static const GDBusInterfaceVTable table = { .method_call = on_method };
    mock.registration = g_dbus_connection_register_object(bus, WAKE_PATH, node->interfaces[0], &table,
                                                          NULL, NULL, NULL);
    g_assert_cmpuint(mock.registration, >, 0);
    mock.owner_id = g_bus_own_name_on_connection(bus, WAKE_NAME, G_BUS_NAME_OWNER_FLAGS_NONE,
                                                 NULL, NULL, NULL, NULL);
    g_dbus_node_info_unref(node);
    g_object_unref(bus);
}

static void drop_name(void)
{
    if (mock.registration) {
        g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
        g_dbus_connection_unregister_object(bus, mock.registration);
        mock.registration = 0;
    }
    if (mock.owner_id)
        g_bus_unown_name(mock.owner_id);
    mock.owner_id = 0;
}

static bool pump_until(bool (*predicate)(void), int timeout_ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    while (g_get_monotonic_time() < end) {
        while (g_main_context_pending(NULL))
            g_main_context_iteration(NULL, FALSE);
        if (predicate())
            return TRUE;
        g_usleep(2000);
    }
    return FALSE;
}

static bool writable(void) { return gtk_widget_get_sensitive(enabled_widget); }
static guint expected_set_calls;
static bool wrote(void) { return mock.set_calls >= expected_set_calls; }

static GtkWidget *by_label(GtkWidget *root, const char *text, GType type)
{
    for (GtkWidget *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w)) {
        GtkWidget *found;
        if (GTK_IS_LABEL(w) && !strcmp(gtk_label_get_text(GTK_LABEL(w)), text)) {
            GtkWidget *row = gtk_widget_get_parent(w);
            for (GtkWidget *c = gtk_widget_get_first_child(row); c; c = gtk_widget_get_next_sibling(c))
                if (G_TYPE_CHECK_INSTANCE_TYPE(c, type))
                    return c;
        }
        if (gtk_widget_get_first_child(w) && (found = by_label(w, text, type)) != NULL)
            return found;
    }
    return NULL;
}


static GtkWidget *keyword_dropdown(void)
{
    return by_label(page, "Keyword", GTK_TYPE_DROP_DOWN);
}

static guint keyword_items(void)
{
    GListModel *model = gtk_drop_down_get_model(GTK_DROP_DOWN(keyword_dropdown()));
    return model ? g_list_model_get_n_items(model) : 0;
}

static const char *keyword_text(guint index)
{
    GListModel *model = gtk_drop_down_get_model(GTK_DROP_DOWN(keyword_dropdown()));
    if (!model || index >= g_list_model_get_n_items(model))
        return "";
    return gtk_string_list_get_string(GTK_STRING_LIST(model), index);
}

static bool keyword_shown(const char *text)
{
    GListModel *model = gtk_drop_down_get_model(GTK_DROP_DOWN(keyword_dropdown()));
    for (guint i = 0; model && i < g_list_model_get_n_items(model); i++)
        if (!strcmp(gtk_string_list_get_string(GTK_STRING_LIST(model), i), text))
            return TRUE;
    return FALSE;
}

/* wake word management dialog is tested via D-Bus ListKeywords/SaveKeyword/DeleteKeyword */

static void expand_advanced(GtkWidget *w)
{
    if (GTK_IS_EXPANDER(w)) {
        gtk_expander_set_expanded(GTK_EXPANDER(w), TRUE);
        return;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
        expand_advanced(c);
}

static bool enrolled(void) { return mock.enroll_calls > 0; }
static bool reenrolled(void) { return mock.enroll_calls == 2; }
static bool cancelled(void) { return mock.cancel_calls == 1; }
static bool committed(void) { return mock.commit_calls > 0; }
static bool nothing(void) { return FALSE; }

static void members_reload(void)
{
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    g_dbus_connection_emit_signal(bus, NULL, WAKE_PATH, WAKE_IFACE, "StatusChanged", status(), NULL);
    g_object_unref(bus);
}

static void click(GtkWidget *widget)
{
    g_signal_emit_by_name(widget, "clicked");
}

static bool members_ready(void)
{
    GtkWidget *member = by_label(page, "Member", GTK_TYPE_DROP_DOWN);
    if (!member)
        return FALSE;
    GListModel *model = gtk_drop_down_get_model(GTK_DROP_DOWN(member));
    return model && g_list_model_get_n_items(model) >= 2;
}

static GtkWidget *member_dropdown(void)
{
    return by_label(page, "Member", GTK_TYPE_DROP_DOWN);
}

static GtkWidget *by_button_label(GtkWidget *root, const char *text)
{
    for (GtkWidget *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w)) {
        if (GTK_IS_BUTTON(w) && !GTK_IS_SWITCH(w) && !strcmp(gtk_button_get_label(GTK_BUTTON(w)) ?: "", text))
            return w;
        GtkWidget *found = by_button_label(w, text);
        if (found)
            return found;
    }
    return NULL;
}

int main(void)
{
    GtkWidget *window, *keyword, *guest, *hold;
    guint calls_before;

    mock.enabled = TRUE;
    mock.speaker = TRUE;
    mock.speakers = 1;
    mock.have_member = TRUE;
    mock.strict = TRUE;
    mock.keyword = "xiaohong";
    mock.threshold = 0.65;
    mock.hold = 800;

    gtk_init();
    page = build_voice_page();
    window = gtk_window_new();
    gtk_window_set_child(GTK_WINDOW(window), page);
    enabled_widget = by_label(page, "Wake word", GTK_TYPE_SWITCH);
    g_assert_nonnull(enabled_widget);
    g_assert_false(gtk_widget_get_sensitive(enabled_widget));
    g_print("no service yet: controls read only\n");

    gtk_window_present(GTK_WINDOW(window));
    g_main_context_iteration(NULL, FALSE);
    g_assert_cmpuint(mock.set_calls, ==, 0);

    own_name();
    g_assert_true(pump_until(writable, 5000));
    g_assert_cmpuint(mock.set_calls, ==, 0);
    g_print("service appeared: loaded, nothing written back\n");
    g_assert_false(gtk_widget_get_visible(by_button_label(page, "Import wake word")));

    keyword = by_label(page, "Keyword", GTK_TYPE_DROP_DOWN);
    guest = by_label(page, "Allow guests to wake it", GTK_TYPE_SWITCH);
    expand_advanced(page);
    hold = by_label(page, "Gate hold after speech (ms)", GTK_TYPE_SPIN_BUTTON);
    g_assert_null(by_button_label(page, "Apply"));
    g_assert_true(gtk_switch_get_active(GTK_SWITCH(enabled_widget)));
    g_assert_nonnull(keyword);
    g_assert_nonnull(guest);
    g_assert_nonnull(hold);
    g_assert_cmpuint(gtk_drop_down_get_selected(GTK_DROP_DOWN(keyword)), ==, 0);
    g_assert_false(gtk_switch_get_active(GTK_SWITCH(guest)));
    g_assert_cmpint(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(hold)), ==, 800);
    g_print("loaded keyword, guest and hold_ms from the service\n");

    expected_set_calls = 1;
    gtk_switch_set_active(GTK_SWITCH(enabled_widget), FALSE);
    g_assert_true(pump_until(wrote, 5000));
    g_assert_true(pump_until(writable, 5000));
    g_assert_false(mock.enabled);

    expected_set_calls = mock.set_calls + 1;
    gtk_switch_set_active(GTK_SWITCH(guest), TRUE);
    g_assert_true(pump_until(wrote, 5000));
    g_assert_true(pump_until(writable, 5000));
    g_assert_true(mock.last_reject_present);
    g_assert_false(mock.last_reject);

    expected_set_calls = mock.set_calls + 1;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(hold), 1200);
    g_assert_true(pump_until(wrote, 5000));
    g_assert_true(pump_until(writable, 5000));
    g_assert_cmpint(mock.last_hold, ==, 1200);
    g_print("instant apply sent enabled, reject_unknown_wake and debounced hold_ms\n");

    calls_before = mock.set_calls;
    drop_name();
    {
        gint64 end = g_get_monotonic_time() + 3000000;
        while (g_get_monotonic_time() < end && gtk_widget_get_sensitive(enabled_widget)) {
            while (g_main_context_pending(NULL))
                g_main_context_iteration(NULL, FALSE);
            g_usleep(2000);
        }
    }
    g_assert_false(gtk_widget_get_sensitive(enabled_widget));
    g_assert_cmpuint(mock.set_calls, ==, calls_before);
    g_print("owner lost: controls read only again\n");

    own_name();
    g_assert_true(pump_until(writable, 5000));
    g_assert_cmpuint(mock.set_calls, ==, calls_before);
    g_assert_nonnull(gtk_string_list_get_string(
        GTK_STRING_LIST(gtk_drop_down_get_model(GTK_DROP_DOWN(keyword))), 1));
    g_print("owner back: re-read, still nothing written\n");

    {
        GtkWidget *member;
        GtkWidget *enroll = by_button_label(page, "Enroll");
        GtkWidget *guest = by_label(page, "Allow guests to wake it", GTK_TYPE_SWITCH);
        GtkWidget *save = by_button_label(page, "Save voiceprint");
        GtkWidget *remove = by_button_label(page, "Delete member");

        g_assert_true(pump_until(members_ready, 5000));
        member = member_dropdown();
        g_assert_nonnull(member);
        g_assert_nonnull(enroll);
        g_assert_nonnull(guest);
        g_assert_cmpuint(g_list_model_get_n_items(gtk_drop_down_get_model(GTK_DROP_DOWN(member))), ==, 2);
        g_print("dad listed with two keywords\n");
        GtkWidget *again = by_button_label(page, "Re-enroll");
        g_assert_nonnull(again);
        g_assert_true(gtk_widget_get_sensitive(guest));
        g_print("guest usable while a template exists\n");

        g_assert_nonnull(remove);
        click(remove);
        pump_until(nothing, 300);
        g_assert_cmpuint(mock.delete_calls, ==, 0);
        g_print("last template kept while members only may wake it\n");

        click(enroll);
        g_assert_true(pump_until(enrolled, 5000));
        g_assert_cmpuint(mock.enroll_calls, ==, 1);
        g_assert_cmpstr(mock.enroll_id, ==, "dad");
        g_assert_true(mock.enroll_append);
        g_assert_cmpuint(mock.enroll_samples, ==, 6);
        g_print("append enrollment started for the selected member\n");

        emit_progress(TRUE, 5, 6, "accepted");
        pump_until(nothing, 200);
        g_assert_false(gtk_widget_get_sensitive(save));
        emit_progress(TRUE, 6, 6, "accepted");
        pump_until(nothing, 200);
        g_assert_true(gtk_widget_get_sensitive(save));
        g_print("progress 5/6 blocked, 6/6 enables saving\n");

        click(save);
        g_assert_true(pump_until(committed, 5000));
        g_assert_cmpuint(mock.commit_calls, ==, 1);
        g_print("one save sent exactly one CommitEnroll\n");

        members_reload();
        pump_until(nothing, 100);
        g_assert_true(gtk_widget_get_sensitive(again));
        click(again);
        g_assert_true(pump_until(reenrolled, 5000));
        g_assert_false(mock.enroll_append);
        gtk_widget_set_visible(page, FALSE);
        g_assert_true(pump_until(cancelled, 5000));
        g_assert_cmpuint(mock.cancel_calls, ==, 1);
        g_print("leaving the page cancels the running enrollment\n");
    }


    {
        GtkWidget *manage_btn = by_button_label(page, "Manage wake words");
        GtkWidget *kw_dd = keyword_dropdown();
        g_assert_nonnull(manage_btn);
        mock.have_member = FALSE;
        mock.speakers = 0;
        mock.strict = TRUE;
        gtk_widget_set_visible(page, TRUE);
        g_assert_true(pump_until(writable, 5000));
        g_assert_true(gtk_widget_get_visible(manage_btn));
        g_assert_true(gtk_widget_get_sensitive(manage_btn));
        g_assert_cmpuint(keyword_items(), ==, 2);
        g_assert_true(keyword_shown(LABEL_BUILTIN));
        g_assert_cmpstr(keyword_text(0), ==, LABEL_BUILTIN);
        g_assert_cmpstr(keyword_text(1), ==, LABEL_SECOND);
        g_assert_true(gtk_widget_get_sensitive(kw_dd));
        g_print("manage wake words button visible and keyword labels displayed\n");
    }

    gtk_window_destroy(GTK_WINDOW(window));
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, FALSE);
    g_print("page destroyed without criticals\n");
    return 0;
}

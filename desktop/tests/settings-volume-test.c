// SPDX-License-Identifier: GPL-3.0-or-later
// GLib regression test for asynchronous, serialized volume writes and display-page-only volume polling.
#include <limits.h>

static char *test_screenctl(void);
#define SCREENCTL (test_screenctl())
#define main thinksmart_settings_application_main
#include "../src/thinksmart-settings.c"
#undef main

GtkWidget *build_voice_page(void)
{
    return NULL;
}

static char screenctl_path[PATH_MAX];
static char test_directory[PATH_MAX];

static char *test_screenctl(void)
{
    return screenctl_path;
}

static char *read_log(const char *path)
{
    char *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL))
        return g_strdup("");
    return contents;
}

static gboolean log_contains(const char *path, const char *needle)
{
    g_autofree char *contents = read_log(path);
    return strstr(contents, needle) != NULL;
}

static int count_log_lines(const char *path, const char *needle)
{
    g_autofree char *contents = read_log(path);
    char **lines = g_strsplit(contents, "\n", -1);
    int count = 0;
    for (size_t i = 0; lines[i]; i++) {
        if (!strcmp(lines[i], needle))
            count++;
    }
    g_strfreev(lines);
    return count;
}

static void pump_for(unsigned int milliseconds)
{
    const gint64 end = g_get_monotonic_time() + (gint64)milliseconds * 1000;
    while (g_get_monotonic_time() < end) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(2000);
    }
}

static gboolean pump_until_line(const char *path, const char *needle, unsigned int timeout_ms)
{
    const gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    while (g_get_monotonic_time() < end) {
        g_main_context_iteration(NULL, FALSE);
        if (log_contains(path, needle))
            return TRUE;
        g_usleep(2000);
    }
    return FALSE;
}

static gboolean pump_until_line_count(const char *path, const char *needle, int wanted, unsigned int timeout_ms)
{
    const gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    while (g_get_monotonic_time() < end) {
        g_main_context_iteration(NULL, FALSE);
        if (count_log_lines(path, needle) >= wanted)
            return TRUE;
        g_usleep(2000);
    }
    return FALSE;
}

static gboolean pump_until_write_idle(SettingsApp *app, unsigned int timeout_ms)
{
    const gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    while (g_get_monotonic_time() < end) {
        g_main_context_iteration(NULL, FALSE);
        if (!app->volume_write_process)
            return TRUE;
        g_usleep(2000);
    }
    return FALSE;
}

static SettingsApp *test_app_new(void)
{
    SettingsApp *app = g_new0(SettingsApp, 1);
    app->refs = 1;
    app->cancel = g_cancellable_new();
    app->gapp = g_application_new(NULL, G_APPLICATION_DEFAULT_FLAGS);
    return app;
}

static void test_app_free(SettingsApp *app)
{
    GApplication *gapp = app->gapp;
    g_clear_handle_id(&app->volume_source, g_source_remove);
    g_clear_handle_id(&app->volume_refresh_source, g_source_remove);
    if (app->volume_read_cancel)
        g_cancellable_cancel(app->volume_read_cancel);
    for (unsigned int i = 0; i < 100 && app->volume_read_process; i++) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(2000);
    }
    g_assert_null(app->volume_read_process);
    g_assert_null(app->volume_write_process);
    settings_free(app);
    g_object_unref(gapp);
}

static void remove_log_state(const char *log)
{
    char path[PATH_MAX];
    unlink(log);
    g_snprintf(path, sizeof(path), "%s.running", log);
    unlink(path);
    g_snprintf(path, sizeof(path), "%s.max-parallel", log);
    unlink(path);
    g_snprintf(path, sizeof(path), "%s.lock", log);
    rmdir(path);
    g_snprintf(path, sizeof(path), "%s/write-release", test_directory);
    unlink(path);
}

static char *test_log_path(void)
{
    static char path[PATH_MAX];
    g_snprintf(path, sizeof(path), "%s/activity.log", test_directory);
    remove_log_state(path);
    return g_strdup(path);
}

static void set_fake_delay(const char *delay)
{
    char path[PATH_MAX];
    g_snprintf(path, sizeof(path), "%s/write-delay", test_directory);
    g_assert_true(g_file_set_contents(path, delay, -1, NULL));
}

static void release_fake_writes(void)
{
    char path[PATH_MAX];
    g_snprintf(path, sizeof(path), "%s/write-release", test_directory);
    g_assert_true(g_file_set_contents(path, "released", -1, NULL));
}

static int read_integer_file(const char *path, int fallback)
{
    g_autofree char *contents = NULL;
    if (!g_file_get_contents(path, &contents, NULL, NULL))
        return fallback;
    return atoi(contents);
}

static int max_parallel_writes(const char *log)
{
    char path[PATH_MAX];
    g_snprintf(path, sizeof(path), "%s.max-parallel", log);
    return read_integer_file(path, 0);
}

static void test_parse_volume_percent(void)
{
    int value = -1;
    g_assert_true(parse_volume_percent_text("42\n", &value));
    g_assert_cmpint(value, ==, 42);
    g_assert_true(parse_volume_percent_text("0\n", &value));
    g_assert_cmpint(value, ==, 0);
    g_assert_true(parse_volume_percent_text("100\n", &value));
    g_assert_cmpint(value, ==, 100);
    g_assert_false(parse_volume_percent_text("", &value));
    g_assert_false(parse_volume_percent_text("nonsense\n", &value));
    g_assert_false(parse_volume_percent_text("42x\n", &value));
    g_assert_false(parse_volume_percent_text("-1\n", &value));
    g_assert_false(parse_volume_percent_text("101\n", &value));
}

static void test_serialized_writes(void)
{
    g_autofree char *log = test_log_path();
    SettingsApp *app = test_app_new();
    set_fake_delay("2");

    volume_write_note_value(app, 10);
    volume_write_note_value(app, 20);
    volume_write_note_value(app, 30);
    g_assert_true(pump_until_line(log, "write-start 30\n", 1400));
    g_assert_false(log_contains(log, "write-start 10\n"));
    g_assert_false(log_contains(log, "write-start 20\n"));

    volume_write_note_value(app, 40);
    /* The first write is release-gated, so the 450 ms debounce for 40 certainly expires in flight. */
    pump_for(500);
    g_assert_cmpuint(app->volume_source, ==, 0);
    g_assert_nonnull(app->volume_write_process);
    g_assert_true(app->volume_write_pending);
    g_assert_false(log_contains(log, "write-end 30\n"));
    volume_write_note_value(app, 50);
    volume_write_note_value(app, 60);
    release_fake_writes();
    g_assert_true(pump_until_line(log, "write-end 60\n", 2500));
    g_assert_true(pump_until_write_idle(app, 500));
    {
        g_autofree char *contents = read_log(log);
        g_assert_cmpstr(contents, ==,
            "write-start 30\n"
            "write-end 30\n"
            "write-start 60\n"
            "write-end 60\n");
    }
    g_assert_cmpint(max_parallel_writes(log), ==, 1);
    g_assert_false(app->volume_write_pending);
    g_assert_null(app->volume_write_process);
    test_app_free(app);
}

static void test_spawn_failure_keeps_pending(void)
{
    g_autofree char *log = test_log_path();
    SettingsApp *app = test_app_new();
    char valid_path[PATH_MAX];
    set_fake_delay("0.05");
    g_strlcpy(valid_path, screenctl_path, sizeof(valid_path));
    g_strlcpy(screenctl_path, "/definitely/not/thinksmart-screen", sizeof(screenctl_path));

    g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "could not write volume*");
    volume_write_note_value(app, 70);
    pump_for(550);
    g_test_assert_expected_messages();
    g_assert_true(app->volume_write_pending);
    g_assert_null(app->volume_write_process);
    g_assert_cmpstr(read_log(log), ==, "");

    g_strlcpy(screenctl_path, valid_path, sizeof(screenctl_path));
    volume_write_note_value(app, 80);
    volume_flush(app);
    release_fake_writes();
    g_assert_true(pump_until_line(log, "write-end 80\n", 1500));
    g_assert_true(pump_until_write_idle(app, 500));
    {
        g_autofree char *contents = read_log(log);
        g_assert_cmpstr(contents, ==,
            "write-start 80\n"
            "write-end 80\n");
    }
    g_assert_cmpint(max_parallel_writes(log), ==, 1);
    g_assert_false(app->volume_write_pending);
    test_app_free(app);
}

static void test_cancelled_read_lifetime(void)
{
    g_autofree char *log = test_log_path();
    SettingsApp *app = test_app_new();
    GApplication *gapp = app->gapp;
    GSubprocess *process_weak = NULL;
    set_fake_delay("0.05");

    app->refs++;
    volume_polling_set_page(app, "display");
    g_assert_true(pump_until_line(log, "get volume_percent\n", 500));
    g_assert_nonnull(app->volume_read_process);
    process_weak = app->volume_read_process;
    g_object_add_weak_pointer(G_OBJECT(process_weak), (gpointer *)&process_weak);

    volume_polling_set_page(app, "wifi");
    settings_free(app);
    g_assert_cmpint(app->refs, ==, 2);
    for (unsigned int i = 0; i < 200 && app->volume_read_process; i++) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(2000);
    }
    g_assert_null(app->volume_read_process);
    g_assert_cmpint(app->refs, ==, 1);
    pump_for(50);
    g_assert_null(process_weak);
    settings_free(app);
    g_object_unref(gapp);
}

static void test_display_page_only_polling(void)
{
    g_autofree char *log = test_log_path();
    SettingsApp *app;
    int count_at_switch;
    app = test_app_new();
    set_fake_delay("0.01");

    volume_polling_set_page(app, "wifi");
    pump_for(1150);
    g_assert_cmpint(count_log_lines(log, "get volume_percent"), ==, 0);

    volume_polling_set_page(app, "display");
    g_assert_true(pump_until_line_count(log, "get volume_percent", 2, 1800));
    volume_polling_set_page(app, "wifi");
    count_at_switch = count_log_lines(log, "get volume_percent");
    pump_for(1250);
    g_assert_cmpint(count_log_lines(log, "get volume_percent"), ==, count_at_switch);
    test_app_free(app);
}

int main(int argc, char **argv)
{
    const char *fake = getenv("THINKSMART_SETTINGS_TEST_SCREENCTL");
    char directory_template[] = "/tmp/thinksmart-settings-volume-test.XXXXXX";
    char *directory;
    int result;

    if (!fake || !realpath(fake, screenctl_path)) {
        fprintf(stderr, "missing THINKSMART_SETTINGS_TEST_SCREENCTL\n");
        return 2;
    }
    directory = mkdtemp(directory_template);
    if (!directory || !realpath(directory, test_directory)) {
        fprintf(stderr, "cannot create test directory\n");
        return 2;
    }
    {
        char log[PATH_MAX];
        g_snprintf(log, sizeof(log), "%s/activity.log", test_directory);
        g_setenv("THINKSMART_SETTINGS_TEST_LOG", log, TRUE);
        g_snprintf(log, sizeof(log), "%s/write-delay", test_directory);
        g_setenv("THINKSMART_SETTINGS_TEST_DELAY_FILE", log, TRUE);
        g_snprintf(log, sizeof(log), "%s/write-release", test_directory);
        g_setenv("THINKSMART_SETTINGS_TEST_RELEASE_FILE", log, TRUE);
        g_setenv("THINKSMART_SETTINGS_TEST_DELAY", "0.05", TRUE);
    }
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/settings-volume/parse-volume-percent", test_parse_volume_percent);
    g_test_add_func("/settings-volume/serialized-writes", test_serialized_writes);
    g_test_add_func("/settings-volume/spawn-failure-keeps-pending", test_spawn_failure_keeps_pending);
    g_test_add_func("/settings-volume/cancelled-read-lifetime", test_cancelled_read_lifetime);
    g_test_add_func("/settings-volume/display-page-only-polling", test_display_page_only_polling);
    result = g_test_run();
    {
        char path[PATH_MAX];
        g_snprintf(path, sizeof(path), "%s/activity.log", test_directory);
        remove_log_state(path);
        g_snprintf(path, sizeof(path), "%s/write-delay", test_directory);
        unlink(path);
        g_snprintf(path, sizeof(path), "%s/write-release", test_directory);
        unlink(path);
    }
    rmdir(test_directory);
    return result;
}

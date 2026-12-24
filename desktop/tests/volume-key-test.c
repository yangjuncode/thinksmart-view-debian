// SPDX-License-Identifier: GPL-3.0-or-later
// Test harness for the hardware volume mapping and programmable volume-key chord logic. It creates a private
// mkdtemp directory, chdirs into it, and uses only relative state paths plus one absolute fake-amixer.sh argv[0].
static const char *test_amixer_path(void);
#define AMIXER_PATH (test_amixer_path())
#define AUDIO_DEFAULTS_PATH "audio-defaults"
#define VOLUME_STATE_DIR "state"
#define VOLUME_STATE_PATH "state/volume"
#define VOLUME_LOCK_PATH "volume-lock"
#define VOLUME_MODE_PATH "volume-mode"
#define main screen_daemon_main
#include "../src/thinksmart-screen.c"
#undef main

#define TEST_AMIXER_RAW_PATH "fake-amixer-raw"
#define TEST_AMIXER_FAIL_PATH "fake-amixer-fail"
#define TEST_AMIXER_FAIL_CSET_PATH "fake-amixer-fail-cset"
#define TEST_AMIXER_CSET_ECHO_PATH "fake-amixer-cset-echo"
#define TEST_AMIXER_LOG_PATH "fake-amixer-log"
#define TEST_ENVIRONMENT_MARKER "relative-paths-v1"

static int failures;
static char amixer_path[PATH_MAX];

static const char *test_amixer_path(void)
{
    return amixer_path;
}

static void die(const char *message)
{
    fprintf(stderr, "volume-key-test: %s\n", message);
    exit(2);
}

static void check(bool condition, const char *name)
{
    if (!condition) {
        fprintf(stderr, "FAIL %s\n", name);
        failures++;
    }
}

static bool write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    ssize_t length;
    if (fd < 0)
        return false;
    length = write(fd, text, strlen(text));
    close(fd);
    return length == (ssize_t)strlen(text);
}

static bool copy_file(const char *source, const char *destination)
{
    char buffer[4096];
    const int in = open(source, O_RDONLY);
    if (in < 0)
        return false;
    const int out = open(destination, O_WRONLY | O_CREAT | O_EXCL, 0700);
    if (out < 0) {
        close(in);
        return false;
    }
    bool ok = true;
    for (;;) {
        const ssize_t count = read(in, buffer, sizeof(buffer));
        if (count < 0) {
            if (errno == EINTR)
                continue;
            ok = false;
            break;
        }
        if (!count)
            break;
        ssize_t written = 0;
        while (written < count) {
            const ssize_t part = write(out, buffer + written, (size_t)(count - written));
            if (part <= 0) {
                ok = false;
                break;
            }
            written += part;
        }
        if (!ok)
            break;
    }
    if (close(in) != 0 || close(out) != 0)
        ok = false;
    return ok && chmod(destination, 0700) == 0;
}

static const char *fake_amixer_source(void)
{
    const char *configured = getenv("THINKSMART_VOLUME_TEST_FAKE_AMIXER");
    const char *candidates[3] = { configured, "desktop/tests/fake-amixer.sh", "fake-amixer.sh" };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        const char *path = candidates[i];
        const char *base;
        if (!path)
            continue;
        base = strrchr(path, '/');
        base = base ? base + 1 : path;
        if (!strcmp(base, "fake-amixer.sh") && access(path, R_OK) == 0)
            return path;
    }
    return NULL;
}

static void remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *dir = opendir(path);
    if (!dir)
        return;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry)
            break;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        char child[PATH_MAX];
        if (snprintf(child, sizeof(child), "%s/%s", path, entry->d_name) >= (int)sizeof(child))
            continue;
        remove_tree(child);
    }
    closedir(dir);
    rmdir(path);
}

static bool read_text_file(const char *path, char *buffer, size_t size)
{
    int fd;
    ssize_t length;
    if (!size)
        return false;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    length = read(fd, buffer, size - 1);
    close(fd);
    if (length < 0)
        return false;
    buffer[length] = '\0';
    return true;
}

static int read_raw_file(void)
{
    char buffer[32] = "";
    int fd = open(TEST_AMIXER_RAW_PATH, O_RDONLY);
    if (fd < 0)
        return -1;
    if (read(fd, buffer, sizeof(buffer) - 1) <= 0) {
        close(fd);
        return -1;
    }
    close(fd);
    return atoi(buffer);
}

static int read_saved_file(void)
{
    char buffer[32] = "";
    int fd = open(VOLUME_STATE_PATH, O_RDONLY);
    if (fd < 0)
        return -1;
    if (read(fd, buffer, sizeof(buffer) - 1) <= 0) {
        close(fd);
        return -1;
    }
    close(fd);
    return atoi(buffer);
}

static void reset_fake_volume(int raw, bool keep_saved)
{
    char text[16];
    snprintf(text, sizeof(text), "%d\n", raw);
    if (!keep_saved)
        unlink(VOLUME_STATE_PATH);
    unlink(VOLUME_LOCK_PATH);
    unlink(TEST_AMIXER_FAIL_PATH);
    unlink(TEST_AMIXER_FAIL_CSET_PATH);
    unlink(TEST_AMIXER_CSET_ECHO_PATH);
    unlink(TEST_AMIXER_LOG_PATH);
    write_text(TEST_AMIXER_RAW_PATH, text);
}

static void expect_raw_pair(const char *expected, const char *name)
{
    char buffer[64];
    bool ok = read_text_file(TEST_AMIXER_RAW_PATH, buffer, sizeof(buffer));
    if (ok)
        trim(buffer);
    check(ok && !strcmp(buffer, expected), name);
}

static int count_log_command(const char *command)
{
    char buffer[512];
    char copy[512];
    int count = 0;
    char *saveptr = NULL;
    char *line;
    if (!read_text_file(TEST_AMIXER_LOG_PATH, buffer, sizeof(buffer)))
        return 0;
    snprintf(copy, sizeof(copy), "%s", buffer);
    for (line = strtok_r(copy, "\n", &saveptr); line; line = strtok_r(NULL, "\n", &saveptr)) {
        if (!strcmp(line, command))
            count++;
    }
    return count;
}

static void test_state(struct state *state, const char *up, const char *down, const char *both)
{
    memset(state, 0, sizeof(*state));
    config_defaults(&state->config);
    snprintf(state->config.volume_up_action, sizeof(state->config.volume_up_action), "%s", up);
    snprintf(state->config.volume_down_action, sizeof(state->config.volume_down_action), "%s", down);
    snprintf(state->config.volume_both_action, sizeof(state->config.volume_both_action), "%s", both);
}

static void tap_key(struct state *state, int key)
{
    volume_key_event(state, key, 1);
    volume_key_event(state, key, 0);
}

static void expect_state(int percent, const char *name)
{
    const int raw = volume_percent_to_raw(percent);
    check(read_raw_file() == raw, name);
    check(read_saved_file() == percent, name);
}

int main(void)
{
    struct state state;
    char original_cwd[PATH_MAX];
    char directory_template[] = ".volume-key-test.XXXXXX";
    const char *fake_source = fake_amixer_source();
    char *directory = NULL;
    int original_fd = -1;

    if (!fake_source)
        die("cannot find a readable fake-amixer.sh fixture");
    if (!getcwd(original_cwd, sizeof(original_cwd)))
        die("cannot read the current directory");
    original_fd = open(original_cwd, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (original_fd < 0)
        die("cannot hold the original directory");
    directory = mkdtemp(directory_template);
    if (!directory)
        die("cannot create the private test directory");
    if (chmod(directory, 0700) != 0)
        die("cannot make the private test directory private");
    if (snprintf(amixer_path, sizeof(amixer_path), "%s/%s/fake-amixer.sh",
                 original_cwd, directory) >= (int)sizeof(amixer_path))
        die("fake amixer path is too long");
    if (!copy_file(fake_source, amixer_path))
        die("cannot copy fake-amixer.sh into the private test directory");
    if (chdir(directory) != 0)
        die("cannot enter the private test directory");
    if (mkdir(VOLUME_STATE_DIR, 0700) != 0)
        die("cannot create the private volume state directory");
    if (!write_text(VOLUME_MODE_PATH, "0\n"))
        die("cannot create the private volume mode file");
    if (setenv("THINKSMART_VOLUME_KEY_TEST", TEST_ENVIRONMENT_MARKER, 1) != 0)
        die("cannot set the dedicated test environment marker");

    /* The real daemon ignores SIGCHLD; volume actions must still be able to run amixer. */
    signal(SIGCHLD, SIG_IGN);

    check(config_value_valid("volume_up_action", "volume-up"), "up accepts volume-up");
    check(config_value_valid("volume_down_action", "volume-down"), "down accepts volume-down");
    check(!config_value_valid("volume_up_action", "volume-down"), "up rejects volume-down");
    check(!config_value_valid("volume_down_action", "volume-up"), "down rejects volume-up");
    check(!config_value_valid("volume_both_action", "volume-up"), "both rejects volume-up");
    check(!config_value_valid("volume_both_action", "volume-down"), "both rejects volume-down");

    reset_fake_volume(61, false);
    {
        int percent = -1;
        check(volume_get_percent(&percent) == 0 && percent == 40, "read maps raw sixty-one to forty percent");
        check(read_saved_file() == -1, "read-only volume query does not write volume state");
    }

    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    tap_key(&state, KEY_VOLUMEUP);
    expect_state(45, "volume up adds five percent");
    tap_key(&state, KEY_VOLUMEDOWN);
    expect_state(40, "volume down subtracts five percent");

    reset_fake_volume(0, false);
    test_state(&state, "volume-up", "volume-down", "none");
    tap_key(&state, KEY_VOLUMEDOWN);
    expect_state(0, "volume down clamps at zero");
    tap_key(&state, KEY_VOLUMEUP);
    expect_state(5, "volume up leaves zero");
    tap_key(&state, KEY_VOLUMEDOWN);
    expect_state(0, "volume down returns to zero");

    {
        static const int low_raws[] = { 1, 11, 22 };
        for (size_t i = 0; i < sizeof(low_raws) / sizeof(low_raws[0]); i++) {
            reset_fake_volume(low_raws[i], false);
            test_state(&state, "volume-up", "volume-down", "none");
            tap_key(&state, KEY_VOLUMEDOWN);
            expect_state(0, "low nonzero raw is written back to zero at the lower clamp");
            expect_raw_pair("0,0", "lower clamp write restores symmetric zero");
        }
    }

    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    write_text(TEST_AMIXER_RAW_PATH, "60,61\n");
    {
        int percent = -1;
        check(volume_get_percent(&percent) == 0 && percent == 40,
              "asymmetric channels read as their rounded mean");
    }
    tap_key(&state, KEY_VOLUMEDOWN);
    expect_state(35, "volume down from asymmetric channels uses their rounded mean");
    expect_raw_pair("59,59", "volume write restores symmetric channels");

    reset_fake_volume(85, false);
    tap_key(&state, KEY_VOLUMEUP);
    expect_state(100, "volume up clamps at hundred");
    tap_key(&state, KEY_VOLUMEDOWN);
    expect_state(95, "volume down leaves hundred");
    tap_key(&state, KEY_VOLUMEUP);
    tap_key(&state, KEY_VOLUMEUP);
    expect_state(100, "volume up returns to and clamps at hundred");

    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    tap_key(&state, KEY_VOLUMEUP);
    expect_state(45, "verified volume up saves the new percent");
    expect_raw_pair("63,63", "verified volume up writes symmetric channels");
    check(count_log_command("cget") == 1, "verified write does not read back with a second cget");
    check(count_log_command("cset") == 1, "verified write sends one cset");

    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    write_text(TEST_AMIXER_CSET_ECHO_PATH, "62,62\n");
    tap_key(&state, KEY_VOLUMEUP);
    check(read_saved_file() == -1, "mismatched cset echo is not saved as verified");
    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    write_text(TEST_AMIXER_CSET_ECHO_PATH, "63,62\n");
    tap_key(&state, KEY_VOLUMEUP);
    check(read_saved_file() == -1, "asymmetric cset echo is not saved as verified");

    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    {
        char output[2048];
        char values[] = "63,63";
        char *argv[] = {
            (char *)AMIXER_PATH, (char *)"-c", (char *)AMIXER_CARD,
            (char *)"cset", (char *)AMP_VOLUME_CONTROL, values, NULL,
        };
        check(argv[0][0] == '/' && strstr(argv[0], "/fake-amixer.sh"), "amixer argv zero is the absolute fixture path");
        write_text(TEST_AMIXER_FAIL_CSET_PATH, "1\n");
        check(run_amixer(argv, output, sizeof(output)) < 0, "failed cset exit status is not hidden by SIGCHLD");
        unlink(TEST_AMIXER_FAIL_CSET_PATH);
    }
    volume_key_event(&state, KEY_VOLUMEUP, 1);
    volume_key_event(&state, KEY_VOLUMEDOWN, 1);
    volume_key_event(&state, KEY_VOLUMEUP, 0);
    volume_key_event(&state, KEY_VOLUMEDOWN, 0);
    check(read_raw_file() == 61, "combination does not run either volume action");
    check(read_saved_file() == -1, "combination does not write volume state");

    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "none", "none");
    tap_key(&state, KEY_VOLUMEDOWN);
    check(read_raw_file() == 61, "unassigned down key does not lower volume");
    test_state(&state, "none", "volume-down", "none");
    tap_key(&state, KEY_VOLUMEUP);
    check(read_raw_file() == 61, "unassigned up key does not raise volume");

    unlink(VOLUME_MODE_PATH);
    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    tap_key(&state, KEY_VOLUMEUP);
    check(read_raw_file() == 61, "missing hardware driver does not move amplifier");
    check(read_saved_file() == -1, "missing hardware driver does not write volume state");
    write_text(VOLUME_MODE_PATH, "0\n");

    {
        static const char *const softvol_configs[] = {
            "VOLUME_CONTROL=softvol\n",
            "VOLUME_CONTROL=\"softvol\"\n",
            "VOLUME_CONTROL=softvol # amplifier must stay untouched\n",
        };
        for (size_t i = 0; i < sizeof(softvol_configs) / sizeof(softvol_configs[0]); i++) {
            write_text(AUDIO_DEFAULTS_PATH, softvol_configs[i]);
            reset_fake_volume(61, false);
            tap_key(&state, KEY_VOLUMEUP);
            check(read_raw_file() == 61, "softvol mode does not move amplifier");
            check(read_saved_file() == -1, "softvol mode does not write amplifier volume state");
        }
        unlink(AUDIO_DEFAULTS_PATH);
    }

    write_text(AUDIO_DEFAULTS_PATH, "VOLUME_CONTROL=softvol\nVOLUME_CONTROL=amplifier\n");
    reset_fake_volume(61, false);
    test_state(&state, "volume-up", "volume-down", "none");
    tap_key(&state, KEY_VOLUMEUP);
    expect_state(45, "a later amplifier VOLUME_CONTROL re-enables hardware volume");

    write_text(AUDIO_DEFAULTS_PATH, "VOLUME_CONTROL=amplifier\nVOLUME_CONTROL=softvol\n");
    reset_fake_volume(61, false);
    tap_key(&state, KEY_VOLUMEUP);
    check(read_raw_file() == 61, "a later softvol VOLUME_CONTROL disables hardware volume");
    check(read_saved_file() == -1, "a later softvol VOLUME_CONTROL does not write amplifier state");
    unlink(AUDIO_DEFAULTS_PATH);

    if (!failures)
        puts("volume_key_tests=pass\n");
    if (fchdir(original_fd) == 0) {
        close(original_fd);
        remove_tree(directory);
    }
    return failures ? 1 : 0;
}

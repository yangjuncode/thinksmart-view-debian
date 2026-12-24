// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrea Mattera
// Screen, proximity, brightness and programmable volume-key daemon for the ThinkSmart View touch desktop.
// The daemon only blanks the display; it never suspends, powers off or reboots the system.
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "proximity.h"
#include "ext-idle-notify-v1.h"
#include "wlr-output-power-management-unstable-v1.h"

#define CONFIG_PATH "/etc/thinksmart/screen.conf"
#define CONFIG_TMP_PATH "/etc/thinksmart/.screen.conf.tmp"
#define PID_PATH "/run/thinksmart-screen.pid"
#define LOCK_PATH "/run/thinksmart-screen.lock"
#define CONFIG_LOCK_PATH "/run/thinksmart-screen-config.lock"
#define BACKLIGHT_DIR "/sys/class/backlight/backlight"
#define BACKLIGHT_PATH BACKLIGHT_DIR "/brightness"
#define BACKLIGHT_MAX_PATH BACKLIGHT_DIR "/max_brightness"
#define HOME_ACTION "/usr/local/sbin/thinksmart-home.sh"
#define SETTINGS_APP "/usr/local/bin/thinksmart-settings"
#ifndef AMIXER_PATH
#define AMIXER_PATH "/usr/bin/amixer"
#endif
#ifndef AMIXER_CARD
#define AMIXER_CARD "cd18781y"
#endif
#ifndef AMP_VOLUME_CONTROL
#define AMP_VOLUME_CONTROL "name=Speaker Amp Master Playback Volume"
#endif
#ifndef AUDIO_DEFAULTS_PATH
#define AUDIO_DEFAULTS_PATH "/etc/default/thinksmart-audio"
#endif
#ifndef VOLUME_STATE_DIR
#define VOLUME_STATE_DIR "/var/lib/thinksmart"
#endif
#ifndef VOLUME_STATE_PATH
#define VOLUME_STATE_PATH VOLUME_STATE_DIR "/volume"
#endif
#ifndef VOLUME_MODE_PATH
#define VOLUME_MODE_PATH "/sys/module/snd_soc_tas5782m/parameters/volume_mode"
#endif
#ifndef VOLUME_LOCK_PATH
#define VOLUME_LOCK_PATH "/run/thinksmart-volume.lock"
#endif

#define MAX_INPUT_DEVICES 32
#define PROXIMITY_ON_MS 1000
#define PROXIMITY_OFF_MS 500
#define BRIGHTNESS_SAVE_DELAY_MS 1500
#define NO_DEADLINE LLONG_MAX

#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)

struct config {
    int idle_timeout_ms;
    int proximity_enabled;
    int proximity_enter_raw;
    int proximity_exit_raw;
    char blank_mode[16];
    int backlight_blank;
    int brightness_percent;
    char volume_up_action[256];
    char volume_down_action[256];
    char volume_both_action[256];
};

struct output_power {
    struct wl_list link;
    struct state *state;
    uint32_t registry_name;
    struct wl_output *output;
    struct zwlr_output_power_v1 *power;
    bool failed;
    int mode;
    int32_t transform;
};

struct input_device {
    int fd;
    char path[128];
    bool volume_up;
    bool volume_down;
    bool grabbed;
};

struct state {
    struct config config;

    struct wl_display *display;
    struct wl_registry *registry;
    struct zwlr_output_power_manager_v1 *power_manager;
    struct ext_idle_notifier_v1 *idle_notifier;
    uint32_t idle_notifier_version;
    struct wl_seat *seat;
    struct ext_idle_notification_v1 *idle_notification;
    struct wl_list outputs;

    bool input_idle;
    bool idle_timeout_pending;
    long long last_input_activity_ms;
    long long last_presence_ms;

    bool blanked;
    int blank_method; /* 0 none, 1 DPMS, 2 backlight */
    uint32_t requested_power_mode;
    int preblank_brightness;
    bool brightness_update_pending;

    char proximity_dir[PATH_MAX];
    bool proximity_present;
    int proximity_enter_streak;
    int proximity_exit_streak;
    bool proximity_missing_logged;
    long long next_proximity_ms;

    struct input_device inputs[MAX_INPUT_DEVICES];
    int input_count;
    long long next_input_scan_ms;
    bool key_up_pressed;
    bool key_down_pressed;
    bool key_combo_triggered;
    long long key_up_since_ms;
    long long key_down_since_ms;
    long long volume_ignore_until_ms;

    long long brightness_save_at_ms;
    bool debug;
};

static volatile sig_atomic_t reload_pending;
static volatile sig_atomic_t quit_pending;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void trim(char *s)
{
    char *end;
    while (isspace((unsigned char)*s))
        memmove(s, s + 1, strlen(s));
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
}

static void config_defaults(struct config *config)
{
    memset(config, 0, sizeof(*config));
    config->idle_timeout_ms = 120000;
    config->proximity_enabled = 1;
    /* IIO counts after thinksmart-light's 9T/8-pulse setup: about 35 at rest, 60-100 for a hand at 30 cm. */
    config->proximity_enter_raw = 55;
    config->proximity_exit_raw = 42;
    snprintf(config->blank_mode, sizeof(config->blank_mode), "dpms");
    config->backlight_blank = 10;
    config->brightness_percent = 75;
    snprintf(config->volume_up_action, sizeof(config->volume_up_action), "none");
    snprintf(config->volume_down_action, sizeof(config->volume_down_action), "none");
    snprintf(config->volume_both_action, sizeof(config->volume_both_action), "home");
}

static int parse_int(const char *value, int fallback)
{
    char *end = NULL;
    long result = strtol(value, &end, 10);
    if (!end || end == value)
        return fallback;
    return (int)result;
}

static bool strict_int(const char *value, long *result)
{
    char *end = NULL;
    long parsed;
    if (!value || !*value)
        return false;
    parsed = strtol(value, &end, 10);
    if (!end || end == value || *end != '\0')
        return false;
    *result = parsed;
    return true;
}

static int parse_bool(const char *value, int fallback)
{
    if (!strcmp(value, "1") || !strcasecmp(value, "yes") || !strcasecmp(value, "true") || !strcasecmp(value, "on"))
        return 1;
    if (!strcmp(value, "0") || !strcasecmp(value, "no") || !strcasecmp(value, "false") || !strcasecmp(value, "off"))
        return 0;
    return fallback;
}

static void copy_value(char *target, size_t size, const char *value)
{
    if (!value || !*value)
        value = "none";
    snprintf(target, size, "%s", value);
}

static void config_sanitize(struct config *config)
{
    if (config->idle_timeout_ms < 0)
        config->idle_timeout_ms = 0;
    if (config->idle_timeout_ms > 86400000)
        config->idle_timeout_ms = 86400000;
    config->proximity_enabled = !!config->proximity_enabled;
    if (config->proximity_enter_raw < 1)
        config->proximity_enter_raw = 1;
    if (config->proximity_exit_raw < 0)
        config->proximity_exit_raw = 0;
    if (config->proximity_exit_raw >= config->proximity_enter_raw)
        config->proximity_exit_raw = config->proximity_enter_raw - 1;
    if (strcmp(config->blank_mode, "backlight") != 0)
        snprintf(config->blank_mode, sizeof(config->blank_mode), "dpms");
    if (config->backlight_blank < 0)
        config->backlight_blank = 0;
    if (config->brightness_percent < 1)
        config->brightness_percent = 1;
    if (config->brightness_percent > 100)
        config->brightness_percent = 100;
}

static void config_apply_pair(struct config *config, const char *key, const char *value)
{
    if (!strcmp(key, "idle_timeout_ms"))
        config->idle_timeout_ms = parse_int(value, config->idle_timeout_ms);
    else if (!strcmp(key, "proximity_enabled"))
        config->proximity_enabled = parse_bool(value, config->proximity_enabled);
    else if (!strcmp(key, "proximity_enter_raw"))
        config->proximity_enter_raw = parse_int(value, config->proximity_enter_raw);
    else if (!strcmp(key, "proximity_exit_raw"))
        config->proximity_exit_raw = parse_int(value, config->proximity_exit_raw);
    else if (!strcmp(key, "blank_mode"))
        copy_value(config->blank_mode, sizeof(config->blank_mode), value);
    else if (!strcmp(key, "backlight_blank"))
        config->backlight_blank = parse_int(value, config->backlight_blank);
    else if (!strcmp(key, "brightness_percent"))
        config->brightness_percent = parse_int(value, config->brightness_percent);
    else if (!strcmp(key, "volume_up_action"))
        copy_value(config->volume_up_action, sizeof(config->volume_up_action), value);
    else if (!strcmp(key, "volume_down_action"))
        copy_value(config->volume_down_action, sizeof(config->volume_down_action), value);
    else if (!strcmp(key, "volume_both_action"))
        copy_value(config->volume_both_action, sizeof(config->volume_both_action), value);
}

static bool config_key_known(const char *key)
{
    static const char *const keys[] = {
        "idle_timeout_ms",
        "proximity_enabled",
        "proximity_enter_raw",
        "proximity_exit_raw",
        "blank_mode",
        "backlight_blank",
        "brightness_percent",
        "volume_up_action",
        "volume_down_action",
        "volume_both_action",
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (!strcmp(key, keys[i]))
            return true;
    }
    return false;
}

static bool action_valid(const char *value)
{
    static const char *const actions[] = {
        "none", "home", "settings", "screen-toggle", "brightness-up", "brightness-down",
        "volume-up", "volume-down",
    };
    for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
        if (!strcmp(value, actions[i]))
            return true;
    }
    return strncmp(value, "command:", 8) == 0 && value[8] != '\0';
}

static bool config_value_valid(const char *key, const char *value)
{
    struct config test;
    if (!config_key_known(key) || !value || !*value)
        return false;
    if (!strncmp(key, "volume_", 7)) {
        if ((!strcmp(key, "volume_up_action") && !strcmp(value, "volume-down")) ||
            (!strcmp(key, "volume_down_action") && !strcmp(value, "volume-up")) ||
            (!strcmp(key, "volume_both_action") &&
             (!strcmp(value, "volume-up") || !strcmp(value, "volume-down"))))
            return false;
        return action_valid(value);
    }
    if (!strcmp(key, "blank_mode"))
        return !strcmp(value, "dpms") || !strcmp(value, "backlight");
    config_defaults(&test);
    config_apply_pair(&test, key, value);
    config_sanitize(&test);
    {
        long number;
        if (!strcmp(key, "idle_timeout_ms"))
            return strict_int(value, &number) && number >= 0 && number <= 86400000;
        if (!strcmp(key, "proximity_enter_raw"))
            return strict_int(value, &number) && number >= 1 && number <= 100000;
        if (!strcmp(key, "proximity_exit_raw"))
            return strict_int(value, &number) && number >= 0 && number <= 100000;
        if (!strcmp(key, "backlight_blank"))
            return strict_int(value, &number) && number >= 0 && number <= 100000;
        if (!strcmp(key, "brightness_percent"))
            return strict_int(value, &number) && number >= 1 && number <= 100;
    }
    if (!strcmp(key, "proximity_enabled"))
        return !strcmp(value, "0") || !strcmp(value, "1") || !strcasecmp(value, "yes") ||
               !strcasecmp(value, "no") || !strcasecmp(value, "true") || !strcasecmp(value, "false") ||
               !strcasecmp(value, "on") || !strcasecmp(value, "off");
    return true;
}

static void config_load(struct config *config, const char *path)
{
    char line[512];
    FILE *file;

    config_defaults(config);
    file = fopen(path, "r");
    if (!file) {
        config_sanitize(config);
        return;
    }
    while (fgets(line, sizeof(line), file)) {
        char *key, *value;
        trim(line);
        if (!*line || *line == '#')
            continue;
        key = line;
        value = strchr(line, '=');
        if (!value)
            continue;
        *value++ = '\0';
        trim(key);
        trim(value);
        if (config_key_known(key))
            config_apply_pair(config, key, value);
    }
    fclose(file);
    config_sanitize(config);
}

static void config_print_value(const struct config *config, const char *key)
{
    if (!strcmp(key, "idle_timeout_ms"))
        printf("%d\n", config->idle_timeout_ms);
    else if (!strcmp(key, "proximity_enabled"))
        printf("%d\n", config->proximity_enabled);
    else if (!strcmp(key, "proximity_enter_raw"))
        printf("%d\n", config->proximity_enter_raw);
    else if (!strcmp(key, "proximity_exit_raw"))
        printf("%d\n", config->proximity_exit_raw);
    else if (!strcmp(key, "blank_mode"))
        printf("%s\n", config->blank_mode);
    else if (!strcmp(key, "backlight_blank"))
        printf("%d\n", config->backlight_blank);
    else if (!strcmp(key, "brightness_percent"))
        printf("%d\n", config->brightness_percent);
    else if (!strcmp(key, "volume_up_action"))
        printf("%s\n", config->volume_up_action);
    else if (!strcmp(key, "volume_down_action"))
        printf("%s\n", config->volume_down_action);
    else if (!strcmp(key, "volume_both_action"))
        printf("%s\n", config->volume_both_action);
}

static void config_list(const struct config *config)
{
    static const char *const keys[] = {
        "idle_timeout_ms", "proximity_enabled", "proximity_enter_raw", "proximity_exit_raw",
        "blank_mode", "backlight_blank", "brightness_percent", "volume_up_action",
        "volume_down_action", "volume_both_action",
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        printf("%s=", keys[i]);
        config_print_value(config, keys[i]);
    }
}

static const char *keyboard_key(const char *key)
{
    if (!strcmp(key, "keyboard_backend"))
        return "backend";
    if (!strcmp(key, "keyboard_suggestions"))
        return "suggestions";
    return NULL;
}

#ifndef KEYBOARD_PATH
#define KEYBOARD_PATH "/etc/thinksmart/keyboard.conf"
#endif

static int run_amixer(char *const argv[], char *output, size_t output_size)
{
    int pipefd[2];
    pid_t pid;
    pid_t waited;
    size_t used = 0;
    int status = 0;
    struct sigaction old_action;
    struct sigaction default_action = { .sa_handler = SIG_DFL };
    bool waitable = false;

    if (output_size)
        output[0] = '\0';
    if (pipe(pipefd) < 0)
        return -1;
    sigemptyset(&default_action.sa_mask);
    /* The daemon ignores SIGCHLD so fire-and-forget helpers do not become zombies, but Linux then
       auto-reaps this child before waitpid(). Make only this short fork/wait cycle waitable. */
    waitable = sigaction(SIGCHLD, &default_action, &old_action) == 0;
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        if (waitable)
            sigaction(SIGCHLD, &old_action, NULL);
        return -1;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO)
            close(pipefd[1]);
        execv(AMIXER_PATH, argv);
        _exit(127);
    }
    close(pipefd[1]);
    for (;;) {
        char buffer[512];
        ssize_t count = read(pipefd[0], buffer, sizeof(buffer));
        if (count < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (!count)
            break;
        if (output_size && used + 1 < output_size) {
            size_t copy = (size_t)count;
            if (copy > output_size - used - 1)
                copy = output_size - used - 1;
            memcpy(output + used, buffer, copy);
            used += copy;
            output[used] = '\0';
        }
    }
    close(pipefd[0]);
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waitable) {
        sigaction(SIGCHLD, &old_action, NULL);
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;
    }
    if (waited != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return -1;
    return 0;
}

static bool parse_amixer_raw_pair(const char *output, int *left, int *right)
{
    const char *values = strstr(output, ": values=");
    char *end = NULL;
    long first, second;
    if (!values)
        return false;
    values += strlen(": values=");
    first = strtol(values, &end, 10);
    if (end == values || *end != ',')
        return false;
    values = end + 1;
    second = strtol(values, &end, 10);
    if (end == values)
        return false;
    if (first < 0 || first > 85 || second < 0 || second > 85)
        return false;
    *left = (int)first;
    *right = (int)second;
    return true;
}

static bool shell_value_is_softvol(char *value)
{
    char *end;
    trim(value);
    if (*value == '\'' || *value == '"') {
        const char quote = *value++;
        end = strchr(value, quote);
        if (!end)
            return false;
        *end = '\0';
        return !strcmp(value, "softvol");
    }
    for (end = value; *end; end++) {
        if (isspace((unsigned char)*end)) {
            *end = '\0';
            break;
        }
    }
    return !strcmp(value, "softvol");
}

static bool softvol_volume_configured(void)
{
    char line[256];
    FILE *file = fopen(AUDIO_DEFAULTS_PATH, "r");
    bool softvol = false;
    if (!file)
        return false;
    while (fgets(line, sizeof(line), file)) {
        char *value;
        trim(line);
        if (!*line || *line == '#')
            continue;
        value = strchr(line, '=');
        if (!value)
            continue;
        *value++ = '\0';
        trim(line);
        if (!strcmp(line, "VOLUME_CONTROL"))
            softvol = shell_value_is_softvol(value);
    }
    fclose(file);
    return softvol;
}

static bool hardware_volume_available(void)
{
    return access(VOLUME_MODE_PATH, F_OK) == 0 &&
           !softvol_volume_configured();
}

static int volume_percent_to_raw(int percent)
{
    if (percent <= 0)
        return 0;
    return (450 + 4 * percent + 5) / 10;
}

static int volume_raw_to_percent(int raw)
{
    const long estimate_twice = (long)(raw - 45) * 5;
    int best = 0;
    int best_difference = INT_MAX;
    long best_tie = LONG_MAX;
    if (raw <= 0)
        return 0;
    for (int percent = 0; percent <= 100; percent++) {
        const int difference = abs(volume_percent_to_raw(percent) - raw);
        const long tie = labs((long)percent * 2 - estimate_twice);
        if (difference < best_difference || (difference == best_difference && tie < best_tie)) {
            best = percent;
            best_difference = difference;
            best_tie = tie;
        }
    }
    return best;
}

static bool read_saved_volume(int *percent)
{
    char buffer[64];
    int fd = open(VOLUME_STATE_PATH, O_RDONLY | O_CLOEXEC);
    ssize_t length;
    long value;
    if (fd < 0)
        return false;
    length = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if (length <= 0)
        return false;
    buffer[length] = '\0';
    trim(buffer);
    if (!strict_int(buffer, &value) || value < 0 || value > 100)
        return false;
    *percent = (int)value;
    return true;
}

static int volume_lock(void)
{
    int fd = open(VOLUME_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void volume_unlock(int fd)
{
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

static bool amplifier_read_raw(int *raw)
{
    char output[2048];
    char *argv[] = {
        (char *)AMIXER_PATH, (char *)"-c", (char *)AMIXER_CARD,
        (char *)"cget", (char *)AMP_VOLUME_CONTROL, NULL,
    };
    int left, right;
    if (!hardware_volume_available())
        return false;
    if (run_amixer(argv, output, sizeof(output)) < 0)
        return false;
    if (!parse_amixer_raw_pair(output, &left, &right))
        return false;
    *raw = (left + right + 1) / 2;
    return true;
}

static bool amplifier_write_raw(int raw)
{
    char output[2048];
    char values[32];
    char *argv[] = {
        (char *)AMIXER_PATH, (char *)"-c", (char *)AMIXER_CARD,
        (char *)"cset", (char *)AMP_VOLUME_CONTROL, values, NULL,
    };
    int left, right;
    snprintf(values, sizeof(values), "%d,%d", raw, raw);
    if (!hardware_volume_available() || run_amixer(argv, output, sizeof(output)) < 0)
        return false;
    return parse_amixer_raw_pair(output, &left, &right) && left == raw && right == raw;
}

static bool volume_percent_from_raw(int raw, int *percent)
{
    int saved;
    if (raw < 0 || raw > 85)
        return false;
    if (read_saved_volume(&saved) && volume_percent_to_raw(saved) == raw) {
        *percent = saved;
        return true;
    }
    *percent = volume_raw_to_percent(raw);
    return true;
}

static bool save_volume_percent(int percent)
{
    char pattern[PATH_MAX];
    char text[16];
    int fd;
    int length;
    bool written, synced;
    int close_rc;

    if (snprintf(pattern, sizeof(pattern), "%s/.volume.XXXXXX", VOLUME_STATE_DIR) >= (int)sizeof(pattern))
        return false;
    mkdir(VOLUME_STATE_DIR, 0755);
    fd = mkstemp(pattern);
    if (fd < 0)
        return false;
    length = snprintf(text, sizeof(text), "%d\n", percent);
    written = write(fd, text, (size_t)length) == length;
    synced = written && fsync(fd) == 0;
    close_rc = close(fd);
    if (written && synced && close_rc == 0) {
        chmod(pattern, 0644);
        if (rename(pattern, VOLUME_STATE_PATH) == 0)
            return true;
    }
    unlink(pattern);
    return false;
}

static bool volume_write_verify_save_locked(int percent)
{
    if (!amplifier_write_raw(volume_percent_to_raw(percent)))
        return false;
    return save_volume_percent(percent);
}

static int volume_get_percent(int *percent)
{
    int lock_fd = volume_lock();
    int raw;
    int result = 1;
    if (lock_fd < 0)
        return 1;
    if (amplifier_read_raw(&raw) && volume_percent_from_raw(raw, percent))
        result = 0;
    volume_unlock(lock_fd);
    return result;
}

static int volume_set_percent(int percent, bool echo)
{
    int lock_fd;
    int result = 1;
    if (percent < 0 || percent > 100)
        return 2;
    lock_fd = volume_lock();
    if (lock_fd < 0)
        return 1;
    if (volume_write_verify_save_locked(percent))
        result = 0;
    volume_unlock(lock_fd);
    if (!result && echo)
        printf("%d\n", percent);
    return result;
}

static void change_volume(int delta)
{
    int lock_fd = volume_lock();
    int raw, current, next;
    if (lock_fd < 0)
        return;
    if (!amplifier_read_raw(&raw) || !volume_percent_from_raw(raw, &current)) {
        volume_unlock(lock_fd);
        return;
    }
    next = current + delta;
    if (next < 0)
        next = 0;
    if (next > 100)
        next = 100;
    if (next == current) {
        if (raw == volume_percent_to_raw(current))
            save_volume_percent(current);
        else
            volume_write_verify_save_locked(next);
    } else {
        volume_write_verify_save_locked(next);
    }
    volume_unlock(lock_fd);
}

static int write_config_pair(const char *key, const char *value, bool notify)
{
    if (!strcmp(key, "volume_percent")) {
        long percent;
        if (!strict_int(value, &percent) || percent < 0 || percent > 100)
            return 2;
        return volume_set_percent((int)percent, true);
    }
    const char *field = keyboard_key(key);
    const char *path = field ? KEYBOARD_PATH : CONFIG_PATH;
    const char *tmp = field ? KEYBOARD_PATH ".tmp" : CONFIG_TMP_PATH;
    FILE *in, *out;
    char line[512];
    bool written = false;
    struct config check;
    int lock_fd;
    int result = 1;

    if (field) {
        bool valid = !strcmp(field, "backend") ? !strcmp(value, "stock") || !strcmp(value, "touch-ime")
                                               : !strcmp(value, "0") || !strcmp(value, "1");
        if (!valid)
            return 2;
        key = field;
        notify = false;
    } else if (!config_value_valid(key, value)) {
        fprintf(stderr, "invalid screen configuration: %s=%s\n", key, value ? value : "");
        return 2;
    }
    if (!field) {
        config_defaults(&check);
        config_apply_pair(&check, key, value);
        config_sanitize(&check);
    }
    /* Settings controls are written asynchronously as independent key/value pairs. Serialize the
       read-modify-write cycle so simultaneous writes cannot lose each other's keys. */
    lock_fd = open(CONFIG_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX) < 0) {
        if (lock_fd >= 0)
            close(lock_fd);
        return 1;
    }

    mkdir("/etc/thinksmart", 0755);
    in = fopen(path, "r");
    if (!in && errno != ENOENT) {
        close(lock_fd);
        return 1;
    }
    out = fopen(tmp, "w");
    if (!out) {
        if (in)
            fclose(in);
        flock(lock_fd, LOCK_UN);
        close(lock_fd);
        return 1;
    }
    if (in) {
        while (fgets(line, sizeof(line), in)) {
            char copy[512];
            char *eq;
            snprintf(copy, sizeof(copy), "%s", line);
            trim(copy);
            eq = strchr(copy, '=');
            if (eq) {
                *eq = '\0';
                trim(copy);
                if (!strcmp(copy, key)) {
                    if (!written)
                        fprintf(out, "%s=%s\n", key, value);
                    written = true;
                    continue;
                }
            }
            fputs(line, out);
        }
        fclose(in);
    }
    if (!written)
        fprintf(out, "%s=%s\n", key, value);
    if (fflush(out) || fsync(fileno(out))) {
        fclose(out);
        unlink(tmp);
    } else if (fclose(out) || rename(tmp, path)) {
        unlink(tmp);
    } else {
        chmod(path, 0644);
        result = 0;
    }
    flock(lock_fd, LOCK_UN);
    close(lock_fd);
    if (result)
        return result;

    if (notify) {
        FILE *pidfile = fopen(PID_PATH, "r");
        if (pidfile) {
            long pid = 0;
            if (fscanf(pidfile, "%ld", &pid) == 1 && pid > 1)
                kill((pid_t)pid, SIGHUP);
            fclose(pidfile);
        }
    }
    return 0;
}

static bool read_int_file(const char *path, int *value)
{
    char buffer[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t len;
    char *end;
    long result;
    if (fd < 0)
        return false;
    len = read(fd, buffer, sizeof(buffer) - 1);
    close(fd);
    if (len <= 0)
        return false;
    buffer[len] = '\0';
    result = strtol(buffer, &end, 10);
    if (end == buffer)
        return false;
    *value = (int)result;
    return true;
}

static bool write_int_file(const char *path, int value)
{
    char buffer[32];
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    ssize_t len;
    if (fd < 0)
        return false;
    len = snprintf(buffer, sizeof(buffer), "%d\n", value);
    len = write(fd, buffer, (size_t)len);
    close(fd);
    return len > 0;
}

static int backlight_max(void)
{
    int value = 4095;
    if (!read_int_file(BACKLIGHT_MAX_PATH, &value) || value <= 0)
        return 4095;
    return value;
}

static int brightness_percent_to_hw(int percent)
{
    long long value = (long long)backlight_max() * percent / 100;
    if (value < 1)
        value = 1;
    if (value > backlight_max())
        value = backlight_max();
    return (int)value;
}

static void apply_brightness(struct state *state)
{
    if (state->blanked) {
        state->brightness_update_pending = true;
        return;
    }
    write_int_file(BACKLIGHT_PATH, brightness_percent_to_hw(state->config.brightness_percent));
}

static bool find_proximity(struct state *state)
{
    DIR *dir = opendir("/sys/bus/iio/devices");
    struct dirent *entry;
    if (!dir)
        return false;
    while ((entry = readdir(dir)) != NULL) {
        char path[PATH_MAX];
        char name[64] = "";
        int fd;
        ssize_t len;
        if (strncmp(entry->d_name, "iio:device", 10) != 0)
            continue;
        snprintf(path, sizeof(path), "/sys/bus/iio/devices/%s/name", entry->d_name);
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        len = read(fd, name, sizeof(name) - 1);
        close(fd);
        if (len <= 0)
            continue;
        name[len] = '\0';
        name[strcspn(name, "\n")] = '\0';
        if (!strcmp(name, "vcnl4000")) {
            snprintf(state->proximity_dir, sizeof(state->proximity_dir), "/sys/bus/iio/devices/%s", entry->d_name);
            closedir(dir);
            return true;
        }
    }
    closedir(dir);
    return false;
}

static void sync_output_power_state(struct state *state)
{
    struct output_power *output;
    bool usable = false;
    bool any_on = false;
    bool any_off = false;

    wl_list_for_each(output, &state->outputs, link) {
        if (!output->power || output->failed)
            continue;
        usable = true;
        if (output->mode == ZWLR_OUTPUT_POWER_V1_MODE_OFF)
            any_off = true;
        else
            any_on = true;
    }
    if (!usable)
        return;
    /* wlopm or another client may have changed output power behind the daemon's back. Track that state;
       otherwise input would not know that it has to issue the wake request. */
    if (!state->blanked && any_off && !any_on) {
        state->blanked = true;
        state->blank_method = 1;
    } else if (state->blanked && state->blank_method == 1 && any_on) {
        state->blanked = false;
        state->blank_method = 0;
        state->brightness_update_pending = false;
        state->last_input_activity_ms = now_ms();
        apply_brightness(state);
    }
}

static void power_mode(void *data, struct zwlr_output_power_v1 *power, uint32_t mode)
{
    (void)power;
    struct output_power *output = data;
    output->mode = (int)mode;
    sync_output_power_state(output->state);
}

static void screen_backlight_off(struct state *state);
static void screen_wake(struct state *state, bool count_activity);

static void power_failed(void *data, struct zwlr_output_power_v1 *power)
{
    (void)power;
    struct output_power *output = data;
    output->failed = true;
    if (output->state && output->state->blanked && output->state->blank_method == 1 &&
        output->state->requested_power_mode == ZWLR_OUTPUT_POWER_V1_MODE_OFF)
        screen_backlight_off(output->state);
}

static const struct zwlr_output_power_v1_listener power_listener = {
    .mode = power_mode,
    .failed = power_failed,
};

static void output_power_destroy(struct output_power *output)
{
    if (output->power)
        zwlr_output_power_v1_destroy(output->power);
    if (output->output)
        wl_output_destroy(output->output);
    wl_list_remove(&output->link);
    free(output);
}

static void output_power_create(struct state *state, struct output_power *output)
{
    if (!state->power_manager || output->power)
        return;
    output->power = zwlr_output_power_manager_v1_get_output_power(state->power_manager, output->output);
    if (output->power)
        zwlr_output_power_v1_add_listener(output->power, &power_listener, output);
}

// wl_output v1 reports the initial transform and subsequent orientation changes.
static void output_geometry(void *data, struct wl_output *wl, int32_t x, int32_t y,
                            int32_t width, int32_t height, int32_t subpixel,
                            const char *make, const char *model, int32_t transform)
{
    struct output_power *output = data;
    (void)wl; (void)x; (void)y; (void)width; (void)height;
    (void)subpixel; (void)make; (void)model;
    if (output->transform >= 0 && output->transform != transform && !output->state->blanked)
        output->state->last_input_activity_ms = now_ms();
    output->transform = transform;
}

static void output_mode(void *data, struct wl_output *wl, uint32_t flags,
                        int32_t width, int32_t height, int32_t refresh)
{
    (void)data; (void)wl; (void)flags; (void)width; (void)height; (void)refresh;
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
    struct state *state = data;
    if (!strcmp(interface, wl_output_interface.name)) {
        struct output_power *output = calloc(1, sizeof(*output));
        if (!output)
            return;
        output->state = state;
        output->registry_name = name;
        output->mode = ZWLR_OUTPUT_POWER_V1_MODE_ON;
        output->output = wl_registry_bind(registry, name, &wl_output_interface, version < 1 ? version : 1);
        output->transform = -1;
        wl_output_add_listener(output->output, &output_listener, output);
        wl_list_insert(&state->outputs, &output->link);
        output_power_create(state, output);
    } else if (!strcmp(interface, zwlr_output_power_manager_v1_interface.name)) {
        struct output_power *output;
        state->power_manager = wl_registry_bind(registry, name, &zwlr_output_power_manager_v1_interface, 1);
        wl_list_for_each(output, &state->outputs, link)
            output_power_create(state, output);
    } else if (!strcmp(interface, wl_seat_interface.name)) {
        if (!state->seat)
            state->seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 1 ? version : 1);
    } else if (!strcmp(interface, ext_idle_notifier_v1_interface.name)) {
        state->idle_notifier_version = version < 2 ? version : 2;
        state->idle_notifier = wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, state->idle_notifier_version);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)registry;
    struct state *state = data;
    struct output_power *output, *tmp;
    wl_list_for_each_safe(output, tmp, &state->outputs, link) {
        if (output->registry_name == name)
            output_power_destroy(output);
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static void idle_idled(void *data, struct ext_idle_notification_v1 *notification)
{
    (void)notification;
    struct state *state = data;
    state->input_idle = true;
    /* An idle notification can arrive after a proximity wake. Never backdate activity. */
}

static void idle_resumed(void *data, struct ext_idle_notification_v1 *notification)
{
    (void)notification;
    struct state *state = data;
    state->input_idle = false;
    state->last_input_activity_ms = now_ms();
    if (state->blanked) {
        state->volume_ignore_until_ms = now_ms() + 600;
        state->key_up_pressed = false;
        state->key_down_pressed = false;
        state->key_combo_triggered = false;
        screen_wake(state, false);
    }
}

static const struct ext_idle_notification_v1_listener idle_listener = {
    .idled = idle_idled,
    .resumed = idle_resumed,
};

static void recreate_idle_notification(struct state *state)
{
    if (state->idle_notification) {
        ext_idle_notification_v1_destroy(state->idle_notification);
        state->idle_notification = NULL;
    }
    if (!state->idle_notifier || !state->seat || state->config.idle_timeout_ms <= 0)
        return;
    if (state->idle_notifier_version >= 2)
        state->idle_notification = ext_idle_notifier_v1_get_input_idle_notification(
            state->idle_notifier, (uint32_t)state->config.idle_timeout_ms, state->seat);
    else
        state->idle_notification = ext_idle_notifier_v1_get_idle_notification(
            state->idle_notifier, (uint32_t)state->config.idle_timeout_ms, state->seat);
    if (state->idle_notification)
        ext_idle_notification_v1_add_listener(state->idle_notification, &idle_listener, state);
}

static int connect_wayland(struct state *state, const char *display_name)
{
    state->display = wl_display_connect(display_name);
    if (!state->display)
        return -1;
    state->registry = wl_display_get_registry(state->display);
    if (!state->registry)
        return -1;
    wl_registry_add_listener(state->registry, &registry_listener, state);
    if (wl_display_roundtrip(state->display) < 0)
        return -1;
    recreate_idle_notification(state);
    if (wl_display_roundtrip(state->display) < 0)
        return -1;
    return 0;
}

static int usable_power_outputs(struct state *state)
{
    struct output_power *output;
    int count = 0;
    wl_list_for_each(output, &state->outputs, link) {
        if (output->power && !output->failed)
            count++;
    }
    return count;
}

static void set_output_power(struct state *state, uint32_t mode)
{
    struct output_power *output;
    wl_list_for_each(output, &state->outputs, link) {
        if (output->power && !output->failed)
            zwlr_output_power_v1_set_mode(output->power, mode);
    }
    wl_display_flush(state->display);
}

static void screen_backlight_off(struct state *state)
{
    int current;
    if (read_int_file(BACKLIGHT_PATH, &current) && current != state->config.backlight_blank)
        state->preblank_brightness = current;
    if (write_int_file(BACKLIGHT_PATH, state->config.backlight_blank)) {
        state->blanked = true;
        state->blank_method = 2;
    }
}

static void screen_off(struct state *state)
{
    if (state->blanked)
        return;
    if (!strcmp(state->config.blank_mode, "dpms") && usable_power_outputs(state) > 0) {
        state->blanked = true;
        state->blank_method = 1;
        state->requested_power_mode = ZWLR_OUTPUT_POWER_V1_MODE_OFF;
        set_output_power(state, ZWLR_OUTPUT_POWER_V1_MODE_OFF);
        if (state->debug)
            fprintf(stderr, "screen off: output power management\n");
        return;
    }
    screen_backlight_off(state);
    if (state->blanked && state->debug)
        fprintf(stderr, "screen off: backlight fallback\n");
}

static void screen_wake(struct state *state, bool count_activity)
{
    int method;
    if (!state->blanked)
        return;
    method = state->blank_method;
    if (state->blank_method == 1) {
        state->requested_power_mode = ZWLR_OUTPUT_POWER_V1_MODE_ON;
        set_output_power(state, ZWLR_OUTPUT_POWER_V1_MODE_ON);
    } else if (state->blank_method == 2) {
        int brightness = state->preblank_brightness;
        int configured = brightness_percent_to_hw(state->config.brightness_percent);
        if (state->brightness_update_pending || brightness <= state->config.backlight_blank || brightness > backlight_max())
            brightness = configured;
        write_int_file(BACKLIGHT_PATH, brightness);
    }
    state->blanked = false;
    state->blank_method = 0;
    state->brightness_update_pending = false;
    if (method == 1)
        apply_brightness(state);
    if (count_activity)
        state->last_input_activity_ms = now_ms();
    if (state->debug)
        fprintf(stderr, "screen on\n");
}

static void screen_toggle(struct state *state)
{
    if (state->blanked)
        screen_wake(state, true);
    else
        screen_off(state);
}

static void child_environment(void)
{
    int fd;
    setsid();
    signal(SIGCHLD, SIG_DFL);
    setenv("XDG_RUNTIME_DIR", "/run/user/0", 1);
    setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    setenv("DISPLAY", ":0", 0);
    fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO)
            close(fd);
    }
}

static void spawn_program(char *const argv[])
{
    pid_t pid = fork();
    if (pid != 0)
        return;
    child_environment();
    execv(argv[0], argv);
    _exit(127);
}

static void spawn_shell_command(const char *command)
{
    pid_t pid = fork();
    if (pid != 0)
        return;
    child_environment();
    execl("/bin/sh", "sh", "-c", command, (char *)NULL);
    _exit(127);
}

static void change_brightness(struct state *state, int delta)
{
    int next = state->config.brightness_percent + delta;
    if (next < 1)
        next = 1;
    if (next > 100)
        next = 100;
    state->config.brightness_percent = next;
    if (!state->blanked)
        apply_brightness(state);
    state->brightness_save_at_ms = now_ms() + BRIGHTNESS_SAVE_DELAY_MS;
}

static void run_action(struct state *state, const char *action)
{
    if (!action || !strcmp(action, "none") || !*action)
        return;
    if (!strcmp(action, "home")) {
        char *argv[] = { (char *)HOME_ACTION, NULL };
        spawn_program(argv);
    } else if (!strcmp(action, "settings")) {
        char *argv[] = { (char *)SETTINGS_APP, NULL };
        spawn_program(argv);
    } else if (!strcmp(action, "screen-toggle")) {
        screen_toggle(state);
    } else if (!strcmp(action, "brightness-up")) {
        change_brightness(state, 5);
    } else if (!strcmp(action, "brightness-down")) {
        change_brightness(state, -5);
    } else if (!strcmp(action, "volume-up")) {
        change_volume(5);
    } else if (!strcmp(action, "volume-down")) {
        change_volume(-5);
    } else if (!strncmp(action, "command:", 8)) {
        spawn_shell_command(action + 8);
    }
}

static bool note_input_activity(struct state *state)
{
    long long now = now_ms();
    bool woke = state->blanked;
    state->last_input_activity_ms = now;
    if (state->blanked)
        screen_wake(state, false);
    return woke;
}

static void volume_key_event(struct state *state, int key, int value)
{
    long long now = now_ms();
    bool combo_before = state->key_combo_triggered;
    bool was_up, was_down;

    if (value != 0 && value != 1)
        return;
    if (value == 1) {
        if (key == KEY_VOLUMEUP && !state->key_up_pressed) {
            state->key_up_pressed = true;
            state->key_up_since_ms = now;
        } else if (key == KEY_VOLUMEDOWN && !state->key_down_pressed) {
            state->key_down_pressed = true;
            state->key_down_since_ms = now;
        }
        if (state->key_up_pressed && state->key_down_pressed && !state->key_combo_triggered) {
            state->key_combo_triggered = true;
            run_action(state, state->config.volume_both_action);
        }
        return;
    }

    was_up = state->key_up_pressed;
    was_down = state->key_down_pressed;
    if (key == KEY_VOLUMEUP)
        state->key_up_pressed = false;
    if (key == KEY_VOLUMEDOWN)
        state->key_down_pressed = false;
    if (!combo_before && key == KEY_VOLUMEUP && was_up)
        run_action(state, state->config.volume_up_action);
    else if (!combo_before && key == KEY_VOLUMEDOWN && was_down)
        run_action(state, state->config.volume_down_action);
    if (!state->key_up_pressed && !state->key_down_pressed)
        state->key_combo_triggered = false;
}

static bool test_bit(unsigned int bit, const unsigned long *bits)
{
    return !!(bits[bit / BITS_PER_LONG] & (1UL << (bit % BITS_PER_LONG)));
}

static bool keyboard_like(const unsigned long *keybits)
{
    static const unsigned int keys[] = {
        KEY_ESC, KEY_ENTER, KEY_SPACE, KEY_BACKSPACE, KEY_TAB,
        KEY_A, KEY_Z, KEY_1, KEY_0,
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (test_bit(keys[i], keybits))
            return true;
    }
    return false;
}

static void scan_input_devices(struct state *state)
{
    state->next_input_scan_ms = now_ms() + 3000;
    DIR *dir = opendir("/dev/input");
    struct dirent *entry;
    if (!dir)
        return;
    while ((entry = readdir(dir)) != NULL && state->input_count < MAX_INPUT_DEVICES) {
        char path[128];
        int fd;
        unsigned long evbits[NBITS(EV_MAX + 1)] = {0};
        unsigned long keybits[NBITS(KEY_MAX + 1)] = {0};
        bool volume_up, volume_down, useful;
        struct input_device *device;

        if (strncmp(entry->d_name, "event", 5) != 0)
            continue;
        if (snprintf(path, sizeof(path), "/dev/input/%s", entry->d_name) >= (int)sizeof(path))
            continue;
        int i = 0;
        while (i < state->input_count && strcmp(path, state->inputs[i].path))
            i++;
        if (i < state->input_count)
            continue;
        fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0) {
            close(fd);
            continue;
        }
        volume_up = volume_down = false;
        if (test_bit(EV_KEY, evbits) && ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) >= 0) {
            volume_up = test_bit(KEY_VOLUMEUP, keybits);
            volume_down = test_bit(KEY_VOLUMEDOWN, keybits);
        }
        useful = volume_up || volume_down || test_bit(EV_ABS, evbits) || test_bit(EV_REL, evbits) || test_bit(EV_KEY, evbits);
        if (!useful) {
            close(fd);
            continue;
        }
        device = &state->inputs[state->input_count++];
        device->fd = fd;
        device->volume_up = volume_up;
        device->volume_down = volume_down;
        device->grabbed = false;
        snprintf(device->path, sizeof(device->path), "%s", path);
        /* Grab only the device's dedicated small key input. A USB keyboard can expose the same multimedia
           keys; grabbing that whole evdev device would make the keyboard unusable. The gpio-keys device on
           this hardware also reports camera/microphone switches through EV_SW, so leave those events visible
           to the compositor and applications instead of grabbing the whole device. */
        if ((volume_up || volume_down) && !keyboard_like(keybits) && !test_bit(EV_SW, evbits) &&
            ioctl(fd, EVIOCGRAB, 1) == 0)
            device->grabbed = true;
    }
    closedir(dir);
}

static bool process_input_device(struct state *state, struct input_device *device)
{
    struct input_event events[16];
    for (;;) {
        ssize_t len = read(device->fd, events, sizeof(events));
        ssize_t count;
        if (len < 0) {
            if (errno == EINTR)
                continue;
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }
        if (!len || len % (ssize_t)sizeof(events[0]))
            return false;
        count = len / (ssize_t)sizeof(events[0]);
        for (ssize_t i = 0; i < count; i++) {
            struct input_event *event = &events[i];
            if (event->type == EV_SYN)
                continue;
            bool volume_key = event->type == EV_KEY &&
                              (event->code == KEY_VOLUMEUP || event->code == KEY_VOLUMEDOWN);
            /* Releases complete a volume-key chord, but cannot wake a screen that the chord just blanked. */
            if (volume_key && event->value != 1 && state->blanked) {
                if (!event->value) {
                    if (event->code == KEY_VOLUMEUP)
                        state->key_up_pressed = false;
                    else
                        state->key_down_pressed = false;
                    if (!state->key_up_pressed && !state->key_down_pressed)
                        state->key_combo_triggered = false;
                }
                continue;
            }
            /* A volume-key press that only wakes a blank screen is not also interpreted as its programmable
               action. Touch events are not grabbed here; the compositor decides whether to pass them through. */
            if (note_input_activity(state)) {
                state->volume_ignore_until_ms = now_ms() + 600;
                state->key_up_pressed = false;
                state->key_down_pressed = false;
                state->key_combo_triggered = false;
                continue;
            }
            if (!volume_key || now_ms() >= state->volume_ignore_until_ms) {
                if (event->type == EV_KEY && event->code == KEY_VOLUMEUP && device->volume_up)
                    volume_key_event(state, KEY_VOLUMEUP, event->value);
                else if (event->type == EV_KEY && event->code == KEY_VOLUMEDOWN && device->volume_down)
                    volume_key_event(state, KEY_VOLUMEDOWN, event->value);
            }
        }
    }
}

static void dispatch_inputs(struct state *state, const struct pollfd *fds)
{
    int kept = 0;
    for (int i = 0; i < state->input_count; i++) {
        struct input_device *device = &state->inputs[i];
        short events = fds[i].revents;
        if ((events & (POLLERR | POLLHUP | POLLNVAL)) ||
            ((events & POLLIN) && !process_input_device(state, device))) {
            close(device->fd);
            if (device->volume_up || device->volume_down) {
                state->key_up_pressed = state->key_down_pressed = false;
                state->key_combo_triggered = false;
            }
            continue;
        }
        if (kept != i)
            state->inputs[kept] = *device;
        kept++;
    }
    state->input_count = kept;
}

static void poll_proximity(struct state *state, long long now)
{
    char path[PATH_MAX];
    int raw;
    bool present_before = state->proximity_present;

    if (!state->config.proximity_enabled)
        return;
    if (!state->proximity_dir[0] && !find_proximity(state)) {
        if (!state->proximity_missing_logged) {
            fprintf(stderr, "thinksmart-screen: vcnl4000 IIO proximity sensor not found\n");
            state->proximity_missing_logged = true;
        }
        return;
    }
    if (snprintf(path, sizeof(path), "%s/in_proximity_raw", state->proximity_dir) >= (int)sizeof(path))
        return;
    char text[64];
    FILE *file = fopen(path, "re");
    bool valid = file && fgets(text, sizeof(text), file) && proximity_counts(text, &raw);
    if (file)
        fclose(file);
    if (!valid) {
        state->proximity_dir[0] = 0;
        state->proximity_present = false;
        state->proximity_enter_streak = state->proximity_exit_streak = 0;
        return;
    }

    if (raw >= state->config.proximity_enter_raw) {
        state->proximity_enter_streak++;
        state->proximity_exit_streak = 0;
    } else if (raw <= state->config.proximity_exit_raw) {
        state->proximity_exit_streak++;
        state->proximity_enter_streak = 0;
    } else {
        state->proximity_enter_streak = 0;
        state->proximity_exit_streak = 0;
    }

    if (state->proximity_enter_streak >= 2)
        state->proximity_present = true;
    else if (state->proximity_exit_streak >= 2)
        state->proximity_present = false;

    if (state->proximity_present)
        state->last_presence_ms = now;
    if (!present_before && state->proximity_present && state->blanked)
        screen_wake(state, true);
}

static long long last_activity_ms(struct state *state)
{
    long long activity = state->last_input_activity_ms;
    if (state->config.proximity_enabled && state->last_presence_ms > activity)
        activity = state->last_presence_ms;
    return activity;
}

static bool can_blank(const struct state *state)
{
    return !state->blanked && state->config.idle_timeout_ms > 0 &&
           (!state->idle_notification || state->input_idle);
}

static void check_screen_timeout(struct state *state, long long now)
{
    long long activity;
    if (!can_blank(state))
        return;
    activity = last_activity_ms(state);
    if (now - activity >= state->config.idle_timeout_ms)
        screen_off(state);
}

static void update_deadline(long long *deadline, long long value)
{
    if (value != NO_DEADLINE && value < *deadline)
        *deadline = value;
}

static int compute_timeout_ms(struct state *state, long long now)
{
    long long deadline = state->next_input_scan_ms;
    long long blank_at;
    long long remaining;
    if (state->config.proximity_enabled)
        update_deadline(&deadline, state->next_proximity_ms);
    if (can_blank(state)) {
        blank_at = last_activity_ms(state) + state->config.idle_timeout_ms;
        update_deadline(&deadline, blank_at);
    }
    if (state->brightness_save_at_ms)
        update_deadline(&deadline, state->brightness_save_at_ms);
    if (deadline == NO_DEADLINE)
        return -1;
    remaining = deadline - now;
    if (remaining <= 0)
        return 0;
    if (remaining > INT_MAX)
        return INT_MAX;
    return (int)remaining;
}

static void process_timers(struct state *state)
{
    long long now = now_ms();
    if (now >= state->next_input_scan_ms)
        scan_input_devices(state);
    if (state->config.proximity_enabled && now >= state->next_proximity_ms) {
        poll_proximity(state, now);
        state->next_proximity_ms = now + (state->blanked ? PROXIMITY_OFF_MS : PROXIMITY_ON_MS);
    }
    if (!state->config.proximity_enabled) {
        state->last_presence_ms = 0;
        state->proximity_present = false;
        state->proximity_enter_streak = state->proximity_exit_streak = 0;
    }
    if (state->brightness_save_at_ms && now >= state->brightness_save_at_ms) {
        char value[16];
        state->brightness_save_at_ms = 0;
        snprintf(value, sizeof(value), "%d", state->config.brightness_percent);
        write_config_pair("brightness_percent", value, false);
    }
    // Replacing an idled Wayland notification loses its next resumed event.
    // Keep the wake path armed until an input or proximity wake has completed.
    if (state->idle_timeout_pending && !state->blanked) {
        state->idle_timeout_pending = false;
        state->input_idle = false;
        state->last_input_activity_ms = now_ms();
        recreate_idle_notification(state);
    }
    check_screen_timeout(state, now);
}

static void reload_config(struct state *state)
{
    struct config old = state->config;
    config_load(&state->config, CONFIG_PATH);
    if (old.idle_timeout_ms != state->config.idle_timeout_ms)
        state->idle_timeout_pending = true;
    if (old.brightness_percent != state->config.brightness_percent)
        apply_brightness(state);
    state->next_proximity_ms = 0;
}

static void sighup_handler(int signal_number)
{
    (void)signal_number;
    reload_pending = 1;
}

static void sigterm_handler(int signal_number)
{
    (void)signal_number;
    quit_pending = 1;
}

static int acquire_lock(void)
{
    int fd = open(LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int write_pid_file(void)
{
    char text[32];
    int fd = open(PID_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    ssize_t len;
    if (fd < 0)
        return -1;
    len = snprintf(text, sizeof(text), "%ld\n", (long)getpid());
    len = write(fd, text, (size_t)len);
    close(fd);
    return len > 0 ? 0 : -1;
}

static int event_loop(struct state *state, int hotplug)
{
    int wlfd = wl_display_get_fd(state->display);
    while (!quit_pending) {
        struct pollfd fds[2 + MAX_INPUT_DEVICES];
        int timeout;
        int result;

        while (wl_display_prepare_read(state->display) != 0) {
            if (wl_display_dispatch_pending(state->display) < 0)
                return -1;
        }
        if (wl_display_flush(state->display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(state->display);
            return -1;
        }

        fds[0].fd = wlfd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        for (int i = 0; i < state->input_count; i++) {
            fds[1 + i] = (struct pollfd){ .fd = state->inputs[i].fd, .events = POLLIN };
        }
        int watch_index = 1 + state->input_count;
        fds[watch_index] = (struct pollfd){ .fd = hotplug, .events = POLLIN };
        timeout = compute_timeout_ms(state, now_ms());
        do {
            result = poll(fds, (nfds_t)(watch_index + 1), timeout);
        } while (result < 0 && errno == EINTR && !reload_pending && !quit_pending);

        if (result < 0 && errno != EINTR) {
            wl_display_cancel_read(state->display);
            return -1;
        }
        if (result > 0 && (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            wl_display_cancel_read(state->display);
            return -1;
        }
        if (result > 0 && (fds[0].revents & POLLIN)) {
            if (wl_display_read_events(state->display) < 0)
                return -1;
        } else {
            wl_display_cancel_read(state->display);
        }
        if (wl_display_dispatch_pending(state->display) < 0)
            return -1;

        if (result > 0)
            dispatch_inputs(state, fds + 1);
        if (result > 0 && (fds[watch_index].revents & POLLIN)) {
            char changes[4096];
            if (read(hotplug, changes, sizeof(changes)) > 0)
                state->next_input_scan_ms = 0;
        }
        if (reload_pending) {
            reload_pending = 0;
            reload_config(state);
        }
        process_timers(state);
    }
    return 0;
}

static int cli_get(const char *key)
{
    if (!strcmp(key, "volume_percent")) {
        int percent;
        if (volume_get_percent(&percent)) {
            fprintf(stderr, "hardware amplifier volume is unavailable\n");
            return 1;
        }
        printf("%d\n", percent);
        return 0;
    }
    const char *field = keyboard_key(key);
    if (field) {
        bool backend = !strcmp(field, "backend");
        bool enabled = !backend;
        FILE *file = fopen(KEYBOARD_PATH, "r");
        if (file) {
            char line[512];
            while (fgets(line, sizeof line, file)) {
                char *eq;
                trim(line);
                if (!*line || *line == '#')
                    continue;
                eq = strchr(line, '=');
                if (!eq)
                    continue;
                *eq++ = '\0';
                trim(line);
                trim(eq);
                if (backend && !strcmp(line, "backend"))
                    enabled = !strcmp(eq, "touch-ime");
                else if (!backend && !strcmp(line, "suggestions"))
                    enabled = !strcmp(eq, "1");
            }
            fclose(file);
        }
        puts(backend ? (enabled ? "touch-ime" : "stock") : (enabled ? "1" : "0"));
        return 0;
    }
    struct config config;
    if (!config_key_known(key)) {
        fprintf(stderr, "unknown screen configuration key: %s\n", key);
        return 2;
    }
    config_load(&config, CONFIG_PATH);
    config_print_value(&config, key);
    return 0;
}

static int cli_list(void)
{
    struct config config;
    config_load(&config, CONFIG_PATH);
    config_list(&config);
    printf("keyboard_backend=");
    cli_get("keyboard_backend");
    printf("keyboard_suggestions=");
    cli_get("keyboard_suggestions");
    return 0;
}

static void usage(const char *program)
{
    fprintf(stderr,
            "usage: %s [--debug] [--display wayland-0]\n"
            "       %s --get KEY\n"
            "       %s --list\n"
            "       %s --set KEY VALUE [--set KEY VALUE ...]\n",
            program, program, program, program);
}

int main(int argc, char **argv)
{
    struct state state;
    const char *display_name = "wayland-0";
    int lock_fd;
    int result;

    memset(&state, 0, sizeof(state));
    wl_list_init(&state.outputs);
    state.last_input_activity_ms = now_ms();
    state.next_proximity_ms = 0;
    state.preblank_brightness = -1;

    if (argc >= 2 && !strcmp(argv[1], "--list"))
        return cli_list();
    if (argc >= 3 && !strcmp(argv[1], "--get"))
        return cli_get(argv[2]);
    if (argc >= 2 && !strcmp(argv[1], "--set")) {
        int i = 1;
        int rc = 0;
        while (i + 2 < argc && !strcmp(argv[i], "--set")) {
            rc = write_config_pair(argv[i + 1], argv[i + 2], true);
            if (rc)
                return rc;
            i += 3;
        }
        if (i != argc) {
            usage(argv[0]);
            return 2;
        }
        return 0;
    }

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--debug"))
            state.debug = true;
        else if (!strcmp(argv[i], "--display") && i + 1 < argc)
            display_name = argv[++i];
        else if (!strcmp(argv[i], "--help")) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    setenv("XDG_RUNTIME_DIR", "/run/user/0", 0);
    lock_fd = acquire_lock();
    if (lock_fd < 0)
        return 0;
    write_pid_file();
    signal(SIGCHLD, SIG_IGN);
    // Under _POSIX_C_SOURCE, signal() can reset the handler after the first configuration change.
    struct sigaction reload = { .sa_handler = sighup_handler };
    sigemptyset(&reload.sa_mask);
    if (sigaction(SIGHUP, &reload, NULL) < 0) {
        perror("sigaction SIGHUP");
        return 1;
    }
    signal(SIGTERM, sigterm_handler);
    signal(SIGINT, sigterm_handler);

    config_load(&state.config, CONFIG_PATH);
    // A newly attached touchscreen can send its first tap before the periodic rescan.
    int hotplug = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (hotplug >= 0 && inotify_add_watch(hotplug, "/dev/input", IN_CREATE | IN_MOVED_TO | IN_ATTRIB) < 0) {
        close(hotplug);
        hotplug = -1;
    }
    scan_input_devices(&state);
    if (connect_wayland(&state, display_name) < 0) {
        fprintf(stderr, "thinksmart-screen: cannot connect to Wayland display %s\n", display_name);
        close(lock_fd);
        return 1;
    }
    apply_brightness(&state);
    result = event_loop(&state, hotplug);
    if (hotplug >= 0)
        close(hotplug);

    if (state.display)
        wl_display_disconnect(state.display);
    unlink(PID_PATH);
    close(lock_fd);
    return result < 0 ? 1 : 0;
}

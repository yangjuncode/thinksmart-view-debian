// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the daemon's deadline calculation without touching the display.
#define main daemon_main
#include "../src/thinksmart-screen.c"
#undef main
#include <assert.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>

static void check_deadline(struct state *state, long long start)
{
    int ms = state->config.idle_timeout_ms;
    assert(compute_timeout_ms(state, start) == ms);
    assert(compute_timeout_ms(state, start + ms - 1) == 1);
    assert(compute_timeout_ms(state, start + ms) == 0);
    assert(compute_timeout_ms(state, start + ms + 1) == 0);
}

static void geometry(struct output_power *out, int angle)
{
    output_geometry(out, NULL, 0, 0, 0, 0, 0, NULL, NULL, angle);
}

static void input_event_to_device(struct state *state, struct input_device *device, int code, int value)
{
    int fd[2];
    assert(pipe(fd) == 0);
    assert(fcntl(fd[0], F_SETFL, O_NONBLOCK) == 0);
    device->fd = fd[0];
    device->volume_up = true;
    device->volume_down = true;
    struct input_event event = {.type = EV_KEY, .code = code, .value = value};
    assert(write(fd[1], &event, sizeof(event)) == sizeof(event));
    assert(process_input_device(state, device));
    close(fd[0]);
    close(fd[1]);
}

int main(void)
{
    struct state chord = {0};
    struct input_device device = {0};
    config_defaults(&chord.config);
    strcpy(chord.config.volume_both_action, "screen-toggle");
    chord.blanked = true;
    chord.key_up_pressed = chord.key_down_pressed = chord.key_combo_triggered = true;
    input_event_to_device(&chord, &device, KEY_VOLUMEUP, 2);
    assert(chord.blanked && chord.key_combo_triggered);
    input_event_to_device(&chord, &device, KEY_VOLUMEUP, 0);
    assert(chord.blanked && !chord.key_up_pressed && chord.key_down_pressed);
    input_event_to_device(&chord, &device, KEY_VOLUMEDOWN, 0);
    assert(chord.blanked && !chord.key_up_pressed && !chord.key_down_pressed && !chord.key_combo_triggered);

    struct state resumed = {.blanked = true};
    idle_resumed(&resumed, NULL);
    assert(!resumed.blanked && resumed.volume_ignore_until_ms > now_ms());
    input_event_to_device(&resumed, &device, KEY_VOLUMEUP, 1);
    assert(!resumed.blanked && !resumed.key_up_pressed);

    struct state external_power = {
        .blanked = true, .blank_method = 1, .input_idle = true,
        .last_input_activity_ms = now_ms() - 5000
    };
    struct output_power output = {
        .state = &external_power, .power = (struct zwlr_output_power_v1 *)1,
        .mode = ZWLR_OUTPUT_POWER_V1_MODE_ON
    };
    wl_list_init(&external_power.outputs);
    wl_list_insert(&external_power.outputs, &output.link);
    config_defaults(&external_power.config);
    sync_output_power_state(&external_power);
    assert(!external_power.blanked && external_power.last_input_activity_ms > now_ms() - 1000);

    pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        struct sigaction ignored = {.sa_handler = SIG_IGN};
        struct sigaction current = {0};
        assert(sigaction(SIGCHLD, &ignored, NULL) == 0);
        child_environment();
        assert(sigaction(SIGCHLD, NULL, &current) == 0);
        _exit(current.sa_handler == SIG_DFL ? 0 : 1);
    }
    int child_status;
    assert(waitpid(child, &child_status, 0) == child);
    assert(WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0);

    const int minutes[] = {2, 5, 10, 20, 30, 60};
    for (size_t i = 0; i < sizeof(minutes) / sizeof(minutes[0]); ++i) {
        struct state state = {.next_input_scan_ms = NO_DEADLINE, .next_proximity_ms = NO_DEADLINE};
        struct output_power out = {.state = &state, .transform = -1};
        config_defaults(&state.config);
        assert(state.config.idle_timeout_ms == 120000);
        int ms = minutes[i] * 60000;
        char text[32];
        snprintf(text, sizeof(text), "%d", ms);
        assert(config_value_valid("idle_timeout_ms", text));
        config_apply_pair(&state.config, "idle_timeout_ms", text);
        config_sanitize(&state.config);
        assert(state.config.idle_timeout_ms == ms);
        state.last_input_activity_ms = -1;
        geometry(&out, WL_OUTPUT_TRANSFORM_NORMAL);
        geometry(&out, WL_OUTPUT_TRANSFORM_NORMAL);
        assert(state.last_input_activity_ms == -1);
        geometry(&out, WL_OUTPUT_TRANSFORM_180);
        long long rotated = state.last_input_activity_ms;
        assert(rotated >= 0);
        check_deadline(&state, rotated);
        state.last_presence_ms = rotated + ms - 1;
        check_deadline(&state, state.last_presence_ms);
        state.last_input_activity_ms = state.last_presence_ms + ms - 1;
        check_deadline(&state, state.last_input_activity_ms);
        state.blanked = true;
        geometry(&out, WL_OUTPUT_TRANSFORM_90);
        assert(state.blanked && compute_timeout_ms(&state, rotated) == -1);
        state.blanked = false;
        state.config.idle_timeout_ms = 0;
        assert(compute_timeout_ms(&state, rotated) == -1);
        printf("%d min deadline OK\n", minutes[i]);
    }
}

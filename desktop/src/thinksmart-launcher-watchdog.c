// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Andrea Mattera
// Touch desktop launcher watchdog: subscribe to the compositor's toplevel window events.
// Start rofi after a delay when no toplevel exists; do nothing while one exists. Do not scan /proc
// in the steady state.
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wlr-foreign-toplevel-management-unstable-v1.h"

#define LOCK_PATH "/run/thinksmart-launcher-watchdog.lock"
#define LAUNCH_DELAY_MS 2000
#define RETRY_DELAY_MS 5000
#define NO_DEADLINE LLONG_MAX

struct state {
    struct wl_display *display;
    struct wl_registry *registry;
    struct zwlr_foreign_toplevel_manager_v1 *manager;
    struct wl_list toplevels;
    size_t toplevel_count;
    long long launch_at_ms;
    bool ready;
    bool manager_finished;
    bool debug;
};

struct toplevel {
    struct wl_list link;
    struct zwlr_foreign_toplevel_handle_v1 *handle;
    struct state *state;
    char *title;
    char *app_id;
};

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void update_launch_deadline(struct state *state)
{
    if (!state->ready)
        return;

    if (state->toplevel_count == 0) {
        if (state->launch_at_ms == NO_DEADLINE)
            state->launch_at_ms = now_ms() + LAUNCH_DELAY_MS;
    } else {
        state->launch_at_ms = NO_DEADLINE;
    }
}

static void free_string(char **value)
{
    free(*value);
    *value = NULL;
}

static void replace_string(char **target, const char *value)
{
    free(*target);
    *target = value && *value ? strdup(value) : NULL;
}

static void toplevel_title(void *data,
                           struct zwlr_foreign_toplevel_handle_v1 *handle,
                           const char *title)
{
    (void)handle;
    struct toplevel *toplevel = data;
    replace_string(&toplevel->title, title);
}

static void toplevel_app_id(void *data,
                            struct zwlr_foreign_toplevel_handle_v1 *handle,
                            const char *app_id)
{
    (void)handle;
    struct toplevel *toplevel = data;
    replace_string(&toplevel->app_id, app_id);
}

static void toplevel_output_enter(void *data,
                                  struct zwlr_foreign_toplevel_handle_v1 *handle,
                                  struct wl_output *output)
{
    (void)data;
    (void)handle;
    (void)output;
}

static void toplevel_output_leave(void *data,
                                  struct zwlr_foreign_toplevel_handle_v1 *handle,
                                  struct wl_output *output)
{
    (void)data;
    (void)handle;
    (void)output;
}

static void toplevel_state_changed(void *data,
                                   struct zwlr_foreign_toplevel_handle_v1 *handle,
                                   struct wl_array *array)
{
    (void)data;
    (void)handle;
    (void)array;
}

static void toplevel_done(void *data,
                          struct zwlr_foreign_toplevel_handle_v1 *handle)
{
    (void)handle;
    struct toplevel *toplevel = data;
    if (toplevel->state->debug) {
        fprintf(stderr, "toplevel done: app_id=%s title=%s\n",
                toplevel->app_id ? toplevel->app_id : "",
                toplevel->title ? toplevel->title : "");
    }
}

static void toplevel_closed(void *data,
                            struct zwlr_foreign_toplevel_handle_v1 *handle)
{
    struct toplevel *toplevel = data;
    struct state *state = toplevel->state;

    if (state->debug) {
        fprintf(stderr, "toplevel closed: app_id=%s title=%s\n",
                toplevel->app_id ? toplevel->app_id : "",
                toplevel->title ? toplevel->title : "");
    }

    wl_list_remove(&toplevel->link);
    if (state->toplevel_count > 0)
        state->toplevel_count--;

    zwlr_foreign_toplevel_handle_v1_destroy(handle);
    free_string(&toplevel->title);
    free_string(&toplevel->app_id);
    free(toplevel);
    update_launch_deadline(state);
}

static void toplevel_parent(void *data,
                            struct zwlr_foreign_toplevel_handle_v1 *handle,
                            struct zwlr_foreign_toplevel_handle_v1 *parent)
{
    (void)data;
    (void)handle;
    (void)parent;
}

static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
    .title = toplevel_title,
    .app_id = toplevel_app_id,
    .output_enter = toplevel_output_enter,
    .output_leave = toplevel_output_leave,
    .state = toplevel_state_changed,
    .done = toplevel_done,
    .closed = toplevel_closed,
    .parent = toplevel_parent,
};

static void manager_toplevel(void *data,
                             struct zwlr_foreign_toplevel_manager_v1 *manager,
                             struct zwlr_foreign_toplevel_handle_v1 *handle)
{
    (void)manager;
    struct state *state = data;
    struct toplevel *toplevel = calloc(1, sizeof(*toplevel));
    if (!toplevel)
        return;

    toplevel->handle = handle;
    toplevel->state = state;
    wl_list_insert(&state->toplevels, &toplevel->link);
    state->toplevel_count++;
    zwlr_foreign_toplevel_handle_v1_add_listener(handle, &toplevel_listener, toplevel);

    if (state->debug)
        fprintf(stderr, "toplevel created: count=%zu\n", state->toplevel_count);
    update_launch_deadline(state);
}

static void manager_finished(void *data,
                             struct zwlr_foreign_toplevel_manager_v1 *manager)
{
    (void)manager;
    struct state *state = data;
    state->manager_finished = true;
    state->manager = NULL;
}

static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {
    .toplevel = manager_toplevel,
    .finished = manager_finished,
};

static void registry_global(void *data,
                            struct wl_registry *registry,
                            uint32_t name,
                            const char *interface,
                            uint32_t version)
{
    struct state *state = data;
    if (strcmp(interface, zwlr_foreign_toplevel_manager_v1_interface.name) != 0)
        return;

    uint32_t bind_version = version < 3 ? version : 3;
    state->manager = wl_registry_bind(registry, name,
                                      &zwlr_foreign_toplevel_manager_v1_interface,
                                      bind_version);
    if (state->manager)
        zwlr_foreign_toplevel_manager_v1_add_listener(state->manager, &manager_listener, state);
}

static void registry_global_remove(void *data,
                                   struct wl_registry *registry,
                                   uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static bool read_first_line(const char *path, char *buffer, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t len = read(fd, buffer, size - 1);
    close(fd);
    if (len <= 0)
        return false;
    buffer[len] = '\0';
    char *newline = strchr(buffer, '\n');
    if (newline)
        *newline = '\0';
    return true;
}

// Check rofi only just before launching it. The event subscription never calls this in the steady
// state, so this is not polling.
static bool rofi_process_running(void)
{
    DIR *dir = opendir("/proc");
    if (!dir)
        return false;

    bool found = false;
    struct dirent *entry;
    char path[320];
    char comm[64];
    while (!found && (entry = readdir(dir)) != NULL) {
        const char *name = entry->d_name;
        if (!isdigit((unsigned char)name[0]))
            continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", name);
        if (read_first_line(path, comm, sizeof(comm)) && strcmp(comm, "rofi") == 0)
            found = true;
    }
    closedir(dir);
    return found;
}

static void spawn_rofi(void)
{
    pid_t pid = fork();
    if (pid != 0)
        return;

    setsid();
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO)
            close(fd);
    }

    setenv("XDG_RUNTIME_DIR", "/run/user/0", 1);
    setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    setenv("DISPLAY", ":0", 0);
    execlp("rofi", "rofi", "-show", "drun",
           "-theme", "/root/.config/rofi/theme.rasi",
           "-me-select-entry", "",
           "-me-accept-entry", "MousePrimary",
           (char *)NULL);
    _exit(127);
}

static void process_launch_timer(struct state *state)
{
    if (!state->ready || state->launch_at_ms == NO_DEADLINE)
        return;

    long long now = now_ms();
    if (now < state->launch_at_ms)
        return;

    if (!rofi_process_running())
        spawn_rofi();

    // Rofi's window normally appears quickly. If it does not, retry after a lightweight process check.
    state->launch_at_ms = now + RETRY_DELAY_MS;
}

static int poll_timeout_ms(const struct state *state)
{
    if (state->launch_at_ms == NO_DEADLINE)
        return -1;
    long long remaining = state->launch_at_ms - now_ms();
    if (remaining <= 0)
        return 0;
    return remaining > INT_MAX ? INT_MAX : (int)remaining;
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
    if (!state->manager)
        return -1;
    if (wl_display_roundtrip(state->display) < 0)
        return -1;

    state->ready = true;
    update_launch_deadline(state);
    return 0;
}

static int event_loop(struct state *state)
{
    int fd = wl_display_get_fd(state->display);

    while (!state->manager_finished) {
        while (wl_display_prepare_read(state->display) != 0) {
            if (wl_display_dispatch_pending(state->display) < 0)
                return -1;
        }

        if (wl_display_flush(state->display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(state->display);
            return -1;
        }

        struct pollfd pfd = {
            .fd = fd,
            .events = POLLIN,
            .revents = 0,
        };
        int timeout = poll_timeout_ms(state);
        int result;
        do {
            result = poll(&pfd, 1, timeout);
        } while (result < 0 && errno == EINTR);

        if (result < 0) {
            wl_display_cancel_read(state->display);
            return -1;
        }

        if (result > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            // Exit when the compositor exits or restarts; the next autostart starts a new watchdog.
            wl_display_cancel_read(state->display);
            return -1;
        }

        if (result > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(state->display) < 0)
                return -1;
        } else {
            wl_display_cancel_read(state->display);
        }

        if (wl_display_dispatch_pending(state->display) < 0)
            return -1;
        process_launch_timer(state);
    }
    return 0;
}

static void close_all_toplevels(struct state *state)
{
    struct toplevel *toplevel;
    wl_list_for_each(toplevel, &state->toplevels, link)
        zwlr_foreign_toplevel_handle_v1_close(toplevel->handle);
    wl_display_flush(state->display);
}

static void dump_toplevels(struct state *state)
{
    printf("count=%zu\n", state->toplevel_count);
    struct toplevel *toplevel;
    wl_list_for_each(toplevel, &state->toplevels, link) {
        printf("app_id=%s title=%s\n",
               toplevel->app_id ? toplevel->app_id : "",
               toplevel->title ? toplevel->title : "");
    }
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

int main(int argc, char **argv)
{
    bool dump = false;
    bool close_all = false;
    const char *display_name = "wayland-0";
    struct state state = {
        .launch_at_ms = NO_DEADLINE,
    };
    wl_list_init(&state.toplevels);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump") == 0)
            dump = true;
        else if (strcmp(argv[i], "--close-all") == 0)
            close_all = true;
        else if (strcmp(argv[i], "--debug") == 0)
            state.debug = true;
        else if (strcmp(argv[i], "--display") == 0 && i + 1 < argc)
            display_name = argv[++i];
        else if (strcmp(argv[i], "--help") == 0) {
            fprintf(stderr, "usage: %s [--dump|--close-all] [--debug] [--display wayland-0]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    setenv("XDG_RUNTIME_DIR", "/run/user/0", 0);

    int lock_fd = -1;
    if (!dump && !close_all) {
        lock_fd = acquire_lock();
        if (lock_fd < 0)
            return 0;
    }

    signal(SIGCHLD, SIG_IGN);

    if (connect_wayland(&state, display_name) < 0) {
        if (lock_fd >= 0)
            close(lock_fd);
        return 1;
    }

    int result;
    if (dump) {
        dump_toplevels(&state);
        result = 0;
    } else if (close_all) {
        close_all_toplevels(&state);
        result = 0;
    } else {
        result = event_loop(&state);
    }

    if (state.display)
        wl_display_disconnect(state.display);
    if (lock_fd >= 0)
        close(lock_fd);
    return result < 0 ? 1 : 0;
}

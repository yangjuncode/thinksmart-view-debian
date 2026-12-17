// SPDX-License-Identifier: GPL-3.0-or-later
#include "ime/control.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "control test failed at %d: %s\n", __LINE__, #expr); exit(1); } } while (0)

static char *display_of(size_t length)
{
    char *display = malloc(length + 1);
    CHECK(display != NULL);
    memset(display, 'a', length);
    display[length] = 0;
    return display;
}

int main(int argc, char **argv)
{
    struct ime_control c, d;
    char expected[256], reply[64];
    CHECK(argc == 2 && argv[1][0] == '/');
    const char *runtime_dir = argv[1];

    CHECK(ime_control_init(&c, runtime_dir, "/run/user/0/wayland-5", "seat-_.x"));
    snprintf(expected, sizeof expected, "%s/ime-_run_user_0_wayland-5-seat-_.x.sock", runtime_dir);
    CHECK(strcmp(c.socket_path, expected) == 0);
    snprintf(expected, sizeof expected, "%s/ime-_run_user_0_wayland-5-seat-_.x.lock", runtime_dir);
    CHECK(strcmp(c.lock_path, expected) == 0);
    CHECK(ime_control_listen(&c) >= 0);
    CHECK(access(c.socket_path, F_OK) == 0);
    ime_control_close(&c);
    CHECK(access(c.socket_path, F_OK) != 0);

    CHECK(ime_control_init(&c, runtime_dir, NULL, NULL));
    snprintf(expected, sizeof expected, "%s/ime-wayland-0-seat0.sock", runtime_dir);
    CHECK(strcmp(c.socket_path, expected) == 0);
    ime_control_close(&c);
    CHECK(ime_control_init(&c, runtime_dir, "", ""));
    CHECK(strcmp(c.socket_path, expected) == 0);
    ime_control_close(&c);

    size_t base = strlen(runtime_dir) + 16;
    char *display = display_of(107 - base);
    CHECK(ime_control_init(&c, runtime_dir, display, "seat0"));
    CHECK(strlen(c.socket_path) == 107);
    ime_control_close(&c);
    free(display);
    display = display_of(108 - base);
    errno = 0;
    CHECK(!ime_control_init(&c, runtime_dir, display, "seat0"));
    CHECK(errno == ENAMETOOLONG);
    errno = 0;
    CHECK(!ime_control_send(runtime_dir, display, "seat0", "status", reply, sizeof reply));
    CHECK(errno == ENAMETOOLONG);
    free(display);

    CHECK(ime_control_init(&c, runtime_dir, "wayland-0", "seat0"));
    errno = 0;
    CHECK(!ime_control_init(&d, runtime_dir, "wayland-0", "seat0"));
    CHECK(errno == EWOULDBLOCK || errno == EAGAIN);
    ime_control_close(&c);
    CHECK(ime_control_init(&d, runtime_dir, "wayland-0", "seat0"));
    ime_control_close(&d);

    errno = 0;
    CHECK(!ime_control_init(&c, "", "wayland-0", "seat0"));
    CHECK(errno == EINVAL);
    errno = 0;
    CHECK(!ime_control_send("", "wayland-0", "seat0", "status", reply, sizeof reply));
    CHECK(errno == EINVAL);

    char *long_ok = display_of(100 - base);
    CHECK(ime_control_init(&c, runtime_dir, long_ok, "seat0"));
    CHECK(ime_control_listen(&c) >= 0);
    snprintf(expected, sizeof expected, "%s/ime-%s-seat0.sock", runtime_dir, long_ok);
    CHECK(strcmp(c.socket_path, expected) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int fd = -1;
        for (int i = 0; i < 500 && fd < 0; i++) {
            fd = ime_control_accept(&c);
            if (fd < 0)
                usleep(1000);
        }
        char buffer[64];
        ssize_t n = -1;
        for (int i = 0; fd >= 0 && i < 500; i++) {
            n = read(fd, buffer, sizeof buffer);
            if (n > 0)
                break;
            usleep(1000);
        }
        if (fd < 0 || n <= 0 || write(fd, "ok\n", 3) != 3)
            _exit(3);
        close(fd);
        _exit(0);
    }
    CHECK(ime_control_send(runtime_dir, long_ok, "seat0", "status", reply, sizeof reply));
    CHECK(strcmp(reply, "ok") == 0);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    ime_control_close(&c);
    free(long_ok);

    puts("control ok");
    return 0;
}

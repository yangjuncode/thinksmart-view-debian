// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "control.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static void make_name(char *out, size_t n, const char *prefix, const char *display,
                      const char *seat, const char *suffix)
{
    char d[32], s[32];
    size_t di = 0, si = 0;
    if (display)
        for (const char *p = display; *p && di + 1 < sizeof d; p++)
            if (*p != '/') d[di++] = *p;
    d[di] = 0;
    if (!di) strcpy(d, "wayland-0");
    if (seat)
        for (const char *p = seat; *p && si + 1 < sizeof s; p++)
            if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9'))
                s[si++] = *p;
    s[si] = 0;
    if (!si) strcpy(s, "seat0");
    snprintf(out, n, "%s/%s-%s-%s%s", prefix, "ime", d, s, suffix);
}

bool ime_control_init(struct ime_control *c, const char *runtime_dir, const char *display,
                      const char *seat)
{
    memset(c, 0, sizeof *c);
    c->lock_fd = -1;
    c->listen_fd = -1;
    const char *rt = runtime_dir ? runtime_dir : getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt)
        return false;
    if (strlen(rt) + 64 >= IME_RUN_DIR_SIZE)
        return false;
    strncpy(c->dir, rt, sizeof c->dir - 1);
    make_name(c->lock_path, sizeof c->lock_path, rt, display, seat, ".lock");
    make_name(c->socket_path, sizeof c->socket_path, rt, display, seat, ".sock");
    c->lock_fd = open(c->lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (c->lock_fd < 0)
        return false;
    if (flock(c->lock_fd, LOCK_EX | LOCK_NB) != 0) {
        close(c->lock_fd);
        c->lock_fd = -1;
        return false;
    }
    unlink(c->socket_path);
    c->owner = true;
    return true;
}

int ime_control_listen(struct ime_control *c)
{
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(c->socket_path) >= sizeof addr.sun_path)
        return -1;
    strcpy(addr.sun_path, c->socket_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || chmod(c->socket_path, 0600) != 0 ||
        listen(fd, 8) != 0) {
        close(fd);
        return -1;
    }
    c->listen_fd = fd;
    return fd;
}

int ime_control_accept(struct ime_control *c)
{
    int fd = accept4(c->listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    return fd;
}

void ime_control_close(struct ime_control *c)
{
    if (c->listen_fd >= 0) {
        close(c->listen_fd);
        c->listen_fd = -1;
    }
    if (c->owner) {
        unlink(c->socket_path);
        c->owner = false;
    }
    if (c->lock_fd >= 0) {
        close(c->lock_fd);
        c->lock_fd = -1;
    }
}

bool ime_control_send(const char *runtime_dir, const char *display, const char *seat,
                      const char *command, char *reply, size_t reply_size)
{
    const char *rt = runtime_dir ? runtime_dir : getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt)
        return false;
    char path[108];
    make_name(path, sizeof path, rt, display, seat, ".sock");
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path)
        return false;
    strcpy(addr.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    struct timeval tv = {.tv_sec = IME_CONTROL_TIMEOUT_MS / 1000,
                         .tv_usec = (IME_CONTROL_TIMEOUT_MS % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return false;
    }
    char line[128];
    snprintf(line, sizeof line, "%s\n", command);
    size_t len = strlen(line), off = 0;
    while (off < len) {
        ssize_t n = write(fd, line + off, len - off);
        if (n <= 0) {
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    if (reply && reply_size) {
        reply[0] = 0;
        ssize_t n = read(fd, reply, reply_size - 1);
        if (n <= 0) {
            close(fd);
            return false;
        }
        reply[n] = 0;
        char *nl = strchr(reply, '\n');
        if (nl) *nl = 0;
    }
    close(fd);
    return true;
}

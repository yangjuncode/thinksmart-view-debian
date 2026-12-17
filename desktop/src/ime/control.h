// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/un.h>

#define IME_CONTROL_TIMEOUT_MS 100

struct ime_control {
    int lock_fd;
    int listen_fd;
    char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    char lock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    bool owner;
};

bool ime_control_init(struct ime_control *c, const char *runtime_dir, const char *display,
                      const char *seat);
void ime_control_close(struct ime_control *c);
int ime_control_listen(struct ime_control *c);
int ime_control_accept(struct ime_control *c);
bool ime_control_send(const char *runtime_dir, const char *display, const char *seat,
                      const char *command, char *reply, size_t reply_size);
int ime_control_cli(int argc, char **argv);

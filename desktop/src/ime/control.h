// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IME_CONTROL_TIMEOUT_MS 100
#define IME_RUN_DIR_SIZE 96

struct ime_control {
    int lock_fd;
    int listen_fd;
    char dir[IME_RUN_DIR_SIZE];
    char socket_path[108];
    char lock_path[108];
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

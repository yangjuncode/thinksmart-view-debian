// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <glib.h>

enum action { LOAD, RESET, TYPE, ERASE, SELECT };
struct request {
    uint64_t generation, sequence, revision;
    uint32_t focus, value;
    enum action action;
};
struct result {
    struct request request;
    uint64_t revision;
    uint32_t state_flags;
    bool failed, stale;
    char *commit, *preedit;
    const char *words[32];
    int count;
};
struct engine;
struct engine *engine_open(const char *library, const char *resources, const char *user, const char *cache);
void engine_run(struct engine *engine, struct result *result);
void engine_close(struct engine *engine);
void result_free(struct result *result);
struct worker;
struct worker *worker_start(void);
int worker_fd(struct worker *worker);
void worker_send(struct worker *worker, struct request request);
struct result *worker_receive(struct worker *worker);
void worker_stop(struct worker *worker);

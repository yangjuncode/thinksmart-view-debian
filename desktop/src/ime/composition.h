// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "engine.h"
#include "layout.h"

struct composition {
    struct worker *worker;
    struct result *view;
    uint64_t generation, sent, received;
    bool loading, ready, failed, selecting;
    char prefix[64];
    int page;
};
void composition_cancel(struct composition *c);
void composition_load(struct composition *c, const struct ime_policy *p);
bool composition_accept(struct composition *c, const struct ime_policy *p, struct result *r);
bool composition_key(struct composition *c, const struct ime_policy *p, const struct ime_layout *layout,
                     const struct ime_key *key);

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "layout.h"
#include <stdbool.h>
#include <stdint.h>

#define IME_MAX_TOUCHES 10
#define IME_SLIDE_HYSTERESIS 8
#define IME_REPEAT_DELAY_MS 400
#define IME_REPEAT_INTERVAL_MS 70
#define IME_DOUBLE_TAP_MS 300
#define IME_TOUCH_POINTER_ID INT32_C(0x7fffffff)

enum ime_touch_event_type {
    IME_TOUCH_HIGHLIGHT = 0,
    IME_TOUCH_PREVIEW,
    IME_TOUCH_CONFIRM,
    IME_TOUCH_PRESS,
    IME_TOUCH_REPEAT,
    IME_TOUCH_CAPS,
};

struct ime_touch_event {
    enum ime_touch_event_type type;
    const struct ime_key *key;
    const char *text;
    bool shift, caps, locked;
};

typedef void (*ime_touch_emit_fn)(void *user, const struct ime_touch_event *ev);

struct ime_touch_slot {
    bool active, highlighted, acted, repeat, released;
    uint64_t order;
    int32_t id;
    const struct ime_key *key;
    uint64_t next_repeat;
};

struct ime_touch_state {
    struct ime_layout *layout;
    ime_touch_emit_fn emit;
    void *user;
    struct ime_touch_slot slots[IME_MAX_TOUCHES];
    bool caps_oneshot, caps_locked;
    uint64_t last_shift_ms, sequence;
};

void ime_touch_init(struct ime_touch_state *t, struct ime_layout *layout, ime_touch_emit_fn emit,
                    void *user);
void ime_touch_set_layout(struct ime_touch_state *t, struct ime_layout *layout);
void ime_touch_reset(struct ime_touch_state *t);
void ime_touch_cancel_all(struct ime_touch_state *t);
void ime_touch_cancel(struct ime_touch_state *t, int32_t id);
void ime_touch_down(struct ime_touch_state *t, int32_t id, int x, int y, uint64_t now_ms);
void ime_touch_motion(struct ime_touch_state *t, int32_t id, int x, int y, uint64_t now_ms);
void ime_touch_up(struct ime_touch_state *t, int32_t id, uint64_t now_ms);
void ime_touch_tick(struct ime_touch_state *t, uint64_t now_ms);
bool ime_touch_active(const struct ime_touch_state *t);

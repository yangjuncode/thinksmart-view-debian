// SPDX-License-Identifier: GPL-3.0-or-later
#include "touch.h"
#include <string.h>

static void emit(struct ime_touch_state *t, enum ime_touch_event_type type, const struct ime_key *k,
                 const char *text, bool shift, bool caps, bool locked)
{
    if (!t->emit)
        return;
    struct ime_touch_event ev = {type, k, text, shift, caps, locked};
    t->emit(t->user, &ev);
}

static struct ime_touch_slot *slot_for(struct ime_touch_state *t, int32_t id, bool create)
{
    struct ime_touch_slot *free_slot = NULL;
    for (int i = 0; i < IME_MAX_TOUCHES; i++) {
        struct ime_touch_slot *s = &t->slots[i];
        if (s->active && !s->released && s->id == id)
            return s;
        if (!s->active && !free_slot)
            free_slot = s;
    }
    if (!create || !free_slot)
        return NULL;
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->active = true;
    free_slot->order = ++t->sequence;
    free_slot->id = id;
    return free_slot;
}

static bool slidable(const struct ime_key *k)
{
    return k->type == IME_KEY_CHAR || k->type == IME_KEY_SPACE;
}

static void apply_caps(struct ime_touch_state *t)
{
    if (t->layout)
        ime_layout_set_caps(t->layout, t->caps_locked || t->caps_oneshot, t->caps_locked);
}

static bool inside_expanded(const struct ime_rect *r, int x, int y)
{
    return x >= r->x - IME_SLIDE_HYSTERESIS && y >= r->y - IME_SLIDE_HYSTERESIS &&
           x < r->x + r->w + IME_SLIDE_HYSTERESIS && y < r->y + r->h + IME_SLIDE_HYSTERESIS;
}

static void highlight(struct ime_touch_state *t, struct ime_touch_slot *s, const struct ime_key *k)
{
    if (s->key == k)
        return;
    s->key = k;
    s->highlighted = true;
    if (k)
        emit(t, IME_TOUCH_HIGHLIGHT, k, NULL, false, false, false);
}

static void confirm(struct ime_touch_state *t, struct ime_touch_slot *s)
{
    const struct ime_key *k = s->key;
    s->active = false;
    s->repeat = false;
    if (!k || k->disabled)
        return;
    if (k->type == IME_KEY_CHAR || k->type == IME_KEY_SPACE) {
        emit(t, IME_TOUCH_CONFIRM, k, k->text, k->shift, false, false);
        if (t->caps_oneshot && !t->caps_locked) {
            t->caps_oneshot = false;
            apply_caps(t);
        }
    } else if (k->type == IME_KEY_PROBE || k->type == IME_KEY_CANDIDATE) {
        emit(t, IME_TOUCH_CONFIRM, k, k->text, false, false, false);
    } else if (k->type == IME_KEY_BACKSPACE && !s->acted) {
        emit(t, IME_TOUCH_PRESS, k, "backspace", false, false, false);
    }
}

static void press_action(struct ime_touch_state *t, struct ime_touch_slot *s, const struct ime_key *k,
                         uint64_t now_ms)
{
    if (k->disabled)
        return;
    switch (k->type) {
    case IME_KEY_CHAR:
    case IME_KEY_SPACE:
        if (t->layout->preview)
            emit(t, IME_TOUCH_PREVIEW, k, k->text, k->shift, t->caps_locked || t->caps_oneshot,
                 t->caps_locked);
        break;
    case IME_KEY_BACKSPACE:
        s->acted = true;
        s->repeat = true;
        s->next_repeat = now_ms + IME_REPEAT_DELAY_MS;
        emit(t, IME_TOUCH_PRESS, k, "backspace", false, false, false);
        break;
    case IME_KEY_SHIFT: {
        bool double_tap = t->last_shift_ms != 0 && now_ms - t->last_shift_ms <= IME_DOUBLE_TAP_MS;
        t->last_shift_ms = now_ms;
        if (double_tap) {
            t->caps_locked = !t->caps_locked;
            t->caps_oneshot = false;
        } else if (t->caps_locked) {
            t->caps_locked = false;
            t->caps_oneshot = false;
        } else {
            t->caps_oneshot = !t->caps_oneshot;
        }
        apply_caps(t);
        emit(t, IME_TOUCH_CAPS, k, NULL, t->caps_oneshot, t->caps_locked || t->caps_oneshot,
             t->caps_locked);
        break;
    }
    case IME_KEY_ENTER:
    case IME_KEY_SYMBOLS:
    case IME_KEY_LETTERS:
    case IME_KEY_LANG:
    case IME_KEY_DISMISS:
    case IME_KEY_CAND_PREV:
    case IME_KEY_CAND_NEXT:
    case IME_KEY_SYMBOL_PAGE:
        s->acted = true;
        emit(t, IME_TOUCH_PRESS, k, k->text, false, false, false);
        break;
    default:
        break;
    }
}

void ime_touch_init(struct ime_touch_state *t, struct ime_layout *layout, ime_touch_emit_fn emit_fn,
                    void *user)
{
    memset(t, 0, sizeof(*t));
    t->layout = layout;
    t->emit = emit_fn;
    t->user = user;
}

void ime_touch_set_layout(struct ime_touch_state *t, struct ime_layout *layout)
{
    ime_touch_cancel_all(t);
    t->layout = layout;
    apply_caps(t);
}

void ime_touch_reset(struct ime_touch_state *t)
{
    ime_touch_cancel_all(t);
    t->caps_oneshot = false;
    t->caps_locked = false;
    t->last_shift_ms = 0;
    apply_caps(t);
}

void ime_touch_cancel_all(struct ime_touch_state *t)
{
    for (int i = 0; i < IME_MAX_TOUCHES; i++)
        memset(&t->slots[i], 0, sizeof(t->slots[i]));
}

void ime_touch_cancel(struct ime_touch_state *t, int32_t id)
{
    struct ime_touch_slot *s = slot_for(t, id, false);
    if (!s)
        return;
    s->key = NULL;
    s->repeat = false;
    if (!s->released)
        ime_touch_up(t, id, 0);
}

bool ime_touch_active(const struct ime_touch_state *t)
{
    for (int i = 0; i < IME_MAX_TOUCHES; i++)
        if (t->slots[i].active)
            return true;
    return false;
}

void ime_touch_down(struct ime_touch_state *t, int32_t id, int x, int y, uint64_t now_ms)
{
    if (!t->layout)
        return;
    for (int i = 0; i < IME_MAX_TOUCHES; i++)
        if (t->slots[i].active && t->slots[i].id == id && !t->slots[i].released)
            return;
    struct ime_touch_slot *s = slot_for(t, id, true);
    if (!s)
        return;
    const struct ime_key *k = ime_layout_key_at(t->layout, x, y);
    if (!k) {
        s->active = false;
        return;
    }
    highlight(t, s, k);
    press_action(t, s, k, now_ms);
}

void ime_touch_motion(struct ime_touch_state *t, int32_t id, int x, int y, uint64_t now_ms)
{
    (void)now_ms;
    if (!t->layout)
        return;
    struct ime_touch_slot *s = slot_for(t, id, false);
    if (!s || !s->key)
        return;
    if (s->key->type == IME_KEY_BACKSPACE) {
        if (ime_layout_key_at(t->layout, x, y) != s->key) {
            s->repeat = false;
            s->key = NULL;
        }
        return;
    }
    if (s->key->type == IME_KEY_PROBE || s->key->type == IME_KEY_CANDIDATE) {
        if (!inside_expanded(&s->key->touch, x, y))
            highlight(t, s, NULL);
        return;
    }
    if (!slidable(s->key))
        return;
    if (inside_expanded(&s->key->touch, x, y))
        return;
    const struct ime_key *hit = ime_layout_key_at(t->layout, x, y);
    if (hit && hit != s->key && slidable(hit))
        highlight(t, s, hit);
    else
        highlight(t, s, NULL);
}

void ime_touch_up(struct ime_touch_state *t, int32_t id, uint64_t now_ms)
{
    (void)now_ms;
    struct ime_touch_slot *s = slot_for(t, id, false);
    if (!s)
        return;
    s->released = true;
    s->highlighted = s->repeat = false;
    for (;;) {
        struct ime_touch_slot *first = NULL;
        for (int i = 0; i < IME_MAX_TOUCHES; i++) {
            struct ime_touch_slot *o = &t->slots[i];
            if (o->active && (!first || o->order < first->order))
                first = o;
        }
        if (!first || !first->released)
            break;
        confirm(t, first);
    }
}

void ime_touch_tick(struct ime_touch_state *t, uint64_t now_ms)
{
    for (int i = 0; i < IME_MAX_TOUCHES; i++) {
        struct ime_touch_slot *s = &t->slots[i];
        if (!s->active || !s->repeat || !s->key || s->key->type != IME_KEY_BACKSPACE)
            continue;
        if (s->next_repeat <= now_ms) {
            s->next_repeat = now_ms + IME_REPEAT_INTERVAL_MS;
            emit(t, IME_TOUCH_REPEAT, s->key, "backspace", false, false, false);
        }
    }
}

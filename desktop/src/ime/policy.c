// SPDX-License-Identifier: GPL-3.0-or-later
#include "policy.h"
#include <string.h>

static bool sensitive_field(enum ime_field_kind field)
{
    return field == IME_FIELD_PASSWORD || field == IME_FIELD_PIN;
}

static bool latin_field(enum ime_field_kind field)
{
    return field == IME_FIELD_PASSWORD || field == IME_FIELD_PIN || field == IME_FIELD_DIGITS ||
           field == IME_FIELD_NUMBER || field == IME_FIELD_PHONE || field == IME_FIELD_EMAIL ||
           field == IME_FIELD_URL || field == IME_FIELD_TERMINAL;
}

static bool context_ok(const struct ime_policy *p)
{
    return p->has_im && p->im_available && p->active && !p->pending_boundary && !p->pending_activate;
}

static bool terminal(const struct ime_policy *p)
{
    return p->app == IME_APP_TERMINAL || p->field == IME_FIELD_TERMINAL;
}

static bool blocked_now(const struct ime_policy *p)
{
    return p->sensitive || latin_field(p->field) || terminal(p) || !p->im_available ||
           !p->engine || p->learning_block;
}

static void refresh_block(struct ime_policy *p)
{
    p->blocked = blocked_now(p);
    if (p->blocked || terminal(p))
        p->lang = IME_LANG_EN;
}

static void clear_pending(struct ime_policy *p)
{
    p->pending_activate = false;
    p->pending_deactivate = false;
    p->pending_boundary = false;
    p->pending_field = false;
    p->pending_hint = 0;
    p->pending_purpose = 0;
}

void ime_policy_init(struct ime_policy *p)
{
    memset(p, 0, sizeof(*p));
    p->im_available = true;
    p->suggestions_enabled = true;
    p->blocked = true;
    p->field = IME_FIELD_NORMAL;
    p->lang = IME_LANG_EN;
    p->session_lang = IME_LANG_EN;
}

void ime_policy_set_probe(struct ime_policy *p, bool probe) { p->probe = probe; }

void ime_policy_set_engine(struct ime_policy *p, bool available)
{
    p->engine = available;
    refresh_block(p);
}

void ime_policy_set_suggestions(struct ime_policy *p, bool enabled)
{
    p->suggestions_enabled = enabled;
}

void ime_policy_set_app(struct ime_policy *p, enum ime_app_class app)
{
    p->app = app;
    refresh_block(p);
}

enum ime_field_kind ime_policy_classify(uint32_t hint, uint32_t purpose)
{
    if (purpose == IME_PURPOSE_PIN)
        return IME_FIELD_PIN;
    if (purpose == IME_PURPOSE_PASSWORD || (hint & (IME_HINT_HIDDEN | IME_HINT_SENSITIVE)))
        return IME_FIELD_PASSWORD;
    if (purpose == IME_PURPOSE_DIGITS)
        return IME_FIELD_DIGITS;
    if (purpose == IME_PURPOSE_NUMBER)
        return IME_FIELD_NUMBER;
    if (purpose == IME_PURPOSE_PHONE)
        return IME_FIELD_PHONE;
    if (purpose == IME_PURPOSE_EMAIL)
        return IME_FIELD_EMAIL;
    if (purpose == IME_PURPOSE_URL)
        return IME_FIELD_URL;
    if (purpose == IME_PURPOSE_TERMINAL)
        return IME_FIELD_TERMINAL;
    return IME_FIELD_NORMAL;
}

uint32_t ime_policy_new_object(struct ime_policy *p)
{
    uint32_t act = p->visible ? IME_ACT_HIDE : IME_ACT_NONE;
    clear_pending(p);
    p->has_im = true;
    p->im_available = true;
    p->serial = 0;
    p->active = false;
    p->visible = false;
    p->manual = false;
    p->dismissed = false;
    p->timer_armed = false;
    p->hide_at = 0;
    p->sensitive = false;
    p->learning_block = false;
    p->field = IME_FIELD_NORMAL;
    p->page = IME_PAGE_LETTERS;
    p->lang = IME_LANG_EN;
    p->session_lang = IME_LANG_EN;
    refresh_block(p);
    return act;
}

uint32_t ime_policy_activate(struct ime_policy *p, uint64_t now_ms)
{
    (void)now_ms;
    uint32_t act = IME_ACT_CANCEL_TOUCHES | IME_ACT_CLEAR_LOCAL | IME_ACT_CANCEL_HIDE_TIMER |
                   IME_ACT_LAYOUT | IME_ACT_BLOCK_ENGINE;
    clear_pending(p);
    p->pending_activate = true;
    p->manual = false;
    p->page = IME_PAGE_LETTERS;
    p->focus_gen++;
    p->dismissed = false;
    p->timer_armed = false;
    p->hide_at = 0;
    p->field = IME_FIELD_NORMAL;
    p->sensitive = false;
    p->learning_block = false;
    p->lang = IME_LANG_EN;
    refresh_block(p);
    return act;
}

uint32_t ime_policy_deactivate(struct ime_policy *p, uint64_t now_ms)
{
    uint32_t act = IME_ACT_CANCEL_TOUCHES | IME_ACT_CLEAR_LOCAL | IME_ACT_BLOCK_ENGINE;
    p->pending_activate = false;
    p->pending_deactivate = true;
    p->pending_boundary = true;
    p->pending_field = false;
    p->pending_hint = 0;
    p->pending_purpose = 0;
    p->lang = IME_LANG_EN;
    p->active = false;
    if (p->timer_armed) {
        act |= IME_ACT_CANCEL_HIDE_TIMER;
    } else if (p->visible) {
        p->timer_armed = true;
        p->hide_at = now_ms + IME_HIDE_DELAY_MS;
    }
    return act;
}

uint32_t ime_policy_content_type(struct ime_policy *p, uint32_t hint, uint32_t purpose)
{
    p->pending_field = true;
    p->pending_hint = hint;
    p->pending_purpose = purpose;
    if (hint & (IME_HINT_HIDDEN | IME_HINT_SENSITIVE) || purpose == IME_PURPOSE_PASSWORD ||
        purpose == IME_PURPOSE_PIN) {
        p->pending_boundary = true;
        p->sensitive = true;
        p->learning_block = true;
        p->lang = IME_LANG_EN;
        refresh_block(p);
        return IME_ACT_BLOCK_ENGINE | IME_ACT_CANCEL_TOUCHES | IME_ACT_CLEAR_LOCAL;
    }
    return IME_ACT_NONE;
}

uint32_t ime_policy_done(struct ime_policy *p, uint64_t now_ms)
{
    p->serial++;
    if (!p->has_im || !p->im_available) {
        clear_pending(p);
        return IME_ACT_NONE;
    }
    uint32_t act = IME_ACT_NONE;
    bool boundary = p->pending_boundary;
    (void)now_ms;
    bool has_field = p->pending_field;
    enum ime_field_kind field = ime_policy_classify(p->pending_hint, p->pending_purpose);
    bool activate = p->pending_activate;
    bool deactivate = p->pending_deactivate;
    clear_pending(p);
    if (has_field) {
        if (p->field != field)
            act |= IME_ACT_LAYOUT | IME_ACT_CANCEL_TOUCHES | IME_ACT_CLEAR_LOCAL;
        p->field = field;
        p->sensitive = sensitive_field(field);
        p->learning_block = p->sensitive;
    }
    if (activate && !deactivate) {
        p->active = true;
        if (!p->dismissed && (p->manual || (p->app != IME_APP_LAUNCHER && !terminal(p)))) {
            p->visible = true;
            act |= IME_ACT_SHOW | IME_ACT_LAYOUT;
        } else if (p->visible) {
            p->visible = false;
            act |= IME_ACT_HIDE;
        }
    }
    if (boundary || p->sensitive) {
        act |= IME_ACT_BLOCK_ENGINE;
        p->lang = IME_LANG_EN;
    }
    refresh_block(p);
    if (p->blocked)
        act |= IME_ACT_BLOCK_ENGINE;
    if (p->active && !p->blocked && !p->sensitive && !p->learning_block)
        p->lang = p->session_lang;
    return act;
}

uint32_t ime_policy_tick(struct ime_policy *p, uint64_t now_ms)
{
    if (!p->timer_armed || now_ms < p->hide_at)
        return IME_ACT_NONE;
    p->timer_armed = false;
    p->hide_at = 0;
    if (p->active || !p->visible)
        return IME_ACT_NONE;
    p->visible = false;
    return IME_ACT_HIDE;
}

uint32_t ime_policy_manual_open(struct ime_policy *p, uint64_t now_ms)
{
    (void)now_ms;
    uint32_t act = IME_ACT_CANCEL_HIDE_TIMER | IME_ACT_CANCEL_TOUCHES | IME_ACT_SHOW |
                   IME_ACT_LAYOUT;
    p->timer_armed = false;
    p->hide_at = 0;
    p->dismissed = false;
    p->manual = true;
    p->visible = true;
    if (context_ok(p) && !p->blocked && !p->sensitive && !terminal(p))
        p->lang = p->session_lang;
    refresh_block(p);
    return act;
}

uint32_t ime_policy_dismiss(struct ime_policy *p, uint64_t now_ms)
{
    (void)now_ms;
    p->dismissed = true;
    p->timer_armed = false;
    p->hide_at = 0;
    p->visible = false;
    p->lang = IME_LANG_EN;
    return IME_ACT_CANCEL_TOUCHES | IME_ACT_CLEAR_PREEDIT | IME_ACT_CLEAR_LOCAL | IME_ACT_HIDE |
           IME_ACT_CANCEL_HIDE_TIMER | IME_ACT_BLOCK_ENGINE;
}

uint32_t ime_policy_toggle(struct ime_policy *p, uint64_t now_ms)
{
    if (p->visible)
        return ime_policy_dismiss(p, now_ms);
    return ime_policy_manual_open(p, now_ms);
}

uint32_t ime_policy_toggle_lang(struct ime_policy *p, uint64_t now_ms)
{
    (void)now_ms;
    if (!context_ok(p)) {
        p->lang = IME_LANG_EN;
        return IME_ACT_NONE;
    }
    if (p->blocked || p->sensitive || terminal(p) || latin_field(p->field)) {
        p->lang = IME_LANG_EN;
        return IME_ACT_BLOCK_ENGINE;
    }
    if (!p->im_available || !p->engine) {
        p->lang = IME_LANG_EN;
        return IME_ACT_NONE;
    }
    p->lang = p->lang == IME_LANG_EN ? IME_LANG_ZH : IME_LANG_EN;
    p->session_lang = p->lang;
    p->page = IME_PAGE_LETTERS;
    return IME_ACT_CLEAR_PREEDIT | IME_ACT_CLEAR_LOCAL | IME_ACT_CANCEL_TOUCHES | IME_ACT_LAYOUT;
}

uint32_t ime_policy_set_page(struct ime_policy *p, enum ime_page page)
{
    if (p->page == page)
        return IME_ACT_NONE;
    p->page = page;
    return IME_ACT_LAYOUT | IME_ACT_CANCEL_TOUCHES | (p->lang == IME_LANG_EN ? IME_ACT_CLEAR_LOCAL : 0);
}

static uint32_t reset_session(struct ime_policy *p, bool resources)
{
    uint32_t act = IME_ACT_CANCEL_TOUCHES | IME_ACT_CLEAR_LOCAL | IME_ACT_CLEAR_PREEDIT |
                   IME_ACT_CANCEL_HIDE_TIMER | IME_ACT_BLOCK_ENGINE;
    clear_pending(p);
    p->im_available = false;
    p->active = false;
    p->timer_armed = false;
    p->hide_at = 0;
    p->lang = IME_LANG_EN;
    if (resources) {
        if (p->visible)
            act |= IME_ACT_HIDE;
        p->visible = false;
        p->has_im = false;
        p->field = IME_FIELD_NORMAL;
        p->sensitive = false;
        p->page = IME_PAGE_LETTERS;
        p->session_lang = IME_LANG_EN;
    }
    refresh_block(p);
    return act;
}

uint32_t ime_policy_im_lost(struct ime_policy *p, bool resources)
{
    return reset_session(p, resources);
}

uint32_t ime_policy_disconnect(struct ime_policy *p)
{
    return reset_session(p, true);
}

bool ime_policy_visible(const struct ime_policy *p) { return p->visible; }
bool ime_policy_active(const struct ime_policy *p) { return p->active; }
bool ime_policy_sensitive(const struct ime_policy *p) { return p->sensitive; }
bool ime_policy_blocked(const struct ime_policy *p) { return p->blocked; }
bool ime_policy_manual(const struct ime_policy *p) { return p->manual; }
bool ime_policy_timer_armed(const struct ime_policy *p) { return p->timer_armed; }
uint32_t ime_policy_serial(const struct ime_policy *p) { return p->serial; }
uint32_t ime_policy_focus_gen(const struct ime_policy *p) { return p->focus_gen; }
enum ime_field_kind ime_policy_field(const struct ime_policy *p) { return p->field; }
enum ime_lang ime_policy_lang(const struct ime_policy *p) { return p->lang; }
enum ime_page ime_policy_page(const struct ime_policy *p) { return p->page; }

bool ime_policy_manual_only(const struct ime_policy *p)
{
    return terminal(p);
}

bool ime_policy_learning(const struct ime_policy *p)
{
    (void)p;
    return false;
}

bool ime_policy_probe_allowed(const struct ime_policy *p)
{
    return p->probe && context_ok(p) && p->visible && !p->sensitive && !p->blocked &&
           !latin_field(p->field);
}

bool ime_policy_accepts_surrounding(const struct ime_policy *p)
{
    (void)p;
    return false;
}

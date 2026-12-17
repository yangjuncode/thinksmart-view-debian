// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define IME_HIDE_DELAY_MS 120

#define IME_HINT_HIDDEN 0x40u
#define IME_HINT_SENSITIVE 0x80u
#define IME_PURPOSE_DIGITS 2u
#define IME_PURPOSE_NUMBER 3u
#define IME_PURPOSE_PHONE 4u
#define IME_PURPOSE_URL 5u
#define IME_PURPOSE_EMAIL 6u
#define IME_PURPOSE_PASSWORD 8u
#define IME_PURPOSE_PIN 9u
#define IME_PURPOSE_TERMINAL 13u

enum ime_field_kind {
    IME_FIELD_NORMAL = 0,
    IME_FIELD_DIGITS,
    IME_FIELD_NUMBER,
    IME_FIELD_PHONE,
    IME_FIELD_EMAIL,
    IME_FIELD_URL,
    IME_FIELD_PASSWORD,
    IME_FIELD_PIN,
    IME_FIELD_TERMINAL,
};

enum ime_page { IME_PAGE_LETTERS = 0, IME_PAGE_SYMBOLS, IME_PAGE_NUMBERS };
enum ime_lang { IME_LANG_EN = 0, IME_LANG_ZH };
enum ime_app_class { IME_APP_UNKNOWN = 0, IME_APP_LAUNCHER, IME_APP_TERMINAL };

enum ime_policy_actions {
    IME_ACT_NONE = 0,
    IME_ACT_SHOW = 1u << 0,
    IME_ACT_HIDE = 1u << 1,
    IME_ACT_CANCEL_TOUCHES = 1u << 2,
    IME_ACT_CLEAR_PREEDIT = 1u << 3,
    IME_ACT_CLEAR_LOCAL = 1u << 4,
    IME_ACT_CANCEL_HIDE_TIMER = 1u << 5,
    IME_ACT_LAYOUT = 1u << 6,
    IME_ACT_BLOCK_ENGINE = 1u << 7,
};

struct ime_policy {
    bool has_im, im_available, active, visible, dismissed, manual, probe, engine;
    bool sensitive, learning_block, blocked, timer_armed;
    bool suggestions_enabled;
    bool pending_activate, pending_deactivate, pending_boundary, pending_field;
    uint32_t pending_hint, pending_purpose, serial, focus_gen;
    uint64_t hide_at;
    enum ime_field_kind field;
    enum ime_lang session_lang, lang;
    enum ime_page page;
    enum ime_app_class app;
};

void ime_policy_init(struct ime_policy *p);
void ime_policy_set_probe(struct ime_policy *p, bool probe);
void ime_policy_set_engine(struct ime_policy *p, bool available);
void ime_policy_set_suggestions(struct ime_policy *p, bool enabled);
void ime_policy_set_app(struct ime_policy *p, enum ime_app_class app);
enum ime_field_kind ime_policy_classify(uint32_t hint, uint32_t purpose);
uint32_t ime_policy_new_object(struct ime_policy *p);
uint32_t ime_policy_activate(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_deactivate(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_content_type(struct ime_policy *p, uint32_t hint, uint32_t purpose);
uint32_t ime_policy_done(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_tick(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_manual_open(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_toggle(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_dismiss(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_toggle_lang(struct ime_policy *p, uint64_t now_ms);
uint32_t ime_policy_set_page(struct ime_policy *p, enum ime_page page);
uint32_t ime_policy_im_lost(struct ime_policy *p, bool resources);
uint32_t ime_policy_disconnect(struct ime_policy *p);
bool ime_policy_visible(const struct ime_policy *p);
bool ime_policy_active(const struct ime_policy *p);
bool ime_policy_sensitive(const struct ime_policy *p);
bool ime_policy_blocked(const struct ime_policy *p);
bool ime_policy_manual(const struct ime_policy *p);
bool ime_policy_manual_only(const struct ime_policy *p);
bool ime_policy_learning(const struct ime_policy *p);
bool ime_policy_timer_armed(const struct ime_policy *p);
bool ime_policy_probe_allowed(const struct ime_policy *p);
bool ime_policy_accepts_surrounding(const struct ime_policy *p);
uint32_t ime_policy_serial(const struct ime_policy *p);
uint32_t ime_policy_focus_gen(const struct ime_policy *p);
enum ime_field_kind ime_policy_field(const struct ime_policy *p);
enum ime_lang ime_policy_lang(const struct ime_policy *p);
enum ime_page ime_policy_page(const struct ime_policy *p);

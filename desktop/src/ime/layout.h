// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "policy.h"
#include <stdbool.h>
#include <stdint.h>

#define IME_MAX_KEYS 96
#define IME_MAX_CANDIDATES 32

#define IME_ROW_H_PORTRAIT 88
#define IME_ROW_H_LANDSCAPE 68
#define IME_NUM_ROW_H_PORTRAIT 72
#define IME_NUM_ROW_H_LANDSCAPE 56
#define IME_BAR_H_PORTRAIT 80
#define IME_BAR_H_LANDSCAPE 64
#define IME_PAD_V 8
#define IME_MARGIN_PORTRAIT 8
#define IME_MARGIN_LANDSCAPE 20
#define IME_CAP_INSET_X 4
#define IME_CAP_INSET_Y 5
#define IME_LETTER_FONT_PORTRAIT 34
#define IME_LETTER_FONT_LANDSCAPE 30
#define IME_CANDIDATE_SPACING 16

extern const char *const ime_symbol_chars[10];

enum ime_key_type {
    IME_KEY_PAD = 0,
    IME_KEY_CHAR,
    IME_KEY_SPACE,
    IME_KEY_ENTER,
    IME_KEY_BACKSPACE,
    IME_KEY_SHIFT,
    IME_KEY_SYMBOLS,
    IME_KEY_LETTERS,
    IME_KEY_LANG,
    IME_KEY_DISMISS,
    IME_KEY_PROBE,
    IME_KEY_CANDIDATE,
    IME_KEY_CAND_PREV,
    IME_KEY_CAND_NEXT,
    IME_KEY_SYMBOL_PAGE,
};

struct ime_rect { int x, y, w, h; };

struct ime_key {
    enum ime_key_type type;
    const char *label, *label_lower, *label_upper, *text;
    uint32_t code;
    bool shift, letter, disabled;
    int row, col, candidate_index;
    struct ime_rect draw, touch;
};

struct ime_layout {
    int width, height;
    bool landscape, probe, sensitive, preview, caps, caps_locked, bar_shown, suggestions, bar_enabled;
    int symbol_page;
    enum ime_page page;
    enum ime_lang lang;
    enum ime_field_kind field;
    int bar_h, row_h, margin, font_px, fn_font_px, candidate_font_px, keyboard_height;
    struct ime_rect bar, preedit, cand_area, probe_rect, pager_prev, pager_next;
    int base_nkeys, nkeys, cand_page, cand_pages;
    struct ime_key keys[IME_MAX_KEYS];
};

void ime_layout_init(struct ime_layout *l);
void ime_layout_set_mode(struct ime_layout *l, enum ime_page page, enum ime_lang lang,
                         enum ime_field_kind field, bool probe);
bool ime_layout_resize(struct ime_layout *l, int width, int height, bool landscape);
void ime_layout_set_caps(struct ime_layout *l, bool caps, bool locked);
const struct ime_key *ime_layout_key_at(const struct ime_layout *l, int x, int y);
const struct ime_key *ime_layout_probe_key(const struct ime_layout *l);
int ime_layout_candidates(struct ime_layout *l, const char *const *items, const int *widths,
                          int count, int page, int *pages_out);
int ime_layout_preedit_offset(int text_width, int cursor_x, int area_width);

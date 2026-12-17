// SPDX-License-Identifier: GPL-3.0-or-later
#include "ime/layout.h"
#include "ime/policy.h"
#include "ime/touch.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct events {
    struct ime_touch_event items[64];
    int count;
};

static void collect(void *user, const struct ime_touch_event *ev)
{
    struct events *e = user;
    assert(e->count < 64);
    e->items[e->count++] = *ev;
}

static int count_type(const struct events *e, enum ime_touch_event_type type)
{
    int n = 0;
    for (int i = 0; i < e->count; i++)
        if (e->items[i].type == type)
            n++;
    return n;
}

static const struct ime_key *key_label(const struct ime_layout *l, const char *label)
{
    for (int i = 0; i < l->nkeys; i++)
        if (l->keys[i].label && !strcmp(l->keys[i].label, label))
            return &l->keys[i];
    return NULL;
}

static const struct ime_key *key_upper(const struct ime_layout *l, const char *upper)
{
    for (int i = 0; i < l->nkeys; i++)
        if (l->keys[i].label_upper && !strcmp(l->keys[i].label_upper, upper))
            return &l->keys[i];
    return NULL;
}

static int cx(const struct ime_rect *r) { return r->x + r->w / 2; }
static int cy(const struct ime_rect *r) { return r->y + r->h / 2; }

static void check_no_overlap(const struct ime_layout *l)
{
    for (int i = 0; i < l->nkeys; i++) {
        const struct ime_key *a = &l->keys[i];
        if (a->type == IME_KEY_PAD || a->touch.w == 0)
            continue;
        assert(a->touch.x >= 0 && a->touch.x + a->touch.w <= l->width);
        assert(a->touch.y >= 0 && a->touch.y + a->touch.h <= l->keyboard_height);
        assert(a->draw.x >= a->touch.x && a->draw.x + a->draw.w <= a->touch.x + a->touch.w);
        assert(a->draw.y >= a->touch.y && a->draw.y + a->draw.h <= a->touch.y + a->touch.h);
        for (int j = i + 1; j < l->nkeys; j++) {
            const struct ime_key *b = &l->keys[j];
            if (b->type == IME_KEY_PAD || b->touch.w == 0)
                continue;
            bool overlap = a->touch.x < b->touch.x + b->touch.w &&
                           b->touch.x < a->touch.x + a->touch.w &&
                           a->touch.y < b->touch.y + b->touch.h &&
                           b->touch.y < a->touch.y + a->touch.h;
            assert(!overlap);
        }
    }
}

static void test_layout(void)
{
    struct ime_layout l;
    ime_layout_init(&l);
    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    assert(l.keyboard_height == 4 * IME_ROW_H_PORTRAIT + IME_PAD_V * 2);
    assert(l.font_px == IME_LETTER_FONT_PORTRAIT && l.margin == IME_MARGIN_PORTRAIT);
    assert(!l.bar_shown && l.preview);
    check_no_overlap(&l);
    const struct ime_key *q = key_label(&l, "q");
    const struct ime_key *p = key_label(&l, "p");
    const struct ime_key *a = key_label(&l, "a");
    const struct ime_key *l9 = key_label(&l, "l");
    const struct ime_key *z = key_label(&l, "z");
    const struct ime_key *m = key_label(&l, "m");
    assert(q && p && a && l9 && z && m);
    assert(q->touch.x == 8 && q->touch.w == 78 && q->touch.h == 88);
    assert(p->touch.x + p->touch.w == 792);
    assert(q->draw.w == 70 && q->draw.h == 78);
    assert(a->touch.x == 47 && a->touch.y == 96);
    assert(a->touch.x + a->touch.w / 2 > q->touch.x + q->touch.w / 2);
    assert(l9->touch.x + l9->touch.w == 752);
    assert(l9->touch.y == 96);
    assert(a->touch.w == 78);
    assert(l9->touch.x == 674);
    for (int c = 0; c < 9; c++) {
        const char *name = "asdfghjkl";
        char s[2] = {name[c], 0};
        const struct ime_key *k = key_label(&l, s);
        assert(k && k->touch.y == 96);
        assert(k->touch.x > 0 && k->touch.x + k->touch.w <= 792);
        assert(k->touch.w >= 78);
        if (c > 0)
            assert(k->touch.x >= key_label(&l, (char[]){name[c - 1], 0})->touch.x + 78);
    }
    const struct ime_key *shift = NULL, *back = NULL;
    for (int i = 0; i < l.nkeys; i++) {
        if (l.keys[i].type == IME_KEY_SHIFT)
            shift = &l.keys[i];
        if (l.keys[i].type == IME_KEY_BACKSPACE)
            back = &l.keys[i];
    }
    assert(shift && back);
    assert(shift->touch.x == 8 && shift->touch.w == 117 && shift->touch.y == 184);
    assert(z->touch.x == 125 && z->touch.y == 184);
    assert(m->touch.x + m->touch.w == back->touch.x);
    assert(back->touch.x + back->touch.w == 792 && back->touch.w == 118);
    assert(m->touch.x == 596 && m->touch.w == 78);
    const struct ime_key *bottom[7];
    for (int i = 0; i < 7; i++)
        bottom[i] = key_label(&l, (const char *[]){"123", "EN", ",", "空格", ".", "收起", "⏎"}[i]);
    for (int i = 0; i < 7; i++)
        assert(bottom[i] && bottom[i]->row == 3 && bottom[i]->col == i);
    assert(bottom[0]->type == IME_KEY_SYMBOLS && !strcmp(bottom[0]->label, "123"));
    assert(bottom[1]->type == IME_KEY_LANG && !strcmp(bottom[1]->label, "EN"));
    assert(bottom[2]->type == IME_KEY_CHAR && !strcmp(bottom[2]->label, ","));
    assert(bottom[3]->type == IME_KEY_SPACE && bottom[3]->touch.w == 224);
    assert(bottom[4]->type == IME_KEY_CHAR && !strcmp(bottom[4]->label, "."));
    assert(bottom[5]->type == IME_KEY_DISMISS && !strcmp(bottom[5]->label, "收起"));
    assert(bottom[6]->type == IME_KEY_ENTER);
    assert(bottom[0]->touch.x == 8 && bottom[6]->touch.x + bottom[6]->touch.w == 792);
    for (int i = 0; i < 6; i++)
        assert(bottom[i]->touch.x + bottom[i]->touch.w == bottom[i + 1]->touch.x);
    assert(bottom[0]->touch.y == 272 && bottom[6]->touch.y == 272);
    assert(ime_layout_key_at(&l, cx(&q->touch), cy(&q->touch)) == q);
    assert(ime_layout_key_at(&l, 0, 600) == NULL);
    assert(ime_layout_key_at(&l, 400, 1279) == NULL);

    ime_layout_set_caps(&l, true, false);
    assert(key_upper(&l, "Q")->shift && !strcmp(key_upper(&l, "Q")->label, "Q"));
    ime_layout_set_caps(&l, false, false);
    assert(!key_upper(&l, "Q")->shift && !strcmp(key_upper(&l, "Q")->label, "q"));

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_ZH, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    assert(l.bar_shown && l.bar_h == 80);
    assert(l.keyboard_height == 4 * 88 + 16 + 80);
    assert(key_label(&l, "q")->touch.y == 88);
    assert(key_label(&l, "中/英") && key_label(&l, "，") && key_label(&l, "。"));
    check_no_overlap(&l);

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, true);
    assert(ime_layout_resize(&l, 800, 1280, false));
    assert(!l.bar_shown);
    const struct ime_key *probe = ime_layout_probe_key(&l);
    assert(probe && probe->type == IME_KEY_PROBE && !strcmp(probe->label, "你好"));
    assert(key_label(&l, "EN") == NULL);
    assert(probe->touch.x == bottom[1]->touch.x && probe->touch.w == bottom[1]->touch.w);
    assert(probe->touch.y == bottom[1]->touch.y);
    check_no_overlap(&l);

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_PASSWORD, true);
    assert(ime_layout_resize(&l, 800, 1280, false));
    assert(!l.preview);
    assert(key_label(&l, "123"));
    assert(ime_layout_probe_key(&l)->disabled);
    check_no_overlap(&l);

    ime_layout_set_mode(&l, IME_PAGE_SYMBOLS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    check_no_overlap(&l);
    const char *syms_page0[] = {"'", "@", "-", "/", "!", "?", ":", ";", "$", "^", "(", ")", "_", "*", "#", "%", "&", "+", "~", "|"};
    for (size_t i = 0; i < sizeof(syms_page0) / sizeof(syms_page0[0]); i++)
        assert(key_label(&l, syms_page0[i]));
    assert(key_label(&l, "ABC") && key_label(&l, "ABC")->type == IME_KEY_LETTERS);
    const struct ime_key *symbol_page = key_label(&l, "2/2");
    assert(symbol_page && symbol_page->type == IME_KEY_SYMBOL_PAGE);
    assert(symbol_page->touch.y + symbol_page->touch.h <= l.keyboard_height);
    assert(symbol_page->touch.x >= 0);
    assert(key_label(&l, "收起") && key_label(&l, "⌫") && key_label(&l, "空格"));
    for (int i = 0; i < 10; i++) {
        char digit[] = {(char)('0' + i), 0};
        const struct ime_key *k = key_label(&l, digit);
        assert(k && ime_layout_key_at(&l, k->touch.x + 10, k->touch.y + 10) == k);
    }
    assert(key_label(&l, "ABC")->touch.y == 88 * 3 + 8);
    assert(key_label(&l, "ABC")->touch.x == 8);
    assert(key_label(&l, "⌫")->touch.y == 88 * 3 + 8);
    l.symbol_page = 1;
    ime_layout_set_mode(&l, IME_PAGE_SYMBOLS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    const char *syms_page1[] = {"=", "\"", "<", ">", "[", "]", "{", "}", "`", "\\", "±", "€", "£", "¥", "¢", "§", "©", "®", "™", "°"};
    for (size_t i = 0; i < sizeof(syms_page1) / sizeof(syms_page1[0]); i++)
        assert(key_label(&l, syms_page1[i]));
    for (int i = 0; i < l.nkeys; i++) {
        if (l.keys[i].label && !strcmp(l.keys[i].label, "\\")) {
            int matches = 0;
            for (int j = 0; j < l.nkeys; j++)
                if (l.keys[j].label && !strcmp(l.keys[j].label, "\\"))
                    matches++;
            assert(matches == 1);
        }
    }
    for (size_t i = 0; i < sizeof(syms_page1) / sizeof(syms_page1[0]); i++)
        assert(key_label(&l, syms_page1[i]));
    assert(key_label(&l, "1/2") && key_label(&l, "1/2")->type == IME_KEY_SYMBOL_PAGE);
    assert(ime_layout_key_at(&l, cx(&key_label(&l, "1/2")->touch),
                             cy(&key_label(&l, "1/2")->touch))->type == IME_KEY_SYMBOL_PAGE);
    check_no_overlap(&l);

    ime_layout_set_mode(&l, IME_PAGE_NUMBERS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    check_no_overlap(&l);
    assert(l.keyboard_height == 5 * 72 + 16);
    for (int i = 1; i <= 9; i++) {
        char s[2] = {(char)('0' + i), 0};
        const struct ime_key *k = key_label(&l, s);
        assert(k && k->row == (i - 1) / 3 && k->col == (i - 1) % 3 && k->touch.h == 72);
        assert(k->touch.w >= 260 && k->touch.w <= 262);
    }
    const struct ime_key *zero = key_label(&l, "0");
    assert(zero && zero->row == 3 && zero->col == 1);
    assert(key_label(&l, ".") && key_label(&l, ".")->row == 4);
    assert(key_label(&l, "⌫") && key_label(&l, "⌫")->row == 3);
    assert(key_label(&l, "收起") && key_label(&l, "收起")->row == 3);
    assert(key_label(&l, "⏎") && key_label(&l, "⏎")->row == 4);
    assert(key_label(&l, "-") && key_label(&l, "-")->row == 4);

    ime_layout_set_mode(&l, IME_PAGE_NUMBERS, IME_LANG_EN, IME_FIELD_PIN, true);
    assert(ime_layout_resize(&l, 800, 1280, false));
    check_no_overlap(&l);
    assert(key_label(&l, "EN") == NULL);
    assert(ime_layout_probe_key(&l) == NULL);
    assert(l.nkeys == 13 && !key_label(&l, ".") && !key_label(&l, "ABC"));

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_DIGITS, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    assert(l.page == IME_PAGE_NUMBERS);

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 1280, 800, true));
    check_no_overlap(&l);
    assert(l.font_px == 30 && l.margin == 20 && l.row_h == 68);
    assert(l.keyboard_height == 4 * 68 + 16);
    assert(key_label(&l, "q")->touch.x == 20 && key_label(&l, "q")->touch.w == 124);
    assert(key_label(&l, "p")->touch.x + key_label(&l, "p")->touch.w == 1260);
    assert(key_label(&l, "q")->draw.w == 116 && key_label(&l, "q")->draw.h == 58);
}

static void test_candidates(void)
{
    struct ime_layout l;
    ime_layout_init(&l);
    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_ZH, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    const char *items[] = {"你好", "尼", "你", "拟", "泥", "妮"};
    const int widths[] = {68, 34, 34, 34, 34, 34};
    int pages = 0;
    int n = ime_layout_candidates(&l, items, widths, 6, 0, &pages);
    assert(pages >= 1);
    assert(n >= 1);
    for (int i = 0; i < n; i++) {
        const struct ime_key *k = &l.keys[l.base_nkeys + i];
        assert(k->type == IME_KEY_CANDIDATE && k->candidate_index == i);
        assert(k->touch.x >= l.cand_area.x);
        assert(k->touch.x + k->touch.w <= l.cand_area.x + l.cand_area.w);
        assert(k->touch.y == 0 && k->touch.h == 80);
        assert(!strcmp(k->label, items[i]));
        if (i > 0)
            assert(l.keys[l.base_nkeys + i - 1].touch.x +
                       l.keys[l.base_nkeys + i - 1].touch.w <=
                   k->touch.x);
    }
    assert(l.keys[l.base_nkeys].touch.w == 84);
    assert(l.keys[l.base_nkeys + 1].touch.w == 50);
    check_no_overlap(&l);
    struct ime_layout fresh;
    ime_layout_init(&fresh);
    ime_layout_set_mode(&fresh, IME_PAGE_LETTERS, IME_LANG_ZH, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&fresh, 800, 1280, false));
    assert(fresh.preedit.w == 200);
    assert(fresh.cand_area.x == fresh.preedit.x + fresh.preedit.w + IME_CANDIDATE_SPACING / 2);
    assert(fresh.cand_area.x + fresh.cand_area.w == 792);
    fresh.preedit.w = 32;
    fresh.cand_area.x = fresh.margin + 32;
    fresh.cand_area.w = fresh.width - fresh.margin - fresh.cand_area.x;
    assert(ime_layout_candidates(&fresh, items, widths, 6, 0, &pages) == 6);
    assert(fresh.keys[fresh.base_nkeys].draw.x == 40);
    assert(ime_layout_key_at(&fresh, 40, 30) == &fresh.keys[fresh.base_nkeys]);
    const char *many[20] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j",
                            "k", "l", "m", "n", "o", "p", "q", "r", "s", "t"};
    int manyw[20];
    for (int i = 0; i < 20; i++)
        manyw[i] = 34;
    fresh.bar_enabled = true;
    ime_layout_set_mode(&fresh, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&fresh, 800, 1280, false));
    const int full[] = {360, 390};
    assert(ime_layout_candidates(&fresh, many, full, 2, 0, &pages) == 2);
    assert(pages == 1 && fresh.keys[fresh.base_nkeys].touch.x == fresh.margin);
    n = ime_layout_candidates(&l, many, manyw, 20, 0, &pages);
    assert(pages >= 2 && n > 0 && n < 20);
    int p0 = n;
    const struct ime_key *next = NULL;
    for (int i = 0; i < l.nkeys; i++)
        if (l.keys[i].type == IME_KEY_CAND_NEXT)
            next = &l.keys[i];
    assert(next && !next->disabled);
    assert(next->touch.x + next->touch.w == l.cand_area.x + l.cand_area.w);
    n = ime_layout_candidates(&l, many, manyw, 20, 1, &pages);
    assert(l.keys[l.base_nkeys].candidate_index == p0);
    assert(l.cand_page == 1);
    n = ime_layout_candidates(&l, many, manyw, 20, 99, &pages);
    assert(l.cand_page == pages - 1);
    assert(l.keys[l.base_nkeys + n - 1].candidate_index == 19);
    for (int i = 0; i < l.nkeys; i++)
        if (l.keys[i].type == IME_KEY_CAND_NEXT)
            assert(l.keys[i].disabled);
    n = ime_layout_candidates(&l, many, manyw, 20, -5, &pages);
    assert(l.cand_page == 0 && l.keys[l.base_nkeys].candidate_index == 0);
    n = ime_layout_candidates(&l, NULL, NULL, 0, 0, &pages);
    assert(n == 0 && pages == 0 && l.nkeys == l.base_nkeys);
    const char *huge[] = {"abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"};
    const int hugew[] = {900};
    n = ime_layout_candidates(&l, huge, hugew, 1, 0, &pages);
    assert(n == 1);
    assert(l.keys[l.base_nkeys].touch.x >= l.cand_area.x);
    assert(l.keys[l.base_nkeys].touch.x + l.keys[l.base_nkeys].touch.w <=
           l.cand_area.x + l.cand_area.w);
    assert(ime_layout_preedit_offset(100, 0, 300) == 0);
    assert(ime_layout_preedit_offset(100, 90, 300) == 0);
    assert(ime_layout_preedit_offset(500, 0, 300) == 0);
    assert(ime_layout_preedit_offset(500, 500, 300) == -200);
    int off = ime_layout_preedit_offset(500, 100, 300);
    assert(off <= 0 && off >= -200);
    assert(ime_layout_preedit_offset(500, 500, 300) == -200);
    assert(ime_layout_preedit_offset(0, 0, 300) == 0);
}

static void test_policy(void)
{
    struct ime_policy p;
    ime_policy_init(&p);
    assert(ime_policy_new_object(&p) == IME_ACT_NONE);
    assert(ime_policy_serial(&p) == 0);
    assert(!ime_policy_visible(&p) && ime_policy_focus_gen(&p) == 0);

    uint32_t act = ime_policy_activate(&p, 100);
    assert(act & IME_ACT_CANCEL_TOUCHES);
    assert(act & IME_ACT_CLEAR_LOCAL);
    assert(act & IME_ACT_CANCEL_HIDE_TIMER);
    assert(act & IME_ACT_LAYOUT);
    assert(!(act & IME_ACT_CLEAR_PREEDIT));
    assert(!ime_policy_visible(&p));
    assert(ime_policy_focus_gen(&p) == 1);
    assert(ime_policy_serial(&p) == 0);
    act = ime_policy_done(&p, 100);
    assert(act & IME_ACT_SHOW);
    assert(ime_policy_serial(&p) == 1);
    assert(ime_policy_active(&p) && ime_policy_visible(&p));
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    act = ime_policy_done(&p, 101);
    assert(!(act & IME_ACT_SHOW) && !(act & IME_ACT_HIDE));
    assert(ime_policy_serial(&p) == 2);
    assert(ime_policy_visible(&p));

    act = ime_policy_deactivate(&p, 200);
    assert(act & IME_ACT_CANCEL_TOUCHES);
    assert(act & IME_ACT_CLEAR_LOCAL);
    assert(!(act & IME_ACT_CLEAR_PREEDIT));
    assert(!(act & IME_ACT_HIDE));
    assert(ime_policy_visible(&p));
    assert(ime_policy_timer_armed(&p));
    assert(ime_policy_tick(&p, 319) == IME_ACT_NONE);
    assert(ime_policy_visible(&p));
    assert(ime_policy_tick(&p, 320) & IME_ACT_HIDE);
    assert(!ime_policy_visible(&p));
    assert(ime_policy_tick(&p, 321) == IME_ACT_NONE);
    {
        struct ime_policy w;
        ime_policy_init(&w);
        ime_policy_new_object(&w);
        ime_policy_activate(&w, 100);
        ime_policy_done(&w, 100);
        ime_policy_deactivate(&w, 0xffffffb0u);
        assert(ime_policy_timer_armed(&w));
        assert(ime_policy_tick(&w, 0xffffffffu) == IME_ACT_NONE);
        assert(ime_policy_tick(&w, (uint64_t)0xffffffb0u + IME_HIDE_DELAY_MS) & IME_ACT_HIDE);
        assert(!ime_policy_visible(&w));
    }
    act = ime_policy_done(&p, 322);
    assert(!(act & IME_ACT_SHOW) && !(act & IME_ACT_HIDE));
    assert(ime_policy_serial(&p) == 3);
    assert(!ime_policy_active(&p));
    assert(!ime_policy_visible(&p));

    ime_policy_activate(&p, 1000);
    ime_policy_done(&p, 1000);
    assert(ime_policy_focus_gen(&p) == 2 && ime_policy_visible(&p));
    ime_policy_deactivate(&p, 1010);
    assert(ime_policy_timer_armed(&p));
    act = ime_policy_activate(&p, 1020);
    assert(act & IME_ACT_CANCEL_HIDE_TIMER);
    assert(!ime_policy_timer_armed(&p));
    assert(ime_policy_tick(&p, 2000) == IME_ACT_NONE);
    assert(ime_policy_visible(&p));
    assert(ime_policy_focus_gen(&p) == 3);

    ime_policy_deactivate(&p, 2100);
    ime_policy_activate(&p, 2110);
    ime_policy_content_type(&p, 0, IME_PURPOSE_EMAIL);
    ime_policy_done(&p, 2110);
    assert(ime_policy_focus_gen(&p) == 4);
    assert(ime_policy_field(&p) == IME_FIELD_EMAIL);
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    assert(!ime_policy_learning(&p));
    ime_policy_done(&p, 2111);
    assert(ime_policy_field(&p) == IME_FIELD_EMAIL);

    ime_policy_deactivate(&p, 2200);
    ime_policy_tick(&p, 2300);
    ime_policy_activate(&p, 2310);
    ime_policy_content_type(&p, 0, IME_PURPOSE_PASSWORD);
    act = ime_policy_content_type(&p, 0, IME_PURPOSE_PASSWORD);
    assert(!(act & IME_ACT_CLEAR_PREEDIT));
    assert(ime_policy_sensitive(&p));
    assert(ime_policy_serial(&p) == 6);
    ime_policy_done(&p, 2310);
    assert(ime_policy_serial(&p) == 7);
    assert(ime_policy_field(&p) == IME_FIELD_PASSWORD);
    assert(ime_policy_sensitive(&p) && ime_policy_blocked(&p));
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    assert(!ime_policy_learning(&p));
    assert(!ime_policy_accepts_surrounding(&p));
    assert(!ime_policy_probe_allowed(&p));
    assert(ime_policy_toggle_lang(&p, 2311) & IME_ACT_BLOCK_ENGINE);
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    assert(ime_policy_manual_open(&p, 2320) & IME_ACT_SHOW);
    assert(ime_policy_visible(&p) && ime_policy_manual(&p));
    assert(!ime_policy_learning(&p) && !ime_policy_probe_allowed(&p));
    assert(ime_policy_dismiss(&p, 2330) & IME_ACT_HIDE);
    assert(!ime_policy_visible(&p));
    ime_policy_done(&p, 2340);
    assert(!ime_policy_visible(&p));
    assert(ime_policy_toggle(&p, 2350) & IME_ACT_SHOW);
    assert(ime_policy_visible(&p));

    ime_policy_activate(&p, 3000);
    assert(!ime_policy_sensitive(&p));
    assert(ime_policy_field(&p) == IME_FIELD_NORMAL);
    ime_policy_dismiss(&p, 2999);
    ime_policy_activate(&p, 3000);
    ime_policy_content_type(&p, IME_HINT_HIDDEN, IME_FIELD_NORMAL);
    assert(ime_policy_sensitive(&p));
    assert(!ime_policy_visible(&p));
    ime_policy_done(&p, 3002);
    assert(ime_policy_visible(&p));
    assert(ime_policy_field(&p) == IME_FIELD_PASSWORD);
    assert(ime_policy_sensitive(&p));
    assert(!ime_policy_learning(&p));

    ime_policy_activate(&p, 4000);
    ime_policy_done(&p, 4000);
    ime_policy_content_type(&p, 0, IME_PURPOSE_PIN);
    act = ime_policy_content_type(&p, 0, IME_PURPOSE_PIN);
    assert(act & IME_ACT_BLOCK_ENGINE);
    assert(ime_policy_sensitive(&p));
    ime_policy_done(&p, 4001);
    assert(ime_policy_field(&p) == IME_FIELD_PIN && ime_policy_sensitive(&p));

    ime_policy_set_engine(&p, true);
    ime_policy_set_probe(&p, true);
    ime_policy_activate(&p, 5000);
    ime_policy_done(&p, 5000);
    assert(ime_policy_probe_allowed(&p));
    assert(!ime_policy_learning(&p));
    act = ime_policy_toggle_lang(&p, 5001);
    assert(act & IME_ACT_CLEAR_PREEDIT);
    assert(act & IME_ACT_CLEAR_LOCAL);
    assert(act & IME_ACT_LAYOUT);
    assert(ime_policy_lang(&p) == IME_LANG_ZH);
    assert(ime_policy_set_page(&p, IME_PAGE_SYMBOLS) & IME_ACT_LAYOUT);
    assert(ime_policy_page(&p) == IME_PAGE_SYMBOLS);
    assert(ime_policy_lang(&p) == IME_LANG_ZH);
    assert(ime_policy_toggle_lang(&p, 5002) & IME_ACT_CLEAR_PREEDIT);
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    assert(ime_policy_page(&p) == IME_PAGE_LETTERS);
    ime_policy_toggle_lang(&p, 5003);
    assert(ime_policy_lang(&p) == IME_LANG_ZH);

    ime_policy_activate(&p, 6000);
    ime_policy_done(&p, 6000);
    assert(ime_policy_lang(&p) == IME_LANG_ZH);
    ime_policy_deactivate(&p, 6100);
    ime_policy_tick(&p, 6300);
    ime_policy_activate(&p, 6400);
    ime_policy_done(&p, 6400);
    assert(ime_policy_lang(&p) == IME_LANG_ZH);
    ime_policy_content_type(&p, 0, IME_PURPOSE_EMAIL);
    ime_policy_done(&p, 6401);
    assert(ime_policy_field(&p) == IME_FIELD_EMAIL);
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    ime_policy_deactivate(&p, 6500);
    ime_policy_tick(&p, 6700);
    ime_policy_activate(&p, 6800);
    ime_policy_done(&p, 6800);
    assert(ime_policy_field(&p) == IME_FIELD_NORMAL);
    assert(ime_policy_lang(&p) == IME_LANG_ZH);

    ime_policy_set_engine(&p, false);
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    assert(ime_policy_blocked(&p));
    ime_policy_activate(&p, 7000);
    ime_policy_done(&p, 7000);
    assert(ime_policy_visible(&p));
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    assert(!ime_policy_learning(&p));

    ime_policy_set_engine(&p, true);
    ime_policy_set_app(&p, IME_APP_TERMINAL);
    ime_policy_dismiss(&p, 7999);
    ime_policy_activate(&p, 8000);
    act = ime_policy_done(&p, 8000);
    assert(!(act & IME_ACT_SHOW));
    assert(!ime_policy_visible(&p));
    assert(ime_policy_manual_only(&p));
    assert(!ime_policy_learning(&p));
    assert(ime_policy_manual_open(&p, 8100) & IME_ACT_SHOW);
    assert(ime_policy_visible(&p));
    assert(ime_policy_toggle_lang(&p, 8101) & IME_ACT_BLOCK_ENGINE);
    assert(ime_policy_lang(&p) == IME_LANG_EN);
    ime_policy_set_app(&p, IME_APP_LAUNCHER);
    ime_policy_dismiss(&p, 8200);
    ime_policy_activate(&p, 8300);
    act = ime_policy_done(&p, 8300);
    assert(!(act & IME_ACT_SHOW));
    assert(!ime_policy_visible(&p));
    assert(ime_policy_manual_open(&p, 8400) & IME_ACT_SHOW);
    assert(ime_policy_visible(&p));
    ime_policy_set_app(&p, IME_APP_UNKNOWN);
    assert(!ime_policy_learning(&p));

    ime_policy_activate(&p, 9000);
    ime_policy_done(&p, 9000);
    ime_policy_deactivate(&p, 9100);
    ime_policy_tick(&p, 9300);
    assert(!ime_policy_visible(&p));
    ime_policy_activate(&p, 9400);
    ime_policy_done(&p, 9400);
    assert(ime_policy_visible(&p));
    act = ime_policy_im_lost(&p, true);
    assert(act & IME_ACT_HIDE);
    assert(act & IME_ACT_CANCEL_TOUCHES);
    assert(act & IME_ACT_CANCEL_HIDE_TIMER);
    assert(!ime_policy_visible(&p) && !ime_policy_active(&p));
    assert(ime_policy_done(&p, 9500) == IME_ACT_NONE);
    assert(!ime_policy_visible(&p));
    assert(ime_policy_manual_open(&p, 9600) & IME_ACT_SHOW);
    assert(ime_policy_visible(&p));
    act = ime_policy_im_lost(&p, false);
    assert(!(act & IME_ACT_HIDE));
    assert(ime_policy_visible(&p));
    assert(ime_policy_blocked(&p));
    act = ime_policy_disconnect(&p);
    assert(act & IME_ACT_HIDE);
    assert(act & IME_ACT_CANCEL_TOUCHES);
    assert(!ime_policy_visible(&p));
    assert(ime_policy_done(&p, 9700) == IME_ACT_NONE);
    assert(ime_policy_tick(&p, 10000) == IME_ACT_NONE);

    assert(ime_policy_classify(0, 0) == IME_FIELD_NORMAL);
    assert(ime_policy_classify(IME_HINT_SENSITIVE, 0) == IME_FIELD_PASSWORD);
    assert(ime_policy_classify(IME_HINT_HIDDEN, IME_PURPOSE_EMAIL) == IME_FIELD_PASSWORD);
    assert(ime_policy_classify(0, IME_PURPOSE_PIN) == IME_FIELD_PIN);
    assert(ime_policy_classify(IME_HINT_SENSITIVE, IME_PURPOSE_PIN) == IME_FIELD_PIN);
    assert(ime_policy_classify(0, IME_PURPOSE_PASSWORD) == IME_FIELD_PASSWORD);
    assert(ime_policy_classify(0, IME_PURPOSE_DIGITS) == IME_FIELD_DIGITS);
    assert(ime_policy_classify(0, IME_PURPOSE_NUMBER) == IME_FIELD_NUMBER);
    assert(ime_policy_classify(0, IME_PURPOSE_PHONE) == IME_FIELD_PHONE);
    assert(ime_policy_classify(0, IME_PURPOSE_URL) == IME_FIELD_URL);
    assert(ime_policy_classify(0, IME_PURPOSE_TERMINAL) == IME_FIELD_TERMINAL);
    assert(ime_policy_classify(0, 77) == IME_FIELD_NORMAL);
}

static void test_touch(void)
{
    struct ime_layout l;
    ime_layout_init(&l);
    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    struct events e = {0};
    struct ime_touch_state t;
    ime_touch_init(&t, &l, collect, &e);
    const struct ime_key *q = key_label(&l, "q");
    const struct ime_key *w = key_label(&l, "w");
    const struct ime_key *a = key_label(&l, "a");
    const struct ime_key *back = key_label(&l, "⌫");

    ime_touch_down(&t, 0, cx(&q->touch), cy(&q->touch), 100);
    assert(count_type(&e, IME_TOUCH_HIGHLIGHT) == 1);
    assert(count_type(&e, IME_TOUCH_PREVIEW) == 1);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(count_type(&e, IME_TOUCH_PRESS) == 0);
    ime_touch_motion(&t, 0, q->touch.x + q->touch.w + 7, cy(&q->touch), 110);
    assert(count_type(&e, IME_TOUCH_HIGHLIGHT) == 1);
    ime_touch_motion(&t, 0, q->touch.x + q->touch.w + 8, cy(&q->touch), 120);
    assert(count_type(&e, IME_TOUCH_HIGHLIGHT) == 2);
    assert(e.items[e.count - 1].key == w);
    ime_touch_motion(&t, 0, cx(&a->touch), cy(&a->touch), 130);
    assert(e.items[e.count - 1].key == a);
    assert(count_type(&e, IME_TOUCH_HIGHLIGHT) == 3);
    ime_touch_up(&t, 0, 140);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "a"));
    assert(count_type(&e, IME_TOUCH_PRESS) == 0);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 1, cx(&w->touch), cy(&w->touch), 200);
    ime_touch_motion(&t, 1, cx(&a->touch), cy(&a->touch), 210);
    ime_touch_motion(&t, 1, w->touch.x + w->touch.w / 2, w->touch.y + 4, 220);
    ime_touch_up(&t, 1, 230);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "w"));

    e.count = 0;
    ime_touch_down(&t, 2, cx(&a->touch), cy(&a->touch), 300);
    ime_touch_motion(&t, 2, 799, 1279, 310);
    ime_touch_up(&t, 2, 320);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 3, cx(&a->touch), cy(&a->touch), 400);
    ime_touch_cancel_all(&t);
    ime_touch_up(&t, 3, 410);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 10, cx(&q->touch), cy(&q->touch), 1000);
    ime_touch_down(&t, 11, cx(&w->touch), cy(&w->touch), 1001);
    ime_touch_up(&t, 11, 1010);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    ime_touch_up(&t, 10, 1020);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 2);
    const char *confirmed[2] = {NULL, NULL};
    int ci = 0;
    for (int i = 0; i < e.count; i++)
        if (e.items[i].type == IME_TOUCH_CONFIRM && ci < 2)
            confirmed[ci++] = e.items[i].text;
    assert(!strcmp(confirmed[0], "q"));
    assert(!strcmp(confirmed[1], "w"));
    e.count = 0;
    ime_touch_down(&t, 1, 45, 45, 1100);
    ime_touch_down(&t, 2, 120, 45, 1101);
    ime_touch_up(&t, 1, 1110);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "q"));
    ime_touch_cancel_all(&t);
    ime_touch_up(&t, 2, 1120);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);

    e.count = 0;
    ime_touch_down(&t, 20, cx(&back->touch), cy(&back->touch), 2000);
    assert(count_type(&e, IME_TOUCH_PRESS) == 1);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 0);
    ime_touch_tick(&t, 2399);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 0);
    ime_touch_tick(&t, 2400);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 1);
    ime_touch_tick(&t, 2470);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 2);
    ime_touch_tick(&t, 2540);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 3);
    ime_touch_motion(&t, 20, cx(&q->touch), cy(&q->touch), 2550);
    ime_touch_tick(&t, 3000);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 3);
    ime_touch_up(&t, 20, 3010);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 3);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 21, cx(&back->touch), cy(&back->touch), 4000);
    ime_touch_motion(&t, 21, back->touch.x - 20, cy(&back->touch), 4010);
    ime_touch_tick(&t, 5000);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 0);
    ime_touch_up(&t, 21, 5010);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);

    e.count = 0;
    const struct ime_key *shift = NULL;
    for (int i = 0; i < l.nkeys; i++)
        if (l.keys[i].type == IME_KEY_SHIFT)
            shift = &l.keys[i];
    ime_touch_down(&t, 30, cx(&shift->touch), cy(&shift->touch), 6000);
    ime_touch_up(&t, 30, 6010);
    assert(count_type(&e, IME_TOUCH_CAPS) == 1);
    {
        const struct ime_touch_event *caps = NULL;
        for (int i = 0; i < e.count; i++)
            if (e.items[i].type == IME_TOUCH_CAPS)
                caps = &e.items[i];
        assert(caps && caps->shift && !caps->locked);
    }
    ime_touch_down(&t, 31, cx(&q->touch), cy(&q->touch), 6100);
    ime_touch_up(&t, 31, 6110);
    assert(!strcmp(e.items[e.count - 1].text, "Q"));
    ime_touch_down(&t, 32, cx(&q->touch), cy(&q->touch), 6200);
    ime_touch_up(&t, 32, 6210);
    assert(!strcmp(e.items[e.count - 1].text, "q"));
    ime_touch_down(&t, 33, cx(&shift->touch), cy(&shift->touch), 6350);
    ime_touch_up(&t, 33, 6360);
    ime_touch_down(&t, 34, cx(&shift->touch), cy(&shift->touch), 6400);
    ime_touch_up(&t, 34, 6410);
    assert(e.items[e.count - 1].type == IME_TOUCH_CAPS && e.items[e.count - 1].locked);
    assert(key_upper(&l, "Q")->shift);
    ime_touch_down(&t, 35, cx(&q->touch), cy(&q->touch), 6600);
    ime_touch_up(&t, 35, 6610);
    assert(!strcmp(e.items[e.count - 1].text, "Q"));
    assert(key_upper(&l, "Q")->shift);
    ime_touch_down(&t, 36, cx(&shift->touch), cy(&shift->touch), 8000);
    ime_touch_up(&t, 36, 8010);
    assert(e.items[e.count - 1].type == IME_TOUCH_CAPS);
    assert(!e.items[e.count - 1].locked && !e.items[e.count - 1].shift);
    assert(!key_upper(&l, "Q")->shift);

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_ZH, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    const char *items[] = {"你好", "尼", "你", "拟"};
    const int widths[] = {68, 34, 34, 34};
    int pages = 0;
    ime_layout_candidates(&l, items, widths, 4, 0, &pages);
    ime_touch_set_layout(&t, &l);
    e.count = 0;
    const struct ime_key *cand = NULL;
    for (int i = 0; i < l.nkeys; i++)
        if (l.keys[i].type == IME_KEY_CANDIDATE) {
            cand = &l.keys[i];
            break;
        }
    assert(cand);
    ime_touch_down(&t, 40, cx(&cand->touch), cy(&cand->touch), 8000);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(count_type(&e, IME_TOUCH_PRESS) == 0);
    ime_touch_motion(&t, 40, 1, 1, 8010);
    ime_touch_up(&t, 40, 8020);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);

    e.count = 0;
    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, true);
    assert(ime_layout_resize(&l, 800, 1280, false));
    ime_touch_set_layout(&t, &l);
    const struct ime_key *probe = ime_layout_probe_key(&l);
    assert(probe);
    ime_touch_down(&t, 50, cx(&probe->touch), cy(&probe->touch), 9000);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(count_type(&e, IME_TOUCH_PRESS) == 0);
    ime_touch_up(&t, 50, 9010);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "你好"));
    ime_touch_up(&t, 50, 9020);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_PASSWORD, true);
    assert(ime_layout_resize(&l, 800, 1280, false));
    ime_touch_set_layout(&t, &l);
    e.count = 0;
    probe = ime_layout_probe_key(&l);
    assert(probe && probe->disabled);
    ime_touch_down(&t, 51, cx(&probe->touch), cy(&probe->touch), 9100);
    ime_touch_up(&t, 51, 9110);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(count_type(&e, IME_TOUCH_PREVIEW) == 0);
    ime_touch_down(&t, 52, cx(&key_label(&l, "q")->touch), cy(&key_label(&l, "q")->touch), 9200);
    assert(count_type(&e, IME_TOUCH_PREVIEW) == 0);
    ime_touch_up(&t, 52, 9210);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "q"));

    ime_layout_set_mode(&l, IME_PAGE_LETTERS, IME_LANG_EN, IME_FIELD_NORMAL, false);
    assert(ime_layout_resize(&l, 800, 1280, false));
    ime_touch_init(&t, &l, collect, &e);
    q = key_label(&l, "q");
    w = key_label(&l, "w");
    e.count = 0;
    ime_touch_down(&t, 60, cx(&q->touch), cy(&q->touch), 100);
    ime_touch_down(&t, 61, cx(&w->touch), cy(&w->touch), 101);
    ime_touch_cancel(&t, 60);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    ime_touch_up(&t, 61, 110);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "w"));
    ime_touch_up(&t, 60, 120);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 62, cx(&q->touch), cy(&q->touch), 200);
    ime_touch_down(&t, 63, cx(&w->touch), cy(&w->touch), 201);
    ime_touch_up(&t, 63, 210);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    ime_touch_cancel(&t, 62);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!strcmp(e.items[e.count - 1].text, "w"));
    ime_touch_cancel(&t, 62);
    ime_touch_cancel(&t, 999);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 70, cx(&q->touch), cy(&q->touch), 300);
    ime_touch_down(&t, 70, cx(&q->touch), cy(&q->touch), 301);
    assert(count_type(&e, IME_TOUCH_HIGHLIGHT) == 1);
    assert(count_type(&e, IME_TOUCH_PREVIEW) == 1);
    ime_touch_up(&t, 70, 310);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 71, cx(&back->touch), cy(&back->touch), 400);
    assert(count_type(&e, IME_TOUCH_PRESS) == 1);
    ime_touch_tick(&t, 800);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 1);
    ime_touch_cancel(&t, 71);
    ime_touch_tick(&t, 2000);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 1);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    ime_touch_up(&t, 71, 2010);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(!ime_touch_active(&t));

    e.count = 0;
    const uint64_t big = 0xfffffff0ull;
    ime_touch_down(&t, 72, cx(&back->touch), cy(&back->touch), big);
    ime_touch_tick(&t, big + 399);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 0);
    ime_touch_tick(&t, big + 400);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 1);
    ime_touch_tick(&t, big + 470);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 2);
    ime_touch_tick(&t, big + 540);
    assert(count_type(&e, IME_TOUCH_REPEAT) == 3);
    ime_touch_up(&t, 72, big + 0x100000000ull + 10);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 0);
    assert(!ime_touch_active(&t));

    e.count = 0;
    ime_touch_down(&t, 73, cx(&q->touch), cy(&q->touch), 100);
    ime_touch_up(&t, 73, 110);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    ime_touch_down(&t, 73, cx(&w->touch), cy(&w->touch), 120);
    ime_touch_cancel(&t, 73);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
    assert(!ime_touch_active(&t));
    ime_touch_up(&t, 73, 130);
    assert(count_type(&e, IME_TOUCH_CONFIRM) == 1);
}

int main(void)
{
    test_layout();
    test_candidates();
    test_policy();
    test_touch();
    puts("ime core ok");
    return 0;
}

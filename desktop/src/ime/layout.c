// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout.h"
#include <string.h>

static const char *const letters_lower[26] = {
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "a", "s", "d",
    "f", "g", "h", "j", "k", "l", "z", "x", "c", "v", "b", "n", "m",
};
static const char *const letters_upper[26] = {
    "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "A", "S", "D",
    "F", "G", "H", "J", "K", "L", "Z", "X", "C", "V", "B", "N", "M",
};

static const char *const symbol_rows[][10] = {
    {"'", "@", "-", "/", "!", "?", ":", ";", "$", "^"},
    {"(", ")", "_", "*", "#", "%", "&", "+", "~", "|"},
    {"=", "\"", "<", ">", "[", "]", "{", "}", "`", "\\"},
};
const char *const ime_symbol_chars[10] = {"±", "€", "£", "¥", "¢", "§", "©", "®", "™", "°"};
static const char *const num_rows[3][3] = {{"1", "2", "3"}, {"4", "5", "6"}, {"7", "8", "9"}};

static bool sensitive_field(enum ime_field_kind field)
{
    return field == IME_FIELD_PASSWORD || field == IME_FIELD_PIN;
}

static bool numeric_field(enum ime_field_kind field)
{
    return field == IME_FIELD_DIGITS || field == IME_FIELD_NUMBER || field == IME_FIELD_PHONE ||
           field == IME_FIELD_PIN;
}

static struct ime_key *add_key(struct ime_layout *l)
{
    if (l->nkeys >= IME_MAX_KEYS)
        return NULL;
    struct ime_key *k = &l->keys[l->nkeys++];
    memset(k, 0, sizeof(*k));
    return k;
}

static void add_char(struct ime_layout *l, int row, int col, const char *label, const char *upper,
                     uint32_t code)
{
    struct ime_key *k = add_key(l);
    if (!k)
        return;
    k->type = IME_KEY_CHAR;
    k->label_lower = label;
    k->label_upper = upper ? upper : label;
    k->letter = upper != NULL;
    k->label = l->caps ? k->label_upper : k->label_lower;
    k->text = k->label;
    k->code = code;
    k->row = row;
    k->col = col;
}

static void build_symbols(struct ime_layout *l);

static void add_special(struct ime_layout *l, enum ime_key_type type, const char *label,
                        const char *text, uint32_t code, int row, int col)
{
    struct ime_key *k = add_key(l);
    if (!k)
        return;
    k->type = type;
    k->label = label;
    k->text = text;
    k->code = code;
    k->row = row;
    k->col = col;
}

static void build_letters(struct ime_layout *l)
{
    for (int r = 0; r < 3; r++) {
        int n = r == 0 ? 10 : r == 1 ? 9 : 7;
        for (int c = 0; c < n; c++) {
            int i = (r == 0 ? 0 : r == 1 ? 10 : 19) + c;
            add_char(l, r, c, letters_lower[i], letters_upper[i], (uint32_t)letters_upper[i][0]);
        }
    }
    add_special(l, IME_KEY_SHIFT, "⇧", NULL, 0, 2, -1);
    add_special(l, IME_KEY_BACKSPACE, "⌫", "backspace", 0, 2, -2);
    add_special(l, IME_KEY_SYMBOLS, "123", NULL, 0, 3, 0);
    const char *comma = l->lang == IME_LANG_ZH ? "，" : ",";
    const char *period = l->lang == IME_LANG_ZH ? "。" : ".";
    add_char(l, 3, 2, comma, NULL, (uint32_t)comma[0]);
    add_special(l, IME_KEY_SPACE, "空格", " ", 32, 3, 3);
    add_char(l, 3, 4, period, NULL, (uint32_t)period[0]);
    add_special(l, IME_KEY_DISMISS, "收起", NULL, 0, 3, 5);
    add_special(l, IME_KEY_ENTER, "⏎", "\n", 13, 3, 6);
    if (l->field != IME_FIELD_PIN) {
        add_special(l, l->probe ? IME_KEY_PROBE : IME_KEY_LANG,
                    l->probe ? "你好" : l->lang == IME_LANG_ZH ? "中/英" : "EN",
                    l->probe ? "你好" : NULL, 0, 3, 1);
        if (l->probe)
            l->keys[l->nkeys - 1].disabled = l->sensitive;
    }
}

static void build_symbols(struct ime_layout *l)
{
    static const char *const digits[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
    for (int c = 0; c < 10; c++)
        add_char(l, 0, c, digits[c], NULL, digits[c][0]);
    int base = l->symbol_page ? 2 : 0;
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 10; c++) {
            const char *ch = base + r == 3 ? ime_symbol_chars[c] : symbol_rows[base + r][c];
            add_char(l, r + 1, c, ch, NULL, (uint32_t)ch[0]);
        }
    add_special(l, IME_KEY_LETTERS, "ABC", NULL, 0, 3, 0);
    add_special(l, IME_KEY_SYMBOL_PAGE, l->symbol_page ? "1/2" : "2/2", NULL, 0, 3, 1);
    add_char(l, 3, 2, ",", NULL, ',');
    add_special(l, IME_KEY_SPACE, "空格", " ", 32, 3, 3);
    add_char(l, 3, 4, ".", NULL, '.');
    add_special(l, IME_KEY_BACKSPACE, "⌫", "backspace", 0, 3, 5);
    add_special(l, IME_KEY_DISMISS, "收起", NULL, 0, 3, 6);
    add_special(l, IME_KEY_ENTER, "⏎", "\n", 13, 3, 7);
}

static void build_numbers(struct ime_layout *l)
{
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            add_char(l, r, c, num_rows[r][c], NULL, (uint32_t)num_rows[r][c][0]);
    add_special(l, IME_KEY_BACKSPACE, "⌫", "backspace", 0, 3, 0);
    add_char(l, 3, 1, "0", NULL, '0');
    add_special(l, IME_KEY_DISMISS, "收起", NULL, 0, 3, 2);
    int col = 0;
    if (l->field == IME_FIELD_PHONE) {
        add_char(l, 4, col++, "+", NULL, '+');
        add_char(l, 4, col++, "*", NULL, '*');
        add_char(l, 4, col++, "#", NULL, '#');
    } else if (l->field != IME_FIELD_PIN && l->field != IME_FIELD_DIGITS) {
        add_char(l, 4, col++, "-", NULL, '-');
        add_char(l, 4, col++, ".", NULL, '.');
    }
    add_special(l, IME_KEY_ENTER, "⏎", "\n", 13, 4, col);
}

void ime_layout_init(struct ime_layout *l)
{
    memset(l, 0, sizeof(*l));
    l->page = IME_PAGE_LETTERS;
    l->lang = IME_LANG_EN;
    l->field = IME_FIELD_NORMAL;
    l->preview = true;
    l->suggestions = true;
}

void ime_layout_set_mode(struct ime_layout *l, enum ime_page page, enum ime_lang lang,
                         enum ime_field_kind field, bool probe)
{
    if (page != IME_PAGE_SYMBOLS)
        l->symbol_page = 0;
    l->page = page;
    l->lang = lang;
    l->field = field;
    l->probe = probe;
    l->sensitive = sensitive_field(field);
    l->preview = !l->sensitive;
    if (numeric_field(field))
        l->page = IME_PAGE_NUMBERS;
}

static void place_cap(struct ime_key *k)
{
    k->draw.x = k->touch.x + IME_CAP_INSET_X;
    k->draw.y = k->touch.y + IME_CAP_INSET_Y;
    k->draw.w = k->touch.w - 2 * IME_CAP_INSET_X;
    k->draw.h = k->touch.h - 2 * IME_CAP_INSET_Y;
}

static void place_weighted(struct ime_layout *l, int row, int y, const int *weights, int n)
{
    int avail = l->width - 2 * l->margin;
    int total = 0;
    for (int i = 0; i < n; i++)
        total += weights[i];
    int edge = l->margin;
    int accum = 0;
    for (int i = 0; i < n; i++) {
        accum += weights[i];
        int next = l->margin + (int)((long long)accum * avail / total);
        struct ime_key *k = NULL;
        for (int j = 0; j < l->nkeys; j++)
            if (l->keys[j].row == row && l->keys[j].col == i) {
                k = &l->keys[j];
                break;
            }
        if (k) {
            k->touch = (struct ime_rect){edge, y, next - edge, l->row_h};
            place_cap(k);
        }
        edge = next;
    }
}

static void place_cells(struct ime_layout *l, int top, int cols, int row, int row_base)
{
    int avail = l->width - 2 * l->margin;
    for (int i = 0; i < l->nkeys; i++) {
        struct ime_key *k = &l->keys[i];
        if (k->type != IME_KEY_CHAR || k->row != row || k->col < 0)
            continue;
        int x0 = l->margin + (int)((long long)k->col * avail / cols);
        int x1 = l->margin + (int)((long long)(k->col + 1) * avail / cols);
        k->touch = (struct ime_rect){x0, top + (row - row_base) * l->row_h, x1 - x0, l->row_h};
        place_cap(k);
    }
}

bool ime_layout_resize(struct ime_layout *l, int width, int height, bool landscape)
{
    if (width <= 0 || height <= 0)
        return false;
    l->width = width;
    l->height = height;
    l->landscape = landscape;
    l->margin = landscape ? IME_MARGIN_LANDSCAPE : IME_MARGIN_PORTRAIT;
    l->row_h = l->page == IME_PAGE_NUMBERS
                   ? (landscape ? IME_NUM_ROW_H_LANDSCAPE : IME_NUM_ROW_H_PORTRAIT)
                   : (landscape ? IME_ROW_H_LANDSCAPE : IME_ROW_H_PORTRAIT);
    l->font_px = landscape ? IME_LETTER_FONT_LANDSCAPE : IME_LETTER_FONT_PORTRAIT;
    l->fn_font_px = l->font_px / 2;
    l->candidate_font_px = landscape ? 26 : 30;
    l->bar_shown = l->page == IME_PAGE_LETTERS && !l->sensitive &&
                   (l->lang == IME_LANG_EN ? l->bar_enabled : l->suggestions);
    l->bar_h = l->bar_shown ? (landscape ? IME_BAR_H_LANDSCAPE : IME_BAR_H_PORTRAIT) : 0;
    l->nkeys = 0;
    l->base_nkeys = 0;
    l->cand_page = 0;
    l->cand_pages = 0;
    int rows = 0;
    switch (l->page) {
    case IME_PAGE_SYMBOLS:
        rows = 4;
        build_symbols(l);
        break;
    case IME_PAGE_NUMBERS:
        rows = 5;
        build_numbers(l);
        break;
    default:
        rows = 4;
        build_letters(l);
        break;
    }
    l->base_nkeys = l->nkeys;
    l->keyboard_height = rows * l->row_h + IME_PAD_V * 2 + l->bar_h;
    l->bar = (struct ime_rect){0, 0, width, l->bar_h};
    int text_w = l->width - l->margin * 2;
    int preedit_w = l->bar_shown ? text_w / 3 : 0;
    if (l->bar_shown && l->lang == IME_LANG_ZH)
        preedit_w = l->font_px * 5 + l->candidate_font_px;
    if (l->bar_shown && l->lang == IME_LANG_EN)
        preedit_w = 0;
    int min_candidate = l->font_px * 3;
    if (l->bar_shown && text_w - min_candidate < preedit_w)
        preedit_w = text_w - min_candidate;
    if (l->bar_shown && l->lang == IME_LANG_ZH && preedit_w < l->font_px * 2)
        preedit_w = l->font_px * 2;
    l->preedit = (struct ime_rect){l->margin, 0, preedit_w, l->bar_h};
    int area_x = l->preedit.x + l->preedit.w + (preedit_w ? IME_CANDIDATE_SPACING / 2 : 0);
    l->cand_area = (struct ime_rect){area_x, 0, width - l->margin - area_x, l->bar_h};
    l->probe_rect = (struct ime_rect){0, 0, 0, 0};
    l->pager_prev = (struct ime_rect){0, 0, 0, 0};
    l->pager_next = (struct ime_rect){0, 0, 0, 0};
    int top = l->bar_h + IME_PAD_V;
    if (l->page == IME_PAGE_NUMBERS) {
        place_cells(l, top, 3, 0, 0);
        place_cells(l, top, 3, 1, 0);
        place_cells(l, top, 3, 2, 0);
        place_weighted(l, 3, top + 3 * l->row_h, (const int[]){1, 1, 1}, 3);
        place_weighted(l, 4, top + 4 * l->row_h, (const int[]){1, 1, 1, 1}, l->nkeys - 12);
    } else if (l->page == IME_PAGE_SYMBOLS) {
        place_cells(l, top, 10, 0, 0);
        place_cells(l, top, 10, 1, 0);
        place_cells(l, top, 10, 2, 0);
        place_weighted(l, 3, top + 3 * l->row_h, (const int[]){2, 2, 2, 5, 2, 2, 3, 2}, 8);
    } else {
        int avail = width - 2 * l->margin;
        for (int i = 0; i < l->nkeys; i++) {
            struct ime_key *k = &l->keys[i];
            if (k->row > 2)
                continue;
            int start = 2 * k->col + (int[]){0, 1, 3}[k->row];
            if (k->type == IME_KEY_SHIFT)
                start = 0;
            if (k->type == IME_KEY_BACKSPACE)
                start = 17;
            int end = start + (k->letter ? 2 : 3);
            int x0 = l->margin + start * avail / 20;
            int x1 = l->margin + end * avail / 20;
            k->touch = (struct ime_rect){x0, top + k->row * l->row_h, x1 - x0, l->row_h};
            place_cap(k);
        }
        place_weighted(l, 3, top + 3 * l->row_h, (const int[]){2, 2, 2, 6, 2, 3, 4}, 7);
        for (int i = 0; i < l->nkeys; i++) {
            struct ime_key *k = &l->keys[i];
            if (k->type != IME_KEY_PROBE)
                continue;
            for (int j = 0; j < l->nkeys; j++)
                if (l->keys[j].row == 3 && l->keys[j].col == 1) {
                    k->touch = l->keys[j].touch;
                    place_cap(k);
                    l->probe_rect = k->touch;
                }
        }
    }
    return true;
}

void ime_layout_set_caps(struct ime_layout *l, bool caps, bool locked)
{
    l->caps = caps;
    l->caps_locked = locked;
    for (int i = 0; i < l->nkeys; i++) {
        struct ime_key *k = &l->keys[i];
        if (!k->letter)
            continue;
        k->label = caps ? k->label_upper : k->label_lower;
        k->shift = caps;
        k->text = k->label;
    }
}

const struct ime_key *ime_layout_key_at(const struct ime_layout *l, int x, int y)
{
    if (x < 0 || y < 0 || x >= l->width || y >= l->height)
        return NULL;
    for (int i = 0; i < l->nkeys; i++) {
        const struct ime_key *k = &l->keys[i];
        if (k->type == IME_KEY_PAD || k->touch.w <= 0 || k->touch.h <= 0)
            continue;
        if (x >= k->touch.x && y >= k->touch.y && x < k->touch.x + k->touch.w &&
            y < k->touch.y + k->touch.h)
            return k;
    }
    return NULL;
}

const struct ime_key *ime_layout_probe_key(const struct ime_layout *l)
{
    for (int i = 0; i < l->nkeys; i++)
        if (l->keys[i].type == IME_KEY_PROBE)
            return &l->keys[i];
    return NULL;
}

int ime_layout_candidates(struct ime_layout *l, const char *const *items, const int *widths,
                          int count, int page, int *pages_out)
{
    l->nkeys = l->base_nkeys;
    l->cand_page = 0;
    l->cand_pages = 0;
    if (pages_out)
        *pages_out = 0;
    if (!l->bar_shown || !items || !widths || count <= 0)
        return 0;
    int pager_w = 0;
    int remaining = l->cand_area.w;
    for (int i = 0; i < count; i++) {
        remaining -= widths[i] + IME_CANDIDATE_SPACING;
        if (remaining < 0 && count > 1) {
            pager_w = l->font_px * 2;
            break;
        }
    }
    int usable = l->cand_area.w - pager_w;
    if (usable <= 0)
        return 0;
    int starts[64], counts[64], pages = 0, idx = 0;
    while (idx < count && pages < 64) {
        int used = 0, n = 0, start = idx;
        while (idx < count) {
            int w = widths[idx] + IME_CANDIDATE_SPACING;
            if (w > usable)
                w = usable;
            if (n > 0 && used + w > usable)
                break;
            used += w;
            n++;
            idx++;
            if (used >= usable)
                break;
        }
        starts[pages] = start;
        counts[pages] = n;
        pages++;
    }
    if (pages_out)
        *pages_out = pages;
    if (pages == 0)
        return 0;
    if (page < 0)
        page = 0;
    if (page >= pages)
        page = pages - 1;
    int used = 0, n = 0;
    for (int i = 0; i < counts[page]; i++) {
        int ci = starts[page] + i;
        int w = widths[ci] + IME_CANDIDATE_SPACING;
        if (w > usable)
            w = usable;
        if (n > 0 && used + w > usable)
            break;
        struct ime_key *k = add_key(l);
        if (!k)
            break;
        k->type = IME_KEY_CANDIDATE;
        k->label = items[ci];
        k->text = items[ci];
        k->candidate_index = ci;
        k->row = -1;
        k->touch = (struct ime_rect){l->cand_area.x + used, l->bar.y, w, l->bar_h};
        k->draw = k->touch;
        used += w;
        n++;
        if (used >= usable)
            break;
    }
    l->cand_page = page;
    l->cand_pages = pages;
    if (pages > 1) {
        int pw = pager_w / 2;
        struct ime_key *prev = add_key(l);
        if (prev) {
            prev->type = IME_KEY_CAND_PREV;
            prev->label = "‹";
            prev->row = -1;
            prev->disabled = page <= 0;
            prev->touch = (struct ime_rect){l->cand_area.x + l->cand_area.w - pager_w, l->bar.y,
                                            pw, l->bar_h};
            prev->draw = prev->touch;
            l->pager_prev = prev->touch;
        }
        struct ime_key *next = add_key(l);
        if (next) {
            next->type = IME_KEY_CAND_NEXT;
            next->label = "›";
            next->row = -1;
            next->disabled = page >= pages - 1;
            next->touch = (struct ime_rect){l->cand_area.x + l->cand_area.w - pw, l->bar.y, pw,
                                            l->bar_h};
            next->draw = next->touch;
            l->pager_next = next->touch;
        }
    }
    return n;
}

int ime_layout_preedit_offset(int text_width, int cursor_x, int area_width)
{
    if (text_width <= area_width || cursor_x <= 0)
        return 0;
    int max = area_width - text_width;
    int off = area_width - cursor_x - IME_CANDIDATE_SPACING;
    if (off > 0)
        off = 0;
    if (off < max)
        off = max;
    return off;
}

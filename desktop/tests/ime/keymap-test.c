// SPDX-License-Identifier: GPL-3.0-or-later
#include "ime/keymap.h"
#include "ime/layout.h"
#include <assert.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>

int main(void)
{
    g_autofree char *text = ime_keymap_compile_xkb();
    assert(text);
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    assert(ctx);
    struct xkb_keymap *keymap = xkb_keymap_new_from_string(ctx, text, XKB_KEYMAP_FORMAT_TEXT_V1,
                                                           XKB_KEYMAP_COMPILE_NO_FLAGS);
    assert(keymap);
    struct xkb_state *st = xkb_state_new(keymap);
    assert(st);
    for (int i = 0; i < (int)G_N_ELEMENTS(ime_symbol_chars); i++) {
        uint32_t u = g_utf8_get_char(ime_symbol_chars[i]);
        uint32_t code = ime_keymap_symbol_code(u);
        assert(code == (uint32_t)(KEY_F13 + i));
        assert(xkb_state_key_get_utf32(st, code + 8) == u);
    }
    assert(ime_keymap_symbol_code('a') == 0);
    assert(ime_keymap_symbol_code('1') == 0);
    assert(ime_keymap_symbol_code(' ') == 0);
    assert(xkb_state_key_get_utf32(st, KEY_A + 8) == 'a');
    assert(xkb_state_key_get_utf32(st, KEY_1 + 8) == '1');
    assert(xkb_state_key_get_utf32(st, KEY_SPACE + 8) == ' ');
    xkb_state_unref(st);
    xkb_keymap_unref(keymap);
    xkb_context_unref(ctx);
    puts("keymap ok");
    return 0;
}

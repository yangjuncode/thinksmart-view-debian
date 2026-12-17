// SPDX-License-Identifier: GPL-3.0-or-later
#include "keymap.h"
#include "layout.h"
#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <xkbcommon/xkbcommon.h>

char *ime_keymap_compile_xkb(void)
{
    GString *s = g_string_new("xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" }; "
                              "xkb_types { include \"complete\" }; "
                              "xkb_compatibility { include \"complete\" }; "
                              "xkb_symbols { include \"pc+us+inet(evdev)\"");
    for (int i = 0; i < (int)G_N_ELEMENTS(ime_symbol_chars); i++) {
        gunichar u = g_utf8_get_char(ime_symbol_chars[i]);
        g_string_append_printf(s, "%s replace key <FK%02d> { [ U%04X ] }", i ? ";" : "",
                               13 + i, (unsigned)u);
    }
    g_string_append(s, "; }; };");
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!ctx) {
        g_string_free(s, TRUE);
        return NULL;
    }
    struct xkb_keymap *keymap = xkb_keymap_new_from_string(ctx, s->str, XKB_KEYMAP_FORMAT_TEXT_V1,
                                                           XKB_KEYMAP_COMPILE_NO_FLAGS);
    g_string_free(s, TRUE);
    xkb_context_unref(ctx);
    if (!keymap)
        return NULL;
    char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    xkb_keymap_unref(keymap);
    return text;
}

uint32_t ime_keymap_symbol_code(uint32_t unicode)
{
    for (int i = 0; i < (int)G_N_ELEMENTS(ime_symbol_chars); i++)
        if (g_utf8_get_char(ime_symbol_chars[i]) == unicode)
            return KEY_F13 + (uint32_t)i;
    return 0;
}

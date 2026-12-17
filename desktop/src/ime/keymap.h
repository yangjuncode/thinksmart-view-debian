// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <glib.h>
#include <stdint.h>

char *ime_keymap_compile_xkb(void);
uint32_t ime_keymap_symbol_code(uint32_t unicode);

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stdlib.h>
#include <ctype.h>

/* VCNL4200 in_proximity_raw reports counts divided by 16, including fractional digits. */
static inline bool proximity_counts(const char *text, int *counts)
{
    char *end;
    double raw = strtod(text, &end);
    if (text == end || !(raw >= 0 && raw <= 65535.0 / 16))
        return false;
    while (isspace((unsigned char)*end))
        end++;
    if (*end)
        return false;
    *counts = (int)(raw * 16 + 0.5);
    return true;
}

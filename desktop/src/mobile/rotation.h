// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdlib.h>
// The BMA253 reports roughly 512 counts per g on this board.
static inline int orientation(int x, int y, int z) {
    int ax = abs(x), ay = abs(y);
    if (abs(z) > 350 || (ax < 350 && ay < 350) || abs(ax - ay) < 80)
        return -1;
    if (ay > ax)
        return y < 0 ? 0 : 180;
    // Positive X points to panel left. Transform 90 maps that edge to logical top.
    return x > 0 ? 90 : 270;
}
void rotation_init(void);
unsigned rotation_get(void);
void rotation_set(unsigned policy);

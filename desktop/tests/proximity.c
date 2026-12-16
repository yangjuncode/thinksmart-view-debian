// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/proximity.h"
#include <assert.h>

int main(void)
{
    int counts;
    assert(proximity_counts("0.437500000\n", &counts) && counts == 7);
    assert(proximity_counts("2.625000000", &counts) && counts == 42);
    assert(proximity_counts("3.437500000", &counts) && counts == 55);
    assert(proximity_counts("4", &counts) && counts == 64);
    assert(!proximity_counts("", &counts));
    assert(!proximity_counts("-1", &counts));
    assert(!proximity_counts("nan", &counts));
    assert(!proximity_counts("4x", &counts));
}

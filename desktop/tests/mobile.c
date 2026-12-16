// SPDX-License-Identifier: GPL-3.0-or-later
#include "gesture.h"
#include "rotation.h"
#include <assert.h>
int main(void) {
    assert(orientation(-12, -501, 147) == 0);
    assert(orientation(0, 510, 15) == 180);
    assert(orientation(-510, 0, 5) == 270);
    assert(orientation(510, 0, 5) == 90);
    assert(orientation(360, 355, 5) == -1);
    assert(orientation(0, 0, 512) == -1);
    const enum Mode modes[] = {NONE, TOOLBAR, CONTROL, APPS};
    for (unsigned int i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        enum Mode mode = modes[i];
        cairo_region_t *r = shell_input_region(mode, 800, 1280);
        assert(cairo_region_contains_point(r, 5, 600));
        assert(cairo_region_contains_point(r, 5, 5));
        assert(cairo_region_contains_point(r, 400, 200) == (mode == APPS || mode == CONTROL));
        assert(cairo_region_contains_point(r, 400, 30) == (mode != NONE));
        assert(!cairo_region_contains_point(r, 400, 1279));
        assert(!cairo_region_contains_point(r, 799, 600));
        assert(!cairo_region_contains_point(r, 799, 5));
        cairo_region_destroy(r);
        assert(gesture_origin(5, 400, 800, 1280, mode) == LEFT);
        assert(gesture_origin(400, mode == NONE ? 5 : 50, 800, 1280, mode) == (mode == NONE ? TOP : HANDLE));
        assert(gesture_origin(799, 50, 800, 1280, mode) == NONE);
        assert(gesture_origin(400, 1279, 800, 1280, mode) == NONE);
    }
    assert(edge_at(200, 5, 800, 1280) == TOP);
    assert(edge_at(1, 1, 800, 1280) == TOP);
    assert(edge_at(30, 1200, 800, 1280) == NONE);
    assert(edge_at(799, 799, 800, 1280) == NONE);
    assert(edge_at(799, 5, 800, 1280) == NONE);
    assert(edge_at(799, 700, 800, 1280) == NONE);
    assert(edge_at(20, 1279, 800, 1280) == NONE);
    assert(edge_at(5, 5, 1280, 800) == TOP);
    assert(edge_at(1270, 400, 1280, 800) == NONE);
    assert(edge_at(20, 790, 1280, 800) == NONE);
    assert(swipe(TOP, 2, 40) == TOOLBAR);
    assert(swipe(TOP, 12, 140) == CONTROL);
    assert(swipe(LEFT, 72, -20) == BACK);
    assert(swipe(LEFT, 70, 0) == NONE);
    assert(swipe(NONE, 200, 0) == NONE);
    assert(swipe(HANDLE, 0, -70) == DISMISS);
    cairo_region_t *empty = shell_input_region(NONE, 20, 20);
    assert(cairo_region_is_empty(empty));
    cairo_region_destroy(empty);
    for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        cairo_region_t *r = shell_input_region(modes[i], 1280, 800);
        assert(cairo_region_contains_point(r, 11, 781));
        assert(cairo_region_contains_point(r, 1267, 13));
        assert(!cairo_region_contains_point(r, 1268, 0));
        assert(!cairo_region_contains_point(r, 0, 782));
        assert(!cairo_region_contains_point(r, 1279, 799));
        assert(cairo_region_contains_point(r, 12, 96) == (modes[i] == CONTROL || modes[i] == APPS));
        cairo_region_destroy(r);
    }
}

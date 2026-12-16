// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <math.h>
#include <cairo.h>
enum Mode { NONE, TOP, LEFT, HANDLE, TOOLBAR, CONTROL, APPS, BACK, DISMISS };
enum { TOP_H = 14, LEFT_W = 12, RIGHT_W = 12, BOTTOM_H = 18 };
static inline enum Mode edge_at(double x, double y, double width, double height) {
    if (x >= width - RIGHT_W || y >= height - BOTTOM_H)
        return NONE;
    if (y < TOP_H)
        return TOP;
    return x < LEFT_W ? LEFT : NONE;
}
static inline enum Mode swipe(enum Mode origin, double dx, double dy) {
    if (origin == LEFT && dx >= 72 && dx > fabs(dy) * 1.5)
        return BACK;
    if (fabs(dy) <= fabs(dx) * 1.5)
        return NONE;
    if (origin == TOP && dy >= 40)
        return dy >= 140 ? CONTROL : TOOLBAR;
    if (origin == HANDLE && dy <= -70)
        return DISMISS;
    return NONE;
}
static inline cairo_region_t *shell_input_region(enum Mode mode, int width, int height) {
    cairo_region_t *region = cairo_region_create();
    if (width < LEFT_W + RIGHT_W || height < TOP_H + BOTTOM_H)
        return region;

    // Left-back and panel controls occupy the top/left; right and bottom stay with the app.
    const int panel_h = mode == NONE ? TOP_H : mode == TOOLBAR ? 96 : height - BOTTOM_H;
    cairo_region_union_rectangle(region, &(cairo_rectangle_int_t){0, 0, width - RIGHT_W, panel_h});
    cairo_region_union_rectangle(region, &(cairo_rectangle_int_t){0, 0, LEFT_W, height - BOTTOM_H});
    return region;
}
static inline enum Mode gesture_origin(double x, double y, double width, double height, enum Mode panel_mode) {
    if (x >= width - RIGHT_W || y >= height - BOTTOM_H)
        return NONE;
    if (panel_mode != NONE && x >= LEFT_W && x < width - RIGHT_W && y < 96)
        return HANDLE;
    enum Mode origin = edge_at(x, y, width, height);
    return origin;
}

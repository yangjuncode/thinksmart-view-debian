// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout.h"
#include "policy.h"
#include "touch.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "input-method-unstable-v2-client-protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <pango/pangocairo.h>
#include <xkbcommon/xkbcommon.h>
#include "drw.h"
#include "shm_open.h"
#include "os-compatibility.h"
#include "control.h"
#include "composition.h"
#include "keymap.h"

struct app {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_touch *wl_touch;
    struct wl_pointer *pointer;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwlr_layer_surface_v1 *layer;
    struct wl_surface *surface;
    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;
    struct zwp_virtual_keyboard_v1 *vkbd;
    struct zwp_input_method_manager_v2 *im_mgr;
    struct zwp_input_method_v2 *im;
    struct wl_output *output;
    int out_w, out_h, transform, configured_height;
    bool configured, shown, dirty, released;
    int64_t redraw_after;
    int pending_w, pending_h;
    struct ime_policy policy;
    struct ime_layout layout;
    struct ime_touch_state touch;
    struct composition comp;
    int cand_pages;
    struct drwsurf surf;
    cairo_surface_t *cairo_surface;
    bool probe;
    uint32_t pointer_x, pointer_y;
    bool pointer_pressed;
    struct wl_surface *pointer_surface;
    bool have_im;
    bool has_preedit;
    bool ready;
    struct ime_control control;
    int control_fd;
    uint64_t control_deadline;
    char control_buf[256];
    size_t control_len;
    bool run;

#ifdef IME_FRAME_TEST
    bool frame_wait, frame_pending_draw;
    int64_t frame_start;
    uint64_t frame_gen, frame_seq;
#endif
};

static struct app app;

static void surf_release_buffer(struct app *a);
static void pointer_cancel(void);

static void buffer_release(void *data, struct wl_buffer *buffer)
{
    (void)data;
    if (app.surf.buf == buffer)
        app.released = true;
}

static const struct wl_buffer_listener buffer_listener = {buffer_release};

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void surf_release_buffer(struct app *a)
{
    struct drwsurf *ds = &a->surf;
    if (ds->layout) {
        g_object_unref(ds->layout);
        ds->layout = NULL;
    }
    if (ds->cairo) {
        cairo_destroy(ds->cairo);
        ds->cairo = NULL;
    }
    if (a->cairo_surface) {
        cairo_surface_destroy(a->cairo_surface);
        a->cairo_surface = NULL;
    }
    if (ds->pool_data && ds->pool_data != MAP_FAILED) {
        munmap(ds->pool_data, ds->size);
        ds->pool_data = NULL;
    }
    if (ds->buf) {
        wl_buffer_destroy(ds->buf);
        ds->buf = NULL;
    }
    ds->width = ds->height = ds->size = 0;
}

static bool surf_allocate(struct app *a, int width, int height)
{
    struct drwsurf *ds = &a->surf;
    surf_release_buffer(a);
    if (width <= 0 || height <= 0 || !a->surface || !a->shm)
        return false;
    int stride = width * 4;
    size_t size = (size_t)stride * height;
    int fd = os_create_anonymous_file((off_t)size);
    if (fd < 0)
        return false;
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(a->shm, fd, (int32_t)size);
    ds->buf = wl_shm_pool_create_buffer(pool, 0, (uint32_t)width, (uint32_t)height, stride,
                                        WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!ds->buf) {
        munmap(data, size);
        return false;
    }
    wl_buffer_add_listener(ds->buf, &buffer_listener, NULL);
    ds->pool_data = data;
    ds->width = (uint32_t)width;
    ds->height = (uint32_t)height;
    ds->size = (uint32_t)size;
    ds->scale = 1.0;
    a->cairo_surface = cairo_image_surface_create_for_data(
        data, CAIRO_FORMAT_ARGB32, width, height, stride);
    if (cairo_surface_status(a->cairo_surface) != CAIRO_STATUS_SUCCESS) {
        surf_release_buffer(a);
        return false;
    }
    ds->cairo = cairo_create(a->cairo_surface);
    ds->layout = pango_cairo_create_layout(ds->cairo);
    pango_layout_set_auto_dir(ds->layout, false);
    return true;
}

// Send paired press/release on the virtual keyboard. Physical keycodes follow the
// XKB evdev layout in keymap_upload().
static void vk_send_keycode(uint32_t code)
{
    if (!app.vkbd)
        return;
    zwp_virtual_keyboard_v1_key(app.vkbd, (uint32_t)now_ms(), code, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_key(app.vkbd, (uint32_t)now_ms(), code, WL_KEYBOARD_KEY_STATE_RELEASED);
}

static uint32_t evdev_keycode(uint32_t ascii)
{
    static const uint8_t letters[26] = {
        KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
        KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
        KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
    };
    if (ascii >= 'a' && ascii <= 'z')
        return letters[ascii - 'a'];
    if (ascii >= 'A' && ascii <= 'Z')
        return letters[ascii - 'A'];
    if (ascii == '0')
        return KEY_0;
    if (ascii >= '1' && ascii <= '9')
        return KEY_1 + (ascii - '1');
    switch (ascii) {
    case ' ': return KEY_SPACE;
    case '\n': return KEY_ENTER;
    case '\b': return KEY_BACKSPACE;
    case ',': return KEY_COMMA;
    case '.': return KEY_DOT;
    case '/': return KEY_SLASH;
    case '-': return KEY_MINUS;
    case '=': return KEY_EQUAL;
    case ';': return KEY_SEMICOLON;
    case '\'': return KEY_APOSTROPHE;
    case '[': return KEY_LEFTBRACE;
    case ']': return KEY_RIGHTBRACE;
    case '\\': return KEY_BACKSLASH;
    case '`': return KEY_GRAVE;
    case '!': return KEY_1;
    case '@': return KEY_2;
    case '#': return KEY_3;
    case '$': return KEY_4;
    case '%': return KEY_5;
    case '^': return KEY_6;
    case '&': return KEY_7;
    case '*': return KEY_8;
    case '(': return KEY_9;
    case ')': return KEY_0;
    case '_': return KEY_MINUS;
    case '+': return KEY_EQUAL;
    case ':': return KEY_SEMICOLON;
    case '"': return KEY_APOSTROPHE;
    case '{': return KEY_LEFTBRACE;
    case '}': return KEY_RIGHTBRACE;
    case '|': return KEY_BACKSLASH;
    case '~': return KEY_GRAVE;
    case '<': return KEY_COMMA;
    case '>': return KEY_DOT;
    case '?': return KEY_SLASH;
    default: return 0;
    }
}

static bool evdev_needs_shift(uint32_t ascii)
{
    if (ascii >= 'A' && ascii <= 'Z')
        return true;
    switch (ascii) {
    case '!': case '@': case '#': case '$': case '%': case '^': case '&': case '*':
    case '(': case ')': case '_': case '+': case ':': case '"': case '{': case '}':
    case '|': case '~': case '<': case '>': case '?':
        return true;
    default:
        return false;
    }
}

static void vk_send_text(const char *text, bool shift)
{
    if (!text)
        return;
    for (const char *p = text; *p;) {
        const char *next = g_utf8_next_char(p);
        uint32_t unicode = g_utf8_get_char(p);
        if (unicode < 0x80) {
            uint32_t code = evdev_keycode(unicode);
            if (code) {
                uint32_t mods = (shift || evdev_needs_shift(unicode)) ? 1 : 0;
                if (app.vkbd) {
                    zwp_virtual_keyboard_v1_modifiers(app.vkbd, mods, 0, 0, 0);
                    vk_send_keycode(code);
                    zwp_virtual_keyboard_v1_modifiers(app.vkbd, 0, 0, 0, 0);
                }
            }
        } else {
            uint32_t code = ime_keymap_symbol_code(unicode);
            if (code) {
                if (app.vkbd) {
                    zwp_virtual_keyboard_v1_modifiers(app.vkbd, 0, 0, 0, 0);
                    vk_send_keycode(code);
                    zwp_virtual_keyboard_v1_modifiers(app.vkbd, 0, 0, 0, 0);
                }
            }
        }
        p = next;
    }
}

static void im_clear_preedit(void)
{
    if (!app.has_preedit)
        return;
    app.has_preedit = false;
    if (!app.im || !app.have_im || app.policy.pending_boundary ||
        app.policy.pending_activate || app.policy.pending_deactivate ||
        !ime_policy_active(&app.policy))
        return;
    zwp_input_method_v2_set_preedit_string(app.im, "", 0, 0);
    zwp_input_method_v2_commit(app.im, ime_policy_serial(&app.policy));
}

static void im_apply(const char *commit, const char *preedit)
{
    if (!app.have_im || !app.im || !app.ready || app.policy.pending_boundary ||
        app.policy.pending_activate || app.policy.pending_deactivate ||
        !ime_policy_active(&app.policy))
        return;
    if (ime_policy_blocked(&app.policy)) {
        commit = NULL;
        preedit = NULL;
    }
    if (!commit || !*commit)
        commit = NULL;
    if (!preedit || !*preedit)
        preedit = NULL;
    if (!commit && !preedit && !app.has_preedit)
        return;
    if (commit)
        zwp_input_method_v2_commit_string(app.im, commit);
    if (preedit) {
        app.has_preedit = true;
        int32_t len = (int32_t)strlen(preedit);
        zwp_input_method_v2_set_preedit_string(app.im, preedit, len, len);
    } else if (app.has_preedit || commit) {
        app.has_preedit = false;
        zwp_input_method_v2_set_preedit_string(app.im, "", 0, 0);
    }
    zwp_input_method_v2_commit(app.im, ime_policy_serial(&app.policy));
}

static bool need_timer(void)
{
    return ime_policy_timer_armed(&app.policy) || ime_touch_active(&app.touch) ||
           (app.dirty && app.shown);
}

static void policy_actions(uint32_t act);
static void refresh_layout(struct app *a);
static void configure_candidates(struct app *a);
static const struct zwlr_layer_surface_v1_listener layer_listener;
static void draw_layout(struct app *a);
void ime_input(struct app *a, const struct ime_key *key);
static void cancel_candidate_touches(struct app *a, struct ime_layout *l);

static void cancel_candidate_touches(struct app *a, struct ime_layout *l)
{
    for (int i = 0; i < IME_MAX_TOUCHES; i++) {
        struct ime_touch_slot *slot = &a->touch.slots[i];
        if (!slot->active || !slot->key)
            continue;
        if (slot->key >= &l->keys[l->base_nkeys] && slot->key < &l->keys[IME_MAX_KEYS]) {
            slot->key = NULL;
            slot->active = false;
        }
    }
}

#ifdef IME_FRAME_TEST
struct frame_clock {
    int64_t start;
};

static void frame_done(void *data, struct wl_callback *cb, uint32_t time)
{
    (void)time;
    struct frame_clock *fc = data;
    fprintf(stderr, "candidate_frame_us %lld\n", (long long)(g_get_monotonic_time() - fc->start));
    fflush(stderr);
    wl_callback_destroy(cb);
    g_free(fc);
}

static const struct wl_callback_listener frame_listener = {.done = frame_done};
#endif

#ifndef KEYBOARD_PATH
#define KEYBOARD_PATH "/etc/thinksmart/keyboard.conf"
#endif

static void load_suggestions(void)
{
    bool enabled = true;
    FILE *file = fopen(KEYBOARD_PATH, "r");
    if (file) {
        char line[512];
        while (fgets(line, sizeof line, file)) {
            char *s = g_strstrip(line);
            char *eq = strchr(s, '=');
            if (!*s || *s == '#' || !eq)
                continue;
            *eq++ = 0;
            if (!strcmp(g_strstrip(s), "suggestions"))
                enabled = !strcmp(g_strstrip(eq), "1");
        }
        fclose(file);
    }
    ime_policy_set_suggestions(&app.policy, enabled);
}

static void apply_key(struct ime_key *key)
{
    if (!key || key->disabled)
        return;
    if (app.policy.pending_activate || app.policy.pending_deactivate ||
        app.policy.pending_boundary || app.policy.timer_armed)
        return;
    uint32_t act = IME_ACT_NONE;
    switch (key->type) {
    case IME_KEY_SYMBOL_PAGE:
        app.layout.symbol_page ^= 1;
        ime_layout_resize(&app.layout, app.layout.width, app.layout.height, app.layout.landscape);
        ime_touch_set_layout(&app.touch, &app.layout);
        app.dirty = true;
        return;
    case IME_KEY_SYMBOLS:
        act = ime_policy_set_page(&app.policy, app.layout.page == IME_PAGE_SYMBOLS
                                                      ? IME_PAGE_LETTERS : IME_PAGE_SYMBOLS);
        break;
    case IME_KEY_LETTERS:
        act = ime_policy_set_page(&app.policy, IME_PAGE_LETTERS);
        break;
    case IME_KEY_LANG:
        act = ime_policy_toggle_lang(&app.policy, now_ms());
        break;
    case IME_KEY_DISMISS:
        act = ime_policy_dismiss(&app.policy, now_ms());
        break;
    case IME_KEY_PROBE:
        if (ime_policy_probe_allowed(&app.policy))
            im_apply("你好", NULL);
        return;
    default:
        break;
    }
    if (act) {
        policy_actions(act);
        app.dirty = true;
        return;
    }
    if (app.policy.sensitive || app.policy.blocked || !app.policy.active) {
        if (key->type == IME_KEY_CHAR || key->type == IME_KEY_SPACE)
            vk_send_text(key->text, key->shift && key->letter);
        else if (key->type == IME_KEY_ENTER)
            vk_send_keycode(KEY_ENTER);
        else if (key->type == IME_KEY_BACKSPACE)
            vk_send_keycode(KEY_BACKSPACE);
        return;
    }
    if (app.policy.engine && app.policy.suggestions_enabled &&
        (app.layout.page == IME_PAGE_LETTERS || app.policy.lang == IME_LANG_ZH)) {
        composition_load(&app.comp, &app.policy);
        if (app.policy.lang == IME_LANG_EN && key->type == IME_KEY_CANDIDATE) {
            struct composition *c = &app.comp;
            int i = key->candidate_index;
            if (c->sent == c->received && c->view && i >= 0 && i < c->view->count && *c->prefix) {
                im_apply(c->view->words[i] + strlen(c->prefix), NULL);
                composition_cancel(c);
                configure_candidates(&app);
                app.dirty = true;
            }
            return;
        }
#ifdef IME_FRAME_TEST
        bool frame_letter = key->type == IME_KEY_CHAR && key->letter && !key->shift &&
                            key->text && key->text[0] >= 'a' && key->text[0] <= 'z' &&
                            !app.policy.sensitive && !app.policy.blocked && app.policy.active &&
                            app.policy.visible && app.comp.ready;
        uint64_t sent_before = app.comp.sent;
        int64_t start = frame_letter ? g_get_monotonic_time() : 0;
#endif
        if (composition_key(&app.comp, &app.policy, &app.layout, key)) {
            if (app.comp.ready && app.comp.sent != app.comp.received)
                app.redraw_after = g_get_monotonic_time() + 5000;
            if (!app.comp.view)
                im_clear_preedit();
            if (!app.comp.view || key->type == IME_KEY_CAND_NEXT ||
                key->type == IME_KEY_CAND_PREV)
                configure_candidates(&app);
#ifdef IME_FRAME_TEST
            if (frame_letter && app.comp.sent != sent_before) {
                app.frame_wait = true;
                app.frame_start = start;
                app.frame_seq = app.comp.sent;
                app.frame_gen = app.comp.generation;
            }
#endif
            app.dirty = true;
            return;
        }
#ifdef IME_FRAME_TEST
        (void)sent_before;
        (void)start;
#endif
    }
    if (app.policy.lang == IME_LANG_EN)
        configure_candidates(&app);
    if (key->type == IME_KEY_CHAR || key->type == IME_KEY_SPACE) {
        if ((unsigned char)key->text[0] >= 128)
            im_apply(key->text, NULL);
        else
            vk_send_text(key->text, key->shift && key->letter);
    } else if (key->type == IME_KEY_ENTER) {
        vk_send_keycode(KEY_ENTER);
    } else if (key->type == IME_KEY_BACKSPACE) {
        vk_send_keycode(KEY_BACKSPACE);
    }
    app.dirty = true;
}

void ime_input(struct app *a, const struct ime_key *key)
{
    (void)a;
    if (!key)
        return;
    apply_key((struct ime_key *)key);
}

static int measure_text(struct app *a, PangoFontDescription *font, const char *text)
{
    if (!a->surf.layout)
        return 0;
    pango_layout_set_font_description(a->surf.layout, font);
    pango_layout_set_width(a->surf.layout, -1);
    pango_layout_set_height(a->surf.layout, -1);
    pango_layout_set_ellipsize(a->surf.layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_text(a->surf.layout, text ? text : "", -1);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(a->surf.layout, &w, &h);
    return w;
}

static void configure_candidates(struct app *a)
{
    struct ime_layout *l = &a->layout;
    cancel_candidate_touches(a, l);
    if (!l->bar_shown || (l->lang == IME_LANG_EN && a->comp.sent != a->comp.received)) {
        l->nkeys = l->base_nkeys;
        l->cand_pages = 0;
        return;
    }
    struct result *r = a->comp.view;
    const char *items[32];
    int widths[32];
    int n = r && r->count > 0 ? r->count : 0;
    if (n > 32)
        n = 32;
    if (!n) {
        l->nkeys = l->base_nkeys;
        l->cand_pages = 0;
        return;
    }
    PangoFontDescription *cf = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(cf, l->candidate_font_px * PANGO_SCALE);
    for (int i = 0; i < n; i++) {
        items[i] = r->words[i] ? r->words[i] : "";
        widths[i] = measure_text(a, cf, items[i]);
    }
    int preedit_width = 0;
    if (a->comp.view && a->comp.view->preedit && *a->comp.view->preedit)
        preedit_width = measure_text(a, cf, a->comp.view->preedit);
    pango_font_description_free(cf);
    int available = l->width - 2 * l->margin;
    int preedit_max = l->font_px * 5 + l->candidate_font_px;
    l->preedit.w = l->lang == IME_LANG_ZH && preedit_width > 0 ? preedit_width + 12 : 0;
    if (l->preedit.w > preedit_max)
        l->preedit.w = preedit_max;
    int min_candidate = l->font_px * 3;
    if (l->preedit.w > available - min_candidate)
        l->preedit.w = available - min_candidate;
    l->cand_area.x = l->preedit.x + l->preedit.w;
    l->cand_area.w = l->width - l->margin - l->cand_area.x;
    int page = a->comp.page;
    if (page < 0)
        page = 0;
    ime_layout_candidates(l, items, widths, n, page, &a->cand_pages);
    a->comp.page = l->cand_page;
}


static void refresh_layout(struct app *a)
{
    struct ime_layout *l = &a->layout;
    enum ime_page page = ime_policy_page(&a->policy);
    enum ime_lang lang = ime_policy_lang(&a->policy);
    enum ime_field_kind field = ime_policy_field(&a->policy);
    bool changed = l->page != page || l->lang != lang || l->field != field ||
                   l->probe != a->probe || !l->nkeys;
    l->suggestions = a->policy.suggestions_enabled && !a->policy.blocked && a->policy.active && !a->probe;
    l->bar_enabled = l->suggestions;
    ime_layout_set_mode(l, page, lang, field, a->probe);
    if (l->width && l->height)
        ime_layout_resize(l, l->width, l->height, l->landscape);
    configure_candidates(a);
    if (changed)
        ime_touch_set_layout(&a->touch, l);
    if (a->layer && l->keyboard_height > 0 && a->configured_height != l->keyboard_height) {
        surf_release_buffer(a);
        a->configured = false;
        a->configured_height = 0;
        zwlr_layer_surface_v1_set_size(a->layer, 0, (uint32_t)l->keyboard_height);
        zwlr_layer_surface_v1_set_exclusive_zone(a->layer, l->keyboard_height);
        if (a->surface)
            wl_surface_commit(a->surface);
    }
    a->dirty = true;
}

static bool show_surface(struct app *a)
{
    if (a->layer)
        return true;
    if (!a->compositor || !a->layer_shell || !a->shm)
        return false;
    a->surface = wl_compositor_create_surface(a->compositor);
    if (!a->surface)
        return false;
    a->layer = zwlr_layer_shell_v1_get_layer_surface(
        a->layer_shell, a->surface, a->output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "thinksmart-ime");
    if (!a->layer)
        return false;
    int height = a->layout.keyboard_height > 0 ? a->layout.keyboard_height : 448;
    zwlr_layer_surface_v1_set_size(a->layer, 0, (uint32_t)height);
    zwlr_layer_surface_v1_set_anchor(a->layer,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(a->layer, height);
    zwlr_layer_surface_v1_set_keyboard_interactivity(a->layer, 0);
    zwlr_layer_surface_v1_add_listener(a->layer, &layer_listener, NULL);
    wl_surface_commit(a->surface);
    a->configured = false;
    return true;
}

static void hide_surface(struct app *a)
{
    ime_touch_cancel_all(&a->touch);
    pointer_cancel();
    a->dirty = false;
    surf_release_buffer(a);
    if (a->layer) {
        zwlr_layer_surface_v1_destroy(a->layer);
        a->layer = NULL;
    }
    if (a->surface) {
        wl_surface_destroy(a->surface);
        a->surface = NULL;
    }
    a->configured = false;
    a->shown = false;
    a->configured_height = 0;
}

static bool upload_keymap(struct app *a)
{
    if (!a->vkbd)
        return false;
    g_autofree char *text = ime_keymap_compile_xkb();
    if (!text)
        return false;
    size_t size = strlen(text) + 1;
    int fd = os_create_anonymous_file((off_t)size);
    if (fd < 0)
        return false;
    void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        return false;
    }
    memcpy(ptr, text, size);
    munmap(ptr, size);
    zwp_virtual_keyboard_v1_keymap(a->vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)size);
    close(fd);
    return true;
}

static void visible_marker(bool visible)
{
    const char *path = getenv("THINKSMART_IME_VISIBLE_MARKER");
    if (!path || !*path)
        return;
    if (visible) {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) {
            ssize_t w = write(fd, "1\n", 2);
            (void)w;
            close(fd);
        }
    } else {
        unlink(path);
    }
}

static void policy_actions(uint32_t act)
{
    struct app *a = &app;
    if (act & IME_ACT_CANCEL_TOUCHES)
        ime_touch_cancel_all(&a->touch);
    if (act & IME_ACT_CLEAR_PREEDIT)
        im_clear_preedit();
    if (act & IME_ACT_CLEAR_LOCAL) {
        composition_cancel(&a->comp);
        a->layout.nkeys = a->layout.base_nkeys;
        a->cand_pages = 0;
    }
    if (act & IME_ACT_BLOCK_ENGINE) {
        bool had = a->comp.view != NULL || a->comp.loading;
        composition_cancel(&a->comp);
        if (app.has_preedit) {
            im_clear_preedit();
            had = true;
        }
        if (had)
            a->dirty = true;
    }
    if (act & IME_ACT_LAYOUT)
        refresh_layout(a);
    if (act & IME_ACT_CLEAR_LOCAL)
        ime_touch_set_layout(&a->touch, &a->layout);
    if (act & IME_ACT_SHOW) {
        if (!a->layer)
            show_surface(a);
        a->shown = true;
        a->dirty = true;
    }
    if (act & IME_ACT_HIDE) {
        hide_surface(a);
        a->shown = false;
    }
    if (act & (IME_ACT_SHOW | IME_ACT_HIDE))
        visible_marker(a->shown && ime_policy_visible(&a->policy));
}

static void im_activate(void *data, struct zwp_input_method_v2 *im)
{
    (void)im;
    (void)data;
    uint32_t act = ime_policy_activate(&app.policy, now_ms());
    policy_actions(act);
}

static void im_deactivate(void *data, struct zwp_input_method_v2 *im)
{
    (void)im;
    (void)data;
    app.has_preedit = false;
    uint32_t act = ime_policy_deactivate(&app.policy, now_ms());
    policy_actions(act);
}

static void im_surrounding_text(void *data, struct zwp_input_method_v2 *im, const char *text,
                                uint32_t cursor, uint32_t anchor)
{
    (void)data; (void)im; (void)text; (void)cursor; (void)anchor;
}

static void im_text_change_cause(void *data, struct zwp_input_method_v2 *im, uint32_t cause)
{
    (void)data; (void)im; (void)cause;
}

static void im_content_type(void *data, struct zwp_input_method_v2 *im, uint32_t hint,
                            uint32_t purpose)
{
    (void)data;
    (void)im;
    uint32_t act = ime_policy_content_type(&app.policy, hint, purpose);
    policy_actions(act);
}

static void im_done(void *data, struct zwp_input_method_v2 *im)
{
    (void)data;
    (void)im;
    uint32_t act = ime_policy_done(&app.policy, now_ms());
    policy_actions(act);
}

static void im_unavailable(void *data, struct zwp_input_method_v2 *im)
{
    (void)data;
    if (im)
        zwp_input_method_v2_destroy(im);
    if (app.im == im)
        app.im = NULL;
    app.have_im = false;
    uint32_t act = ime_policy_im_lost(&app.policy, true);
    policy_actions(act);
}

static const struct zwp_input_method_v2_listener im_listener = {
    .activate = im_activate,
    .deactivate = im_deactivate,
    .surrounding_text = im_surrounding_text,
    .text_change_cause = im_text_change_cause,
    .content_type = im_content_type,
    .done = im_done,
    .unavailable = im_unavailable,
};

static void setup_im(void)
{
    if (!app.im_mgr || !app.seat)
        return;
    app.im = zwp_input_method_manager_v2_get_input_method(app.im_mgr, app.seat);
    if (!app.im)
        return;
    zwp_input_method_v2_add_listener(app.im, &im_listener, NULL);
    app.have_im = true;
    uint32_t act = ime_policy_new_object(&app.policy);
    policy_actions(act);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *surface, uint32_t serial,
                            uint32_t w, uint32_t h)
{
    (void)data;
    (void)h;
    zwlr_layer_surface_v1_ack_configure(surface, serial);
    int out_w = app.out_w > 0 ? app.out_w : (int)w;
    int out_h = app.out_h > 0 ? app.out_h : 1280;
    bool rotated = app.transform == WL_OUTPUT_TRANSFORM_90 ||
                   app.transform == WL_OUTPUT_TRANSFORM_270;
    if (rotated) {
        int t = out_w;
        out_w = out_h;
        out_h = t;
    }
    bool landscape = out_w > out_h;
    if (app.layout.width != out_w || app.layout.height != out_h ||
        app.layout.landscape != landscape) {
        ime_layout_set_mode(&app.layout, ime_policy_page(&app.policy),
                            ime_policy_lang(&app.policy), ime_policy_field(&app.policy),
                            app.probe);
        ime_layout_resize(&app.layout, out_w, out_h, landscape);
        configure_candidates(&app);
        ime_touch_set_layout(&app.touch, &app.layout);
    }
    int kh = app.layout.keyboard_height > 0 ? app.layout.keyboard_height : 448;
    if ((int)h != kh) {
        surf_release_buffer(&app);
        zwlr_layer_surface_v1_set_size(surface, 0, (uint32_t)kh);
        zwlr_layer_surface_v1_set_exclusive_zone(surface, kh);
        if (app.surface)
            wl_surface_commit(app.surface);
        app.configured = false;
        app.configured_height = 0;
        return;
    }
    app.configured_height = kh;
    app.configured = true;
    app.dirty = true;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *surface)
{
    (void)data;
    (void)surface;
    hide_surface(&app);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void pointer_cancel(void)
{
    if (app.pointer_pressed) {
        ime_touch_cancel(&app.touch, IME_TOUCH_POINTER_ID);
        app.pointer_pressed = false;
        app.dirty = true;
    }
    app.pointer_pressed = false;
    app.pointer_surface = NULL;
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)serial; (void)p;
    app.pointer_surface = surface;
    app.pointer_x = (uint32_t)wl_fixed_to_int(x);
    app.pointer_y = (uint32_t)wl_fixed_to_int(y);
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface)
{
    (void)data; (void)serial; (void)p; (void)surface;
    pointer_cancel();
}

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x,
                           wl_fixed_t y)
{
    (void)data; (void)p; (void)time;
    app.pointer_x = (uint32_t)wl_fixed_to_int(x);
    app.pointer_y = (uint32_t)wl_fixed_to_int(y);
    if (app.pointer_pressed && app.pointer_surface && app.pointer_surface == app.surface)
        ime_touch_motion(&app.touch, IME_TOUCH_POINTER_ID, (int)app.pointer_x, (int)app.pointer_y,
                         now_ms());
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
                           uint32_t button, uint32_t state)
{
    (void)data; (void)p; (void)serial; (void)time;
    if (button != BTN_LEFT)
        return;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (app.pointer_pressed || !app.pointer_surface || app.pointer_surface != app.surface)
            return;
        app.pointer_pressed = true;
        ime_touch_down(&app.touch, IME_TOUCH_POINTER_ID, (int)app.pointer_x, (int)app.pointer_y,
                       now_ms());
    } else if (state == WL_POINTER_BUTTON_STATE_RELEASED && app.pointer_pressed) {
        app.pointer_pressed = false;
        if (app.pointer_surface && app.pointer_surface == app.surface)
            ime_touch_up(&app.touch, IME_TOUCH_POINTER_ID, now_ms());
    }
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis,
                         wl_fixed_t value)
{
    (void)data; (void)p; (void)time; (void)axis; (void)value;
}

static void pointer_frame(void *data, struct wl_pointer *p) { (void)data; (void)p; }
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t s) { (void)data; (void)p; (void)s; }
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)data; (void)p; (void)t; (void)a; }
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t a, int32_t d) { (void)data; (void)p; (void)a; (void)d; }

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

static void touch_down(void *data, struct wl_touch *t, uint32_t serial, uint32_t time,
                       struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)t; (void)serial; (void)time;
    if (id == IME_TOUCH_POINTER_ID || !app.surface || surface != app.surface)
        return;
    ime_touch_down(&app.touch, id, wl_fixed_to_int(x), wl_fixed_to_int(y), now_ms());
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id)
{
    (void)data; (void)t; (void)serial; (void)time;
    if (id == IME_TOUCH_POINTER_ID)
        return;
    ime_touch_up(&app.touch, id, now_ms());
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time, int32_t id, wl_fixed_t x,
                         wl_fixed_t y)
{
    (void)data; (void)t; (void)time;
    if (id == IME_TOUCH_POINTER_ID)
        return;
    ime_touch_motion(&app.touch, id, wl_fixed_to_int(x), wl_fixed_to_int(y), now_ms());
}

static void touch_frame(void *data, struct wl_touch *t) { (void)data; (void)t; }

static void touch_cancel(void *data, struct wl_touch *t)
{
    (void)data; (void)t;
    ime_touch_cancel_all(&app.touch);
    app.pointer_pressed = false;
    app.dirty = true;
}

static void touch_shape(void *data, struct wl_touch *t, int32_t id, wl_fixed_t major,
                        wl_fixed_t minor)
{
    (void)data; (void)t; (void)id; (void)major; (void)minor;
}

static void touch_orientation(void *data, struct wl_touch *t, int32_t id, wl_fixed_t o)
{
    (void)data; (void)t; (void)id; (void)o;
}

static const struct wl_touch_listener touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
    .shape = touch_shape,
    .orientation = touch_orientation,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app.wl_touch) {
        app.wl_touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(app.wl_touch, &touch_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app.pointer) {
        app.pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app.pointer, &pointer_listener, NULL);
    }
    if (!(caps & WL_SEAT_CAPABILITY_POINTER) && app.pointer) {
        pointer_cancel();
        wl_pointer_destroy(app.pointer);
        app.pointer = NULL;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name)
{
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

static void wl_output_geometry(void *data, struct wl_output *o, int x, int y, int pw, int ph,
                               int subpixel, const char *make, const char *model, int transform)
{
    (void)data; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)subpixel; (void)make;
    (void)model;
    app.transform = transform;
}

static void wl_output_mode(void *data, struct wl_output *o, uint32_t flags, int w, int h,
                           int refresh)
{
    (void)data; (void)o; (void)flags; (void)refresh;
    if (w > 0 && h > 0) {
        app.out_w = w;
        app.out_h = h;
    }
}

static void wl_output_done(void *data, struct wl_output *o) { (void)data; (void)o; }
static void wl_output_scale(void *data, struct wl_output *o, int s) { (void)data; (void)o; (void)s; }
static void wl_output_name(void *data, struct wl_output *o, const char *n) { (void)data; (void)o; (void)n; }
static void wl_output_description(void *data, struct wl_output *o, const char *d) { (void)data; (void)o; (void)d; }

static const struct wl_output_listener output_listener = {
    .geometry = wl_output_geometry,
    .mode = wl_output_mode,
    .done = wl_output_done,
    .scale = wl_output_scale,
    .name = wl_output_name,
    .description = wl_output_description,
};

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *interface, uint32_t version)
{
    (void)data;
    if (!strcmp(interface, wl_compositor_interface.name)) {
        app.compositor = wl_registry_bind(reg, name, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        app.shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (!strcmp(interface, wl_seat_interface.name)) {
        app.seat = wl_registry_bind(reg, name, &wl_seat_interface, version < 7 ? version : 7);
        wl_seat_add_listener(app.seat, &seat_listener, NULL);
    } else if (!strcmp(interface, zwlr_layer_shell_v1_interface.name)) {
        app.layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface,
                                           version < 4 ? version : 4);
    } else if (!strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name)) {
        app.vkbd_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    } else if (!strcmp(interface, zwp_input_method_manager_v2_interface.name)) {
        app.im_mgr = wl_registry_bind(reg, name, &zwp_input_method_manager_v2_interface, 1);
    } else if (!strcmp(interface, wl_output_interface.name) && !app.output) {
        app.output = wl_registry_bind(reg, name, &wl_output_interface, version < 2 ? version : 2);
        wl_output_add_listener(app.output, &output_listener, NULL);
    }
}

static void registry_remove(void *data, struct wl_registry *reg, uint32_t name)
{
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove,
};

static void on_touch_event(void *user, const struct ime_touch_event *ev)
{
    (void)user;
    if (ev->type == IME_TOUCH_CONFIRM || ev->type == IME_TOUCH_PRESS ||
        ev->type == IME_TOUCH_REPEAT) {
        if (ev->key)
            ime_input(&app, ev->key);
    }
    app.dirty = true;
}

static void control_close(void);
static void control_send(const char *msg)
{
    if (app.control_fd < 0 || !msg)
        return;
    ssize_t n = write(app.control_fd, msg, strlen(msg));
    (void)n;
    control_close();
}

static void control_close(void)
{
    if (app.control_fd >= 0)
        close(app.control_fd);
    app.control_fd = -1;
    app.control_deadline = 0;
    app.control_len = 0;
}

static void handle_control(void)
{
    if (app.control_fd < 0)
        return;
    if (app.control_deadline && now_ms() >= app.control_deadline) {
        control_close();
        return;
    }
    ssize_t n = read(app.control_fd, app.control_buf + app.control_len,
                     sizeof app.control_buf - 1 - app.control_len);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return;
    if (n <= 0) {
        control_close();
        return;
    }
    app.control_len += (size_t)n;
    app.control_buf[app.control_len] = 0;
    char *newline = strchr(app.control_buf, '\n');
    if (!newline) {
        if (app.control_len >= sizeof app.control_buf - 1)
            control_close();
        return;
    }
    *newline = 0;
    char *start = g_strstrip(app.control_buf);
    app.control_len = 0;
    if (!*start) {
        control_send("unknown\n");
        return;
    }
    if (!strcmp(start, "toggle") || !strcmp(start, "show") || !strcmp(start, "hide")) {
        uint32_t act;
        if (!strcmp(start, "show")) {
            act = ime_policy_visible(&app.policy) ? 0 : ime_policy_manual_open(&app.policy, now_ms());
        } else if (!strcmp(start, "hide")) {
            if (!ime_policy_visible(&app.policy)) {
                control_send("already\n");
                return;
            }
            act = ime_policy_dismiss(&app.policy, now_ms());
        } else {
            act = ime_policy_toggle(&app.policy, now_ms());
        }
        policy_actions(act);
        control_send(ime_policy_visible(&app.policy) ? "visible\n" : "hidden\n");
    } else if (!strcmp(start, "status")) {
        char out[96];
        snprintf(out, sizeof out, "%s %s\n", ime_policy_visible(&app.policy) ? "visible" : "hidden",
                 app.ready ? "ready" : "starting");
        control_send(out);
    } else if (!strcmp(start, "reload")) {
        load_suggestions();
        policy_actions(IME_ACT_CLEAR_PREEDIT | IME_ACT_CLEAR_LOCAL | IME_ACT_CANCEL_TOUCHES | IME_ACT_LAYOUT);
        app.dirty = true;
        control_send("ok\n");
    } else if (!strcmp(start, "quit")) {
        control_send("bye\n");
        app.run = false;
    } else {
        control_send("unknown\n");
    }
}

static void handle_result(struct app *a, struct result *r)
{
    bool had = a->comp.view && a->comp.view->preedit && *a->comp.view->preedit;
#ifdef IME_FRAME_TEST
    uint64_t frame_seq = r->request.sequence, frame_gen = r->request.generation;
    bool frame_match = a->frame_wait && frame_seq == a->frame_seq && frame_gen == a->frame_gen;
#endif
    if (!composition_accept(&a->comp, &a->policy, r)) {
        if (a->comp.failed) {
            composition_cancel(&a->comp);
            if (ime_policy_lang(&a->policy) == IME_LANG_ZH)
                ime_policy_toggle_lang(&a->policy, now_ms());
            ime_policy_set_engine(&a->policy, false);
            policy_actions(IME_ACT_CLEAR_LOCAL | IME_ACT_LAYOUT);
        }
        return;
    }
#ifdef IME_FRAME_TEST
    if (frame_match && a->comp.view->count > 0 && a->frame_wait) {
        a->frame_pending_draw = true;
        a->frame_wait = false;
    } else if (a->frame_wait && frame_match) {
        a->frame_wait = false;
    }
#endif
    if (a->policy.lang == IME_LANG_EN) {
        configure_candidates(a);
        a->dirty = true;
        return;
    }
    char *commit = g_strdup(a->comp.view->commit);
    char *preedit = g_strdup(a->comp.view->preedit);
    if ((commit && *commit) || preedit || had)
        im_apply(commit, preedit);
    g_free(commit);
    g_free(preedit);
    configure_candidates(a);
    a->dirty = true;
}

static bool drain_worker(struct app *a)
{
    bool any = false;
    if (!a->comp.worker)
        return false;
    for (;;) {
        struct result *r = worker_receive(a->comp.worker);
        if (!r)
            break;
        handle_result(a, r);
        any = true;
    }
    return any;
}

static void draw_layout(struct app *a)
{
    struct ime_layout *l = &a->layout;
    struct drwsurf *ds = &a->surf;
    if (!l->width || !l->height || !a->surface || !a->shm)
        return;
    if (!a->released || !ds->buf || ds->width != (uint32_t)l->width ||
        ds->height != (uint32_t)l->keyboard_height) {
        if (!surf_allocate(a, l->width, l->keyboard_height))
            return;
    }
    a->released = false;
    pango_layout_set_ellipsize(ds->layout, PANGO_ELLIPSIZE_NONE);
    cairo_save(ds->cairo);
    cairo_set_operator(ds->cairo, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(ds->cairo, 0.11, 0.14, 0.18, 1.0);
    cairo_paint(ds->cairo);
    cairo_restore(ds->cairo);

    PangoFontDescription *font = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(font, l->font_px * PANGO_SCALE);
    PangoFontDescription *fn = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(fn, l->fn_font_px * PANGO_SCALE);
    PangoFontDescription *cf = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(cf, l->candidate_font_px * PANGO_SCALE);

    if (l->bar_shown) {
        Color bar = {{0x22, 0x2a, 0x33, 0xff}};
        drw_fill_rectangle(ds, bar, 0, 0, (uint32_t)l->width, (uint32_t)l->bar_h, 0);
        if (l->lang == IME_LANG_ZH && a->comp.view && a->comp.view->preedit && *a->comp.view->preedit) {
            cairo_save(ds->cairo);
            cairo_rectangle(ds->cairo, l->preedit.x, l->preedit.y, l->preedit.w, l->preedit.h);
            cairo_clip(ds->cairo);
            pango_layout_set_font_description(ds->layout, cf);
            pango_layout_set_text(ds->layout, a->comp.view->preedit, -1);
            pango_layout_set_width(ds->layout, (l->preedit.w - 12) * PANGO_SCALE);
            pango_layout_set_ellipsize(ds->layout, PANGO_ELLIPSIZE_START);
            int th = 0;
            pango_layout_get_pixel_size(ds->layout, NULL, &th);
            cairo_set_source_rgba(ds->cairo, 0.93, 0.95, 0.97, 1.0);
            cairo_move_to(ds->cairo, l->preedit.x + 6, l->preedit.y + (l->bar_h - th) / 2);
            pango_cairo_show_layout(ds->cairo, ds->layout);
            cairo_restore(ds->cairo);
        } else if (a->comp.loading) {
            cairo_save(ds->cairo);
            pango_layout_set_font_description(ds->layout, fn);
            pango_layout_set_width(ds->layout, -1);
            pango_layout_set_height(ds->layout, -1);
            pango_layout_set_ellipsize(ds->layout, PANGO_ELLIPSIZE_NONE);
            pango_layout_set_text(ds->layout, "载入中", -1);
            int th = 0;
            pango_layout_get_pixel_size(ds->layout, NULL, &th);
            cairo_set_source_rgba(ds->cairo, 0.72, 0.76, 0.80, 1.0);
            cairo_move_to(ds->cairo, l->preedit.x + 6, l->preedit.y + (l->bar_h - th) / 2);
            pango_cairo_show_layout(ds->cairo, ds->layout);
            cairo_restore(ds->cairo);
        }
    }
    for (int i = 0; i < l->nkeys; i++) {
        const struct ime_key *k = &l->keys[i];
        if (k->type == IME_KEY_PAD || k->touch.w <= 0)
            continue;
        bool pressed = false;
        for (int s = 0; s < IME_MAX_TOUCHES; s++)
            if (a->touch.slots[s].active && a->touch.slots[s].key == k)
                pressed = true;
        Color text = k->disabled ? (Color){{0x70, 0x78, 0x82, 0xff}}
                                 : (Color){{0xec, 0xef, 0xf1, 0xff}};
        if (k->type == IME_KEY_CANDIDATE || k->type == IME_KEY_CAND_PREV ||
            k->type == IME_KEY_CAND_NEXT) {
            bool first = k->type == IME_KEY_CANDIDATE && i == l->base_nkeys &&
                         l->keys[i].type == IME_KEY_CANDIDATE;
            if (first)
                drw_fill_rectangle(ds, (Color){{0x3d, 0x5a, 0x80, 0xff}}, (uint32_t)k->draw.x, 4,
                                   (uint32_t)k->draw.w, (uint32_t)(k->draw.h - 8), 0);
            cairo_save(ds->cairo);
            cairo_rectangle(ds->cairo, k->draw.x, k->draw.y, k->draw.w, k->draw.h);
            cairo_clip(ds->cairo);
            drw_draw_text(ds, first ? (Color){{0xf5, 0xc0, 0x4c, 0xff}} : text,
                          (uint32_t)k->draw.x, (uint32_t)k->draw.y, (uint32_t)k->draw.w,
                          (uint32_t)k->draw.h, 4, k->label, cf);
            cairo_restore(ds->cairo);
            continue;
        }
        Color cap;
        if (k->type == IME_KEY_ENTER)
            cap = pressed ? (Color){{0x40, 0x60, 0xa0, 0xff}} : (Color){{0x2d, 0x5a, 0x9e, 0xff}};
        else if (k->type == IME_KEY_CHAR || k->type == IME_KEY_SPACE)
            cap = pressed ? (Color){{0x6c, 0x8c, 0xc0, 0xff}} : (Color){{0x4a, 0x5a, 0x6e, 0xff}};
        else
            cap = pressed ? (Color){{0x55, 0x65, 0x77, 0xff}} : (Color){{0x2d, 0x37, 0x43, 0xff}};
        drw_fill_rectangle(ds, cap, (uint32_t)k->draw.x, (uint32_t)k->draw.y,
                           (uint32_t)k->draw.w, (uint32_t)k->draw.h, 0);
        PangoFontDescription *use = k->letter || k->type == IME_KEY_CHAR ? font : fn;
        drw_draw_text(ds, text, (uint32_t)k->draw.x, (uint32_t)k->draw.y, (uint32_t)k->draw.w,
                      (uint32_t)k->draw.h, 6, k->label ? k->label : "", use);
    }
    pango_font_description_free(font);
    pango_font_description_free(fn);
    pango_font_description_free(cf);
    cairo_surface_flush(a->cairo_surface);
    wl_surface_damage_buffer(a->surface, 0, 0, (int32_t)ds->width, (int32_t)ds->height);
    wl_surface_attach(a->surface, ds->buf, 0, 0);
#ifdef IME_FRAME_TEST
    if (a->frame_pending_draw) {
        a->frame_pending_draw = false;
        struct frame_clock *fc = g_new0(struct frame_clock, 1);
        fc->start = a->frame_start;
        struct wl_callback *cb = wl_surface_frame(a->surface);
        wl_callback_add_listener(cb, &frame_listener, fc);
    }
#endif
    wl_surface_commit(a->surface);
}

static void tick(struct app *a)
{
    uint32_t act = ime_policy_tick(&a->policy, now_ms());
    if (act)
        policy_actions(act);
    ime_touch_tick(&a->touch, now_ms());
    composition_load(&a->comp, &a->policy);
    if (a->comp.sent != a->comp.received && g_get_monotonic_time() < a->redraw_after)
        return;
    a->redraw_after = 0;
    if (a->configured && a->shown && a->surface && a->dirty) {
        draw_layout(a);
        a->dirty = false;
    }
}

static void cleanup(void)
{
    composition_cancel(&app.comp);
    if (app.comp.worker) {
        worker_stop(app.comp.worker);
        app.comp.worker = NULL;
    }
    if (app.layer) {
        zwlr_layer_surface_v1_destroy(app.layer);
        app.layer = NULL;
    }
    if (app.surface) {
        wl_surface_destroy(app.surface);
        app.surface = NULL;
    }
    surf_release_buffer(&app);
    if (app.im) {
        zwp_input_method_v2_destroy(app.im);
        app.im = NULL;
    }
    if (app.im_mgr)
        zwp_input_method_manager_v2_destroy(app.im_mgr);
    if (app.vkbd)
        zwp_virtual_keyboard_v1_destroy(app.vkbd);
    if (app.vkbd_mgr)
        zwp_virtual_keyboard_manager_v1_destroy(app.vkbd_mgr);
    if (app.wl_touch)
        wl_touch_destroy(app.wl_touch);
    if (app.pointer)
        wl_pointer_destroy(app.pointer);
    if (app.seat)
        wl_seat_destroy(app.seat);
    if (app.output)
        wl_output_destroy(app.output);
    if (app.layer_shell)
        zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.shm)
        wl_shm_destroy(app.shm);
    if (app.compositor)
        wl_compositor_destroy(app.compositor);
    if (app.registry)
        wl_registry_destroy(app.registry);
    if (app.display)
        wl_display_disconnect(app.display);
    control_close();
    ime_control_close(&app.control);
    free(app.surf.ctx);
    app.surf.ctx = NULL;
}

int main(int argc, char **argv)
{
    bool probe = false;
    bool hidden = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--probe"))
            probe = true;
        else if (!strcmp(argv[i], "--visible"))
            hidden = false;
        else if (!strcmp(argv[i], "--hidden"))
            hidden = true;
        else if (!strcmp(argv[i], "--help")) {
            puts("usage: thinksmart-ime [--probe] [--hidden|--visible]");
            return 0;
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    memset(&app, 0, sizeof app);
    app.control_fd = -1;
    app.control.lock_fd = -1;
    app.control.listen_fd = -1;
    app.probe = probe;
    if (!ime_control_init(&app.control, NULL, getenv("WAYLAND_DISPLAY"),
                          getenv("THINKSMART_SEAT"))) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            fprintf(stderr, "another instance holds the session lock\n");
            return 3;
        }
        perror("control init");
        return 1;
    }
    if (ime_control_listen(&app.control) < 0) {
        perror("control listen");
        cleanup();
        return 1;
    }
    app.display = wl_display_connect(NULL);
    if (!app.display) {
        fprintf(stderr, "cannot connect to Wayland display\n");
        cleanup();
        return 1;
    }
    ime_policy_init(&app.policy);
    load_suggestions();
    ime_policy_set_probe(&app.policy, probe);
    ime_policy_set_engine(&app.policy, true);
    ime_layout_init(&app.layout);
    app.surf.ctx = calloc(1, sizeof *app.surf.ctx);
    if (!app.surf.ctx) {
        cleanup();
        return 1;
    }
    ime_touch_init(&app.touch, &app.layout, on_touch_event, NULL);
    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &registry_listener, NULL);
    if (wl_display_roundtrip(app.display) < 0) {
        fprintf(stderr, "wayland registry roundtrip failed\n");
        cleanup();
        return 4;
    }
    if (!app.compositor || !app.shm || !app.layer_shell || !app.seat) {
        fprintf(stderr, "missing wayland globals\n");
        cleanup();
        return 1;
    }
    app.surf.ctx->shm = app.shm;
    if (!app.vkbd_mgr) {
        fprintf(stderr, "missing virtual keyboard manager\n");
        cleanup();
        return 1;
    }
    app.vkbd = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(app.vkbd_mgr, app.seat);
    if (!app.vkbd || !upload_keymap(&app)) {
        fprintf(stderr, "virtual keyboard keymap failed\n");
        cleanup();
        return 1;
    }
    setup_im();
    if (wl_display_roundtrip(app.display) < 0) {
        fprintf(stderr, "wayland setup roundtrip failed\n");
        cleanup();
        return 4;
    }
    app.ready = true;
    if (!hidden) {
        uint32_t act = ime_policy_manual_open(&app.policy, now_ms());
        policy_actions(act);
    }
    signal(SIGPIPE, SIG_IGN);
    struct pollfd fds[4];
    app.run = true;
    int exit_code = 0;
    int wlfd = wl_display_get_fd(app.display);
    while (app.run) {
        tick(&app);
        while (wl_display_prepare_read(app.display) != 0) {
            if (wl_display_dispatch_pending(app.display) < 0) {
                exit_code = 4;
                app.run = false;
                break;
            }
            tick(&app);
        }
        if (!app.run)
            break;
        bool want_write = false;
        if (wl_display_flush(app.display) < 0) {
            if (errno != EAGAIN) {
                wl_display_cancel_read(app.display);
                exit_code = 4;
                break;
            }
            want_write = true;
        }
        int timeout = app.redraw_after ? 5 : need_timer() ? 16 : -1;
        if (app.control_fd >= 0) {
            uint64_t now = now_ms();
            int remain = app.control_deadline > now ? (int)(app.control_deadline - now) : 0;
            if (timeout < 0 || remain < timeout)
                timeout = remain;
            if (remain == 0) {
                control_close();
                timeout = app.redraw_after ? 5 : need_timer() ? 16 : -1;
            }
        }
        fds[0] = (struct pollfd){.fd = wlfd,
                                 .events = POLLIN | (want_write ? POLLOUT : 0)};
        fds[1] = (struct pollfd){.fd = app.control.listen_fd, .events = POLLIN};
        fds[2] = (struct pollfd){.fd = app.comp.worker ? worker_fd(app.comp.worker) : -1,
                                 .events = POLLIN};
        fds[3] = (struct pollfd){.fd = app.control_fd, .events = POLLIN};
        int r = poll(fds, 4, timeout);
        if (r < 0 && errno == EINTR) {
            wl_display_cancel_read(app.display);
            continue;
        }
        if (r < 0) {
            wl_display_cancel_read(app.display);
            exit_code = 4;
            break;
        }
        if (r > 0 && (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            wl_display_cancel_read(app.display);
            exit_code = 4;
            break;
        }
        if (r > 0 && (fds[0].revents & POLLIN)) {
            if (wl_display_read_events(app.display) < 0) {
                exit_code = 4;
                break;
            }
        } else {
            wl_display_cancel_read(app.display);
        }
        if (wl_display_dispatch_pending(app.display) < 0) {
            exit_code = 4;
            break;
        }
        if (r == 0) {
            if (app.control_fd >= 0 && now_ms() >= app.control_deadline)
                control_close();
            continue;
        }
        if (fds[3].fd >= 0 &&
            (fds[3].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
            handle_control();
        if (app.control_fd >= 0 && now_ms() >= app.control_deadline)
            control_close();
        if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            exit_code = 4;
            break;
        }
        while (fds[1].revents & POLLIN) {
            int c = ime_control_accept(&app.control);
            if (c < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (app.control_fd >= 0) {
                ssize_t w = write(c, "busy\n", 5);
                (void)w;
                close(c);
                continue;
            }
            app.control_fd = c;
            app.control_len = 0;
            app.control_deadline = now_ms() + IME_CONTROL_TIMEOUT_MS;
            handle_control();
            break;
        }
        if (fds[2].fd >= 0 && (fds[2].revents & POLLIN)) {
            drain_worker(&app);
            tick(&app);
        }
    }
    cleanup();
    return exit_code;
}

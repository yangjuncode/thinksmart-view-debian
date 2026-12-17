// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include <string.h>
#include <wayland-client.h>

struct seen {
    int count;
    int matched;
    const char *wanted[4];
};

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface,
                   uint32_t version)
{
    (void)registry;
    (void)name;
    struct seen *s = data;
    printf("%s %u\n", interface, version);
    s->count++;
    for (int i = 0; i < 4; i++)
        if (s->wanted[i] && !strcmp(interface, s->wanted[i]))
            s->matched |= 1 << i;
}

static void remove_global(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener listener = {global, remove_global};

int main(void)
{
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) {
        fprintf(stderr, "probe: no wayland display\n");
        return 1;
    }
    struct seen seen = {
        .wanted = {
            "zwp_text_input_manager_v3",
            "zwp_input_method_manager_v2",
            "zwp_virtual_keyboard_manager_v1",
            "zwlr_layer_shell_v1",
        },
    };
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listener, &seen);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    printf("required %d/4\n", (seen.matched & 15) == 15 ? 4
                                : __builtin_popcount(seen.matched & 15));
    return (seen.matched & 15) == 15 ? 0 : 1;
}

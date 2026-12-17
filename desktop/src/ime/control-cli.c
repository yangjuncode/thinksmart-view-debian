// SPDX-License-Identifier: GPL-3.0-or-later
#include "control.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "toggle";
    const char *display = getenv("WAYLAND_DISPLAY");
    const char *seat = getenv("THINKSMART_SEAT");
    if (!seat || !*seat) seat = "seat0";
    if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h")) {
        fprintf(stderr, "usage: thinksmart-ime-control [toggle|hide|status|show|quit]\n");
        return 0;
    }
    if (strcmp(cmd, "toggle") && strcmp(cmd, "hide") && strcmp(cmd, "status") &&
        strcmp(cmd, "show") && strcmp(cmd, "reload") && strcmp(cmd, "quit")) {
        fprintf(stderr, "unknown command: %s\n", cmd);
        return 2;
    }
    char reply[128] = "";
    if (!ime_control_send(NULL, display, seat, cmd, reply, sizeof reply)) {
        if (!strcmp(cmd, "status")) {
            printf("backend=touch-ime visible=hidden ready=no\n");
            return 1;
        }
        if (!strcmp(cmd, "hide"))
            return 1;
        if (!strcmp(cmd, "show") || !strcmp(cmd, "quit"))
            return 1;
        return 1;
    }
    if (!strcmp(reply, "busy")) {
        printf("busy\n");
        return 1;
    }
    if (!strcmp(cmd, "hide")) {
        int rc = !strcmp(reply, "hidden") ? 0 : 1;
        printf("%s\n", reply[0] ? reply : "already");
        return rc;
    }
    if (!strcmp(cmd, "status")) {
        printf("backend=touch-ime visible=%s ready=%s\n",
               !strncmp(reply, "visible", 7) ? "visible" : "hidden",
               strstr(reply, "ready") ? "yes" : "no");
        return 0;
    }
    printf("%s\n", reply[0] ? reply : "ok");
    return !strcmp(reply, "unknown") ? 1 : 0;
}

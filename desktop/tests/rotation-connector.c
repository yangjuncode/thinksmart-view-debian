// SPDX-License-Identifier: GPL-3.0-or-later
// Only for the single-output headless rotation test.
const char *gdk_monitor_get_connector(void *monitor) {
    (void)monitor;
    return "DSI-1";
}

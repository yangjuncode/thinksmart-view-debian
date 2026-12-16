# ThinkSmart desktop helpers

Small C helpers for the optional `DESKTOP=1` layer. They are cross-built off the device and copied to
`image/parts/`:

```sh
# in a Debian trixie build container/host with the arm64 Wayland and GTK development files
./desktop/build.sh
```

Build dependencies on Debian:

```sh
dpkg --add-architecture arm64
apt-get update
apt-get install --no-install-recommends \
  gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu pkg-config gettext \
  libwayland-bin libwayland-dev libwayland-dev:arm64 libgtk-4-dev:arm64 libgtk4-layer-shell-dev:arm64
```

`thinksmart-launcher-watchdog` subscribes to labwc's wlr-foreign-toplevel events instead of polling `/proc`.
In classic mode it starts rofi when the last window closes. Home opens the launcher without closing windows.

The mobile shell is built from `src/mobile/`. Run the gesture and input-region tests on the build host with
`cc -Wall -Wextra -Werror -Isrc/mobile tests/mobile.c $(pkg-config --cflags --libs cairo) -lm -o /tmp/test-mobile && /tmp/test-mobile`
from this directory.

Run `python3 tests/wifi.py` from a graphical build host with GTK4 development packages, PyGObject,
dbus-python and dbus-daemon. The test creates its own private bus, mocks a wired and a wireless device,
and checks button labels and sensitivity across service restarts. It leaves system networking untouched.

Run the following tests separately over SSH on an idle test desktop as root. Both require the default
two-minute timeout, proximity enabled and wtype. Keep the SSH session connected until cleanup finishes.

- `bash tests/screen-landscape.sh` starts with auto rotation, an upright unit and the display already off.
  It changes output orientation and temporarily lowers both proximity thresholds. After the test, check
  that the original thresholds and normal orientation have been restored.
- Run `python3 tests/screen-hotplug.py` on the upright device with multitouch.py alongside it. It sets a three-second timeout for five wake cycles and restores the original timeout on exit.
- `bash tests/screen-no-sensor.sh` temporarily hides IIO from the screen daemon using a runtime systemd
  drop-in. It checks the missing-sensor diagnostic, waits for blanking and restores sensor access by
  removing the test drop-in and restarting the daemon. Neither test restarts labwc.


`thinksmart-screen` is the display-only screen/proximity/brightness/volume-key daemon. Its Wayland protocol XML files
are in `protocols/`; generated protocol code is a build artifact and is not committed. See
[../docs/desktop.md](../docs/desktop.md) for the state machine, configuration keys and volume-key policy.

`thinksmart-settings` is the native GTK4 settings application. `po/zh_CN.po` is compiled to
`thinksmart-settings.zh_CN.mo`; regenerate the template with `xgettext` after changing user-visible strings and keep
the translation in sync.

For the fullscreen regression, copy tests/fullscreen.py and tests/multitouch.py into the same directory
on the test desktop. Run `python3 fullscreen.py` with the device upright, automatic rotation selected
and no open panel. This test uses the live output and a virtual touchscreen. It restores the normal
transform on exit. The moving test signal exercises the Wayland sink without a video decoder.

Run `bash tests/last-window.sh` on the device for an isolated headless labwc and WayVNC session.
The test covers app filtering, the last window, Vim insert mode and Back key routing using foot
with different app IDs. Set TS_BROWSER to the absolute Firefox ESR or Chromium executable path to also test real history navigation.
The optional browser test creates a fresh profile and two local pages. On 81 run it inside a private
network namespace, for example `TS_BROWSER=/usr/bin/firefox-esr unshare -n bash tests/last-window.sh`.
The test checks the rendered colors before following a link and after returning in both orientations.

### Flutter navigation probe

On a Linux x64 build host with Flutter 3.50.1, cached pub dependencies, Clang/lld, GTK3 headers and
a Debian arm64 sysroot, run the following from desktop. The second argument must be a new directory.


    bash tests/flutter/build.sh /path/to/arm64-sysroot /tmp/flutter-test

The script checks the debug engine archive against the tested SHA-256. Set ENGINE_ZIP to an absolute
path for an offline build. Copy the resulting bundle to a temporary directory on 81. Run the following
from the bundle directory with the screen upright in automatic mode and all panels closed.

    bash navigation-test.sh

The first pass exercises fallback to tasks with the second page preserved. The second pass
creates a temporary NoDisplay launcher with X-ThinkSmart-Navigation=true. Back should pop the
second page, then show tasks from the root page. Both passes use virtual touch and restore the
normal transform. The launcher is removed on exit. Delete the temporary bundle after testing.

### Application Back protocol

Use the same valid application ID for the Wayland app_id, session bus name and desktop filename
before the .desktop suffix. Set X-ThinkSmart-Navigation=true in the Desktop Entry group. Export
org.thinksmart.Navigation at /org/thinksmart/Navigation. Back takes no arguments and returns one
string. Reply handled after consuming Back, at-root on the first page, or unsupported when there
is no active route. The application should check window focus before acting. The Shell uses a
300 ms timeout and disables service auto-start. An unhandled request opens tasks only while the
original window is still active and no panel is open. See tests/flutter/main.c and lib/main.dart
in the same sample for the GTK3 bridge and Navigator.maybePop implementation.

### Chromium test

For Chromium run last-window.sh as an unprivileged user inside an isolated network namespace.
Set TS_LABWC_RC to an accessible copy of the mobile rc.xml and TS_BROWSER to the Chromium
executable (filename containing chromium). The script uses a fresh Wayland session, a private
profile and software rendering. Chromium keeps its sandbox enabled.

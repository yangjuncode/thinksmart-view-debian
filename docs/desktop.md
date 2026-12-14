# Touch desktop (`DESKTOP=1`)

`DESKTOP=1` is the default and adds a small local touch desktop for the 800×1280 panel. `DESKTOP=0` remains the
upstream-style headless base system for explicit minimal builds. It is a layer, not a different distribution: the
same kernel, Mesa, audio, networking and recovery rules apply.

## What is installed

- **labwc** on `tty1` as the Wayland compositor, started by `thinksmart-labwc.service` through `dbus-run-session`
  so desktop children have a private session bus without adding a user-session service. The accessibility bus is
  disabled (`GTK_A11Y=none`) because no screen-reader stack is installed. `getty@tty1` is masked and the default
  target becomes `graphical.target`.
- **rofi** as the application grid (`rofi -show drun`). Debian's rofi is an X11 client and uses labwc's XWayland
  support; this is intentional until a maintained Wayland rofi is packaged. The launcher theme is touch-sized.
- **waybar** with a minimal clock/network bar, **foot** and `foot-terminfo`/`ncurses-term`, **wvkbd** as the
  on-screen keyboard, **htop**, `wtype` and `grim`. wvkbd's layouts have no dismiss key, so the launcher's
  keyboard entry runs `/usr/local/bin/thinksmart-keyboard`: it starts the keyboard on the first tap and toggles
  it between shown and hidden (SIGRTMIN) on later taps, keeping exactly one instance. A copy of
  `wvkbd.desktop` in `/usr/local/share/applications` shadows the package's own entry, which would otherwise
  pile up one unclosable instance per tap.
- **wayvnc** with remote cursor support (`wayvnc -r 127.0.0.1`). It listens only on localhost; use ssh forwarding,
  for example `ssh -L 5900:127.0.0.1:5900 root@<device>`, rather than exposing VNC on the LAN.
- the Adwaita icons and the small WenQuanYi Micro Hei CJK font instead of the much larger Noto CJK package.
  There is deliberately no `nm-connection-editor`: the GTK settings application covers ordinary Wi-Fi use, while
  advanced NetworkManager editing remains available through `nmtui`/`nmcli` in foot. This avoids the polkit-agent
  dependency chain that otherwise pulls a large Qt/OpenCV stack onto the device.
- **thinksmart-launcher-watchdog**: a small C/Wayland daemon subscribed to the compositor's foreign-toplevel events.
  It does not scan `/proc` in the steady state. When no application toplevel exists it opens the rofi grid after a
  short delay; `--close-all` closes current toplevels and is the basis of the Home action.
- **thinksmart-screen**: the display policy daemon described below.
- **thinksmart-settings**: a native GTK4/C settings application with gettext translations. It is intentionally not
  implemented in a heavier application runtime. It configures the screen policy and scans/connects Wi-Fi through
  NetworkManager's `nmcli` without a shell.

The desktop packages are installed only **after** the `mesa-freedreno` package. Several of them depend on the virtual
`libgbm1`/EGL packages; installing them first would make apt choose Debian's Mesa. `image/verify.sh` fails if Debian
Mesa or LLVM is present. Debian's GTK4 package has a small hard dependency on the `libvulkan1` loader (about 0.6 MB),
but no Freedreno Vulkan/Turnip driver is installed: Adreno 506 is unsupported upstream and GTK renders through the
EGL/OpenGL ES path here.

Keeping `wayvnc` is a deliberate remote-administration trade-off: Debian's `libneatvnc0` uses FFmpeg and pulls the
libavfilter/libavcodec codec dependency chain. Removing wayvnc is the largest remaining desktop size reduction, but it
is included because localhost VNC over ssh forwarding is useful for recovering or inspecting the touch UI remotely.

## Watching and controlling the screen remotely

labwc runs as root on `tty1` with `XDG_RUNTIME_DIR=/run/user/0` and `WAYLAND_DISPLAY=wayland-0`; every method below
needs those two variables when it is invoked over ssh.

**Interactive VNC**: wayvnc listens on localhost only and is reached through ssh forwarding:

```sh
ssh -fN -L 5900:127.0.0.1:5900 root@<device>
vncviewer 127.0.0.1:5900
```

`wayvnc -r` accepts the client's pointer and keyboard, so tapping and typing in the viewer act on the device like
local touch input. This is the way to operate the touch UI from another machine, including the rofi grid and the
on-screen keyboard toggle.

**One-shot screenshots** need no VNC client at all; `grim` captures the compositor output directly:

```sh
ssh root@<device> 'env XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0 grim /tmp/screen.png'
scp root@<device>:/tmp/screen.png .
```

This is the fastest way to check what is actually on the panel (stacked windows, keyboard visibility, rendering
artifacts), scriptable and free of a running viewer.

**Panel power** can be flipped remotely with `wlopm` (installed with the desktop) without rebooting or stopping the
compositor, which is also how the blanking policy itself can be tested end to end:

```sh
ssh root@<device> 'env XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0 wlopm --off "*"'   # blank the panel
ssh root@<device> 'env XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0 wlopm --on "*"'    # wake it
```

Turning the panel off this way changes only the display output: the system, ssh and all services keep running.

## Display power policy

The device is an always-on appliance. The screen service **only blanks the panel**; it never suspends, powers off or
reboots the system.

The policy is phone-like:

1. touch, mouse/keyboard input or another compositor input event wakes the panel and resets the idle timer;
2. when the VCNL4200 proximity sensor reports a person/hand nearby, the panel wakes and the idle timer is held;
3. with no input and nobody nearby for `idle_timeout_ms`, the panel blanks;
4. blanking uses the compositor's `zwlr_output_power_manager_v1` output-power protocol first (`blank_mode=dpms`) and
   falls back to sysfs backlight if the protocol is unavailable or reports failure. `blank_mode=backlight` skips the
   protocol;
5. in the backlight fallback the previous brightness is restored on wake when possible. Brightness is otherwise kept
   as a persistent percentage in the configuration;
6. the first volume-key press that wakes a blank panel is not also interpreted as its programmed action.

Idle input is taken both from evdev devices and, when the compositor offers it, `ext_idle_notifier_v1` version 2
(input-only idle notification). The daemon does not poll `/proc` and does not hard-code `eventN` numbers.

## Configuration

`/etc/thinksmart/screen.conf` is a small key/value file:

```ini
idle_timeout_ms=120000
proximity_enabled=1
proximity_enter_raw=55
proximity_exit_raw=42
blank_mode=dpms
backlight_blank=10
brightness_percent=75
volume_up_action=none
volume_down_action=none
volume_both_action=home
```

`idle_timeout_ms=0` disables automatic blanking; `blank_mode` is `dpms` or `backlight`; `backlight_blank` is the low
but nonzero fallback value preferred by the hardware notes. With the sensor settings applied by `thinksmart-light.service`, measurements behind the cover glass are roughly 35
counts at rest, 60-100 for a hand at 30 cm, 100-170 at 10 cm and over 1500 very close. The defaults therefore use a
55/42 enter/exit hysteresis. They are starting points, not a promise that the short-range sensor can detect a person
across a room.

The command line is the stable interface used by the settings application:

```sh
thinksmart-screen --list
thinksmart-screen --get idle_timeout_ms
thinksmart-screen --set idle_timeout_ms 300000
thinksmart-screen --set brightness_percent 60
```

`--set` rewrites the file atomically and sends `SIGHUP` to the running daemon. Multiple `--set KEY VALUE` triplets
can be passed in one invocation.

## Volume keys

The volume keys are reserved for appliance actions, not for silently changing ALSA volume. The three-state model is:

- Volume Up alone: `volume_up_action`;
- Volume Down alone: `volume_down_action`;
- both together: `volume_both_action` (default `home`).

Supported actions are `none`, `home`, `settings`, `screen-toggle`, `brightness-up`, `brightness-down` and
`command:<shell command>`. `command:` runs as root and is intended for local device configuration only.

labwc has built-in media-key bindings that run `amixer sset Master ...`. On this device `Master` is the ALSA softvol
control, not the amplifier's hardware volume control. `root/.config/labwc/rc.xml` explicitly clears those bindings;
do not remove the empty `XF86_AudioLowerVolume`, `XF86_AudioRaiseVolume` and `XF86_AudioMute` entries. Hardware volume
remains the amplifier control `Speaker Amp Master` managed by `thinksmart-audio`.

## Settings application

`thinksmart-settings` is a single small GTK4 executable. It uses the system GTK4 runtime, gettext and no web engine.
The zh_CN catalog is installed at `/usr/local/share/locale/zh_CN/LC_MESSAGES/thinksmart-settings.mo`. Set `LOCALE=zh_CN.UTF-8`
in `image/config.env` to generate that glibc locale and make it the system default; the default `LOCALE=C.UTF-8` keeps
the English/default UI.

The Display page exposes brightness, idle timeout, blanking method, proximity enable/thresholds and the three key
actions. The Wi-Fi page rescans with NetworkManager, shows SSID/signal/security, and creates a connection with
`nmcli device wifi connect`. `thinksmart-settings --wifi` opens directly on that page and is what the network
launcher uses. Passwords are passed directly as subprocess arguments, never through a shell and never
written by the application itself; NetworkManager stores the resulting system connection with its normal root-only
permissions.

The USB page controls `thinksmart-usbsetup.service`. It shows whether a USB host is connected and whether the server
is running; without a USB host the controls are disabled. **Start USB setup server** is a deliberate local action:
the HTTP server is not enabled at boot and does not appear merely because a cable is inserted. It binds only
`172.16.42.1:8080` on the point-to-point USB link, exits when USB disconnects, and can be stopped from the same page.
On a clean device the first setup page is open so Wi-Fi, the root password and ssh keys can be installed. Setting a
root password is required before completion. Completion stops the HTTP server; when it is started again later the
browser page requires that root password even though ssh password authentication remains disabled.
`thinksmart-settings --usb` opens directly on the USB page.

## Building

The C programs are never compiled on the device. Build them in a Debian trixie container or host with the arm64
development packages:

```sh
dpkg --add-architecture arm64
apt-get update
apt-get install --no-install-recommends \
  gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu pkg-config gettext \
  libwayland-bin libwayland-dev libwayland-dev:arm64 libgtk-4-dev:arm64
./desktop/build.sh
```

This writes `thinksmart-launcher-watchdog`, `thinksmart-screen`, `thinksmart-settings` and
`thinksmart-settings.zh_CN.mo` to `image/parts/`. `DESKTOP=1` is already the default; set `DESKTOP=0` explicitly for
a headless image, then run the normal image build. CI cross-builds the same artifacts.

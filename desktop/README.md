# ThinkSmart desktop helpers

Small C helpers for the optional `DESKTOP=1` layer. They are cross-built off the device and copied to
`image/parts/`:

```sh
# in a Debian trixie build container/host with the arm64 Wayland development files
./desktop/build.sh
```

Build dependencies on Debian:

```sh
dpkg --add-architecture arm64
apt-get update
apt-get install --no-install-recommends \
  gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu pkg-config \
  libwayland-bin libwayland-dev libwayland-dev:arm64
```

`thinksmart-launcher-watchdog` subscribes to labwc's wlr-foreign-toplevel events instead of polling `/proc`.
When the last ordinary toplevel closes it starts the rofi launcher again; `--close-all` asks every current
toplevel to close and is used by the programmable keys' Home action.

`thinksmart-screen` is the display-only screen/proximity/brightness/volume-key daemon. Its Wayland protocol XML files
are in `protocols/`; generated protocol code is a build artifact and is not committed.

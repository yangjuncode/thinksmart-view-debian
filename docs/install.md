# Installation guide

From a sealed ThinkSmart View to Debian with audio, Wi-Fi and ssh, step by step. Plan an afternoon: most of the time
is waiting (backup ~10 min, image build ~10 min, flashing ~5 min).

This guide builds **your own image**, with your Wi-Fi password and ssh keys in it, which is why nobody else can give it to
you. **Most people do not need it**: from v0.6 there is a ready-made one without any of these, which gets them from a
phone at its first start, and one command that downloads and installs it ([README](../README.md#installation)).

> Everything below rewrites the eMMC of the device. Do the full backup in step 2 first: it is the only way back to
> the original Lenovo firmware.

## What you need

- A **Lenovo ThinkSmart View CD-18781Y** with its power supply. Tested on the Himax panel variant; two units with the
  FT8201 panel run the same image with these steps unchanged (see [hardware.md](hardware.md#the-ft8201-panel-variant)).
- A **USB-A to USB-C cable** (the device's USB-C port has no CC resistors: a plain C-to-C cable is often not seen).
- A **Linux machine** (Debian/Ubuntu, x86_64 or arm64; a VM with loop devices is fine) with root and **~20 GB
  free**: ~8 GB for the EDL backup, up to ~10 GB for the image build in `WORK_DIR`, ~2 GB for the kernel source and
  the Mesa build. EDL also works from macOS.

## 1. Tools

```bash
git clone https://github.com/m0s4ik/thinksmart-view-debian.git
cd thinksmart-view-debian
python3 -m venv ~/edl-venv
~/edl-venv/bin/pip install git+https://github.com/bkerler/edl@1cda1a616748d608667b2d13b73a28d3197ceb45
```

This is the commit of `edl` that was used on a device: the newest one may not start. It needs Python 3.10 or newer and,
before it, `sudo apt install git gcc python3-dev python3-venv libusb-1.0-0` (on macOS `brew install libusb`).

On Linux, `edl` needs raw access to the USB device: install the udev rules shipped with
[bkerler/edl](https://github.com/bkerler/edl) or run it with `sudo`, and stop ModemManager
(`sudo systemctl stop ModemManager`), which otherwise grabs the device.

From [rickx/ubuntu-thinksmart](https://github.com/rickx/ubuntu-thinksmart) download three files:

- [`prebuilt/lk2nd.img`](https://github.com/rickx/ubuntu-thinksmart/blob/main/prebuilt/lk2nd.img) (the bootloader);
- the postmarketOS bootstrap image, `bootstrap-pmos-ssh-generic-qcom-msm8953.img`, from his
  [releases](https://github.com/rickx/ubuntu-thinksmart/releases) (`bootstrap-<date>`, with a `.sha256`): check it,
  decompress it if it is compressed, and rename it to `bootstrap.img`;
- [`sources/scripts/apply-ubuntu-gpt.sh`](https://github.com/rickx/ubuntu-thinksmart/blob/main/sources/scripts/apply-ubuntu-gpt.sh)
  (the larger partition layout, step 7).

## 2. Backup over EDL

Put the device in EDL mode: unplug the power, hold **Vol+ and Vol−**, plug the power back in, release after 5-10 s
(the screen stays black). Then:

```bash
~/edl-venv/bin/edl rf stock-full-emmc.bin
~/edl-venv/bin/edl printgpt > gpt-original.txt
```

Check that `stock-full-emmc.bin` is **7,818,182,656 bytes** (a full disk truncates it silently). Keep it safe.

## 3. lk2nd and the postmarketOS bootstrap

The bootstrap has no Wi-Fi profile and the device has no keyboard, so **prepare `bootstrap.img` on the build machine
before flashing it** (details in [kernel.md](kernel.md), "Getting them"). Its user is `pmos` (rickx's image; its
password, needed for `doas`, is in rickx's README). Write a NetworkManager
keyfile `wifi.nmconnection`:

```ini
[connection]
id=wifi
type=wifi
autoconnect=true

[wifi]
mode=infrastructure
ssid=YOUR_SSID

[wifi-security]
key-mgmt=wpa-psk
psk=YOUR_WIFI_PASSWORD

[ipv4]
method=auto

[ipv6]
method=auto
```

Then put it, a machine-id and your public key into the root partition (the second one) of the image:

```bash
LOOP=$(sudo losetup -P --show -f bootstrap.img)
sudo mount "${LOOP}p2" /mnt
sudo install -m 600 wifi.nmconnection /mnt/etc/NetworkManager/system-connections/
cat /proc/sys/kernel/random/uuid | tr -d - | sudo tee /mnt/etc/machine-id   # empty in the image
sudo install -d -m 700 /mnt/home/pmos/.ssh
sudo install -m 600 ~/.ssh/id_ed25519.pub /mnt/home/pmos/.ssh/authorized_keys
sudo chown -R --reference=/mnt/home/pmos /mnt/home/pmos/.ssh
sudo umount /mnt && sudo losetup -d "$LOOP"
```

`ls /mnt/home` shows the user if a newer bootstrap uses another name. Then, in EDL mode:

```bash
~/edl-venv/bin/edl w boot lk2nd.img
~/edl-venv/bin/edl w system bootstrap.img
~/edl-venv/bin/edl reset
```

The bootstrap is only needed to get the kernel 7.1.3 files (step 4). Android will not boot any more.

## 4. Kernel, firmware and the speaker driver

The bootstrap joins your Wi-Fi: find the device's IP address in your router and log in with `ssh pmos@<device-ip>`.
Upgrade its kernel to 7.1.3 as in [kernel.md](kernel.md) ("Getting them", step 3), reboot, then from the build
machine:

```bash
./image/fetch-parts.sh pmos@<device-ip>
```

Without the bootstrap, `sudo ./image/fetch-parts-mirror.sh` makes the same files from the postmarketOS package
mirror; the kernel, modules, firmware and UCM are the same files byte for byte, but the initramfs is a newer
postmarketOS version that has booted on one device, with one image ([kernel.md](kernel.md#without-a-device)). The way
tested longer is the bootstrap.

Build `snd-soc-tas5782m.ko` as described in [driver/tas5782m/README.md](../driver/tas5782m/README.md) and copy it to
`image/parts/` (optional: `vcnl4000.ko` for the light sensor, [driver/vcnl4000/README.md](../driver/vcnl4000/README.md),
`venus-core.ko` for the hardware video decoder, [driver/venus/README.md](../driver/venus/README.md), and, v0.5,
`q6asm.ko` + `q6asm-dai.ko` for playback that restarts after a stop or an underrun,
[driver/q6asm/README.md](../driver/q6asm/README.md)). The CI of this repository builds all of them for the 7.1.3 kernel:
you can also take them from the artifacts of a green run.

## 5. Mesa for the GPU

The image uses a reduced Mesa (freedreno only, no LLVM) built by a script as a Debian package. Install its build
dependencies once, as root (cross build on x86_64; the list is also at the top of the script):

```bash
sudo dpkg --add-architecture arm64 && sudo apt update
sudo apt install --no-install-recommends ca-certificates curl xz-utils binutils meson ninja-build \
  python3-mako python3-yaml python3-packaging bison flex gcc-aarch64-linux-gnu g++-aarch64-linux-gnu pkg-config \
  dpkg-dev libwayland-bin libwayland-dev libdrm-dev:arm64 zlib1g-dev:arm64 libzstd-dev:arm64 libexpat1-dev:arm64 \
  libwayland-dev:arm64 libwayland-egl-backend-dev:arm64 libglvnd-dev:arm64
./image/build-mesa.sh        # as a normal user, ~10 min
```

It writes `image/parts/mesa-freedreno_<version>_arm64.deb`. You now have six files in `image/parts/`
(`boot.tar`, `modules-7.1.3-msm8953.tar`, `firmware.tar`, `ucm.tar`, `snd-soc-tas5782m.ko` and the Mesa package,
plus the optional `vcnl4000.ko`, `venus-core.ko`, `q6asm.ko` and `q6asm-dai.ko`); you never need the bootstrap again.

For the default touch desktop (`DESKTOP=1`), follow the [desktop cross-build instructions](desktop.md#building)
and run `./desktop/build.sh` from the repository root. Check that `image/parts/` contains `thinksmart-launcher-watchdog`,
`thinksmart-screen`, `thinksmart-settings` and `thinksmart-settings.zh_CN.mo`. Skip this step for `DESKTOP=0`.

Optional, for applications that show web pages: the **web layer** (`WEB=1` in `config.env`) needs
`libwpewebkit-2.0-1_*_arm64.deb` in `image/parts/`, built by `image/build-wpe.sh` on a fast arm64 machine with Docker
(see the top of the script). For an AirPlay receiver (UxPlay, shipped by your application), `AIRPLAY=1` installs
the GStreamer runtime it needs from Debian: nothing to build. For the front camera (`CAMERA=1`), `s5kc505a.ko` and
the camera DTB go in `image/parts/` too ([driver/s5kc505a](../driver/s5kc505a/README.md#building); CI builds both);
libcamera comes from Debian.

## 6. Build the image

```bash
cp image/config.env.example image/config.env
chmod 600 image/config.env
nano image/config.env
```

The defaults build a **clean touch-desktop image**: no personal Wi-Fi profile, no ssh authorized key and no root
password are embedded. Set `WIFI_COUNTRY`, `TIMEZONE` and `LAN_V4` (your home network). Wi-Fi and ssh keys are
optional preseeding for a private image: `WIFI_SSID` and `WIFI_PSK` must either both be empty or both be set, and
`SSH_AUTHORIZED_KEYS_FILE` is an absolute path such as `/home/YOU/.ssh/id_ed25519.pub` when used (under `sudo`,
`$HOME` is root's). Optional: `LAN_TCP_PORTS` (ports of your application; or let the application install its own
rules in `/etc/nftables.d/`), `ROOT_PASSWORD` (for `su` or the console login; ssh never accepts it), `CUSTOMIZE`
(a script that adds your application, see [image/README.md](../image/README.md#customization)),
`APPS_TICKED` (applications pre-ticked in the Wi-Fi setup page). `DESKTOP=1` is already the default;
set `DESKTOP=0` only for a headless image. Provide an SSH key, a local console password or a `CUSTOMIZE` script
that handles initialization. Wi-Fi alone gives no login access. Set `ALLOW_UNMANAGED=1` only to accept a device
without a management entry. This leaves SSH key-only, and setup through the Wi-Fi setup page or the USB setup
server manual.

```bash
sudo ./image/build.sh image/config.env
```

It ends with `VERIFY OK` and the image in `/var/tmp/thinksmart-build/out/thinksmart-debian-YYYYMMDD.img`.

## 7. Repartition and flash

(The steps of this chapter and the backup of chapter 2 in one command:
[flashing.md](flashing.md#in-one-command), tried on one device.)

With the device in EDL mode, run rickx's `apply-ubuntu-gpt.sh` as documented in his repository: it enlarges
`system` to the end of the eMMC. Check the new size (`edl printgpt`): it must equal `SYSTEM_SECTORS` of your
`config.env` (14280671 on our device). If it differs, set `SYSTEM_SECTORS` to your value and build again (step 6)
before flashing. Then:

```bash
~/edl-venv/bin/edl w system /var/tmp/thinksmart-build/out/thinksmart-debian-YYYYMMDD.img
~/edl-venv/bin/edl reset
```

Within half a minute the device is up. If you preseeded Wi-Fi, it joins your network, and its screen shows the
status and the line to log in with (`thinksmart-console`, or the desktop): `ssh root@<device-ip>`. Tip: give it a
fixed address in the router (set `WIFI_MAC` in `config.env` if you want a stable MAC).

With the default clean image there is no network yet: the device opens its own setup network
(`thinksmart-setup-…`, no password) with a page at `http://10.42.0.1/`; join it from a phone or a computer and
follow the steps ([wifi-setup.md](wifi-setup.md)). On a `DESKTOP=1` image another way in is the USB setup server:

1. connect the device to the computer with a **USB-A to USB-C** cable (C-to-C usually does not enumerate because the
   device has no CC resistors);
2. on the device open **Settings → USB** and choose **Start USB setup server**;
3. the server listens on every interface the device has and the settings app shows the addresses to open
   (`172.16.42.1` on `usb0`, and the Wi-Fi address once there is one);
4. scan/connect Wi-Fi, set the root password and install one or more ssh public keys. The server checks at startup whether
   setup is incomplete and no root password exists. In that case it stays open until completion or shutdown,
   even after setting the required password. Keep the host you set it up from trusted throughout setup.
5. choose **Complete initial setup**. The setup server stops; later uses of the same page require the root password.

ssh always uses keys only; setting the root password does not enable ssh password login.

## 8. Check the hardware

```bash
speaker-test -c 2 -t sine -l 1          # a tone from the speaker
amixer -c 0 sset 'Speaker Amp Master' 70   # volume: 0-85, 85 = 0 dB, 1 dB per step
arecord -d 5 -f S16_LE -r 16000 -c 2 /tmp/mic.wav && aplay /tmp/mic.wav
cat /sys/bus/iio/devices/iio:device0/in_accel_y_raw   # accelerometer
evtest                                  # touch and volume keys (apt install evtest)
```

## Everyday use and updates

| What | How |
|---|---|
| Speaker volume | `amixer -c 0 sset 'Speaker Amp Master' N` (0-85); at boot, in percent, from `/var/lib/thinksmart/volume` or `/etc/default/thinksmart-audio` |
| Screen brightness | `/sys/class/backlight/backlight/brightness` (0-4095) |
| Update Debian | `apt update && apt upgrade` (kernel and modules are untouched) |
| Rebuild everything | `sudo ./image/build.sh image/config.env` and flash again (step 7, no repartitioning): machine-id and ssh host keys are generated again on the device's first boot, so ssh host-key verification notices after a reflash are expected |
| Logs | `journalctl -b`, audio: `journalctl -u thinksmart-audio` |

## If something goes wrong

- **No sound, or no microphone**: `journalctl -u thinksmart-audio`; the card `cd-18781y` must be in `aplay -l`
  (needs `snd-soc-tas5782m`).
- **No network**: after ten minutes without it the Wi-Fi setup opens by itself, with what to do on the screen: a phone
  gives the device the right network ([wifi-setup.md](wifi-setup.md)). Correct the profile in `config.env` too, for the
  next image. With this kernel the USB port takes no keyboard: you cannot plug one in, log in on
  the screen and run `nmcli`.
- **It worked, and now it stays black and off the network**: the disk may be damaged. An image made with
  `fetch-parts-mirror.sh` repairs it by itself; one made with `fetch-parts.sh` stops there, and no key helps. Read
  [known-issues.md](known-issues.md#boot) before you write an image again, which erases what is on the device.
- **It does not boot**: see "Going back" in [flashing.md](flashing.md); the original firmware is always one
  `edl wf stock-full-emmc.bin` away.
- More in [known-issues.md](known-issues.md).

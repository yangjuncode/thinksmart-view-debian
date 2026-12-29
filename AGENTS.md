# Notes for coding agents

You are probably helping someone install Debian on a Lenovo ThinkSmart View (CD-18781Y). The procedure for people
is [docs/install.md](docs/install.md): follow it step by step and do not invent shortcuts. This file adds what an
agent needs on top: where things are, the exact checks, and **where to stop and ask**.

## Stop and ask the person

Flashing over EDL can make the device unbootable, and only the full backup brings it back. So:

- **Never write to the device over EDL** (`edl w`, `edl wf`, `edl wl`, `apply-ubuntu-gpt.sh`, any repartitioning)
  without an explicit "yes" for that exact command. Before asking, say which partition it writes and what is lost.
- **No EDL write before the full backup exists and is checked**: `stock-full-emmc.bin` must be exactly
  **7,818,182,656 bytes** (`edl rf` truncates it silently when the disk is full) and `gpt-original.txt` must exist.
  If either is missing, stop.
- **Physical steps are the person's**: entering EDL mode (power off, hold Vol+ and Vol−, power on), cables, watching
  the screen. Tell them what to do and wait for them to confirm.
- **Secrets**: `image/config.env` can hold preseeded Wi-Fi and root passwords or ssh authorized keys, and a
  preseeded image holds them too. Never print them, commit them (`config.env` is git-ignored: keep it so) or upload
  any image; machine-id and ssh host keys must not be embedded or cached either.
- **Sound**: tell the person before playing anything on the speaker (`speaker-test`, `aplay`).
- `image/build.sh` needs root and loop devices. In a privileged LXC container it creates the missing loop nodes
  itself, and `verify.sh` skips (and says so) the one udev test that needs to open a device-mapper device. If it fails
  on permissions anyway, say so; do not change the container's configuration on your own.

## Map

| Path | What |
|---|---|
| `docs/install.md` | the procedure, from a sealed device to ssh |
| `docs/flashing.md` | EDL details and how to go back to the original firmware |
| `docs/kernel.md` | where the kernel, modules, firmware and UCM in `image/parts/` come from |
| `docs/boot.md`, `docs/hardware.md`, `docs/known-issues.md` | what is in the system, what works, what does not |
| `image/build.sh` | builds the image (root); `image/verify.sh` checks it read-only (build.sh runs it) |
| `image/fetch-parts.sh` | copies kernel parts from a device running postmarketOS 7.1.3 |
| `image/fetch-parts-mirror.sh` | the same parts without a device, from pinned postmarketOS packages; the initramfs is generated (3.12; one generic image booted with it on one device) |
| `GENERIC=1` in `config.env` | image with no Wi-Fi profile, keys, password, host keys or machine-id (made at the first boot); `image/rootfs-generic/`; booted and set up on one device |
| `thinksmart-console.service`, `image/rootfs/usr/local/sbin/thinksmart-console` | the screen when no application has it: status (network, address, ssh line), in `fbterm` turned as the device stands, in place of `getty@tty1`; `thinksmart-console-back` puts it back when an application stops (`docs/wifi-setup.md`, "When nothing else is on the screen") |
| `docs/redistribution.md` | licences of what a built image contains and where its source is (not legal advice); a generic image is published with each release, an image built with someone's settings never is |
| `.github/workflows/release.yml`, `docs/releasing.md` | releases: a tag `v*` or a start by hand (`gh workflow run release.yml -f version=v1.2.3 -f commit=<sha>`) → GitHub builds all the files from that commit and tries them → **draft** → the owner publishes. Never publish, and never move or delete a tag or a release, unless the person asks for exactly that |
| `image/tests/install-image.py`, `image/tests/boot-qemu.py`, `image/tests/qemu-kernel.sh` | the finished files of a release: `install.py` on a file that stands for the eMMC, and the image started in QEMU (kernel with virtio, no device drivers); how to run them is at their top. The start in QEMU stands still for two minutes 1 or 2 times in 100: known, not a failure |
| `image/build-mesa.sh` | reduced Mesa (freedreno, Wayland platform, libglvnd vendor) as the package `mesa-freedreno_*_arm64.deb` |
| `image/build-lk2nd.sh` | lk2nd 23.1 for msm8953, AVB1-signed (`lk2nd-23.1-quiet-cd-18781y.img`; `LK2ND_QUIET=0`: `lk2nd-23.1-cd-18781y.img`); booted on one device, upgrade and way back in `docs/flashing.md` |
| `image/build-wpe.sh` | WPE WebKit 2.54 backport for the optional web layer (`WEB=1`; Docker on a fast arm64 machine) |
| `AIRPLAY=1` in `config.env` | optional GStreamer runtime for an AirPlay receiver built on UxPlay (Debian packages only) |
| `image/config.env.example` | every setting, with comments; copy to `image/config.env` |
| `image/rootfs/` | files copied into the image |
| `docs/desktop.md`, `desktop/`, `image/desktop-rootfs/` | optional `DESKTOP=1` touch desktop, C daemons and GTK settings |
| `docs/wifi-setup.md` | Wi-Fi setup, a web page in steps (v0.6; done from an iPhone on one device): `thinksmart-setup` (Python, `image/rootfs/usr/local/sbin/`), its page, units and state file; `thinksmart-setup render --state NAME` prints its screens; unit tests in `image/tests/` (`python3 -m unittest discover -s image/tests`) |
| `image/rootfs/usr/local/sbin/thinksmart-app-install` | installs the applications ticked in the Wi-Fi setup: latest stable GitHub release (a newer pre-release only if asked for: "advanced" on the page, `--prerelease` by hand) of what `/etc/thinksmart-setup/apps.d/*.json` lists, SHA-256 checked, its installer run as root (`docs/wifi-setup.md`, Applications); one application installed with it on one device |
| `image/tools/install.py`, `install.sh` | the install over EDL in one command (`curl … install.sh \| sh` fetches and starts `install.py`; backup, lk2nd, partition table, image, boot picture); without `--image` it downloads them from a release (`--release TAG`, default the latest) and checks them against its `SHA256SUMS`; `--app ID` ticks an application in the setup; tests with a stand-in for `edl` (`image/tests/test_install.py`); run on one device with v0.6-rc2 from Lenovo's Android (25 December 2026); over an earlier install and the way back only against the stand-in: every write over EDL still needs the person's yes |
| `image/tools/setup-device-test.sh` | guarded test of the Wi-Fi setup on a device with a saved network (a watchdog cleans up and brings the network back): only with the person at the device |
| `driver/tas5782m/` | speaker driver (GPL-2.0-only), its build recipe and `install-module.sh`; `image/tests/test_tas5782m.py` runs it without a device, on a made-up chip whose I2C bus fails |
| `driver/vcnl4000/` | optional light sensor module: recipe for the upstream driver, built out of tree |
| `driver/venus/` | optional video decoder core: kernel source + `hfi_parser.patch`, built out of tree |
| `driver/q6asm/` | optional audio stream modules: `q6asm` + `q6asm-dai` with patches so playback/capture streams restart cleanly and dmix works, built out of tree; `install-module.sh`, `restart-test.py` |
| `driver/msm8916-wcd-digital/` | optional DMIC clock fix: `snd-soc-msm8916-digital.ko` plus the baseline DTB with `qcom,dmic-sample-rate = 2.4 MHz`; codec module and DTB are installed together |
| `driver/s5kc505a/` | optional front camera: jethac's sensor driver with our flip controls (out of tree) + device tree patch; needs a rebuilt DTB (sha256 pinned in `dtb.sha256`), `fdt` and `cma=128M` in `extlinux.conf`: `CAMERA=1` in `config.env`, or by hand |

## Commands and the checks that must pass

```bash
./image/fetch-parts.sh user@<device-ip>          # then image/parts/ has boot.tar, modules-7.1.3-msm8953.tar,
                                                 # firmware.tar, ucm.tar
# build snd-soc-tas5782m.ko: driver/tas5782m/README.md, then copy it to image/parts/
# optional: vcnl4000.ko (light sensor) from driver/vcnl4000/README.md, also to image/parts/
# optional: venus-core.ko (video decoder) from driver/venus/README.md, also to image/parts/
# optional, v0.5: q6asm.ko + q6asm-dai.ko (both, driver/q6asm/README.md), also to image/parts/
# optional, CAMERA=1: s5kc505a.ko + apq8053-lenovo-cd-18781y-camera.dtb (driver/s5kc505a/README.md or CI artifacts)
./image/build-mesa.sh                            # reduced Mesa for the GPU -> image/parts/mesa-freedreno_*_arm64.deb
./desktop/build.sh                               # optional DESKTOP=1: cross-build the C desktop programs
/sbin/modinfo image/parts/snd-soc-tas5782m.ko    # vermagic "7.1.3-msm8953 SMP preempt mod_unload aarch64"
                                                 # and parm volume_mode + standby_ms
cp image/config.env.example image/config.env     # clean by default; optional Wi-Fi/ssh preseeding; SYSTEM_SECTORS from edl printgpt
sudo ./image/build.sh image/config.env           # ~10 min; ends with verify.sh: every line "ok", none "FAIL"
```

After flashing (step 7 of the guide), on the device:

```bash
aplay -l                                  # card cd-18781y
journalctl -u thinksmart-audio -b         # "audio ready (... on amplifier: amplifier N, softvol 100%)"
nmcli -t -f GENERAL.STATE dev show wlan0  # 100 (connected)
```

## Known traps

- The speaker module must be built with **clang 22** against the exact 7.1.3 source and `.config` (KCFI): built
  with GCC it loads but `init` fails. Without `dwarves` (pahole) it fails with "Exec format error".
- `build.sh` refuses a `snd-soc-tas5782m.ko` without the `volume_mode` parameter (the old driver, no hardware
  volume). Rebuild it; `ALLOW_OLD_TAS5782M=1` only if the person asks.
- Install only `snd-soc-tas5782m.ko` in `extra/`, never the `-dbg` module (same aliases).
- lk2nd reads a **single entry** in `extlinux.conf`; the boot partition is ext2 with 1 KiB blocks: do not "fix" it.
- The `append` line ends with `deviceinfo_no_framebuffer=true` (then `cma=128M` with `CAMERA=1`): it saves the
  initramfs's 10 s wait for `/dev/fb0`, keep it. A broken `append` line means no root file system and someone at the
  device: change `extlinux.conf` only by writing a new file and checking it first
  ([image/README.md](image/README.md#upgrading-without-reflashing)), and ask before rebooting.
- `SYSTEM_SECTORS` must equal the `system` partition size after repartitioning, or the image does not fit / boot.
  rickx's layout fixes it at 14280671 on every device.
- `fetch-parts-mirror.sh` pins the kernel package by sha256: the mirror keeps only the current package, so when it
  moves on the script stops (keep its cache). Never swap in another kernel build: our modules need this exact one.
  Its initramfs (postmarketOS 3.12) has booted on one device only: tell the person, and keep the backup at hand.
- A `GENERIC=1` image has no Wi-Fi profile, no ssh key and a locked root: the only way in is the account (user and
  password, or SSH keys) made in the Wi-Fi setup (`docs/wifi-setup.md`). It has been booted and set up on one device only: say so before flashing one as
  someone's only system. `build.sh` refuses it with Wi-Fi, key or password settings filled in.
- The USB-C port has no CC resistors: if EDL does not see the device, suggest a USB-A to USB-C cable.
- Mesa lives in `/usr` as the package `mesa-freedreno`, which provides `libgbm1`, `libegl-mesa0` and `libglx-mesa0`:
  never install Debian's Mesa (`libgl1-mesa-dri`, `mesa-libgallium`, `libgbm1`). apt cannot put it next to
  `mesa-freedreno`, so it offers to **remove** `mesa-freedreno` instead: read the list of removals before answering yes.
  `-dev` packages (`libgbm-dev`, pulled by GStreamer's or WebKit's `-dev`) do this: build elsewhere.
  Our Mesa fixes live in `image/mesa-patches/` (applied by `build-mesa.sh`, each with its reason in the header; bump
  the package revision `MESA_DEBREV` with them). `FD_MESA_DEBUG=sysmem` is only for packages before 26.3.3-2, and
  only in the browser's environment, never system-wide.
- The camera DTB ([driver/s5kc505a](driver/s5kc505a/README.md)) changes what lk2nd boots: keep the old DTB, keep a
  copy of `extlinux.conf`, and ask before rebooting into it (or flashing a `CAMERA=1` image). `kernel.panic` is 0 and
  there is no watchdog, so a hang needs someone at the device. Never put `fdt` next to `fdtdir` (fdtdir wins) and never
  name a DTB that is not in `/boot` (no boot); `build.sh` refuses a camera DTB other than the one in
  `driver/s5kc505a/dtb.sha256`: rebuild it; the sum changes only together with the patch. The DT says `rotation = <180>`
  (the read-out is upside down on the stand); libcamera 0.7 (trixie-backports) turns it with the sensor's flips, which
  change the Bayer order: trixie's 0.4 cannot follow that, do not install it. A raw capture sets the flips first
  (they keep the last program's value). libcamera's default 2560x1600 needs `cma=128M` on the kernel command line
  (`CAMERA=1` adds it; a hand install must add it too): with the default 32 MB CMA ask for 1280x960. Without root:
  groups `video` (with the `dma_heap` udev rule) and `render`.
- q6asm ([driver/q6asm](driver/q6asm/README.md)): never ship 0001 without 0002; the two modules go together; a
  device needs a reboot to load them: ask first.
- Writing lk2nd to `boot` (over EDL or with `dd` from Debian) is a bootloader change: if it does not boot, only EDL
  brings the device back. Take the copy of `boot` first and ask before writing and before rebooting
  ([docs/flashing.md](docs/flashing.md#upgrading-lk2nd)).
- The Wi-Fi setup opens an **open** access point on its own interface, `ap0`, next to the Wi-Fi connection on `wlan0`,
  which stays (measured on one device: an access point on channel 6 with the client on channel 44). Still do not start it
  (`systemctl start thinksmart-setup`) on a device reached over Wi-Fi without the person's "yes": it takes the screen
  if it is free, and joining another network from the page moves the device there. For tests use
  `image/tools/setup-device-test.sh`, which schedules the way back first. `ap0` needs a MAC address other than
  `wlan0`'s ("Name not unique on network" otherwise), and its clients must never be forwarded: keep the
  `thinksmart_setup` table.
- Do not offer Volume Up at power-on (the `recovery` partition) as a way back: tried once with a rescue image there,
  it did not boot. EDL is the tested way back; lk2nd's `fastboot boot` is not tried yet.
- `verify.sh` needs `systemctl`, `udevadm`, `dmsetup` and `nft` on the build machine (`build.sh` installs them); run on
  its own without them it stops and names what is missing.
- Desktop packages must stay in the post-Mesa `DESKTOP_PACKAGES` step, not in the first `PACKAGES` batch: their
  libgbm/EGL dependencies must resolve to `mesa-freedreno`. Do not re-add `nm-connection-editor` casually; its
  `polkit-1-auth-agent` alternative can otherwise make apt choose `ukui-polkit` and pull a large Qt/OpenCV stack.
  Ordinary Wi-Fi is in the GTK settings program, advanced editing is `nmtui`/`nmcli`.
- The empty labwc `XF86_AudioLowerVolume`/`XF86_AudioRaiseVolume`/`XF86_AudioMute` keybind entries are deliberate:
  they clear labwc's built-in `amixer` bindings so the programmable volume keys do not change ALSA softvol.
- More in [docs/known-issues.md](docs/known-issues.md).

## Before committing

- `.github/scripts/check-private.sh`: no private IP or MAC addresses, home host names, tokens or keys (CI runs it too;
  put your own host names, SSIDs and serial numbers in the git-ignored `.private-patterns`).
- `shellcheck -S warning` on the scripts you touched (CI runs it on all of them).
- `python3 -B -m unittest discover -s image/tests` (CI runs it; the QR code test needs `qrencode` and `zbarimg`, the
  drivers' a C compiler).
- A release is built from what is on GitHub, not from a working copy: push first, then `docs/releasing.md`.
- Code, comments and docs in English; new files start with the SPDX header of their neighbours.
- After a change to `thinksmart-setup` or the firewall, also `test_setup_system.py` for real: it makes users and loads
  the firewall, so it runs in a container that is thrown away (the command is in `.github/workflows/ci.yml`).

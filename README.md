# 🖥️ ThinkSmart View Debian

Give a **Lenovo ThinkSmart View** (CD-18781Y, the 8" Teams/Zoom desk display) a second life with a **light Debian 13**:
screen, touch, GPU, speaker, microphones, Wi-Fi, sensors and hardware video decoder all work. No Android:
a clean Linux base for what you want to build on it, a voice assistant, a smart-home panel, a clock, a kiosk — with an
optional touch desktop (`DESKTOP=1`) and offline voice services (wake word, TTS) on top. Its
sister for the Amazon Echo Show 5 is [echo-show-debian](https://github.com/m0s4ik/echo-show-debian).

**One line installs it, your phone sets it up, and it starts in 9 seconds.**

<p align="center"><img src="docs/images/thinksmart-view.png" width="720" alt="A ThinkSmart View in landscape showing fastfetch: Debian GNU/Linux 13 (trixie) aarch64, kernel 7.1.3-msm8953, GPU freedreno FD506"></p>
<p align="center"><sub>The ThinkSmart View running this system: the real <code>fastfetch</code> output (v0.1, no application
running). This project is not affiliated with or endorsed by Lenovo; ThinkSmart is a trademark of its owner.</sub></p>

[<img src="https://img.shields.io/github/v/release/m0s4ik/thinksmart-view-debian?include_prereleases&logo=github&label=Release">](https://github.com/m0s4ik/thinksmart-view-debian/releases)
[<img src="https://github.com/m0s4ik/thinksmart-view-debian/actions/workflows/ci.yml/badge.svg">](https://github.com/m0s4ik/thinksmart-view-debian/actions/workflows/ci.yml)
[<img src="https://img.shields.io/badge/Debian-13%20trixie-A81D33?logo=debian&logoColor=white">](https://www.debian.org)
[<img src="https://img.shields.io/badge/kernel-postmarketOS%207.1.3-009900?logo=linux&logoColor=white">](docs/kernel.md)
[<img src="https://img.shields.io/badge/arch-arm64-informational">](docs/hardware.md)
[<img src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue">](LICENSE)
[<img src="https://img.shields.io/badge/Buy%20me%20a%20coffee-m0s4ik-FFDD00?logo=buymeacoffee&logoColor=black">](https://buymeacoffee.com/m0s4ik)

<a href="#installation">Install it 🚀</a> | <a href="#what-works">What works</a> | <a href="#built-on-it">Built on it</a> |
<a href="#documentation">Documentation</a> | <a href="docs/known-issues.md">Known issues</a>

**⭐ If you have one of these devices gathering dust, give it a second life, and star the repo if it helps!**

If this project saved you some time, you can also
[buy me a coffee ☕](https://buymeacoffee.com/m0s4ik): it keeps the next one coming.

## What's new in v0.6

- ⏱️ **It starts in 9 seconds instead of 14**: lighter firmware and audio start-up, and the current lk2nd, which gives the
  kernel its random seed at once.
- 📱 **Set up from your phone**: the device opens its own network and shows a QR code; a page asks for your Wi-Fi and a
  login, and offers Alfred, our voice assistant for Home Assistant, already ticked: untick it for the system alone. No
  file to edit. It opens again by itself when your network stays away for ten minutes.
- 📟 **A screen that says how to reach it**: while no application uses it, the network, the address and the `ssh` line.
- 🪄 **One line installs it**: a script downloads a ready-made image, copies the whole device to your computer and writes
  it. Nothing to build.

Everything else, with the fixes: the [release notes](https://github.com/m0s4ik/thinksmart-view-debian/releases). Already
running v0.5? [Upgrade without reflashing](image/README.md#from-v05-to-v06).

## Installation

> [!WARNING]
> Installing rewrites the eMMC. The script first makes a **full backup** on your computer, the only way back to the
> Lenovo firmware: keep it.

You need a ThinkSmart View CD-18781Y with its power supply, a **USB-A to USB-C cable**, and a computer with Linux or
macOS, Python 3.10 or later and about 11 GB free. One line does the rest:

```bash
curl -fsSL https://raw.githubusercontent.com/m0s4ik/thinksmart-view-debian/main/image/tools/install.sh | sh
```

1. **Download**: a ready-made image with nobody's data inside, checked against the release's checksums.
2. **Connect**: it shows which buttons to hold, and waits for the device.
3. **Backup**: the whole eMMC, on your computer.
4. **Install**: it asks before writing, and reads back what it has written.
5. **Set up from your phone**: the device opens its own Wi-Fi network and shows a QR code; there you choose the Wi-Fi and
   a login. The box of **[home-companion](https://github.com/m0s4ik/home-companion)**, that is Alfred, starts ticked:
   untick it for the system alone. It is the latest stable release; under "advanced" you can ask for a release candidate,
   a version still being tested ([docs/wifi-setup.md](docs/wifi-setup.md)). Until home-companion 0.6.0 is out, what is
   new in Alfred is only there.

To see it first, put `--demo` at the end of the line (a made-up device: no cable, nothing touched) or `--dry-run`
(your device, nothing written). `--restore thinksmart-backup` puts back what was there. The line takes the latest
release; `--release v0.6` stays with this one. Everything it does, and every step by hand:
[docs/flashing.md](docs/flashing.md#in-one-command).

> [!NOTE]
> The script was run on one real device, on 25 December 2026, with v0.6-rc2, from Lenovo's Android: the backup took 7
> minutes, the writing about 5, and the first start 9.4 s; the setup from a phone and the application went through.
> What came after rc2 (the box already ticked, the release candidates under "advanced", what the installer of an
> application is doing, who is on the setup network) is tested without a device, and so are `--restore` and an install
> over an earlier one. The Himax panel variant is the one we have; two units with the FT8201 panel are reported working.

<p align="center"><img src="docs/images/thinksmart-view-status.png" width="720" alt="A ThinkSmart View with no application running: the network, the address, who can log in and the ssh commands"></p>
<p align="center"><sub>What the screen shows while no application uses it: the network, the address and how to log in.</sub></p>

The setup, as the screen shows it from the first start to the end:

<table>
<tr>
<td><img src="docs/images/setup-waiting.png" alt="The screen at the first start: join the Wi-Fi of the setup or scan the QR code, open the page, enter the code"></td>
<td><img src="docs/images/setup-wifi.png" alt="The page was opened: the list of what is left, the Wi-Fi first"></td>
</tr>
<tr>
<td><img src="docs/images/setup-finish-installing.png" alt="Network, login, name and time zone are done; the application is being installed, with what its installer is doing"></td>
<td><img src="docs/images/setup-ready.png" alt="Ready: how to log in with ssh"></td>
</tr>
</table>

<sub>These are not photographs: the text, its place and its colours come from the system's own program, with made-up data
(<code>thinksmart-setup render</code>), drawn at the size of the panel with the letters the device uses. The picture of
the device is generated.</sub>

## Why this one

Built to be **as light as possible**, so that the 2 GB of RAM and the eight small Cortex-A53 cores are left to your
application:

| | |
|---|---|
| 🪶 **~190 MB of RAM** | used by the whole system, kernel included, with no application running: ~1.7 GB left for yours |
| ⏱️ **~9 s boot** | 4 s kernel and initramfs, 5 s userspace (`systemd-analyze`; it was 24 s in v0.3) |
| ⚙️ **A handful of services** | systemd, journald, udev, NetworkManager, wpa_supplicant, ssh, timesyncd, nftables, avahi (mDNS), plus the audio and light sensor setup and the status on the screen; `DESKTOP=1` adds a small labwc/GTK touch desktop |
| 🎮 **GPU without the weight** | Mesa built for this GPU only and without LLVM: ~22 MB instead of the ~170 MB of Debian's Mesa |
| 📦 **Only what you need** | the ready-made image holds the web engine, the AirPlay runtime and the camera, for the applications that want them (370 MB to download); your own build without them has ~220 packages and takes ~470 MB |
| 🧱 **Plain Debian** | apt and Debian's security updates, systemd, nothing custom to learn; the whole image comes from one script you can read |

<sub>RAM: our device with v0.1, no application running (the picture above). Boot: the same device with v0.6 in development,
9.0-9.9 s over four boots ([docs/boot.md](docs/boot.md)). Packages and disk of the build without layers: v0.3-rc3.</sub>

## What works

| | |
|---|---|
| 🖥️ **Display** | 800×1280 Himax or FT8201 panel, framebuffer `/dev/fb0`, backlight 0-4095 |
| ✋ **Touch** | Himax touchscreen, or FT8201 multi-touch (evdev) |
| 🖐️ **Touch desktop (optional)** | labwc with a mobile GTK shell, on-screen keyboard, settings app and file manager (`DESKTOP=1`, the default in `config.env.example`; `DESKTOP=0` is headless) — [docs/desktop.md](docs/desktop.md) |
| 🗣️ **Voice (optional)** | offline wake words and speaker ID, NeuTTS speech, WebRTC echo cancellation (`VOICE_*` in `config.env`) — [docs/tts-usage.md](docs/tts-usage.md) |
| 🎮 **GPU** | Adreno 506 with a reduced Mesa 26.3 (freedreno, OpenGL ES 3.1, EGL/GBM, Wayland platform, no LLVM): 60 fps with vsync |
| 🎞️ **Video decoder** | Venus hardware decoder (H.264, HEVC, VP8, VP9, MPEG-2/4) through V4L2, with a rebuilt `venus-core` module: 1080p30 H.264 with ~5% of one core |
| 🌐 **Web (optional)** | WPE WebKit 2.54 on the GPU with its sandbox, for an application that shows web pages (`WEB=1`) |
| 📡 **AirPlay runtime (optional)** | GStreamer plugins and libraries for an AirPlay receiver built on UxPlay, shipped by the application (`AIRPLAY=1`) |
| 📷 **Front camera (optional)** | Samsung S5KC505A with jethac's driver (plus flip controls) and a patched DTB: raw RAW10 frames up to 2608×1960 through V4L2, libcamera 0.8 with auto exposure and the GPU debayering, upright, ~14 fps at 2560×1600 (`CAMERA=1`, or [by hand](driver/s5kc505a/README.md#installing)) |
| 🔊 **Speaker** | TAS5782M amplifier with the out-of-tree driver, hardware volume (`Speaker Amp Master`), 16-bit playback |
| 🎙️ **Microphones** | two digital microphones, for wake word and speech recognition |
| 📶 **Wi-Fi** | QCA9379 (ath10k) with NetworkManager, set up from a phone ([docs/wifi-setup.md](docs/wifi-setup.md)), the desktop or the USB setup server, or from the build config |
| 🧭 **Sensors and keys** | BMA253 accelerometer (rotation), VCNL4200 ambient light and proximity, Vol+ / Vol− keys, camera shutter switch |
| 📟 **Status on the screen** | while no application uses it: network, address and `ssh` line, turned as the device stands ([docs/wifi-setup.md](docs/wifi-setup.md#when-nothing-else-is-on-the-screen)) |
| 🔒 **Access** | the login you choose in the setup (password or ssh keys, root stays locked), nftables firewall open only to your LAN; a USB setup server (Settings → USB) is another way in on `DESKTOP=1` images |
| 🌙 **Suspend** | `systemctl suspend`: under 0.5 W, Vol+ / Vol− or an RTC alarm wake it |
| 🚀 **Headless boot** | ready in ~9 s; a file system damaged by a power cut is repaired, no keyboard needed |
| 🖼️ **Boot picture** | a neutral one in place of the Lenovo logo, or [yours](docs/splash.md) |
| 🧩 **Your app on top** | a [tick box in the setup](docs/wifi-setup.md#applications) installs it from its GitHub release, or a hook adds it to your own image |

Not yet: camera tuning. `poweroff` does not stay off with the power supply plugged in (use suspend, or `systemctl
halt` before unplugging). See [known issues](docs/known-issues.md).

## Built on it

The system is a base: the application is yours. Projects that run on it:

- **[home-companion](https://github.com/m0s4ik/home-companion)** (ours, the one the setup offers): a lightweight voice
  companion for Home Assistant with **Alfred**, an elderly butler, on the screen: a wake word heard on the device, local
  timers and alarms, AirPlay music and screen mirroring, the Home Assistant dashboard one tap away; the thinking is done
  by the AI you already set up in Home Assistant. It is what the optional layers are for: `WEB=1` for the dashboard,
  `AIRPLAY=1` and the video decoder for AirPlay, the freedreno fixes for the web engine on the GPU.

<p align="center"><img src="https://raw.githubusercontent.com/m0s4ik/home-companion/main/docs/images/device-home.png" width="560" alt="A ThinkSmart View running home-companion: Alfred's home screen with the clock, the weather, a reminder, a timer and AirPlay music, and the HA, Talk and More buttons"></p>

- **[Thinksmart-Home](https://github.com/rabfulton/Thinksmart-Home)** (by rabfulton): a native Qt Quick dashboard with
  a voice assistant, radio, weather, music (Jellyfin, Navidrome), films, news and chess, in landscape and portrait;
  you choose the modules.

**Built something on this system?** Add it with a pull request: one line in this list, in the same form (name and
link, then one sentence on what it does), at the end. It should be public and run on this image (say which options, if
any: `WEB=1`, `AIRPLAY=1`, `CAMERA=1`). No repository yet? Open an issue with a few screenshots.

## Build your own image

For other settings or your own application inside, or with your Wi-Fi and ssh keys already there. On Debian or Ubuntu
(or a VM) with root and about 20 GB free, after putting the parts in `image/parts/`:

```bash
git clone https://github.com/m0s4ik/thinksmart-view-debian.git
cd thinksmart-view-debian
cp image/config.env.example image/config.env && chmod 600 image/config.env   # Wi-Fi, ssh key, time zone, firewall
sudo ./image/build.sh image/config.env                                         # ~10 min, ends with VERIFY OK
```

Every step, from the parts to the flashing: the **[installation guide 📚](docs/install.md)**.

## Documentation

| | |
|---|---|
| [Flashing over EDL](docs/flashing.md) | the installation script; by hand: backup, lk2nd, repartitioning, writing the image, going back |
| [Build and install your own image](docs/install.md) | from a sealed device to Debian over ssh, step by step |
| [Setup from a phone](docs/wifi-setup.md) | Wi-Fi, login and applications at the first start, release candidates, what the screen shows |
| [Touch desktop](docs/desktop.md) | the optional labwc/GTK desktop (`DESKTOP=1`): mobile shell, keyboard, settings |
| [Voice services](docs/tts-usage.md) | offline wake word, speaker ID and NeuTTS speech (`VOICE_*` in `config.env`) |
| [Kernel and device files](docs/kernel.md) | where kernel, initramfs, firmware and UCM come from, with or without a device |
| [Making a release](docs/releasing.md) | what GitHub builds and tries, what stays by hand |
| [Licences of a built image](docs/redistribution.md) | each component's licence, where its source is, and the firmware without a licence statement (not legal advice) |
| [Boot](docs/boot.md) | image layout, system services, the headless-boot fixes |
| [Boot picture](docs/splash.md) | replacing the logo the bootloader shows, with your own or a neutral one |
| [Hardware](docs/hardware.md) | panel, audio, Wi-Fi, sensors, keys, camera |
| [Known issues](docs/known-issues.md) | what does not work (yet) |
| [`image/`](image/README.md) | the build script, its options (web layer, AirPlay runtime, front camera), customization hook and upgrades in place |
| [`driver/`](driver/) | the speaker driver ([tas5782m](driver/tas5782m/README.md)), the light sensor ([vcnl4000](driver/vcnl4000/README.md)), video decoder ([venus](driver/venus/README.md)), audio stream ([q6asm](driver/q6asm/README.md)) and front camera ([s5kc505a](driver/s5kc505a/README.md)) modules, the experimental [thinksmart-poweroff](driver/thinksmart-poweroff/README.md) |

## Roadmap

What is still to do; what is done is in the [release notes](https://github.com/m0s4ik/thinksmart-view-debian/releases).

- [ ] `poweroff` that stays off with the supply plugged in
- [ ] Camera sensor tuning (the colours are acceptable without)
- [ ] An even faster boot: what is left is in the initramfs (`check_keys`, the mapping of the sub-partitions)
- [ ] Our freedreno fixes proposed to Mesa, so that nobody has to carry them

Missing something? [Open an issue](https://github.com/m0s4ik/thinksmart-view-debian/issues).

## Credits

This project stands on the work of others:

- **[rickx/ubuntu-thinksmart](https://github.com/rickx/ubuntu-thinksmart)**: the TAS5782M driver, lk2nd and bootstrap
  images, the repartitioning script, and the research that made Linux on this device practical.
- **[jethac/lenovo-thinksmart-view](https://github.com/jethac/lenovo-thinksmart-view)**: mainline work on the device,
  panel drivers and the camera (S5KC505A) analysis, driver and device tree (the driver used here with flip controls
  added, the device tree rewritten for 7.1.3).
- **[Felix Kaechele (FelixKa)](https://github.com/kaechele)**: the device's support in the kernel this image runs
  ([msm8953-mainline/linux](https://github.com/msm8953-mainline/linux)): the ThinkSmart View device tree, the
  FocalTech FT8201 touchscreen (`edt-ft5x06`) and the QCA9379 SDIO Wi-Fi (`ath10k`); the device's postmarketOS port
  and lk2nd builds ([his images](https://felix.kaechele.ca/projects/thinksmart/)), and the community work in the
  [Home Assistant forum thread](https://community.home-assistant.io/t/lenovo-thinksmart-view-rom-os-development/676324).
- **[msm8953-mainline](https://github.com/msm8953-mainline)**: the kernel.
- **[postmarketOS](https://postmarketos.org)**: kernel package, initramfs, firmware packaging, msm-firmware-loader,
  UCM profiles.
- **[lk2nd](https://github.com/msm8916-mainline/lk2nd)** and **[bkerler/edl](https://github.com/bkerler/edl)**.

## License

Copyright (C) 2026 Andrea Mattera.

- **GPL-3.0-or-later** for everything written for this project (`image/`, `docs/`): see [LICENSE](LICENSE). Source
  files carry an `SPDX-License-Identifier: GPL-3.0-or-later` header.
- **GPL-2.0-only** for the kernel code in [`driver/`](driver/): the TAS5782M driver, a modified copy of rickx's
  driver (changes listed in [driver/tas5782m/README.md](driver/tas5782m/README.md#changes-2026-12-25)), its
  `install-module.sh` and the program that tests it (`image/tests/tas5782m-bench.c`); `thinksmart-poweroff`; the build
  files and `hfi_parser.patch` of the venus and vcnl4000 modules, the build files, patches and `install-module.sh` of
  the q6asm modules (they build the kernel's own sources). Like any Linux kernel module they stay under the kernel's
  license (GPL-2.0-only is not compatible with GPL-3.0). See [driver/tas5782m/LICENSE](driver/tas5782m/LICENSE).
- **BSD-3-Clause** for [`driver/s5kc505a/cd-18781y-front-camera.patch`](driver/s5kc505a/cd-18781y-front-camera.patch),
  the front camera's device tree change: the licence of the kernel's device tree file it applies to.
- [`kernel/config-7.1.3-msm8953`](kernel/config-7.1.3-msm8953) is the kernel configuration of the postmarketOS
  package `linux-postmarketos-qcom-msm8953` (GPL-2.0).
- `image/rootfs/usr/local/sbin/msm-firmware-loader.sh` is based on postmarketOS's msm-firmware-loader and stays under
  its MIT license (rewritten in v0.6 to start fewer processes, same result).
- `image/splash/debian.png` and the `debian.splash` made from it show the Debian Open Use Logo, Copyright 1999
  Software in the Public Interest, Inc.: LGPL-3.0-or-later or CC BY-SA 3.0, at your option.
- **Built images** also contain third-party components under their own licenses: Debian packages, Mesa (MIT and
  others), the postmarketOS kernel, initramfs, firmware and UCM profiles. An image **you** build with your settings
  holds your secrets (Wi-Fi password, ssh host keys): never pass it on. The generic image attached to a release holds
  none; some of its firmware files belong to Qualcomm and Lenovo and carry no licence statement. What each component
  allows, and where the source of the free parts is: [docs/redistribution.md](docs/redistribution.md).

This project is not affiliated with or endorsed by Lenovo. Lenovo and ThinkSmart are trademarks of their owner.

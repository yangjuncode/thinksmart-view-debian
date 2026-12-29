# Kernel, initramfs, firmware: the device files

The image uses the **postmarketOS kernel package `linux-postmarketos-qcom-msm8953` 7.1.3** (built from
[msm8953-mainline/linux](https://github.com/msm8953-mainline/linux), tag `v7.1.3-r0`), its **initramfs**, the
firmware and the UCM profile of postmarketOS, unchanged. The kernel is **frozen**: Debian packages never touch
`/boot` or `/usr/lib/modules/7.1.3-msm8953`.

None of these binaries are in this repository. `image/build.sh` expects them in `image/parts/`; the first four come
from a device ([below](#getting-them-what-we-did)) or from the package mirror without one
([Without a device](#without-a-device)):

| File | Content |
|---|---|
| `boot.tar` | `/boot` of the device: `vmlinuz`, `initramfs`, `config`, `System.map`, flat DTBs (`apq8053-lenovo-cd-18781y.dtb`, the one lk2nd reads, and the other msm8953 ones) and `dtbs/qcom/…` |
| `modules-7.1.3-msm8953.tar` | `/usr/lib/modules/7.1.3-msm8953` |
| `firmware.tar` | `/lib/firmware` (ath10k QCA9379, Adreno a530/a506 zap, TAS5782M DSP, `regulatory.db`, …) |
| `ucm.tar` | UCM profile of the ThinkSmart: `conf.d/cd-18781y`, `Lenovo/cd-18781y`, `codecs/msm8953-wcd` |
| `snd-soc-tas5782m.ko` | the speaker driver built for this kernel ([driver/tas5782m/README.md](../driver/tas5782m/README.md)) |
| `vcnl4000.ko` | optional: the light sensor driver built for this kernel ([driver/vcnl4000/README.md](../driver/vcnl4000/README.md)) |
| `venus-core.ko` | optional: the video decoder core rebuilt with the mainline HFI parser ([driver/venus/README.md](../driver/venus/README.md)); replaces the kernel package's one |
| `q6asm.ko`, `q6asm-dai.ko` | optional: the audio stream modules rebuilt with patches so that playback/capture streams restart cleanly and dmix works ([driver/q6asm/README.md](../driver/q6asm/README.md)); both together, they replace the kernel package's ones |
| `snd-soc-msm8916-digital.ko`, `apq8053-lenovo-cd-18781y-dmic.dtb` | optional, together: the digital microphone codec and baseline DTB with the configurable 2.4 MHz DMIC clock ([driver/msm8916-wcd-digital/README.md](../driver/msm8916-wcd-digital/README.md)); they replace the kernel package's codec module and baseline DTB |
| `s5kc505a.ko`, `apq8053-lenovo-cd-18781y-camera.dtb` | optional, only for the front camera (`CAMERA=1`): the sensor driver and the patched DTB ([driver/s5kc505a/README.md](../driver/s5kc505a/README.md)); CI builds both |
| `mesa-freedreno_<version>_arm64.deb` | reduced Mesa for the GPU (freedreno only, EGL, GBM, OpenGL ES, Wayland platform, no LLVM, ~22 MB installed), built by `image/build-mesa.sh` (see [Mesa](#mesa) below) |
| `libwpewebkit-2.0-1_*~bpo13+1_arm64.deb` (+ `-dev`, `wpewebkit-webdriver`) | optional, only for the web layer (`WEB=1`): WPE WebKit 2.54 backported from Debian forky to Debian 13 (Debian 13's 2.48 cannot use the GPU with Mesa 26), built by `image/build-wpe.sh` on a fast arm64 machine with Docker. The image installs only `libwpewebkit-2.0-1` |

The kernel package's DTB is used as it is unless the optional DMIC clock fix is present. The DTS of
msm8953-mainline `v7.1.3-r0` rebuilds the original byte for byte (`make … qcom/apq8053-lenovo-cd-18781y.dtb` with
the `.config` above), which is how the optional DTBs are made: first with
[driver/msm8916-wcd-digital](../driver/msm8916-wcd-digital/README.md)'s `qcom,dmic-sample-rate` patch, then with
[driver/s5kc505a](../driver/s5kc505a/README.md)'s camera patch on top. Their sha256 are pinned in
`driver/msm8916-wcd-digital/dtb.sha256` and `driver/s5kc505a/dtb.sha256`: CI rebuilds and checks them, and
`image/build.sh` installs only pinned files.

## Getting them (what we did)

1. Flash lk2nd and rickx's postmarketOS bootstrap ([flashing.md](flashing.md), step 2). The bootstrap of
   2026-05-22 ships kernel 6.12.
2. Get it on the network. The bootstrap has no Wi-Fi profile and no keyboard; we added one offline by loop-mounting
   the image on a Linux machine (`losetup -P`) and writing, inside the root partition:
   - a NetworkManager keyfile in `/etc/NetworkManager/system-connections/` (mode 0600);
   - a non-empty `/etc/machine-id` (it is empty in the image: dbus and NetworkManager do not start without it);
   - your public key in `~/.ssh/authorized_keys` of the default user (`pmos` on the bootstrap of 2026-05-22).

   The commands are in [install.md](install.md), step 3. Do this before flashing the bootstrap.
3. On the device, upgrade the kernel package: `doas apk upgrade linux-postmarketos-qcom-msm8953` (6.12 → 7.1.3).
   The bootstrap still has `/lib` separate from `/usr/lib`, so the new modules land in `/usr/lib/modules` and `depmod`
   fails: `doas ln -s /usr/lib/modules/7.1.3-msm8953 /lib/modules/7.1.3-msm8953 && doas depmod -a 7.1.3-msm8953`.
   lk2nd only handles **one** entry in `extlinux.conf` (it ignores `default`; the last entry's lines overwrite the
   first), so keep a copy of the old file to go back.
4. Reboot; screen, touch and Wi-Fi work on 7.1.3 with the Himax panel (and on two units with the FT8201 panel).
5. From the build machine: `./image/fetch-parts.sh user@device` copies the four tar files to `image/parts/`.
6. Build `snd-soc-tas5782m.ko` (and, optionally, `vcnl4000.ko` for the light sensor, `venus-core.ko` for the
   video decoder, `q6asm.ko` + `q6asm-dai.ko` for the audio stream fixes, and the DMIC codec/DTB pair) and copy
   them to `image/parts/`.
7. Build the reduced Mesa: `./image/build-mesa.sh` (cross-compiles in ~10 minutes; dependencies at the top of the
   script). It writes `image/parts/mesa-freedreno_<version>_arm64.deb`.

The parts do not change between builds: you need the bootstrap only once.

## Without a device

`image/fetch-parts-mirror.sh` makes the same four files from public packages, with no device and no postmarketOS
bootstrap (root, for a chroot; through qemu-user-static on an x86_64 machine, natively on arm64):

```bash
sudo ./image/fetch-parts-mirror.sh            # -> image/parts/boot.tar, modules-…, firmware.tar, ucm.tar, parts-mirror.txt
```

| Part | From | Same as the tested device? |
|---|---|---|
| kernel, `config`, `System.map`, DTBs, modules | `linux-postmarketos-qcom-msm8953-7.1.3-r2.apk` of the postmarketOS mirror (now `mirror.nura.eco`, branch `main`, i.e. edge), sha256 pinned | **yes**, byte for byte: `vmlinuz`, `config`, `System.map`, all 405 DTBs and all 816 modules. The device's package was this very build (built 2026-09-05; the source tag is `v7.1.3-r0`). Only the `modules.*` index files differ: `build.sh` runs `depmod` anyway |
| flat DTBs next to the kernel | copies of `dtbs/qcom/{apq8053,msm8953,sdm450,sdm632}-*.dtb` (`deviceinfo_dtb` of `device-qcom-msm8953`) | yes, the same 23 files |
| firmware | `firmware-qcom-msm8953-5-r0` and `firmware-qcom-adreno-a530-20260110-r1` (postmarketOS), `wireless-regdb-2024.07.04-r0` (Alpine 3.21), sha256 pinned | yes for all 47 files of the device; version 5 adds 5 files for two other phones (`flipkart/rimob`, `xiaomi/oxygen`), unused here |
| UCM | `soc-qcom-msm8953-ucm-22-r0`, the three directories `fetch-parts.sh` takes | yes, all 14 files |
| initramfs | **generated**: `mkinitfs` in a small Alpine arm64 root made with `apk.static` (`postmarketos-initramfs`, `postmarketos-mkinitfs`, `device-qcom-msm8953`, the pinned kernel), as the device does after `apk upgrade`, plus one script of ours ([below](#how-the-postmarketos-initramfs-boots-debian)) | **no**: postmarketOS initramfs **3.12.x** instead of the tested **3.7.2** |

What to keep in mind:

- **The initramfs is little tested.** postmarketOS has moved on since our device made its initramfs: 3.12 parses the
  kernel command line itself, opens the sub-partitions with a loop device instead of kpartx and checks
  `/usr/lib/os-release` of the root. What this image depends on is still there
  (`pmos_boot_uuid`/`pmos_root_uuid`, the root grown and checked, `deviceinfo_no_framebuffer`, `switch_root` to
  systemd), and one generic image with it has booted on one device (v0.6 in development, 10-11 s; 9.4 s
  at the first start of v0.6-rc2, with lk2nd 23.1). The old 3.7.2 initramfs is not on
  any mirror and no published image carries it. `/etc/thinksmart-version` names the initramfs version of every image.
- **Only today's packages.** The mirror keeps the current package of each branch only (7.1.3-r0 and -r1 are gone).
  When the kernel package is updated there, the download stops matching the pinned sum and the script stops: the
  modules built by CI (vermagic `7.1.3-msm8953`, KCFI) need exactly this kernel build. Keep the cache directory
  (`MIRROR_CACHE`, default `/var/tmp/thinksmart-parts-mirror/cache`) if you will rebuild later; a cached file is used
  when its sum matches. The `7.1.3-r2` of the stable branch `v26.12` is **another build** (different `vmlinuz`): the
  script takes `main`'s.
- **A newer kernel** would need, rebuilt against its source and `.config`: `snd-soc-tas5782m`, `vcnl4000`,
  `venus-core`, `q6asm` + `q6asm-dai`, `s5kc505a` and the camera DTB (with new pins in `driver/s5kc505a/dtb.sha256`),
  `kernel/config-*`, `KVER` in `build.sh`, `verify.sh`, `fetch-parts*.sh` and CI, and a test on a device.
- Trust: package and key checksums are pinned in the script; `apk.static` is checked against Alpine's signature, and the
  packages of the initramfs root against the signed indexes of postmarketOS and Alpine. Those packages are whatever
  the branches carry that day, so two runs can give different initramfs files (`parts-mirror.txt` names the main versions,
  `parts-mirror-packages.txt` every package). The script stops when a package it needs is missing or `apk` reports
  an error other than the one it expects; `build.sh` checks the four parts against `parts.sha256`.
- Published postmarketOS/Nura images for `qcom-msm8953` (`images.nura.eco/bpo/`) carry the same generic
  initramfs (3.12.x), with a UI on top and a lifetime of weeks; taking one apart gains nothing over generating it.

## Mesa

Debian's Mesa pulls LLVM (~450 MB on disk) and drivers for every GPU. `image/build-mesa.sh` builds **Mesa
26.3.3** with only the freedreno Gallium driver, EGL, GBM and OpenGL ES, without LLVM, X11, Vulkan or video
acceleration, and packs it as `mesa-freedreno_26.3.3-3_arm64.deb`. The tarball's sha256 is pinned in the script
(checked against the release signature). The v0.3 release candidates shipped 26.3.0-rc3, v0.3 and v0.4 26.3.0-1, v0.5 26.3.0-2 (the first with our patch).

- **Our patches** in `image/mesa-patches/`, applied in order on top of the release: 0001 counts the depth/stencil
  MSAA samples once when sizing GMEM tiles (from v0.5, 26.3.0-2), 0002 draws straight to memory when not even the
  smallest tile fits (from v0.6, 26.3.3-2). They end the endless loop of
  [known-issues.md](known-issues.md#gpu-and-web-layer).

- **OpenGL ES 1 configs are enabled** (package revision 26.3.2-2, carried into 26.3.3-3) even though applications use
  ES2/ES3 or desktop OpenGL: GTK 4.18 calls `eglChooseConfig()` without `EGL_RENDERABLE_TYPE`, and EGL then defaults
  to ES1. Without ES1 configs GTK reports "No EGL configuration available" and disables GL. Newer GTK passes the
  renderable type explicitly; ES1 is enabled here for compatibility with Debian 13's GTK, not because the compositor
  uses ES1.

- **Wayland platform, always on**: WPE WebKit 2.54 (web layer) creates its EGL displays and buffers through it, also
  when drawing off screen. Cost: `libwayland-client0`, ~90 KB.
- **Under `/usr`**, built for `/usr/lib/aarch64-linux-gnu`: WebKit's bubblewrap sandbox does not expose `/opt`, and
  libgbm looks for its backend (`gbm/dri_gbm.so`) at the path it was built for. Earlier images had Mesa in
  `/opt/mesa-freedreno` with an `ld.so.conf.d` entry; that is gone.
- **libglvnd, as in Debian**: Debian's `libegl1`, `libgles1`, `libgles2` and `libgl1` are libglvnd dispatchers,
  and other packages link against them (GStreamer's GL library, needed by WPE, links `libGL.so.1` and `libEGL.so.1`).
  Our Mesa is built with `-Dglvnd=enabled` and is the vendor behind them (`libEGL_mesa.so.0`,
  `/usr/share/glvnd/egl_vendor.d/50_mesa.json`). The dispatchers cost ~1 MB (`libgles1` alone is ~226 KB); the
  alternative, a non-glvnd `libEGL.so.1` posing as `libegl1`, would still need libglvnd's `libGL.so.1` for GStreamer,
  and mixing the two dispatch schemes in one process is fragile.
- **The package replaces Debian's Mesa**: `mesa-freedreno` provides `libgbm1` (with its own version, so WPE's
  `libgbm1 (>= 21.3)` is satisfied), `libegl-mesa0` and `libglx-mesa0` (there is no GLX: no X server on the device),
  and conflicts with `mesa-libgallium` and `libgl1-mesa-dri`. apt therefore never installs Debian's Mesa or LLVM next
  to it. A package that really needs them (for example `libgbm-dev`, which wants Debian's exact `libgbm1`) makes apt
  propose removing `mesa-freedreno` instead: see [known-issues.md](known-issues.md#gpu-and-web-layer).
- Mesa 26 bundles wayland-protocols 1.49, whose XML Debian 13's `wayland-scanner` (1.23) rejects in `--strict` mode:
  with a scanner older than 1.24 the script runs it through a small wrapper without `--strict` (found by meson
  through `PKG_CONFIG_PATH_FOR_BUILD`). The options `gallium-vdpau` and `gallium-xa` no longer exist in Mesa 26.
- freedreno has a GMEM tiling bug that browsers hit: see [known-issues.md](known-issues.md#gpu-and-web-layer).

## How the postmarketOS initramfs boots Debian

The initramfs, whether 3.12 (`fetch-parts-mirror.sh`, the generic images) or 3.7.2 (`fetch-parts.sh`, from a device
with the 7.1.3 package):

- opens the partition with two sub-partitions and finds boot and root by `pmos_boot_uuid` / `pmos_root_uuid` from the
  kernel command line (`build.sh` writes the same UUIDs in `extlinux.conf` and in the file systems; there is no
  fallback);
- runs `e2fsck -p`, grows p2 and the root file system if the partition is larger, mounts root, requires only an
  `os-release` file (on Debian `/etc/os-release` is a symlink to `/usr/lib/os-release`, which is fine) and
  `switch_root`s to `/sbin/init` (systemd);
- **stops when `e2fsck -p` finds damage that it does not dare to repair by itself**: it waits for Volume Up for ever,
  with nothing on the screen ([known-issues.md](known-issues.md#boot));
- waits up to 10 s for `/dev/fb0`, which never comes (the panel driver is not in the initramfs), unless
  `deviceinfo_no_framebuffer=true` is on the kernel command line: the image puts it there since v0.4
  ([boot.md](boot.md#kernel-command-line)).

Where the two differ:

| | 3.12 | 3.7.2 |
|---|---|---|
| The sub-partitions | `losetup -P`: `/boot` is `/dev/loop0p1`, the root `/dev/loop0p2` | `kpartx -afs`: `/dev/dm-0` and `/dev/dm-1` |
| `/run` | goes to Debian | stays behind: Debian starts without the initramfs udev database, which is why the image needs `54-dm-initramfs.rules` ([boot.md](boot.md)) |
| Kernel modules | `evdev` (the keys), panels and touchscreens of other phones | none (ext4, dm and mmc are built in): it never sees a key |
| A damaged root file system | repaired by our script | stops the boot, and no key helps |

Our script is [`image/initramfs/10-thinksmart-fsck.sh`](../image/initramfs/10-thinksmart-fsck.sh), which
`fetch-parts-mirror.sh` gives to `mkinitfs` as a hook (`/hooks-extra`). It runs before the check above: when
`e2fsck -p` leaves errors, it runs `e2fsck -fy`, writes a line for `journalctl -t thinksmart` and lets the boot go on.
In any other case it changes nothing. It cannot be added to 3.7.2, which `fetch-parts.sh` copies as the device made it.
Tried with the whole image in a virtual machine, not on a device.

The kernel has everything systemd needs (cgroups, `FHANDLE`, `DEVTMPFS`, `AUTOFS`, seccomp, BPF).

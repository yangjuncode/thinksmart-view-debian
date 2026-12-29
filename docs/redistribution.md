# Licences of a built image

What a built image contains besides Debian, under which terms each part is passed on, and where the source of the
free parts is.

**Since v0.6 a [generic image](../image/README.md#generic-image) is attached to each release**: it holds no Wi-Fi
profile, key, password or host key. An image built with someone's `config.env` holds their secrets and is never to be
passed on. The published image contains, unmodified, a few firmware files of the device that come with **no licence
statement** (the table below): they are there only so that the hardware they were shipped with keeps working, as in
postmarketOS's packages for this device, and are removed if whoever holds the rights asks
([open an issue](https://github.com/m0s4ik/thinksmart-view-debian/issues)). The image carries a shorter version of this
page, `/usr/share/doc/thinksmart/THIRD-PARTY.md`, with the licence texts next to it
([below](#what-goes-with-a-published-image)).

**This is not legal advice.** It is a careful reading of the licence statements that come with each component, done
on 2026-12-09. Where a component has no licence statement, it says so; the absence of a statement is not a permission.

## Kernel, modules, DTBs

- **Kernel and its modules** (`linux-postmarketos-qcom-msm8953` 7.1.3, from
  [msm8953-mainline/linux](https://github.com/msm8953-mainline/linux) tag `v7.1.3-r0`): **GPL-2.0-only**. Whoever
  distributes the binary must also give the *complete corresponding source*: the kernel tree at that tag, the
  `.config` ([kernel/config-7.1.3-msm8953](../kernel/config-7.1.3-msm8953)) and the build recipe (postmarketOS's
  `APKBUILD`), either next to the image or with a written offer valid for three years (GPL-2.0 §3). A link to
  someone else's repository is not enough under §3(a)/(b); §3(c), passing on an offer received, is for non-commercial
  distribution only, and postmarketOS ships no written offer to pass on. The safe way: publish the source tarball of
  that tag and the recipe in the same place as the image.
- **Our modules** ([driver/](../driver/): TAS5782M, vcnl4000, venus-core, q6asm, s5kc505a): GPL-2.0-only, their
  source and build recipes are in this repository, at the commit the image says in `/etc/thinksmart-version`. Same
  rule: the source must be offered with the image (the tagged repository is the natural place).
- **DTBs**: built from the kernel's device tree sources, so the source of the kernel covers them. Every file there has
  its own licence. This device's tree is made of `apq8053-lenovo-cd-18781y.dts`, `msm8953.dtsi` and `pm8953.dtsi`
  (**BSD-3-Clause**, like our camera patch) and `pmi8950.dtsi` (GPL-2.0-only). BSD-3-Clause wants its copyright notices
  and text with the binary too: they are in the image as `LICENSE.device-tree`.

## initramfs

The postmarketOS initramfs is a cpio archive of scripts and programs: the scripts of `postmarketos-initramfs`
(GPL-2.0-or-later), one script of ours (GPL-3.0-or-later), BusyBox (GPL-2.0-only), e2fsprogs, util-linux, cryptsetup,
btrfs-progs and others from Alpine (mostly GPL-2.0, some LGPL), musl (MIT), and kernel modules copied from the kernel
package. Every GPL program in it carries the same source obligation as the kernel: the Alpine and postmarketOS source of
exactly those package versions. `image/fetch-parts-mirror.sh` records the main versions in `parts-mirror.txt`; a
publisher would have to archive the matching source packages (aports and pmaports at those commits, with their upstream
tarballs).

## Firmware in `firmware.tar`

| File | Comes from | Licence statement |
|---|---|---|
| `qcom/a530_pm4.fw`, `qcom/a530_pfp.fw`, `qcom/a530v3_gpmu.fw2` | linux-firmware (via postmarketOS `firmware-qcom-adreno-a530`) | WHENCE: "Redistributable. See LICENSE.qcom and NOTICE.qcom for details". Binary only, unmodified, with the licence and notice files |
| `qcom/msm8953/lenovo/cd-18781y/a506_zap.mdt`, `.b02` (GPU zap shader) | extracted from the device's stock `/vendor/firmware/` by Felix Kaechele ([postmarketos-vendor-lenovo-cd-18781y](https://gitlab.com/kaechele/postmarketos-vendor-lenovo-cd-18781y)), packaged in postmarketOS `firmware-qcom-msm8953` | **none**: the repository has no licence file; the package says `license="proprietary"`. Qualcomm/Lenovo code signed for this device; not in linux-firmware |
| `ath10k/QCA9379/hw1.0/firmware-sdio-6.bin` (Wi-Fi) | made with `ath10k-fwencoder` from `otp30.bin` + `qwlan30.bin` of the device's own `modem` partition (same repository) | **none**. Not in linux-firmware (which has QCA9377 SDIO firmware under `LICENSE.QualcommAtheros_ath10k`, but not this QCA9379 build) |
| `ath10k/QCA9379/hw1.0/board-2.bin` (Wi-Fi calibration) | the device's `bdwlan30.bin` (same repository) | **none** |
| `qca/nvm_00150100.bin`, `qca/rampatch_00150100.bin` (Bluetooth) | the device's `btnvnpla.bin`, `btfwnpla.tlv` (same repository) | **none**; not in linux-firmware |
| `tas5728m_dsp_lenovo_cd-18781y.bin` (speaker DSP program) | per that repository's README, "part of kernel driver (`tas5872m.h`)": the register table of Lenovo's own Android kernel driver, turned into a file; our driver loads it with `request_firmware()` and embeds nothing ([driver/tas5782m](../driver/tas5782m/README.md)) | if it really comes from Lenovo's published kernel source, it was released as part of a GPL-2.0 file and can follow GPL-2.0; **the published Lenovo source has not been checked** |
| `qcom/msm8953/<other phones>/…`, `WCNSS_qcom_wlan_nv.bin` | other devices' vendor files, same package | none; useless on this device |
| `regulatory.db`, `regulatory.db.p7s` | wireless-regdb (Alpine) | **ISC**: OK, with its text (in the image as `LICENSE.wireless-regdb`) |

## Firmware that stays on the device

Not in the image: `msm-firmware-loader` (`image/rootfs/usr/local/sbin/msm-firmware-loader.sh`) mounts the device's
own `apnhlos`, `bluetooth`, `modem` and `persist` partitions read-only at every boot and links their `image/*` blobs
(audio DSP/ADSP, modem, venus video decoder, Wi-Fi and Bluetooth parts) into a tmpfs that the kernel uses as its extra
firmware path. Those files never leave the device and nothing is redistributed. Note: the `vendor` partition (where
the stock zap shader lives) does not survive repartitioning, which is why the zap shader is in `firmware.tar`.

## UCM, our files, Mesa, WPE, Debian

- **UCM profiles** (`conf.d/cd-18781y`, `Lenovo/cd-18781y`, `codecs/msm8953-wcd`, postmarketOS `soc-qcom-msm8953`):
  **BSD-3-Clause** per the package and [their repository](https://github.com/msm8953-mainline/alsa-ucm-conf). OK: the
  notice to keep is the ALSA project's, which the image has in `/usr/share/doc/alsa-ucm-conf/copyright`.
- **Our files** (`image/rootfs/`, `rootfs-generic/`, scripts): GPL-3.0-or-later; `msm-firmware-loader.sh` MIT.
  Source: this repository.
- **`mesa-freedreno`** (our build of Mesa 26.3.3): MIT for the most part (some files under other permissive
  licences: see Mesa's `docs/license.rst`). The image carries its licence statement as
  `/usr/share/doc/mesa-freedreno/copyright`; our patches are in `image/mesa-patches/`.
- **WPE WebKit backport** (`WEB=1` only): LGPL-2.1-or-later and BSD-2-Clause. LGPL needs the source of the shipped
  binaries: Debian's `wpewebkit` source package (forky) plus `image/build-wpe.sh`. The published image has it (below).
- **Debian packages**: each under its own licence (`/usr/share/doc/*/copyright`); the GPL ones need their source made
  available by whoever distributes the binaries. The usual way for a derived image is to keep the exact source packages
  (`apt-get source` of every installed version, or a `snapshot.debian.org` reference plus a written offer). The
  AirPlay runtime (`AIRPLAY=1`) adds FFmpeg's codec libraries, with their own patent and licence questions (below).

## Summary

| Status | Component |
|---|---|
| OK to redistribute | `regulatory.db` (ISC), UCM profiles (BSD-3-Clause), our own files (GPL-3.0-or-later, MIT), `mesa-freedreno` (MIT, with its copyright file) |
| OK with conditions | kernel, modules and DTBs (GPL-2.0: complete source with the image, or a written offer; BSD-3-Clause files in the DTBs: with their notices), initramfs (GPL programs: the matching Alpine/postmarketOS source), Adreno a530 microcode (linux-firmware `LICENSE.qcom`: binary, unmodified, with licence and notice), Debian packages (their licences; source for the GPL ones), WPE (LGPL, source) |
| No licence statement (published anyway, see the top of this page) | ThinkSmart Wi-Fi firmware and board file (QCA9379), Bluetooth `nvm`/`rampatch`, the a506 zap shader, the other phones' files: extracted from vendor images, no licence; the TAS5782M DSP file: probably GPL-2.0 via Lenovo's kernel source, not verified |

## What goes with a published image

A release that carries an image also carries, as files of the same release ([releasing.md](releasing.md) says how they
are made):

- `linux-msm8953-7.1.3-source.tar.gz`: the kernel source at the tag the package was built from, its `.config` and
  postmarketOS's build recipe (GPL-2.0 section 3(a): the source next to the binary).
- `packages.txt`: every Debian package in the image with its version (source: `snapshot.debian.org`), and
  `parts-mirror-packages.txt`: the postmarketOS and Alpine packages the kernel parts and the initramfs came from.
- the image's SHA-256, and the commit it was built from in `/etc/thinksmart-version`.

Inside the image, `/usr/share/doc/thinksmart/` holds `THIRD-PARTY.md` (this page in short, with an offer of the
sources on request for three years), `LICENSE.qcom` and `NOTICE.qcom` for the Adreno microcode, `LICENSE.wireless-regdb`
for `regulatory.db` and `LICENSE.device-tree` for the device tree. `image/verify.sh` checks that they are there.

`WEB=1` and `AIRPLAY=1` are on in the published image, because the applications people install on it need them: WPE
WebKit (LGPL, Debian's source package) and Debian's own GStreamer and FFmpeg packages, unmodified. FFmpeg's codecs
have patent questions of their own in some countries; they come exactly as Debian distributes them.

## An image without the files that have no licence

Not made, and not planned while nobody objects. It would have to:

1. Leave out of `firmware.tar`: the QCA9379 Wi-Fi firmware and `board-2.bin`, the Bluetooth files, the zap shader, the
   other phones' files, and the TAS5782M DSP file until its provenance is confirmed.
2. Get them on the person's computer or device instead: from postmarketOS's package at install time (as
   `image/fetch-parts-mirror.sh` does for a build), or from that device's own copy (the Wi-Fi firmware can be rebuilt
   from `otp30.bin` and `qwlan30.bin` on the `modem` partition with `ath10k-fwencoder`; the zap shader and the DSP
   file only from the person's own EDL backup). Without the Wi-Fi firmware a generic image cannot reach the network
   for its setup.

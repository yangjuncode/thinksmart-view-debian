# Flashing over EDL

Everything is written over Qualcomm's **EDL** (emergency download) mode with
[bkerler/edl](https://github.com/bkerler/edl). It works on Linux and macOS. Nothing here needs Android, adb or an
unlocked bootloader.

> **Make a full backup first.** It is the only way back to the original Lenovo firmware.

## Tools and cable

- `edl` from git, in a venv, at the commit that was used on a device (with Python 3.12); it recognises the Lenovo
  firehose loader by itself:
  `pip install git+https://github.com/bkerler/edl@1cda1a616748d608667b2d13b73a28d3197ceb45`.
  Without the commit pip takes the newest one, which may not start, or write differently. It installs and starts with
  Python 3.10 to 3.15, not with 3.9, which is what macOS calls `python3` (`brew install python` has a newer one).
  It needs these first: `sudo apt install git gcc python3-dev python3-venv libusb-1.0-0` on Debian and Ubuntu,
  `brew install libusb` on macOS.
- A **USB-A to USB-C** cable (or a hub/adapter with a USB-A port): the device's USB-C port has no CC resistors, so a
  plain C-to-C cable from a laptop is often not detected. USB 2.0 ports/hubs are the safest (USB 3 sometimes gives
  Sahara errors); a dock hub and a Mac's USB-C port with an adapter both worked for us.
- About 8 GB of free disk space for the backup.
- On Linux, `edl` needs raw access to the USB device: install the udev rules shipped with bkerler/edl or run it with
  `sudo`, and stop ModemManager (`sudo systemctl stop ModemManager`), which otherwise grabs the device.

## Entering EDL

1. Unplug the power supply.
2. Hold **Vol+ and Vol−** together, plug the power supply back in, release after 5-10 s.
3. The screen stays black; the host sees a Qualcomm `QUSB__BULK` device (USB ID `05c6:9008`;
   `lsusb` on Linux, `ioreg -p IOUSB` on macOS).

From Android with adb enabled (LineageOS, for example) `adb reboot edl` does the same without the buttons.

`edl reset` reboots the device. It may print `USBError(5)`; the device reboots anyway.

The device does not stay in EDL forever: on one unit it dropped off the bus a few minutes after the last command.
Run the commands one after the other, and if `05c6:9008` is gone, enter EDL again.

## In one command

**Tried on one device**, on 25 December 2026, with v0.6-rc2 and from Lenovo's Android: backup 7 minutes, writing about 5.
`image/tools/install.py` does chapters 1 to 4 below by itself, from Lenovo's Android or over an earlier install; over
an earlier install and the way back are tested only against a file that stands for the eMMC, byte by byte, with a
stand-in for `edl`.

```bash
curl -fsSL https://raw.githubusercontent.com/m0s4ik/thinksmart-view-debian/main/image/tools/install.sh | sh
```

That is the whole install, on Linux or macOS: the line fetches the installer and starts it, and the installer
takes the latest release. What it takes goes after `sh -s --`:

```bash
... | sh -s -- --demo                    # every step on a made-up device, in a minute: no cable, nothing touched
... | sh -s -- --dry-run                 # everything is checked and read, nothing is written
... | sh -s -- --app home-companion      # with that application ticked in the device's setup
... | sh -s -- --release v0.6            # a release by name (candidates are never "the latest")
... | sh -s -- --restore thinksmart-backup     # back to what was on the device
```

From a clone of the repository it is `python3 image/tools/install.py` with the same arguments, and
`--image IMAGE.img.gz --lk2nd lk2nd.img` uses your own files, with nothing downloaded.

It opens with what is needed (the device, its power supply, a USB-A to USB-C cable; it checks the disk space,
about 11 GB, and `edl`, which it offers to install into `./edl-venv` when none starts) and then leads through four
steps, saying at each one what comes next: the download, connecting the device (it shows the buttons to press and
waits until the device is on USB, with what usually is wrong when it does not appear), the backup and the install,
each with its progress. A dropped connection is said, with what to do, and the script goes
on from where it was.
Without `--image` it downloads the image, lk2nd and the neutral boot picture of the release into the backup folder and
checks each against the release's `SHA256SUMS` before anything is written; a second run does not download them
again. It refuses a device whose partition table is not a ThinkSmart View's, copies the whole eMMC to the computer
before it writes anything, and asks before writing. Everything it writes is read back and compared, the system in six
places: what the device did not take is written once more, and then the script stops and says that the install is not
finished. `--splash PICTURE.splash` writes your own boot picture,
`--no-splash` leaves the one on the device. The script alone is enough, without a clone of the repository. After
the restart the device opens its
setup ([wifi-setup.md](wifi-setup.md)).

**A backup folder is for one device.** It is `thinksmart-backup` in the folder where the line is run, or the one named
with `--backup-dir`. The first copy in it stays, because it is the one that brings Lenovo's firmware back: a later
install of the same device says of which day it is and makes no other, so what the device has by then is not copied.
With a second device the script stops before it writes anything, and prints the line to use, with a folder of its own.
`--restore` stops too: a copy goes back only to the device it was made from.

The script tells devices apart by the serial number of their eMMC, and keeps a digest of it next to the copy
(`emmc.bin.device`). A copy without one (from v0.6-rc1) is recognised by the contents of `persist`, on a device that
still has Lenovo's Android and has not started it since. When nothing tells, the script asks whether the copy is of
this device; with `--yes` it stops there.

A copy that was interrupted goes on from the parts that are there. If Android was started in between, the copy holds its
data as of two moments: begin again with an empty folder for one that holds together. The beginning and the end of every
part are read twice and compared.

`--app ID` has that application's box already ticked in the setup; the image is the same for everybody, the script
writes the choice into the image file first (and a run without `--app` clears it again; home-companion is ticked in the
image itself). Which applications there are: [wifi-setup.md](wifi-setup.md#applications).

## 1. Full backup

```bash
edl rf stock-full-emmc.bin
```

The eMMC is 7,818,182,656 bytes (15,269,888 sectors). **Check the size of the file afterwards**: if the disk fills up,
`edl rf` truncates the file without failing. Keep a checksum and a compressed copy somewhere safe
(`gzip` brings it to ~1.1 GB on a device that was never used; more if the partitions hold more data). Also save the partition table: `edl printgpt > gpt-original.txt`.

Restore (everything, including the partition table): `edl wf stock-full-emmc.bin`.

If `edl rf` stops halfway (on one unit behind a monitor's USB hub the connection dropped at 68 % and `edl` kept
printing `USBError` without exiting), read the eMMC in parts with `edl rs` and join them. A part that fails is read
again after entering EDL again; the parts already read stay:

```bash
for ((start = 0; start < 15269888; start += 1048576)); do   # 15 parts of 512 MiB, the last one shorter
  count=$((15269888 - start)); [ "$count" -gt 1048576 ] && count=1048576
  f=$(printf 'part-%08d.bin' "$start")
  [ "$( { wc -c < "$f"; } 2>/dev/null)" -eq $((count * 512)) ] 2>/dev/null || edl rs "$start" "$count" "$f"
done
cat part-*.bin > stock-full-emmc.bin                    # then check: 7,818,182,656 bytes
```

Stop a stalled `edl rs` with Ctrl-C (it does not exit on its own) and run the loop again. Reading every part a second
time and comparing the two (`cmp`) shows that the backup is good.

## 2. lk2nd and the bootstrap

We use the pieces published by [rickx/ubuntu-thinksmart](https://github.com/rickx/ubuntu-thinksmart):

- **lk2nd** (`prebuilt/lk2nd.img`, a secondary bootloader from [msm8916-mainline/lk2nd](https://github.com/msm8916-mainline/lk2nd))
  into the `boot` partition: `edl w boot lk2nd.img`. lk2nd reads `extlinux/extlinux.conf` from the first partition of
  the MBR inside `system`.
- rickx's **postmarketOS bootstrap image** into the `system` partition: `edl w system bootstrap.img`. It is only
  needed to obtain the kernel, initramfs and firmware (see [kernel.md](kernel.md)) and as a fallback system.

From now on Android does not boot any more; the backup brings it back.

## 3. Repartitioning

Android's `system` partition is too small for comfort. rickx's `apply-ubuntu-gpt.sh` (from the same repository;
follow its instructions) rewrites the GPT: partitions 1-23 (among them `boot` with lk2nd and `modem`) stay as they
are; every partition after `system` (p25-p51: `vendor`, `cache`, `persist`, `oem`, … `userdata`) is removed; `system`
grows to sector 15204318 and a new **`persist`** (p27, 65536 sectors) takes the last 32 MiB of the eMMC.

The new `persist` does not get the old one's contents: the old `persist` (p27 of the stock GPT, sector 5238784, 65536
sectors) now lies inside `system` and the image overwrites it, and the new one holds whatever `userdata` left there.
msm-firmware-loader mounts `persist` read-only; the only file it links from it is `WCNSS_qcom_wlan_nv.bin`, which is
for Qualcomm's WCNSS Wi-Fi (this device's Wi-Fi is the QCA9379, `ath10k`). To keep the original contents anyway (Android's
calibration files), copy them from the full backup into the new `persist`, over EDL after repartitioning:

```bash
dd if=stock-full-emmc.bin of=persist-original.bin bs=512 skip=5238784 count=65536
edl ws 15204319 persist-original.bin       # by sector: see below why not "edl w persist"
```

`edl` at commit 1cda1a6 stops reading the GPT at the first empty entry, so after repartitioning `edl printgpt` ends at
`system` and does not find `persist` (p27 comes after the empty p25 and p26; fix proposed in
[bkerler/edl#840](https://github.com/bkerler/edl/pull/840)). Linux and `sfdisk -l` on the device see all 25.

On our device, after the script: `system` starts at sector 923648 and is **14,280,671 sectors** (6.8 GB) long. That is
the default `SYSTEM_SECTORS` of `image/build.sh`; check yours with `edl printgpt` and, if different, set it in
`config.env` and rebuild the image before writing it.

## 4. Writing the Debian image

```bash
gunzip -k thinksmart-debian-YYYYMMDD.img.gz     # only if you have just the .gz; build.sh leaves the .img too
edl w system thinksmart-debian-YYYYMMDD.img
edl reset
```

About 28 MB/s, ~4.5 minutes. The image contains its own MBR (p1 `/boot`, p2 root), relative to the start of
`system`. The first boot starts the touch desktop. A preseeded image then joins your Wi-Fi and accepts
`ssh root@<device>` with your key; a clean image is configured through Settings → USB as described in
[install.md](install.md#7-repartition-and-flash).

To update only the boot partition (kernel, DTB, extlinux) you can write p1 alone at its absolute offset. Cut p1 out
of the image (it starts at sector 2048 of the image and is 497664 sectors long), then write it at
`<system start + 2048>` (923648 + 2048 = 925696 on our layout):

```bash
dd if=thinksmart-debian-YYYYMMDD.img of=p1.img bs=512 skip=2048 count=497664
edl ws 925696 p1.img
```

### Seeing why an image does not boot

The image boots with `quiet loglevel=0 systemd.show_status=0`, so the screen shows nothing. To see the kernel log,
remove those words from `extlinux/extlinux.conf` in p1 of the image on the build machine and write p1 again:

```bash
LOOP=$(sudo losetup -P --show -f thinksmart-debian-YYYYMMDD.img)
sudo mount "${LOOP}p1" /mnt
sudo nano /mnt/extlinux/extlinux.conf     # drop "quiet loglevel=0 systemd.show_status=0", or add pmos.debug-shell
sudo umount /mnt && sudo losetup -d "$LOOP"
dd if=thinksmart-debian-YYYYMMDD.img of=p1.img bs=512 skip=2048 count=497664
edl ws 925696 p1.img && edl reset
```

`pmos.debug-shell` gives a shell in the initramfs. lk2nd reads only one entry of `extlinux.conf`: edit it, do not add
a second one.

## Upgrading lk2nd

The install guide flashes rickx's prebuilt lk2nd, which reports itself in `/sys/firmware/devicetree/base/chosen/lk2nd,version`
as `20.0-next-b9c007bb5492-20250123` (a commit between lk2nd 20.0 and 21.0). [`image/build-lk2nd.sh`](../image/build-lk2nd.sh)
builds lk2nd **23.1** (commit `e9c8b21735c1`) the same way, signed for AVB1. **Tested on one device** (Himax panel,
2026-12-23), written from the running Debian: it boots, `lk2nd,version` reads `23.1` (`23.1-quiet` for the default build, below), the kernel logs
`KASLR enabled` and `random: crng init done` at 0.0 s (2.9 s before), and the boot went from 11.1 s to 9.0 s
(kernel and initramfs 5.6 s → 3.8 s). The FT8201 panel has not been booted with it.

By default the script builds **`23.1-quiet`** (`LK2ND_QUIET=1`,
[`image/lk2nd-patches/0001-quiet-boot.patch`](../image/lk2nd-patches/0001-quiet-boot.patch)): lk2nd 23.1 that does
not write its board name and version at the bottom of the screen over the boot picture ([splash.md](splash.md));
its menu is unchanged. It is the one the device runs now. `LK2ND_QUIET=0` builds lk2nd as released
(`lk2nd-23.1-cd-18781y.img`); the commands below use the default build's name.
What follows about the changes is read from the source and from a comparison of the two images.

### What it changes

- **A random seed for the kernel.** Since 23.0 lk2nd asks TrustZone's PRNG (an SCM call, the same one Qualcomm's
  bootloader uses for `kaslr-seed`) for 64 bytes and puts them in `/chosen/rng-seed`, and puts 8 more in
  `/chosen/kaslr-seed` (module `lk2nd/rng-seed`, commit `51bdb5ba3bc8`; enabled for msm8953 by
  `ENABLE_KASLRSEED_SUPPORT=1`, commit `3b7c97f854dd`, now in `lk2nd/project/msm8953.mk`). The kernel credits
  `rng-seed` in full (`random.trust_bootloader` is on by default; 512 bits, the pool needs 256), so its random pool is
  ready before `/init` starts. Today there is no seed: the kernel logs `KASLR disabled due to lack of seed`, and
  `random: crng init done` comes at 3.04 s, after 1.8 s in which nothing is logged, 5 ms before the initramfs's udevd
  starts ([boot.md](boot.md#boot-time)). If that silence is udevd waiting for random numbers (likely, but inferred,
  not traced), the boot gets **up to ~1.8 s** shorter. Both seeds are best effort: if the SCM call fails, lk2nd logs it
  and boots without them, as today. KASLR becomes active as a side effect (the kernel is built with
  `CONFIG_RANDOMIZE_BASE=y`).
- **`extlinux.conf`**: 23.x reads `label` and `default` and boots the default label (the first one without
  `default`); a file **without any `label` line is not booted any more**. Our images have one `label` (`verify.sh`
  checks it) and a `default` naming it; `fdt`, `fdtdir` (still winning over `fdt`) and the order in which the
  DTB is searched are unchanged. Relative paths are now taken from `/extlinux/`; ours are absolute.
- **Memory for the kernel and initramfs**: 20.0 gave the kernel a fixed 32 MiB and the initramfs 16 MiB; 23.x puts the
  initramfs at the top of 50 MiB and gives the kernel everything below it. The 7.1.3 kernel needs 31.9 MB
  (`image_size` in its header) and the initramfs is 11.5 MB: about 7 MB to spare, more than the ~1.7 MB of the fixed
  32 MiB today.
- **Panel**: the device's lk2nd DT is identical in 20.0-next and 23.1 (`lenovo,cd-18781y-panel` with the FT8201 and
  Himax subnodes), and the panel is still chosen by the name the stock bootloader passes. New: a touchscreen node
  that cannot be enabled is a warning instead of an error.
- Fastboot: small changes (serial number). Booting into recovery no longer goes through `extlinux.conf`
  (`app/aboot/aboot.c`). Neither is used by this project.

Comparison of the two images (`edl r boot` or the `dd` below, against the build): both are Android boot images
(`ANDROID!`, page size 2048, kernel at `0x80008000`, command line `lk2nd`, no QCDT), both signed with the same AOSP
test certificate (the 1319-byte AVB1 signature is byte for byte the same up to the signature value) and ending with
`SEANDROIDENFORCE`. 20.0-next: 331,156 bytes of lk2nd with 22 appended DTBs; 23.1: 350,276 bytes with 28 (6 new
devices); the device's own DTB differs only in the placeholder `memory` node, which the stock bootloader fills. The
image is 357,687 bytes; the `boot` partition is 32 MiB.

### How it is done

First keep the lk2nd that works, from the running Debian (reads only), and copy it off the device:

```bash
ssh root@<device> 'cat /sys/firmware/devicetree/base/chosen/lk2nd,version; echo'
ssh root@<device> 'dd if=/dev/disk/by-partlabel/boot bs=1M status=none' > boot-before-lk2nd-23.img
ls -l boot-before-lk2nd-23.img            # 33,554,432 bytes
```

**Over EDL** (the way the install guide writes lk2nd; only the 23.1 image itself is new):

```bash
edl w boot lk2nd-23.1-quiet-cd-18781y.img
edl reset
```

**From the running Debian** (possible: `boot` is `mmcblk0p21`, not read-only; no EDL, no cable). Nothing checks the
image before the next power-on, and if it does not boot, only EDL brings the device back, so someone must be at the
device with the EDL cable and `boot-before-lk2nd-23.img`:

```bash
scp lk2nd-23.1-quiet-cd-18781y.img lk2nd-23.1-quiet-cd-18781y.img.sha256 root@<device>:/root/
ssh root@<device>
cd /root && sha256sum -c lk2nd-23.1-quiet-cd-18781y.img.sha256
dd if=lk2nd-23.1-quiet-cd-18781y.img of=/dev/disk/by-partlabel/boot bs=4096 conv=fsync
cmp -n "$(stat -c %s lk2nd-23.1-quiet-cd-18781y.img)" lk2nd-23.1-quiet-cd-18781y.img /dev/disk/by-partlabel/boot && echo same
reboot
```

The rest of the partition keeps what was there (today: the tail of Android's boot image after the old lk2nd); the
bootloader reads only as far as the header says. After the reboot, check:

```bash
cat /sys/firmware/devicetree/base/chosen/lk2nd,version; echo     # 23.1-quiet
dmesg | grep -E 'KASLR|crng init'                                 # no "lack of seed"; crng init well before 1 s
systemd-analyze
```

`/chosen/rng-seed` itself is not visible afterwards: the kernel erases it from the DT once it has used it.

**Going back**: from Debian if it still boots, `dd if=boot-before-lk2nd-23.img of=/dev/disk/by-partlabel/boot bs=1M
conv=fsync`; otherwise over EDL, `edl w boot boot-before-lk2nd-23.img` (or rickx's `lk2nd.img`, the same as the
install guide).

### Risks

- If the stock bootloader rejects the image (signature) or lk2nd 23.1 does not get as far as Linux, the screen stays
  black or shows a bootloader screen, and the device does not join the network: only EDL brings it back. The
  signature is made like the one of the image that works (same tool, same certificate), which makes a rejection
  unlikely, not impossible.
- lk2nd's own fastboot (Volume Down held at power-on, according to the source) might help if lk2nd starts but Linux
  does not; it is not tried on this device ([known-issues.md](known-issues.md#boot)), so plan for EDL.
- The FT8201 and Himax panels use the same DT and code path as before; only the Himax one has been booted with 23.1.
- The seed comes from Lenovo's TrustZone: its PRNG call answers on the tested device. If it does not on another,
  nothing is lost but the gain.

## Going back

| Situation | What to do |
|---|---|
| New image does not boot | remove `quiet` from `extlinux.conf` to see the kernel log, or add `pmos.debug-shell` for a shell in the initramfs ([above](#seeing-why-an-image-does-not-boot)); otherwise rewrite the last good image (`edl w system`) |
| It worked, and now it stays black and off the network | first press Volume Up, a minute after plugging it in: [known-issues.md](known-issues.md#boot). Writing an image erases what is on the device |
| Debian unusable | write rickx's bootstrap image to `system` again (its MBR is relative to `system`, so it also works after repartitioning) |
| New lk2nd does not boot | `edl w boot boot-before-lk2nd-23.img`, the copy taken before ([above](#upgrading-lk2nd)) |
| Back to Android | `edl wf stock-full-emmc.bin` (restores the original GPT too) |
| Before an experiment | `edl rf current.bin` takes a full backup of the working system (~8 GB raw, about 1 GB or less with `gzip`, depending on how much data it holds) |

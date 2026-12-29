# S5KC505A front camera (driver + device tree)

**Status: works on the 7.1.3 kernel of this system** (one device, 2026-11-10 and 11): udev loads `i2c-qcom-cci`,
`s5kc505a` and `qcom-camss` at boot, the sensor answers with chip ID 0x5034, test pattern and real scene captured
through CAMSS with `v4l2-ctl` up to the full 2608x1960, no errors in the kernel log, boot time unchanged by the camera
(about 14 s). The read-out is upside down on the stand, so the DT says `rotation = <180>`, and the driver here has
flip controls: libcamera 0.7.1 (trixie-backports) sets both flips from that rotation and delivers **upright** frames
with acceptable colours, debayered on the GPU, about 25 fps at 1280x960 and 14 fps at 2560x1600 (`cma=128M` on the
kernel command line for full size; [below](#libcamera)). The camera needs a patched DTB, so it is optional:
`CAMERA=1` in `image/config.env` builds it into the image together with libcamera
([image/README.md](../../image/README.md#front-camera-optional), which also says what was tested as a written image
and what by hand), or install it by hand as below.

The ThinkSmart View's front camera is a Samsung **S5KC505A** (5 Mpixel, RAW10 GRBG, 2 CSI-2 lanes at 480 MHz, 24 MHz
MCLK) on the camera I²C controller (CCI) of the SoC. Two pieces are needed on top of the frozen 7.1.3 kernel:

| File | What |
|---|---|
| `s5kc505a.c`, `Makefile` | the sensor driver (jethac's, with flip controls added), built out of tree into `s5kc505a.ko` |
| `cd-18781y-front-camera.patch` | patch for `arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dts` of msm8953-mainline `v7.1.3-r0`: enables `camss` and `cci`, adds the camera rails and the sensor node |
| `samsung,s5kc505a.yaml` | the device tree binding (only for `dtbs_check`) |
| `dtb.sha256` | sha256 of the kernel package's DTB (rebuilt from the unpatched source) and of the camera DTB: CI checks both builds against it, `image/build.sh` and `verify.sh` the files they install |
| `make-test-bootimg.sh` | builds an Android boot image for a one-off `fastboot boot` from lk2nd with a different DTB, to try the device tree without writing to the device |
| `raw10-to-png.py` | turns one raw frame into a PNG (standard library only, runs on the device) |
| `lens-cover.py` | prints whether the lens cover is open or closed ([below](#lens-cover)) |

The kernel's own `qcom-camss`, `i2c-qcom-cci`, `v4l2-cci`, `v4l2-fwnode` and `v4l2-async` modules are used as they
are; only the DTB changes and one module is added.

## Electrical values

Taken from the Lenovo DTB (`qcom,camera@0` in the "APQ8053 Lite DragonBoard V2.0" DTB appended to the stock boot
image, `qcom,board-id = <0x1010520 0>` like this device), and checked against jethac's and rickx's notes.
**A wrong VDIG can damage the sensor: do not change these.**

| Rail / line | Value | Lenovo DTB |
|---|---|---|
| VANA (`vdda`) | `pm8953_l17`, 2.85 V, switched by GPIO 119 | `cam_vana-supply` → `pm8953_l17` (2850000 fixed), `cam-vreg-min/max-voltage` 2850000, `qcom,gpio-vana` → GPIO 119 "CAM_VANA" |
| VDIG (`vddd`) | `pm8953_l2`, 1.2 V, switched by GPIO 118 | `cam_vdig-supply` → `pm8953_l2` (range 975000-1225000), `cam-vreg-min/max-voltage` 1200000, `qcom,gpio-vdig` → GPIO 118 "CAM_VDIG" |
| VIO (`vddio`) | `pm8953_l6`, 1.8 V | `cam_vio-supply` → `pm8953_l6` (1800000 fixed) |
| CSI PHY supply | `pm8953_s3`, 1.224 V (already on for the display) | CSID `qcom,mipi-csi-vdd-supply` → `pm8953_s3` 1225000 |
| MCLK | GPIO 26, MCLK0, 24 MHz | `gpios[0]` = 26 "CAMIF_MCLK0", `qcom,clock-rates` 24000000 |
| Reset | GPIO 40, active low | `gpios[1]` = 40 "CAM_RESET0" |
| Standby | GPIO 39, active low | `gpios[2]` = 39 "CAM_STANDBY0" |
| Bus | CCI master 0, 7-bit address 0x37 | `qcom,cci-master = <0>`; 8-bit 0x6e in the Lenovo sensor library (rickx, jethac); jethac read chip ID 0x5034 there |
| CSI | CSIPHY 0 / CSID 0, 2 data lanes | `qcom,csiphy-sd-index`, `qcom,csid-sd-index` = 0 |
| Mount | front; DT `rotation = <180>` (see below) | `qcom,sensor-position = <1>`, `qcom,mount-angle = <270>` |

Notes:

- A fixed regulator does not set the voltage of its supply, so the patch pins `pm8953_l2` at 1.2 V (min = max): Linux
  asks the RPM for exactly 1.2 V at boot. Lenovo leaves L2 at 0.975 V while the camera is off and sets 1.2 V while it
  is on; with the patch L2 stays at 1.2 V (still inside Lenovo's own range), and GPIO 118 keeps it off the sensor until
  the driver powers it. The Lenovo DTB has no other consumer of L2.
- The Lenovo DTB's pin state `cam_sensor_rear_vdig` configures GPIO 134, not 118: it is left over from Qualcomm's
  reference board; the line the Lenovo driver drives is the `gpios` entry, GPIO 118.
- **Rotation.** `video-interface-devices.yaml` defines `rotation` between the sensor's read-out and the scene. With
  the device on its stand (landscape, as it is used) the read-out is **upside down** (raw frames without flips,
  through `media-ctl` and `v4l2-ctl`). So the patch sets `rotation = <180>`. Lenovo's `qcom,mount-angle = <270>` is
  relative to the panel's native portrait orientation (800x1280), an Android convention, and jethac's DT patch has
  270 too: wrong for landscape. An earlier version of this patch had 0, judged on a dim frame: also wrong. The
  sensor turns the image itself: the driver has `horizontal_flip` and `vertical_flip` (register 0x0101), and
  libcamera 0.7 sets both from the rotation property (`camera_sensor_rotation` on the subdevice), so its frames are
  upright. A raw capture sets them by hand ([below](#capturing-a-raw-frame)). The flips change the Bayer order (the
  read-out window does not move): GRBG without flips, RGGB with `horizontal_flip`, BGGR with `vertical_flip`, GBRG
  with both (all four checked on the device with raw frames); the driver reports the current order on its pad, the controls carry
  `V4L2_CTRL_FLAG_MODIFY_LAYOUT` and cannot change while streaming.
- Read on the device (2026-11-11, not measured with a meter): the RPM regulator `l2` reports 1.200 V, which is what
  is requested and what the consumer `cam_vddd` sees; the read-only SPMI view of the same LDO decodes its register as
  1.175 V. The other two camera rails agree in both views (1.8 V, 2.85 V). Most likely the SPMI driver decodes this
  LDO type one step (25 mV) differently, not a low rail.
- Power-up order in the driver (from the Lenovo library): reset and standby low, VANA, VDIG, VIO, MCLK, reset high,
  standby high.

## Building

Toolchain, kernel source and `.config` as in [driver/tas5782m/README.md](../tas5782m/README.md#building-for-the-postmarketos-713-kernel),
steps 1-3 (kernel source in `/tmp/linux-7.1.3`). Then, from the root of this repository:

```sh
make -C /tmp/linux-7.1.3 -j"$(nproc)" ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 KBUILD_MODPOST_WARN=1 M="$PWD/driver/s5kc505a" modules
/sbin/modinfo driver/s5kc505a/s5kc505a.ko      # vermagic "7.1.3-msm8953 SMP preempt mod_unload aarch64"

# device tree: the unpatched source rebuilds the device's DTB byte for byte, so check that first. The camera DTB
# is built on top of the DMIC clock device tree patch, so that reverting to fdtdir keeps the microphone fix.
make -C /tmp/linux-7.1.3 ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 qcom/apq8053-lenovo-cd-18781y.dtb
sha256sum /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb   # = /boot/apq8053-lenovo-cd-18781y.dtb
patch -d /tmp/linux-7.1.3 -p1 --fuzz=0 < driver/msm8916-wcd-digital/cd-18781y-dmic-clock.patch
rm /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb
make -C /tmp/linux-7.1.3 ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 qcom/apq8053-lenovo-cd-18781y.dtb
cp /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb apq8053-lenovo-cd-18781y-dmic.dtb
patch -d /tmp/linux-7.1.3 -p1 --fuzz=0 < driver/s5kc505a/cd-18781y-front-camera.patch
rm /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb
make -C /tmp/linux-7.1.3 ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 qcom/apq8053-lenovo-cd-18781y.dtb
cp /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb apq8053-lenovo-cd-18781y-camera.dtb
```

`cd` to a directory with the original and camera DTBs under those names and `sha256sum -c
driver/s5kc505a/dtb.sha256` must say OK twice (`driver/msm8916-wcd-digital/dtb.sha256` checks the original and DMIC
baseline). CI does all of this on every push and keeps `s5kc505a.ko` and the DTBs as artifacts
(`s5kc505a-7.1.3-msm8953`, `cd-18781y-dtbs`); copy the camera DTB to `image/parts/` for `CAMERA=1`, and the DMIC DTB
together with the codec module for the microphone clock fix. A change to either device tree patch changes the camera
DTB's sum: update `dtb.sha256` in the same commit.

Every symbol the module needs is exported by the 7.1.3 kernel, the media modules already loaded for the video
decoder (`videodev`, `mc`) or `v4l2-cci`, `v4l2-fwnode`, `v4l2-async` of the kernel package.

## Trying it without writing to the device (not tried yet)

lk2nd ([docs/boot.md](../../docs/boot.md)) also has a fastboot mode, and `fastboot boot` runs an image from RAM: the
installed system is untouched and a power cycle goes back to it. Copy `vmlinuz`, `initramfs` and
`extlinux/extlinux.conf` from the device's `/boot`, then:

```sh
./driver/s5kc505a/make-test-bootimg.sh boot-copy/ apq8053-lenovo-cd-18781y-camera.dtb boot-camera-test.img
./driver/s5kc505a/make-test-bootimg.sh boot-copy/ boot-copy/apq8053-lenovo-cd-18781y.dtb boot-current.img   # rescue
```

The command line comes from `extlinux.conf` (it holds the file system UUIDs: keep the images to yourself).
On the device: `systemctl reboot bootloader`, or power on holding **Volume Down**; lk2nd shows its menu. Connect a
USB-A to USB-C cable (the port has no CC resistors), then `fastboot boot boot-camera-test.img`. Load the driver from
RAM instead of installing it: `modprobe v4l2-cci; modprobe v4l2-fwnode; insmod /run/s5kc505a.ko`; the kernel log
should show `s5kc505a ...-0037: chip id 0x5034`.

## Installing

`CAMERA=1` (above) does these steps in the image. On a running system, by hand: lk2nd reads one entry of
`extlinux.conf`. With `fdtdir /` it loads `/apq8053-lenovo-cd-18781y.dtb` (it tries `/qcom/…` and `/qcom-…` first,
which do not exist on the boot partition); `fdtdir` wins over `fdt` when both are present. To keep the old DTB
untouched:

```sh
cp -a /boot/extlinux/extlinux.conf /boot/extlinux/extlinux.conf.nocamera
install -m 644 apq8053-lenovo-cd-18781y-camera.dtb /boot/
sed -i 's|^\([[:space:]]*\)fdtdir /$|\1fdt /apq8053-lenovo-cd-18781y-camera.dtb|' /boot/extlinux/extlinux.conf
grep -q ' cma=' /boot/extlinux/extlinux.conf || sed -i '/^[[:space:]]*append /s/$/ cma=128M/' /boot/extlinux/extlinux.conf
install -m 644 s5kc505a.ko /usr/lib/modules/7.1.3-msm8953/extra/ && depmod -a 7.1.3-msm8953
diff /boot/extlinux/extlinux.conf.nocamera /boot/extlinux/extlinux.conf   # exactly two changed lines: fdt, and append ending in cma=128M
sync && systemctl reboot     # only if the diff is right
```

`cma=128M` reserves contiguous memory for libcamera's full-size buffers ([below](#libcamera)); raw frames through
`v4l2-ctl` do not need it. udev then loads the camera modules by itself (`i2c-qcom-cci`, `s5kc505a`, `qcom-camss`); the
sensor's subdevice, `/dev/media*` and the `msm_vfe*_video*` nodes appear about 21 s after power-on. The live DT should
have `rotation = <180>` (`/proc/device-tree/soc@0/cci@1b0c000/i2c-bus@0/camera@37/rotation`; a camera DTB built before
the change has 0).

Back: `cp /boot/extlinux/extlinux.conf.nocamera /boot/extlinux/extlinux.conf`, remove `extra/s5kc505a.ko`,
`depmod -a`, reboot. If Linux does not come up, boot `boot-current.img` with `fastboot boot` and do the same (not
tried yet; holding Volume Up at power-on with a rescue image in `recovery` did not boot it on the one device tried, see
[known-issues.md](../../docs/known-issues.md#boot)), or rewrite p1 over EDL
([docs/flashing.md](../../docs/flashing.md#seeing-why-an-image-does-not-boot)).

How it was tried first, on a device without a USB cable at hand: the camera boot counted once. A oneshot unit
ordered before `boot.mount` and `sysinit.target` (`DefaultDependencies=no`; it mounts the `pmOS_boot` file system
itself, found with `blkid -L`, when `/boot` is not mounted yet) moved `extlinux.conf.nocamera` back over
`extlinux.conf` at the start of that boot, so any later reboot came up with the old DTB; `/etc/modprobe.d/` had
`blacklist` and `install … /bin/false` for `qcom_camss`, `i2c_qcom_cci` and `s5kc505a`, and the modules were loaded
by hand with `modprobe -i`, `kernel.panic=10` and `kernel.panic_on_oops=1` set first (the defaults are 0: a panic
does not reboot, and there is no watchdog). A hang before that unit runs would still need someone at the device.

## Capturing a raw frame

`apt install v4l-utils`. CAMSS path: sensor → `msm_csiphy0` → `msm_csid0` → `msm_ispif0` → `msm_vfe0_rdi0` →
video node `msm_vfe0_video0`, the sensor's Bayer order on every pad, packed RAW10 in memory. Modes: 2608x1960,
1936x1096, 1304x980 (binned), 1296x736. Set the flips first: they decide the Bayer order, which every pad and the
video node must match (CAMSS checks the formats of the links when streaming starts). With both flips the frame is
upright on the stand and GBRG (`SGBRG10_1X10`, `pGAA`):

```sh
MD=$(for m in /dev/media*; do media-ctl -d "$m" -p 2>/dev/null | grep -q msm_vfe0_rdi0 && echo "$m"; done | head -n 1)
SENSOR=$(media-ctl -d "$MD" -p | sed -n 's/.*: \(s5kc505a [0-9]*-0037\).*/\1/p')
SD=$(media-ctl -d "$MD" -e "$SENSOR")
v4l2-ctl -d "$SD" -c horizontal_flip=1,vertical_flip=1
W=1304 H=980 F=SGBRG10_1X10
media-ctl -d "$MD" -r
media-ctl -d "$MD" -l '"msm_csiphy0":1->"msm_csid0":0[1],"msm_csid0":1->"msm_ispif0":0[1],"msm_ispif0":1->"msm_vfe0_rdi0":0[1]'
media-ctl -d "$MD" -V "\"$SENSOR\":0[fmt:$F/${W}x$H],\"msm_csiphy0\":0[fmt:$F/${W}x$H],\"msm_csid0\":0[fmt:$F/${W}x$H],\"msm_ispif0\":0[fmt:$F/${W}x$H],\"msm_vfe0_rdi0\":0[fmt:$F/${W}x$H]"
v4l2-ctl -d "$SD" -c test_pattern=0          # 2 = colour bars
v4l2-ctl -d "$(media-ctl -d "$MD" -e msm_vfe0_video0)" --set-fmt-video=width=$W,height=$H,pixelformat=pGAA \
	--stream-mmap --stream-skip=4 --stream-count=1 --stream-to=/run/frame.raw
python3 raw10-to-png.py /run/frame.raw $W $H /run/frame.png --bayer gbrg    # 652x490, upright
```

Without flips (`horizontal_flip=0,vertical_flip=0`): `F=SGRBG10_1X10`, `pixelformat=pgAA`, and `raw10-to-png.py
… --rotation 180` (GRBG is its default). The controls keep the value the last program set (libcamera sets both to
1), so set them before every raw capture; `v4l2-ctl -d "$SD" -l` shows them.

A 1304x980 frame is 1,599,360 bytes (1632 bytes per line). **Full resolution** works the same way with
`W=2608 H=1960`: a 6,397,440-byte frame (3264 bytes per line), which `raw10-to-png.py` turns into a 1304x980 PNG (it
makes one RGB pixel of each 2x2 block). Raw capture uses no CMA (`v4l2-ctl` buffers are scatter-gather), so it needs
no `cma=`. The sensor subdevice has `horizontal_flip`, `vertical_flip`, `exposure` (lines; in the
1304x980 mode the default is already 2000 and the maximum 2022 at 30 fps; longer needs a larger
`vertical_blanking`), `analogue_gain` (32 = 1x … 511) and `vertical_blanking`. In a room in half-light
`analogue_gain=256` (8x) at the default exposure gives a recognisable but dark image (mean green about 1 % of full
scale): raise `vertical_blanking` for longer exposures (lower frame rate) or use the remaining gain up to 511.

### Lens cover

The sliding cover is the switch `SW_CAMERA_LENS_COVER` (code 9) of `gpio-keys` (GPIO 87), the input device that also has
Vol+. It does **not** cut the sensor's power, so software has to read it before capturing. `gpio-keys`
was `/dev/input/event0` on the device tried, but find it rather than hard-code it: its
`/sys/class/input/event*/device/capabilities/sw` is `210` (bit 9, and bit 4 `SW_MICROPHONE_INSERT`, the
microphone switch on GPIO 86 of [hardware.md](../../docs/hardware.md): an application on the device reads its state
from the same input device). The state comes from the `EVIOCGSW`
ioctl, a bitmap with one bit per switch code; `lens-cover.py` does both and prints `open` or `closed` (as root):

```sh
python3 lens-cover.py          # open (exit 0) / closed (exit 1)
```

Checked on the device: bit 9 reads 0 with the cover open and 1 with it closed (the kernel's meaning, 1 = covered).
The sensor keeps streaming with the cover closed (a dark frame). Changes also arrive as `EV_SW` events on the same
device, for an application that wants to react instead of polling.

The microphone switch goes the other way: bit 4 reads 1 with the microphones on and 0 when they are muted. Muted, it
cuts them in hardware: the device tree says so, and [home-companion](https://github.com/m0s4ik/home-companion), which
reads the switch, recorded exact zeros on one device. The sound card's "Headset Jack" input has a bit 4 too, always 0
here: take the device that also has bit 9.

## libcamera

**libcamera 0.7.1 of trixie-backports** works (one device, 2026-11-11, installed by hand as below; `CAMERA=1`
installs the same packages):

```sh
# trixie-backports in /etc/apt/sources.list.d/ first (image/README.md#front-camera-optional); no Debian Mesa
apt install --no-install-recommends libcamera0.8/trixie-backports libcamera-ipa/trixie-backports \
	gstreamer1.0-libcamera/trixie-backports gstreamer1.0-tools
timeout -s INT 6 gst-launch-1.0 -e libcamerasrc ! video/x-raw,width=1280,height=960,format=RGBA ! \
	filesink location=/run/frames.rgba      # 4,915,200-byte RGBA frames one after the other: take the last one
gst-launch-1.0 libcamerasrc ! video/x-raw,width=2560,height=1600 ! fakesink num-buffers=60   # timing
```

The `simple` pipeline handler with the software ISP (`ipa_soft_simple`) picks up `qcom-camss` and debayers **on the
GPU** (EGL on freedreno, i.e. `mesa-freedreno`; the log says `EGL_VENDOR: Mesa Project`). From the DT's
`rotation = <180>` it sets both sensor flips, so the frame is **upright** (sensor format `SGBRG10_1X10`, ISP input
`1304x980-GBRG-10-CSI2P`). Auto exposure works (exposure 4-2022 lines, gain 0-511), and colours look
neutral without tuning (mean R/G/B 133/141/136 on a white-ish scene). Measured: 30 buffers of 1280x960 in 1.18 s
(about 25 fps), 30 of 2560x1600 in 2.1 s and 60 in 3.9 s (about 14 fps); full size uses about 80 MB of the 128 MB
CMA while streaming. Warnings that remain: no static sensor properties, no `s5kc505a.yaml` tuning (falls back to
`uncalibrated.yaml`), no camera sensor helper.

- **Without root**: dma-buf memory comes from `/dev/dma_heap/*`, `root:root 0600` by default. The udev rule
  `SUBSYSTEM=="dma_heap", GROUP="video", MODE="0660"` (`CAMERA=1` installs it as
  `/etc/udev/rules.d/70-camera-dma-heap.rules`) gives them to group `video`, which already has the media, video and
  sensor nodes. The GPU debayer also needs group `render` (`/dev/dri/renderD128`): with `video` only, libcamera fails
  with `eglInitialize fail` and "Failed to start the camera: No such device". So a service that uses the camera
  wants `SupplementaryGroups=video render` (tried: a user without privileges in both groups streams 2560x1600).
- **Without `cma=`** the kernel reserves 32 MB, and full size fails: `dma-heap allocation failure`, kernel `cma: ...
  alloc failed, req-size: 3000 pages, ret: -16`; ask for 1280x960 then. With `cma=128M` the kernel logs `cma:
  Reserved 128 MiB` (`CmaTotal: 131072 kB` in `/proc/meminfo`); boot time is unchanged and so, in practice, is
  `MemAvailable`, since the kernel lends free CMA pages to movable allocations until a driver needs them. 64M and 96M
  are not tried.
- The GPU debayer leaves a one-pixel border in the wrong colour (first row, first and last column, measured at
  1280x960): crop it if it matters.
- `multifilesink location=… max-files=1 next-file=buffer` wrote nothing with 0.7.1 (no error; not investigated):
  use `filesink` as above. `libcamerasrc` has no `num-buffers`; `fakesink num-buffers=N` ends the pipeline.
- **trixie's own 0.4.0** debayers on the CPU (about 10.6 fps at 2560x1600, a slight green cast) and does not use the
  flips: with jethac's driver without flip controls its frames are upside down (`videoflip method=rotate-180` turns
  them). With this driver it would have to follow the Bayer order that changes with the flips, which 0.4's `simple`
  pipeline does not do for the video node: expected to fail at stream start (from reading its code, not tried). Use
  0.7.
- `CAMERA=1` installs the packages above (20 with their dependencies), not `gstreamer1.0-plugins-base` or `-good`
  (`videoconvert`, `videoflip`, `multifilesink`): they pull X11 libraries, cairo, PulseAudio and more (+93 packages,
  ~110 MB; no Mesa). On a device that already has them (`AIRPLAY=1`) they are there.

## Credits and licence

The driver is **jethac's** ([jethac/lenovo-thinksmart-view](https://github.com/jethac/lenovo-thinksmart-view),
commit `fe9c0a58`, `kernel/patches/0402-media-i2c-add-samsung-s5kc505a-sensor-driver.patch` plus `0404`, by Jetha
Chan). `s5kc505a.c` started as the file those two patches create (sha256 `d044ecca…07946fe25`); this repository adds
the horizontal and vertical flip controls (register 0x0101) with the Bayer order that follows them, so that libcamera
can turn the upside-down read-out in the sensor, and corrects what an error left behind: after one failed stop or
power-up the camera starts again, and settings the sensor did not take are not the ones the driver declares (tried on
this kernel with a simulated sensor, not on a device). `git log driver/s5kc505a/s5kc505a.c` has the changes. It is
**GPL-2.0-only** like the other drivers here (header `SPDX-License-Identifier: GPL-2.0`); the binding
(`0401`) is `GPL-2.0-only OR BSD-2-Clause`. The device tree patch follows jethac's `0403`, rewritten for the 7.1.3
source (the original does not apply to it) and with `rotation = <180>` instead of 270; it is **BSD-3-Clause**, like the
device tree source it changes (SPDX line at the top of the patch). Register tables, I²C
address and power sequence were decoded by jethac and rickx
([rickx/ubuntu-thinksmart research/camera](https://github.com/rickx/ubuntu-thinksmart/tree/main/research/camera))
from Lenovo's sensor library.

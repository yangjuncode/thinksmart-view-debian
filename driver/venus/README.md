# Venus video decoder module

The ThinkSmart View's SoC has a hardware video codec block, **Venus**, with its own firmware (`venus.mdt`, version
VIDEO.VE.4.2, loaded from the device's `modem` partition by `msm-firmware-loader`). The kernel driver `qcom-venus`
exposes it as two standard V4L2 memory-to-memory devices:

| Device | Name | Formats |
|---|---|---|
| decoder | `qcom-venus-decoder` | in: H.264, HEVC, VP8, VP9, MPEG-2, MPEG-4 Part 2, H.263, VC-1, Xvid; out: NV12 (and a Qualcomm compressed format) |
| encoder | `qcom-venus-encoder` | H.264, HEVC, VP8, MPEG-4, H.263 |

GStreamer uses them through `v4l2h264dec`, `v4l2h265dec`, `v4l2vp9dec`, … (`gstreamer1.0-plugins-good`), ffmpeg through
`h264_v4l2m2m` and friends.

## Why a rebuilt module

With the `venus-core` of the postmarketOS 7.1.3 kernel the probe fails:

```
qcom-venus 1d00000.venus: Unsupported property: 0
qcom-venus 1d00000.venus: probe with driver qcom-venus failed with error -5
```

The firmware starts and answers the init with the list of what it supports; the msm8953-mainline 7.1.3 tree carries a
rewritten `hfi_parser.c` that reads that list with the wrong sizes, loses alignment and rejects it. Mainline Linux
(7.0, 7.1, 7.2 and master) keeps the older parser, with two fixes from 2026 (`a51cea23e409` and `bd595b745eb7`,
"fix payload size …"), and rickx's 6.19 kernel decodes video with the same firmware.

[`hfi_parser.patch`](hfi_parser.patch) replaces the 7.1.3 `hfi_parser.c` with the mainline one (master after
`bd595b745eb7`), adapted to the 7.1.3 headers (the `IS_V1` codec filter instead of the newer codec blacklist,
`hfi_platform_get_codecs()`, `plane_info` as a flexible array). Only `venus-core` changes; `venus-dec` and `venus-enc`
of the kernel package are used as they are.

## Measured on our device

1080p30 H.264 High (300 frames, GStreamer `filesrc ! h264parse ! <decoder> ! fakesink sync=false`):

| Stream | `v4l2h264dec` (Venus) | `avdec_h264` (software) |
|---|---|---|
| no B-frames | 1.2 s, 0.5 s of CPU | 2.2 s, 8.3 s of CPU (all four cores) |
| B-frames (3) | all 300 frames, in order; **the pipeline then hangs at end of stream** | 2.5 s, 11.2 s of CPU |

B-frames decode fine: every frame comes out, in presentation order. What hangs is the drain at the end of a file: after
the last frame the decoder never reports the end of the stream (`V4L2_DEC_CMD_STOP` gets no last buffer), so the
pipeline waits forever. Live streams (AirPlay mirroring, cameras) never drain, so they are not affected; for files use
a timeout or the software decoder. rickx saw streams with B-frames stall at frame 0 through ffmpeg's `h264_v4l2m2m`
(6.19 kernel); through GStreamer they do not.

## Building

Same toolchain, kernel source and `.config` as the speaker driver: follow steps 1-3 of
[driver/tas5782m/README.md](../tas5782m/README.md#building-for-the-postmarketos-713-kernel) (kernel source in
`/tmp/linux-7.1.3`), then, from the root of this repository:

```sh
cp /tmp/linux-7.1.3/drivers/media/platform/qcom/venus/*.[ch] driver/venus/
patch -d driver/venus -p1 < driver/venus/hfi_parser.patch
make -C /tmp/linux-7.1.3 -j"$(nproc)" ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 KBUILD_MODPOST_WARN=1 M="$PWD/driver/venus" modules
/sbin/modinfo driver/venus/venus-core.ko        # vermagic "7.1.3-msm8953 SMP preempt mod_unload aarch64"
cp driver/venus/venus-core.ko image/parts/
```

`image/build.sh` installs `image/parts/venus-core.ko` over the kernel package's
`kernel/drivers/media/platform/qcom/venus/venus-core.ko` when it is there; it is optional (without it the image builds
and has no hardware video decoder). The CI builds it too (artifact `venus-core-7.1.3-msm8953`).

On a running device: copy the module over
`/usr/lib/modules/$(uname -r)/kernel/drivers/media/platform/qcom/venus/venus-core.ko` (keep the old one), `depmod -a`,
then `rmmod venus_dec venus_enc venus_core; modprobe venus_core` (or reboot). `/dev/video*` appear, named as above in
`/sys/class/video4linux/*/name`.

## MSM8953 drain investigation on 81, 2026-12-16

The kernel source tested was msm8953-mainline/linux v7.1.3-r0, commit
7213855948c70fd165356526f1de1c3b6bf4d554. The device tree reports qcom,msm8953-venus.
A temporary trace of vdec_buf_done and the return of venus_helper_find_buf recorded 150 non-empty
capture completions per file followed by an empty capture completion with tag 0, HFI flags 0x1
and V4L2 flags 0x100000 (LAST). The table records separate runs with GStreamer 1.26.2.

| Input | fakesink sync | Buffer lookup at LAST | Pipeline exit |
| --- | --- | --- | --- |
| 1080p without B-frames | false | found | EOS |
| same file | true | NULL | timeout |
| 1080p with B-frames | false | NULL | timeout |
| Gallery flower | true | NULL | timeout |

The V4L2 trace shows index 0 still carrying a normal frame or awaiting requeue in the failing cases.
The existing missing-buffer branch exits before queuing the EOS event. Firmware did signal completion.

[vdec-eos.patch](vdec-eos.patch) is an experimental decoder-only change. It defers a missing empty
LAST with tag 0 during a drain to the next capture QBUF. It keeps the extra state in the decoder
allocation so the shared venus_inst layout stays unchanged. Streamoff clears the pending flag.
This requires another QBUF after EOS. A client holding every remaining buffer can still stall.
Concurrent QBUF, streamoff, seek and resolution changes require hardware validation.

To reproduce the compile check with a prepared kernel tree, set K to the kernel source directory
and run from this repository root. This builds in a fresh temporary directory without installing.

~~~sh
D=$(mktemp -d)
cp "$K"/drivers/media/platform/qcom/venus/*.[ch] "$D/"
patch -d "$D" -p1 <driver/venus/vdec-eos.patch
printf '%s\n' 'obj-m := venus-dec.o' 'venus-dec-objs := vdec.o vdec_ctrls.o' >"$D/Makefile"
make -C "$K" LOCALVERSION= ARCH=arm64 LLVM=1 KBUILD_MODPOST_WARN=1 M="$D" modules
modinfo "$D/venus-dec.ko"
~~~

The local Clang 23 compile produced the expected vermagic. The device kernel used Clang 22.
The build lacked Module.symvers and vmlinux, so symbol resolution and module BTF remain unchecked.
The Clang 23 build was never loaded. The separate Clang 22 trial below used a temporary module only.

Run [venus-eos.sh](../../desktop/tests/venus-eos.sh) on 81 with the expected frame count followed
by MP4 paths. Allow more time than the longest clip. It checks the 1.26.2 decoder debug messages,
EOS and normal process exit. The display and audio sinks need separate playback tests.

### Temporary decoder trial on 81

With Debian Clang and LLD 22.1.8 and pahole 1.30 the unpatched decoder's .text matched the
packaged module byte for byte (SHA-256 7a21c14b2bacb215662bc823094e2d4f40e5b1cb8f8b99ec701a813dad0d6eab).
The test build used the device's /sys/kernel/btf/vmlinux for split BTF. The full build-time
Module.symvers was unavailable. A local index mapped all 122 imports to live kernel exports
and module owners with CONFIG_MODVERSIONS disabled. This does not verify symbol namespaces,
export restrictions or ABI compatibility by itself. The module loaded without forcing it.

The unsigned test module (SHA-256 09228ce51b4799a962f93acd83ebac03b987e9ba75ca4a9c1c29d6942e92dfd9)
passed six runs of the three-clip, two-clock matrix on 81. All 36 pipelines decoded 150 frames,
reported EOS and exited normally. The original packaged driver passed one of six previously.

Gallery still failed to loop. With the test module present throughout the isolated run, the
video process held /dev/video1 and its PLAYING graph contained v4l2h264dec. The graph changed
from PAUSED to PLAYING at 6.28 s and back at 11.16 s. The final 41 of 46 video crop samples
were identical. Investigate seek and preroll after the first drain separately. A successful
single-file pipeline exit is insufficient evidence for loop playback. The stock module was
reloaded and its on-disk digest was unchanged. Keep Gallery's software fallback.

### Gallery seek trial on 81

Apply [vdec-seek.patch](vdec-seek.patch) after vdec-eos.patch in the Venus source directory.
Apply [gst-v4l2-flush.patch](gst-v4l2-flush.patch) at the root of gst-plugins-good 1.26.2.
Both patches are experimental. Keep the rebuilt video4linux2 plugin isolated to the test
process with a private GST_REGISTRY and GST_PLUGIN_SYSTEM_PATH_1_0 containing the rebuilt
plugin and symlinks to the remaining system plugins. Exclude the stock video4linux2 plugin.
Check the Filename line from gst-inspect-1.0 v4l2h264dec before launching the test.

The unchanged plugin rebuilt from source reproduced the stall after one PLAYING graph.
STREAMOFF released a capture memory group. Its synchronous callback attempted to requeue
while flush held the pool lock. Blocking that handler around STREAMOFF lets STREAMON refill
the queue. With this change alone both queues restarted but output stopped at 150 frames.
CAPTURE restarted before OUTPUT and the Venus capture setup returned early. The seek patch
submits the initial capture buffers on MSM8953 when OUTPUT restarts in this order.

With both changes and the EOS patch, a 13-sample trial produced three hardware PLAYING graphs
and 380 decoded frames. A 46-sample trial produced eight starts, 1187 decoded frames and 33
different video crops. All 46 observations showed the player holding /dev/video1. The new
module passed 30 single-file EOS trials with the system plugin. Test concurrent flush,
resolution changes, other capture devices and long playback before system-wide use.

Run python3 desktop/tests/gallery-loop.py alongside multitouch.py in an idle upright Wayland
session with uinput access. It launches a separate Gallery process, taps Play, and checks
GStreamer graphs, frame counts and movement near the end of the sampling interval. It
bypasses the desktop launcher and leaves the installed driver and plugin selection to the caller.

### Dynamic resolution and concurrent decode

Generate an Annex B test stream on the build host in an empty directory.

~~~sh
for size in 640x360 1280x720; do
    ffmpeg -v error -f lavfi -i testsrc2=size=$size:rate=15 -frames:v 30 \
        -c:v libx264 -preset veryfast -bf 0 -g 15 -f h264 "$size.h264"
done
cat 640x360.h264 1280x720.h264 640x360.h264 >drc.h264
~~~

Copy drc.h264 to the device. Run bash desktop/tests/venus-resolution.sh drc.h264 with the
plugin environment above. For concurrent operation start the screen and media soak first.
On 81, while a 1080p30 stream was decoding, the second pipeline delivered 30 buffers per
segment with both sink clock settings and exited with EOS. The negotiated DMA buffer height
for 360 lines was 368. A single 640x360 segment correctly failed the test. This checks
buffer delivery and renegotiation, leaving visible crop and simultaneous seek untested.

### Optional playback installation and rollback

The December 16 test build uses VENUS_PLAYBACK=1 with DESKTOP=1 and DESKTOP_SHELL=mobile.
The default is off. Put venus-core.ko, venus-dec.ko and libgstvideo4linux2.so in PARTS_DIR.
The installer pins the three tested binaries by SHA-256. A rebuild that changes any digest
needs fresh compatibility testing before revising the pins. The module is unsigned and
out of tree. It affects all decoder clients. The packaged decoder stays on disk.

For a mounted 7.1.3-msm8953 root with the tested core already installed, run the following
from the extracted playback bundle. Set ROOT to the mount directory. Run depmod with a
host kmod supporting the target module format or use depmod inside the target chroot.

~~~sh
bash install-playback.sh "$ROOT" .
depmod -b "$ROOT" -a 7.1.3-msm8953
~~~

Run thinksmart-venus before a GStreamer client command to select the private plugin set.
The command uses a separate registry and links to the system plugins present at installation.
Repeat installation after adding plugins. The Debian V4L2 plugin remains the default outside
the wrapper. The new plugin was built without libv4l2 and GUdev. Use the Debian plugin for
camera applications. The image includes no proprietary Gallery binary. On 81 the user entry
runs /usr/local/bin/thinksmart-venus env GTK_A11Y=none GDK_BACKEND=wayland followed by the
existing Gallery executable and arguments. Already running instances retain their old settings.

To roll back on 81, restore the saved user launcher first. Stop playback and confirm the
module reference count is zero. Keep the original kernel directory intact. These commands
restore the packaged decoder without restarting the desktop. They leave the unused private
plugin files available for a later trial.

~~~sh
set -eu
test "$(uname -r)" = 7.1.3-msm8953
backup=/var/backups/thinksmart-venus.4U4MsR
cp -a "$backup/nsgo-gallery.desktop" /root/.local/share/applications/
test "$(cat /sys/module/venus_dec/refcnt)" = 0
mv /usr/lib/modules/7.1.3-msm8953/updates/venus-dec.ko "$backup/"
depmod -a 7.1.3-msm8953
modinfo -n venus_dec | grep '/kernel/drivers/media/platform/qcom/venus/venus-dec.ko$'
rmmod venus_dec
modprobe venus_dec
~~~

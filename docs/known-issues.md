# Known issues and open work

## Audio

- **dmix** works only with the rebuilt q6asm modules ([driver/q6asm](../driver/q6asm/README.md), v0.5): on the
  stock ones `hw_ptr` stays at 0 and `aplay` on dmix never finishes draining, so one program plays at a time.
  The [shared speaker option](../image/README.md#shared-speaker-playback) routes speaker and default through dmix for clients using the same UID. Direct hw clients remain exclusive.
- **24-bit playback is silent**: the card offers S16_LE and S24_LE, but with S24_LE the speaker plays nothing (no error).
  Anything decoded to 32 bit (GStreamer's `avdec_*`, ffmpeg) was converted to S24_LE by the plug and came out silent.
  Since v0.3-rc3 `/etc/asound.conf` converts everything going through `speaker` (and `default`) to S16_LE
  (`speaker_hw`); programs that open `hw:0,0` directly must use S16_LE. Where the 24-bit path breaks (q6asm, the DSP or
  the amplifier's 32-bit I2S word) is not known yet; driver/q6asm does not change formats.
- **Speaker start-up pop or missing first words (mitigated, root cause open)**: on CD-18781Y, a 3.4 s test sentence sometimes starts
  distorted even when all 81,600 mono samples were synthesized before playback and the player reports no underruns.
  Five fixed-seed renders were byte-identical. Replaying the same file through `pw-cat` also showed onset loss.
  In three alternating pairs, the first-half acoustic envelope correlation with the source (5 ms RMS windows,
  aligned on the second half) was 0.862–0.884 without priming and 0.929–0.950 with one second of leading silence.
  These are onset diagnostics, not a measure of pop loudness. Monitoring the speaker port itself can wake the device.
  Keeping the output running helped, but is not an idle policy. Setting `standby_ms=-1` alone did not reliably
  preserve the onset after the PCM closed. Both experiments were reverted; the driver default is 3000 ms.
  The [amplifier driver](../driver/tas5782m/README.md) can take about 550 ms to reload firmware, but the exact
  source of the pop is unconfirmed. The system fix below primes only a cold output, holds the first frames
  until ready, keeps the output warm briefly between streams, then releases it on idle; it does not prepend
  silence to any application request.

  Shipped with VOICE_AEC=1: `thinksmart-speaker-prewarm` (voice/speaker-prewarm.cpp, a root user service) keeps a
  silent stream linked to `thinksmart.aec.sink`. The stream is connected but inactive while the device is idle;
  when an application output stream appears the helper activates it so the amplifier path starts running, and
  publishes through the default PipeWire metadata whether the hardware PCM has been continuously RUNNING for
  one second. The prewarm hook in `thinksmart-voice.lua` holds back the linking of a cold stream targeting
  `thinksmart.aec.sink` until then (four-second timeout as a safe fallback, cancelled streams are released
  within one polling interval); a warm stream links immediately. After 60 seconds without a running application
  stream the silent stream is paused again and the normal suspend policy closes the PCM. The helper polls only
  while engaged: fully idle it writes no metadata and its timer is disarmed, registry and node state events
  wake it. There is no fade-in and no volume change anywhere. This does not cover direct ALSA or resuming an
  already linked paused stream.

  Validated first as a temporary on-device trial (not shipped): WirePlumber deferred linking a new playback
  stream to `thinksmart.aec.sink` until a zero stream had kept the hardware PCM running for one second, and the
  next stream linked immediately. Both low-gain test sentences sounded normal to the listener; the acoustic
  recordings were inconclusive. Differences in the shipped version: the silent stream starts inactive instead
  of running briefly at helper startup, a cancelled stream stops waiting instead of holding the link until the
  timeout, and a fully idle helper does not poll. The revised helper passed silent cold, warm, idle and second
  cold tests. During a simultaneous manual restart, a missing prewarm node caused a four-second fallback;
  restarting the helper after WirePlumber was ready restored prewarming. To remove temporary test overrides,
  stop the transient prewarm helper, unmount only the trial bind layers on
  `/usr/share/wireplumber/scripts/thinksmart-voice.lua` (check `findmnt` after each), then restart the root
  user's `wireplumber.service`.
- **Amplifier power-up**: after a stream the amplifier is muted and goes to standby `standby_ms` later (default 3 s,
  see [driver/tas5782m/README.md](../driver/tas5782m/README.md)). The first sound after standby still needs ~0.5 s for
  the DSP firmware to load, which swallows short sounds: start them with ~600 ms of silence, raise `standby_ms`, or keep
  the pcm open. Sounds within `standby_ms` of the previous one start at once.
- **A sound that is missing, wrong or at full volume** can be a write to the amplifier that did not get through. The
  driver repeats those that fail and says in the log when it did not manage: `journalctl -k | grep tas5782m`
  ([what the lines mean](../driver/tas5782m/README.md#when-writes-to-the-chip-fail)). Not seen on a device yet.
- **Playback does not restart after a stop or an underrun** (stock q6asm modules): after `snd_pcm_drop()` or an
  underrun followed by `snd_pcm_prepare()`, playback does not restart (nothing reaches the DSP) or the driver sends
  bogus buffers, depending on the period size; an underrun itself is never detected, and drain ends only on its
  timeout. A fix is in [driver/q6asm](../driver/q6asm/README.md): the two modules rebuilt with three patches,
  optional, v0.5, tested on a device. Without them: keep the pcm open and fed (silence when there is nothing to
  play), or close and reopen it instead of dropping and preparing.
- **The end of a sound is missing, or a short sound is not heard at all**: the driver plays only whole periods, with the
  rebuilt q6asm modules too, and the drain of such a sound ends with an error after its timeout. A program that plays
  completes its last period with silence, and adds 30 ms more if it closes the pcm right after the drain. `aplay` does
  the first by itself; `ffmpeg -f alsa`, `mpg123` and `mpv` do not. From a shell: `ffmpeg -i FILE -f wav - | aplay`
  ([details](../driver/q6asm/README.md#what-it-does-not-fix)).
- **Sound in fragments from a program with a small buffer** (rebuilt q6asm modules): the DSP takes 20 to 30 ms ahead,
  and a buffer that is not longer than that is always empty. Use at least 40 ms, filled before the start; for SDL 2,
  blocks of 2048 frames ([details](../driver/q6asm/README.md#what-it-does-not-fix)).

## Wi-Fi

- **ath10k key install timeouts**: rickx reports drops on every group key renewal without his ath10k patch. On our
  device it did not happen: about 11 hours of journal (then still persistent) showed no drop on a key renewal. The one drop seen was
  a roam between two access points: `failed to install key ... -110` while leaving the old one, then a reconnect within
  about 3 s. The patch (report success when the key install times out) would not prevent that and could leave the
  link silently broken if it fired on a new association, so it is **not used**. If drops on key renewal ever show up
  (`failed to install key` followed by `deauthenticating` with no roam), a patch limited to the group key and to
  -ETIMEDOUT can be built with the clang recipe of the TAS5782M driver.
- **Fast roaming (802.11r, FT-PSK): associated but no traffic**: reported in
  [issue #2](https://github.com/m0s4ik/thinksmart-view-debian/issues/2), not reproduced on our device. During an FT
  transition between two access points ath10k logs `failed to install key ... -110`, `failed to remove key ... from
  hardware (-110)` and `Got RX ind from invalid peer`; the reassociation succeeds and wpa_supplicant reports
  `COMPLETED`, but no IP traffic passes until the connection is brought up again (`nmcli connection up <name>`). The
  timeout comes from the QCA9379 firmware not answering the key removal in time, so a real fix belongs upstream in
  ath10k. Workarounds for a device that stays on a desk: use the network without FT (plain WPA-PSK), so that a
  transition is a normal reconnection, or reconnect when the interface is associated but the gateway does not answer.

## Boot

- **Boot time**: about 9 s (`systemd-analyze`) since v0.6 with lk2nd 23.1, which the installation script writes, about
  11 s with the older lk2nd; about 14 s in v0.4 and v0.5. Up to v0.3 the postmarketOS initramfs lost 10 s waiting for
  `/dev/fb0`, which cannot appear there (no modules in it); since v0.4 `deviceinfo_no_framebuffer=true` on the
  kernel command line skips the wait, with no change to the initramfs ([boot.md](boot.md#kernel-command-line)). The
  largest pieces left are in files the image takes as they are: ~2 s before the initramfs's udev starts (it ends at
  `random: crng init done`; gone with lk2nd 23.1), `check_keys` (~1 s, a `sleep 1`) and the sub-partition mapping (~1 s): all in the initramfs, not planned yet.
  The 2.5 s of `msm-firmware-loader.service` are 0.3 s since v0.6. Timeline in [boot.md](boot.md#boot-time).
- **Open: a slow boot now and then** (85 s once in v0.4, 62 s once in seven boots on 2026-12-09). The second one
  has the same signature as the first, described below: normal up to ~1 s of kernel time, then everything bound by
  the CPU many times slower (`Run /init` at 30 s instead of 0.9 s), and full speed again at `remoteproc0: adsp is
  available` (59 s). It started in the kernel, before userspace, so the v0.6 boot changes are not involved; the boot
  report recorded it (CPU benchmark 17-46 ms against 17-25 ms, frequencies as usual). The device ends up working
  normally either way. The first one:
- **One slow boot (85 s), seen once** (about ten boots since the framebuffer-wait fix, all
  13.1-14.1 s). Compared with the journals of normal boots (kernel timestamps), it is identical up to ~0.95 s; from
  there the CPU was slow: steps bound by the CPU took 18-27 times longer, those bound by I/O ~1.5 times, and only in
  that boot systemd logged more than a second of CPU time for trivial units (`modprobe@configfs.service: Consumed
  1.296s CPU time`). 8 CPUs online, as in the other boots; no thermal or throttling messages (temperatures were not
  logged then). In that boot `cpufreq-dt` came online (0.952 s) before the late initcalls `clk: Disabling unused
  clocks` and `PM: genpd: Disabling unused power domains` (1.008 s); most boots have the other order (unused clocks
  off at ~0.87 s, cpufreq at 0.96-0.98 s), but the boot report has since seen the slow boot's order in roughly one
  boot in four or five without a slow boot (cpufreq 1.0019 s, unused clocks off 1.0082 s, boot 13.4 s): the order is
  not sufficient. Speed came back abruptly at 81.555 s, at `remoteproc0: adsp is available`; nothing in the log says
  what changed. Most likely a probe-order race between cpufreq-dt/CPR and the clean-up of unused clocks and power
  domains that left the CPUs clocked from a slow source: not proven. Not related, as far as the logs show: the camera
  DTB's `rotation`, `kernel.panic` set at run time, `modprobe -i`. It came right after the first camera session
  (captures, then a warm reboot), which cannot be excluded, but two reboots after captures were normal. Side effect:
  the `/boot` device came up after the 15 s `x-systemd.device-timeout` of fstab and `/boot` was not mounted
  (`systemctl start boot.mount` mounts it once the device is there); since v0.4 the timeout is 90 s (on an older
  device edit `/etc/fstab` as in [image/README.md](../image/README.md#upgrading-without-reflashing)).
  **If it happens again**, the boot report has recorded it: `journalctl -t thinksmart-boot -p warning` lists the
  `SLOW` boots, each followed by the samples taken while it was slow, the CPU clock state and the order of the two
  kernel messages ([boot.md](boot.md#boot-report)). Copy that journal somewhere else before rebooting: it is in RAM.
- **A device that worked stays black after a power cut and does not join the network** (the generic image v0.6-rc1):
  the disk can be damaged in a way that the check made at every boot does not dare to repair without asking. It waits
  for a key, for ever, and nothing on the screen says so. A minute after plugging the device in, press **Volume Up**:
  Debian starts. Not in the first half minute: if the key is already down when the initramfs looks at the keys, it
  stops the boot until the power is cut again. The damage is still there, and every boot asks again until it is
  repaired, from Debian, as root:

  ```sh
  sync; echo u > /proc/sysrq-trigger       # from here on nothing is written to the disk
  e2fsck -fy "$(findmnt -no SOURCE /)"     # files that lost their name go to /lost+found
  echo b > /proc/sysrq-trigger             # restarts at once
  ```

  From v0.6 on, the images made with `fetch-parts-mirror.sh`, like the generic one, repair the disk by themselves and
  go on: `journalctl -t thinksmart` tells when they did. All this was tried with whole images in a virtual machine,
  damaged on purpose, and with a virtual keyboard, **not on a device**. An image made with the initramfs of a
  device (`fetch-parts.sh`; all those before v0.6) stops in the same way, but sees no key: there the way out is to read
  the partition over EDL (`edl r system system.img`), repair the second partition inside that file on a Linux computer
  (`losetup -P --show -f system.img`, then `e2fsck -fy` on its `p2`) and write it back (not tried).
- lk2nd supports a **single entry** in `extlinux.conf`.
- **Volume Up at power-on is not a rescue path**: with a rescue boot image written to the `recovery` partition,
  holding Volume Up at power-on did not boot it (tried once on one device, 2026-11-11: black screen, no Linux; cause
  unknown). EDL ([flashing.md](flashing.md#going-back)) is the tested way back; lk2nd's fastboot (`fastboot boot`) is
  not tried yet.
- `kernel.panic` is 0 and there is no watchdog device: after a kernel panic the device stays stopped until the power
  is cut.
- Harmless messages: `Failed to set OPP config` on cpu0, `psci: failed to set PC mode`. Now and then (one boot in
  seven with v0.6, where udev starts earlier; reported on FT8201 units too) two `WARNING: drivers/clk/qcom/clk-rcg2.c:136`
  with `pclk0_clk_src: rcg didn't update its configuration` while the panel driver probes: the display comes up as usual.
- **Suspend works** (`systemctl suspend`, s2idle, the only mode the kernel offers): screen off, under 0.5 W at the
  wall (a smart plug with 1 W resolution reads 0 W, against ~1 W idle with the screen on), Wi-Fi off. **Vol+ and Vol−
  wake it** within a second or two, and so does an RTC alarm (`rtcwake -m freeze -s <seconds>`); Wi-Fi reconnects by
  itself a few seconds later. Tested on 2026-11-04. Logged at suspend, harmless: ath10k `failed to install key ...
  -110` while leaving the access point. A program that uses the camera should close it first ([below](#camera)).
- **`poweroff` turns the device back on** about 25 s later while the power supply is plugged in: there is no battery
  and no power button, so the PMIC takes the supply itself as a power-on event (CBLPWR_N). For "off" in daily use,
  suspend it instead (above): a volume key brings it back. To switch it off for unplugging, run `systemctl halt`
  (the screen goes black and nothing restarts), then unplug the supply; wait ~30 s before plugging it back in. An experimental module that keeps `poweroff` off is in
  [driver/thinksmart-poweroff](../driver/thinksmart-poweroff/README.md), not tested yet.
- **No battery-backed clock**: until `systemd-timesyncd` gets the time from the network, the clock starts from the
  last saved time, so the first lines of each boot in the journal can carry an old date.

## Screen

- `/dev/fb0` (fbdev emulation) has no vsync and no double buffering. For tear-free drawing use DRM/KMS with page
  flipping through the GPU (the reduced Mesa, EGL/GBM); a program must then be DRM master of `/dev/dri/card0` (root,
  or the `video` group with nobody else holding it).
- Landscape orientations from the accelerometer are derived from its axes ([hardware.md](hardware.md)), not verified.

## GPU and web layer

- **freedreno looped forever on buffers too big for the GPU's own memory** (Adreno 5xx, GMEM tiling; 136 KB on the
  Adreno 506). The GPU draws a picture in bins that fit there; when not even the smallest bin did, `calc_nbins()` kept
  adding bins forever: the thread spun at 100 %, the page hung. In every Mesa up to 26.3.3 and in Mesa's main branch
  (checked 2026-12-25). **Fixed in `mesa-freedreno`** by two patches of ours:
  - [0001](../image/mesa-patches/0001-freedreno-count-depth-stencil-MSAA-once-in-GMEM-sizing.patch), from 26.3.0-2
    (v0.5): `gmem_key_init()` counted the depth/stencil buffer's MSAA samples twice (`layout.cpp` already includes
    them), so a page with 4x MSAA and depth was always too big. Seen with WebKit's GPU 2D canvas, WebGL and, with WPE
    2.54, some ordinary Home Assistant dashboards. Root cause found by lzl51230
    ([rickx/ubuntu-thinksmart#5](https://github.com/rickx/ubuntu-thinksmart/pull/5)). On the device, a 1280x800 FBO
    with 4x MSAA and Z24S8: 60 frames in 0.5 s with the patch, a hang without.
  - [0002](../image/mesa-patches/0002-freedreno-render-to-memory-when-no-bin-fits-in-GMEM.patch), from 26.3.3-2
    (v0.6): what really is too big is drawn straight to memory, without bins. With 4x MSAA and depth that is four
    RGBA8 colour buffers, two RGBA16F or one RGBA32F, as a WebGL 2 page with several render targets may ask for. Checked
    with Mesa's simulated GPU (the commands, not the picture), **not on a device**.

  **From 26.3.3-2 on, drop `FD_MESA_DEBUG=sysmem`** (everything straight to memory) wherever you set it. With older
  packages it is still the workaround: up to 26.3.0-1 for any page, with 26.3.0-2 and 26.3.3-1 for WebGL pages with
  several or heavy colour buffers. It is also worth a try on a page that hangs the GPU itself (a heavy WebGL page did,
  once, with 26.3.0-2; the kernel recovered it). **In the browser's environment only**, never system-wide.
- **Debian's Mesa replaces ours if a package asks for it**: `mesa-freedreno` provides `libgbm1` and `libegl-mesa0`
  and conflicts with Debian's Mesa, so apt never installs both; but a package that needs Debian's exact versions
  (`libgbm-dev`, pulled by many `-dev` packages) makes apt propose removing `mesa-freedreno` and installing Debian's
  Mesa 25 with LLVM. Seen on a device while installing build dependencies. Check apt's list of removals, and build
  software for the device elsewhere; to go back, `apt install --no-install-recommends ./mesa-freedreno_*_arm64.deb`.
- **WPE WebKit 2.48** (Debian 13's own) cannot use Mesa 26 (`egl: failed to create dri2 screen`): the web layer
  uses our 2.54 backport (`image/build-wpe.sh`).
- **WebKit's sandbox does not see `/opt`**: Mesa and anything the web process loads must live under `/usr`; that is
  why the image installs Mesa as a package in `/usr/lib/aarch64-linux-gnu` since v0.3.

## Video

On device 81, the NSGo Gallery flower clip with B-frames stalled on its first pass with Venus.
For a comparison, run each command separately in the Wayland session, press Play on the initially
paused Video page and observe for at least 45 seconds. Exit the first instance before starting the second.
Use a fresh graph directory for each run. Compare the PAUSED_PLAYING graphs and the video area over time.

```sh
NSGO_GALLERY_OPEN=Video GST_DEBUG_DUMP_DOT_DIR="$(mktemp -d)" /opt/nsgo-gallery/gallery
GST_PLUGIN_FEATURE_RANK=v4l2h264dec:NONE NSGO_GALLERY_OPEN=Video GST_DEBUG_DUMP_DOT_DIR="$(mktemp -d)" /opt/nsgo-gallery/gallery
```

The second process used avdec_h264 and looped repeatedly. Keep the override scoped to the test process
so other applications can use Venus. The Gallery sample is muted and does not test audio output.

The end-of-stream timeout also occurred in the [screen and media soak test](../desktop/tests/screen-av-soak.sh)
on device 81 with a 5-second 1080p30 Annex B stream without B-frames. Concatenating 36 or 480 copies into
one clocked pipeline produced continuous output until the end, then timed out waiting for EOS. One and two
copies with an unsynchronized fakesink exited normally. These runs also differ in sink and timing, so they
do not isolate a single cause. Keep a timeout even for long streams without B-frames.

On 81, a follow-up using the same 150-frame MP4 without B-frames, qtdemux, h264parse and v4l2h264dec
exited normally with fakesink sync=false. With sync=true, the decoder logged all 150 buffers and waited
for stop until the nine-second timeout. Adding a queue, disabling last-sample retention or converting to
I420 did not resolve the timeout. Both the B-frame 1080p sample and the Gallery flower clip timed out
with either clock setting. Follow-up tracing on 81 found a firmware EOS completion
with tag zero and a failed buffer lookup in the decoder. See the [trace findings and experimental patch](../driver/venus/README.md#msm8953-drain-investigation-on-81-2026-12-16).
The packaged decoder still exhibits this issue. Device 81 uses the [optional playback overlay](../driver/venus/README.md#optional-playback-installation-and-rollback).
The Gallery user launcher selects the private V4L2 plugin. Other clients retain the Debian
plugin and may still block when seeking. The previous launcher that forces software decoding
is backed up on the device. Cold boot verification remains pending.

- The video decoder `venus` of the 7.1.3 kernel package fails to start (-5, `Unsupported property: 0`): since v0.3-rc3
  the image replaces `venus-core` with the module of [driver/venus](../driver/venus/README.md) (optional part, without
  it there is no hardware decoder). With it, a stream with B-frames decodes but the drain at end of file hangs: give
  file playback a timeout. Live streams (AirPlay screen mirroring from an iPhone, tested) are not affected.
- The decoder rejects H.264 streams whose caps declare the sRGB transfer function (`not-negotiated`), which iPhones
  do when mirroring: override the colorimetry before the decoder, e.g. `h264parse ! capssetter
  caps="video/x-h264,colorimetry=(string)1:3:5:1" ! v4l2h264dec`.
- Decoded frames live in memory the CPU reads slowly: scaling or rotating them on the CPU (`videoflip`, `kmssink`)
  gives 5-8 fps at 1080p. Import them into the GPU instead (`glupload` of the dmabuf, `glvideoflip`, `glimagesink`):
  smooth playback. That takes GStreamer's GL plugins (`gstreamer1.0-gl`, not part of `AIRPLAY=1`) or an application
  that imports the dmabuf itself.
- GStreamer's GL elements on GBM pick a 10-10-10-2 EGL config by default, which turns the colours of an 8-bit
  (AR24) scanout buffer into noise: set `GST_GL_CONFIG=gst-gl-context-config,red-size=(int)8,green-size=(int)8,blue-size=(int)8,alpha-size=(int)8`
  (with `GST_GL_WINDOW=gbm GST_GL_PLATFORM=egl GST_GL_API=gles2`).

## Sensors

- Proximity is short-range: behind the cover glass it reads ~35 at rest, ~60-100 for a hand at 30 cm, ~100-170 at
  10 cm and over 1500 at 2-3 cm, with [settings to ask for](../driver/vcnl4000/README.md#proximity). Reliable for "a
  hand in front of the screen", not for "someone in the room". With the settings at boot, or the driver's own, it
  reads 0.
- Reading the light also lights the infrared LED of the proximity part, until two seconds after the last reading. The
  driver's 8 pulses per measurement may be too much for it, so `thinksmart-light.service` sets one
  ([more](../driver/vcnl4000/README.md#the-infrared-led)).
- The first light reading after a pause of two seconds is usually 0: read twice.

## Touch desktop

- The display service only blanks the panel; it never powers off or suspends the device. Use `wlopm --on "*"` (or ssh
  with `XDG_RUNTIME_DIR=/run/user/0 WAYLAND_DISPLAY=wayland-0`) if it is off and input does not wake it.
- labwc has built-in media-key bindings that call `amixer sset Master ...`; on this device that is the ALSA softvol
  control, not the amplifier's hardware volume. The desktop image clears those bindings in `rc.xml`. Do not remove the
  empty `XF86_AudioLowerVolume`/`XF86_AudioRaiseVolume`/`XF86_AudioMute` entries if the volume keys are used for Home
  or other appliance actions.
- Debian's rofi is an X11 client and runs through labwc's XWayland support. Its keyboard grabs are normal for an
  application launcher; do not treat them as a stuck touch screen.
- The FT8201 panel variant may lose touch when the panel itself is power-managed ([hardware.md](hardware.md)); if
  that happens on such a unit, use `blank_mode=backlight` in `/etc/thinksmart/screen.conf` until the panel driver is
  patched.

## Camera

- The camera does not change boot time: about 14 s with it as without it (13.1 s on the first boot of a written
  `CAMERA=1` image). The one slow boot seen after the first camera session points to the CPU clock, not to the
  camera: see [Boot](#boot).
- From v0.6 `CAMERA=1` installs **libcamera 0.8.0** (trixie-backports moved on from 0.7.1, which is what every
  camera result in these documents was measured with): the image builds and its checks pass, but 0.8 has **not been
  tried with this sensor yet**.
- No sensor tuning: libcamera 0.7.1 falls back to `uncalibrated.yaml` and warns about missing sensor properties and
  helper; colours are acceptable (neutral on a white-ish scene), not calibrated.
- The GPU debayer leaves a one-pixel border in the wrong colour (first row, first and last column): crop it if it
  matters.
- The sensor's flips change the Bayer order and keep the value the last program set (libcamera sets both): a raw
  capture sets them first ([driver/s5kc505a](../driver/s5kc505a/README.md#capturing-a-raw-frame)). They cannot change
  while streaming. trixie's own libcamera 0.4 does not follow the changing Bayer order (expected to fail at stream
  start with this driver, from its code, not tried): use the one from trixie-backports, as `CAMERA=1` does (0.8 since v0.6: frames at 1280x960 on one device, the
  picture not looked at; 0.7 before).
- With libcamera 0.7.1, `multifilesink` wrote no file (no error, not investigated); `filesink` works.
- **Close the camera before suspending**, and open it again afterwards. Nothing stops the sensor of a camera in use: it
  stays on while the device sleeps, and after the wake-up the frames probably do not come back, with no error, until
  the program closes the camera and opens it again (from the kernel's code and a simulated sensor, not tried on a
  device).
- The lens cover does not cut the sensor's power: software reads the switch before capturing
  ([lens cover](../driver/s5kc505a/README.md#lens-cover)).

## Not done yet

- The initramfs part of the boot time (entropy wait, `check_keys`, sub-partition mapping): it needs changes to the
  initramfs ([Boot](#boot)).
- Camera sensor tuning ([Camera](#camera)).
- A newer kernel (the image is frozen on 7.1.3).

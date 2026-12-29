# q6asm audio stream modules (v0.5)

**Device results for 0001-0003 only**: installed with `install-module.sh` on v0.4 (results below), then in a v0.5 image written to the device (2026-11-15: `restart-test.py --quiet` all ok). Optional: an image without these modules
uses the kernel package's ones, as v0.4 does.

`q6asm` (the client of the DSP's audio stream manager) and `q6asm-dai` (the ALSA PCM on top of it) of the 7.1.3
kernel, rebuilt out of tree with six patches. The rest of the audio stack (`q6core`, `q6afe`, `q6adm`, `q6routing`,
the machine driver, the TAS5782M driver) is the kernel package's, unchanged.

The complete 0001-0006 series targets `7.1.3-msm8953`. **Device testing of 0004-0006 is pending.**

## Why

On the stock modules a playback stream that is stopped and prepared again (`snd_pcm_drop()` then
`snd_pcm_prepare()`, or the recovery after an underrun) does not restart properly, and an underrun is never detected:
the stream stays `RUNNING` and `snd_pcm_drain()` only ends on its timeout. And dmix, which plays the ring like a DMA
buffer without moving `appl_ptr`, gets nothing to the DSP at all.

| Patch | Origin | What breaks without it |
|---|---|---|
| [`0001-…-wrap-the-position-of-a-full-ring-to-0.patch`](0001-ASoC-qcom-q6asm-dai-wrap-the-position-of-a-full-ring-to-0.patch) | upstream [`222d04cf55bc`](https://git.kernel.org/torvalds/c/222d04cf55bc), the unmodified commit (`Cc: stable`, not yet in 7.1.y) | the position is reported one frame short: an underrun is never detected, drain waits for its timeout; on capture the last frame of each period is held back |
| [`0002-…-Reset-PCM-positions-when-preparing-a-stream.patch`](0002-ASoC-qcom-q6asm-Reset-PCM-positions-when-preparing-a-stream.patch) | upstream [`54e89fab723d`](https://git.kernel.org/torvalds/c/54e89fab723d), the unmodified commit (`Cc: stable`, merged for 7.4, not yet in 7.1.y) | after a prepare ALSA restarts `appl_ptr` from 0 but `queue_ptr` keeps the old value: with 480, 2400 or 4800 frames per period nothing reaches the DSP any more (silent stall); with 960, 1440 or 1920 the driver sends hundreds of millions of bogus write commands until the transport refuses one. `dsp_buf` and `hw_ptr` also survive a re-prepare: the DSP is handed the ring from where the last run stopped (stale audio, and an out-of-bounds read if the new stream has fewer periods), the position is the previous run's until the first buffer returns (a spurious xrun); on capture up to that many stale periods |
| [`0003-…-play-a-free-running-ring-like-a-DMA-buffer.patch`](0003-ASoC-qcom-q6asm-dai-play-a-free-running-ring-like-a-DMA-buffer.patch) | ours, not upstream | buffers are handed to the DSP only when `appl_ptr` moves; a stream with `stop_threshold` at the boundary (dmix) never moves it, so nothing is played, the position stays at 0 and dmix never ends. With 0003 such a stream is fed like a DMA ring: the whole ring at start, then one period per write done. Streams with the default `stop_threshold` are unchanged |
| [0004](0004-ASoC-qcom-q6asm-dai-requeue-capture-reads-only-while-the-stream-is-alive.patch) | `isilweo/thinksmart-view-mainline`, `tsv-v7.1.3-r2.patch` | Capture completions can queue another read during stop. Check ALSA state under the PCM stream lock, including pause and suspend/resume. |
| [0005](0005-ASoC-qcom-q6asm-dai-track-and-tear-down-partial-stream-setup.patch) | `isilweo/thinksmart-view-mainline`, `tsv-v7.1.3-r2.patch` | Failed prepare can leave buffers mapped, a DSP stream open or routing configured. Track each step and reuse teardown on failure, re-prepare and close. |
| [0006](0006-ASoC-qcom-q6asm-validate-DSP-buffer-tokens-before-using-them.patch) | `isilweo/thinksmart-view-mainline`, `tsv-v7.1.3-r2.patch` | Stale read/write completions can index outside the period ring. Validate the ring and token before indexing, then check the DMA address before advancing the capture pointer. |

- **0001 must not be used without 0002.** On the stock modules an underrun goes unnoticed and the stream resumes by
  itself when data comes back. With 0001 the underrun is detected, the application prepares again, and without 0002
  that prepare stalls the stream or floods the DSP: xrun recovery would be worse than before.
- **0002 was ours first.** Until v0.5-rc1 it was two patches of ours (queue pointer in prepare; buffer index and hw
  pointer when mapping), found by reading the code and confirmed on the device (results below). The same fix, written
  independently for the Moto G10, was merged upstream as `54e89fab723d`; it replaced ours (same code, reset in a
  slightly different place: `queue_ptr` before the buffers are mapped instead of after the format block). **0003 is
  ours.**
- Apply 0004-0006 in order after 0003. These backports preserve the free-running dmix playback path in 0003.
  0004 and 0005 change `q6asm-dai` capture and stream lifetime. 0006 changes completion handling in `q6asm`.
  Build and install both modules **together**.

Already in 7.1.3, so not to be backported again: `cee3e63e7106` with `048c540ee76d` (STOP and EOS do not change the
stream state) and `4b4db09f283d` (a failed prepare keeps the audio client). Between 7.1.3 and Linus' master the only
other changes to these two files are a comment typo and `devm_kzalloc_obj` conversions.

## What it does not fix

- **24-bit silence**: nothing here touches formats. Expected unchanged; not retested.
- **The end of a sound that does not fill a whole period is never played.** The driver hands only whole periods to the
  DSP, and the rest stays in the ring: a sound shorter than a period is not heard at all, `snd_pcm_drain()` waits for
  its timeout and returns `-EIO`, and an underrun is not noticed. **A program that plays has to complete its last period
  with silence.** `aplay`, SoX, GStreamer and SDL do it by themselves. `ffmpeg -f alsa`, `mpg123` and `mpv` do not: with
  the periods that they choose on this card they lose up to 0.34 s, 0.1 s and 0.02 s. From a shell, `aplay` can do the
  playing: `ffmpeg -i FILE -f wav - | aplay`.
- **Drain returns about 20 ms before the end**: the position counts the periods that the DSP has taken, not those that
  it has played. A program that closes the pcm right after the drain adds at least 30 ms of silence to the sound.
- **Small rings play worse than on the stock modules.** The DSP takes 20 to 30 ms ahead. If that is the whole ring,
  every round is an underrun and almost nothing is heard; the stock modules do not notice underruns, and there such a
  ring plays. **Ask for at least 40 ms (4 periods of 480 frames) and fill the ring before the start.** 30 ms may be too
  little, and so may a longer ring if the sound starts after the first period. SDL 2 always starts that way, with a ring
  of two blocks: blocks of 2048 frames play, 512 or fewer do not, 1024 is not certain. The driver still accepts small
  rings: a higher minimum would not help a program that starts too early, and would lengthen or refuse rings of two long
  periods, which play well.

What each program asks for was measured with those of Debian 13 on a made-up card with the limits of this driver, and
the small rings with this driver on a made-up DSP: not on a device.

## Building

Same toolchain, kernel source and `.config` as the speaker driver: follow steps 1-3 of
[driver/tas5782m/README.md](../tas5782m/README.md#building-for-the-postmarketos-713-kernel) (kernel source in
`/tmp/linux-7.1.3`), then, from the root of this repository:

```sh
cp /tmp/linux-7.1.3/sound/soc/qcom/qdsp6/q6asm.c /tmp/linux-7.1.3/sound/soc/qcom/qdsp6/q6asm-dai.c driver/q6asm/
(cd driver/q6asm && sha256sum --strict -c source.sha256)   # the unpatched 7.1.3 files
for p in driver/q6asm/000*.patch; do patch -d driver/q6asm -p5 --fuzz=0 < "$p"; done
make -C /tmp/linux-7.1.3 -j"$(nproc)" ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 KBUILD_MODPOST_WARN=1 M="$PWD/driver/q6asm" modules
/sbin/modinfo driver/q6asm/q6asm.ko driver/q6asm/q6asm-dai.ko   # vermagic "7.1.3-msm8953 SMP preempt mod_unload aarch64"
cp driver/q6asm/q6asm.ko driver/q6asm/q6asm-dai.ko image/parts/
```

Only the two `.c` files are copied: the headers come from the kernel tree (`ccflags-y` in the [Makefile](Makefile)).
The patches are applied with `-p5` because their paths are the kernel's (`a/sound/soc/qcom/qdsp6/…`). Without the
kernel's `Module.symvers` modpost warns about undefined symbols and the `depends` field of `modinfo` is incomplete;
`depmod` on the device (or in `image/build.sh`) still finds the dependencies from the symbols. The CI builds both
modules (artifact `q6asm-7.1.3-msm8953`). It checks the six patch numbers, lock-protected capture requeue,
three teardown calls and both token bounds checks in the patched sources.

`image/build.sh` installs `image/parts/q6asm.ko` and `q6asm-dai.ko` over the kernel package's
`kernel/sound/soc/qcom/qdsp6/` ones when both are there, refuses only one of them, and without them builds the image
with the stock modules (a NOTE). `/etc/thinksmart-version` then says `audio: q6asm and q6asm-dai rebuilt`.

## Installing on a running device, and going back

Copy the two `.ko` files and [`install-module.sh`](install-module.sh) to the device, then as root:

```sh
./install-module.sh /dir/with/the/two/ko   # checks vermagic, backs up the current pair once, installs, depmod
systemctl reboot                           # only when the person agrees: the new modules load at boot
./install-module.sh restore                # puts back the original pair (from /var/lib/thinksmart/q6asm-before)
```

Nothing is reloaded live: the whole sound card hangs off these modules. A wrong module can only cost the sound card:
nothing in the initramfs or the boot path uses it, so ssh stays up and `restore` plus a reboot works remotely.

## Testing on the device

Tell the person before any sound and do not raise the volume. [`restart-test.py`](restart-test.py) (Python standard
library, `ctypes` on `libasound.so.2`) plays short tones at −20 dBFS (`--quiet`: digital silence) with periods of
480 frames × 4, and prints `ok` or `FAIL` for each step:

| Step | What it does | Pass | Exercises |
|---|---|---|---|
| 1 | write 1 s, drop, prepare, write 1 s at another pitch, drain | the second second is accepted in ~1 s; two beeps heard | 0002 |
| 2 | write 0.3 s, sleep 1 s, check the state, recover with prepare, write 0.5 s | `XRUN` after the sleep; playback continues after recovery | 0001 + 0002 |
| 3 | write 0.5 s, drain | drain returns in under ~1.5 s | 0001 |
| 4 | `--cycles` times: write 1…7 periods (the stop falls mid-lap), drop, prepare, write one full buffer, wait one period | avail the same wherever the previous run stopped and below the whole ring, no immediate xrun | 0002 |
| 5 | only with `--capture-device`: read 0.5 s, drop, prepare, read 0.5 s | both reads complete in time | 0001 + 0002 on capture |
| 6 | start without data and with no underrun limit, as dmix does; nobody writes (it plays silence) | the position moves on by 1 s in 1 s | 0003 |
| 7 | write 0.5 s and 100 frames more, drain | nothing to pass, it prints a `note`: the 100 frames are never played and drain does not end ([why](#what-it-does-not-fix)) | none |

Run the duplex cycles alone with `python3 restart-test.py --duplex --device hw:cd18781y,0 --capture-device hw:cd18781y,1 --cycles 20`.
It plays digital silence and opens the microphone. Tell people nearby and release both PCMs from PipeWire and
other clients first. Each cycle alternates which side starts first. Mid-cycle, one side restarts or closes and
reopens while the other stays open. Use `--device null --capture-device null` for a dry run without hardware.

On the stock modules step 2 never reaches `XRUN` and in step 6 the position stays at 0: those are the expected "before"
results. Step 4 sounds like a burst of clicks by design (fragments of 10-70 ms cut without a fade): judge it by the
numbers, not by ear. `--device null` runs the script without a sound card, as a dry run that says nothing about the
driver.

In this order:

1. Before installing: `./restart-test.py` on the stock modules; keep the output as the baseline.
2. `./install-module.sh`, reboot (the person agrees), then `aplay -l`, `journalctl -u thinksmart-audio -b`
   ("audio ready"), `dmesg | grep -i q6asm` (no new errors), `cat /sys/module/q6asm/taint` (the rebuilt modules are
   out of tree: `O`).
3. `./restart-test.py` again: every step `ok` (7 is only a note).
4. Normal use: `aplay` of a file, `arecord` as in [docs/install.md](../../docs/install.md), one suspend and resume with a
   stream open.
5. **AirPlay pause latency**, a measurement and not a pass criterion: with an AirPlay receiver playing straight to
   ALSA, pause from the phone and time until silence, before and after. The modules shorten nothing by themselves: they
   make `snd_pcm_drop()` + `snd_pcm_prepare()` usable, which an application can then use to cut queued audio at once.
6. **S24_LE**: `aplay -D hw:0,0 -f S24_LE` of a tone: still silent? An optional experiment, a guess from memory and
   not from this code: the DSP may expect the 24 bits in the top of the 32-bit word, which would make ALSA's
   `S24_LE` 48 dB quieter rather than broken. Play 32-bit MSB-aligned data declared as `S24_LE` at the normal volume
   setting and note what comes out.
7. dmix: `aplay` of 1 s through a `dmix` pcm on `hw:0,0` ends in about 1 s; two at once both end in time and are
   heard mixed. `/etc/asound.conf` does not use dmix (yet): define a `dmix` pcm to try it.
8. Small rings: `aplay -D hw:0,0 --period-size=480 --buffer-size=1440 FILE` (30 ms). Does it play whole, or in fragments
   with `underrun!!!` at each round? With 960 (20 ms) fragments are expected.
9. To roll back: `./install-module.sh restore` and a reboot.

### Pending device checks for 0004-0006

With both rebuilt modules loaded, repeat full-duplex start/stop, pause/resume and interrupted capture followed
by immediate reopen. Check that both streams keep advancing and that the kernel log shows no new DSP errors.
The historical tests below predate these patches. They do not exercise partial setup failures or stale DSP replies.

## Results on the device (2026-11-13)

`restart-test.py --capture-device plughw:0,1`, with `home-companion` stopped (steps 6 and 7 are newer and have not run
on a device yet):

| Step | Stock modules (v0.4) | Rebuilt modules |
|---|---|---|
| 1 | FAIL: 3839 of 48000 frames accepted after the re-prepare, then stalled; drain timed out | ok: 0.94 s, drain 0.04 s; two clean beeps |
| 2 | FAIL: still `RUNNING` after 1 s without data; drain timed out | ok: `XRUN`, recovery plays on |
| 3 | FAIL: drain timed out (3 s) | ok: 0.04 s |
| 4 | FAIL: avail 1919 (the whole ring minus the frame of 0001) on every restart | ok: avail 1440 on every restart, wherever the previous run stopped (the DSP takes three periods ahead) |
| 5 | ok | ok |

Also with the rebuilt modules: the sound card, `thinksmart-audio` and the microphones come up at boot (taint `OE`); a
suspend with a stream open resumes with the underrun detected and playback going on; in normal use a voice answer
and AirPlay music play with no underrun. The AirPlay pause still takes 2-3 s: the receiver does not drop its queue yet.

dmix (0003), with a `dmix` pcm on `hw:0,0` (periods of 480 × 4): on the stock modules and with 0001-0002 `aplay` of 1 s
never ends (killed after 8 s); with 0003 it ends in 1.08 s, and two `aplay` at once (2 s and 1 s, the second started
0.5 s later) end in 2.08 s and 1.03 s. Two tones played that way are heard together. `restart-test.py` unchanged
with 0003 (every step `ok`).

## Upstream

0001 and 0002 are upstream. 0003 could be proposed to linux-sound (the ASoC maintainers); it carries no
`Signed-off-by` yet. Whether and when to send it is the owner's decision.

## License

The Makefile, the patches and `install-module.sh` are GPL-2.0-only like the kernel files they change; 0001 is the
upstream commit as published. `restart-test.py` is GPL-3.0-or-later like the rest of this repository.

<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# NeuTTS service and client usage

This document describes the C++ NeuTTS service in `tts/`. It is an optional disk-image feature
(`VOICE_TTS`, see "Image packaging" below) and can also run from any manual installation with the same layout.
The service uses fixed NeuTTS Mini 1 model assets and does not use Python at runtime.

## Reproducible build inputs

The fixed model distribution revision is `0d00c58515ae2063ef41a9781a64005a0bab6ed0`. Do not silently substitute
another model revision or quantization. The runtime source checkout is separately pinned by `tts/CMakeLists.txt` and
`tts/build-arm64.sh` to NeuTTS commit `4041ce56190932e061ba9103e3175ddc9f29e868` with ggml commit
`d9fe7bff3d2bf4d077e25c654486d02c321734aa`; both checkouts must be clean. ARM builds always use
`-DGGML_NATIVE=OFF -DGGML_CPU_ARM_ARCH=armv8-a` and the trimmed ICU 78.3 aarch64 prefix produced through the upstream
NeuTTS CMake targets.

A host development build is:

```sh
cmake -S tts -B build/tts-host -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DNEUTTS_SOURCE=/path/to/neutts \
  -DTTS_DEMO=ON
cmake --build build/tts-host
```

The ThinkSmart View aarch64 build is:

```sh
./tts/build-arm64.sh /path/to/neutts build/tts-arm64
```

For a headless build use `-DTTS_SERVICE=ON -DTTS_DEMO=OFF` on the host or `TTS_DEMO=OFF` before the cross-build
command. Only the demo needs GTK4. PipeWire is linked only into the daemon. The script reuses the host
build only for host-generated ICU data and refuses a wrong or modified NeuTTS/ggml checkout.

## Fixed asset directory

The daemon expects one asset root. In the disk image this is `/usr/local/share/thinksmart/tts/current`;
tests and manual installations may pass another directory with `--assets`. The required layout is:

```text
neutts-backbone-q8_0.gguf
neutts-decoder-q8_0.gguf
mei.mtv
amelia.mtv
data/zh_g2p.bin
data/base/acronyms.txt
data/english/acronyms.txt
```

At startup the daemon reads every file and validates these SHA-256 digests before making synthesis available:

| file | SHA-256 |
|---|---|
| `neutts-backbone-q8_0.gguf` | `03385d49ed39ff33cb560cb996b4d687c2bd504d9f9cc4bc1e829ee6deb7c119` |
| `neutts-decoder-q8_0.gguf` | `3d08dd4dc9ba827b15aa14dc6e3f84bf5fee78d72f4e70ceb204090025bdc72d` |
| `mei.mtv` | `e590e90b3300548838bf66dbe6608e39f7bdaa089818bafce715e20631640819` |
| `amelia.mtv` | `70269ae8443989c559e65ff56c9d2e30bc9dd5f64bd411f4cc375f782011a48e` |
| `data/zh_g2p.bin` | `07db49a42334a808513a469bdc49d0b710fbabf855e69af0b8482a3f8c2aee30` |
| `data/base/acronyms.txt` | `9e653d0477290c36e0570901d3f6dbf35f369e06aa551dc23770bb700e154555` |
| `data/english/acronyms.txt` | `8e4a9a8337bda4ae2a708e32fba44eb5ac858e1200830604634dedad0e613251` |

A missing, unreadable, or mismatched asset does not crash or terminate the daemon. Control operations remain available;
synthesis returns `model_unavailable` with the first validation failure.

## Programs

- `thinksmart-ttsd`: single-user local service. It owns the model, serializes synthesis, queues a small number of
  requests, converts PCM, and performs speaker playback through PipeWire.
- `thinksmart-ttsctl`: command-line client for status, voice listing, cancellation, text-to-PCM, and speaking.
- `thinksmart-tts-demo`: GTK test client. It uses the same client protocol and does not load the model itself.
- `thinksmart-tts-test`: deterministic utility tests plus a raw protocol client for integration tests.

The daemon command line is:

```text
thinksmart-ttsd --assets DIR [--socket PATH] [--idle-sec N]
```

The default socket is `/run/user/0/thinksmart-tts/tts.sock`. The parent directory is private (`0700`), the socket is
`0600`, and every accepted peer must have the same uid as the daemon. `--idle-sec` controls when the resident model
is unloaded; `0` disables idle unloading.

## Wire protocol v1

One connection carries one request. The client sends a four-byte big-endian length followed by one UTF-8 JSON object.
Known fields are checked strictly; unknown fields, wrong types, invalid UTF-8, invalid values, unknown operations,
trailing non-whitespace bytes after the JSON object, and escaped or embedded NUL characters in protocol strings are
rejected.

Request fields:

| field | type | meaning |
|---|---|---|
| `version` | integer | must be `1` |
| `operation` | string | `status`, `voices`, `cancel`, `text-to-pcm`, or `speak` |
| `request_id` | string | synthesis request id, or the target id for `cancel`; ASCII letters, digits, `-`, `_`, `.`, at most 64 bytes |
| `text` | string | synthesis input; required for `text-to-pcm` and `speak` |
| `language` | string | `zh` or `en`; inferred from `voice_id`, otherwise `zh` |
| `voice_id` | string | `mei` for `zh`, `amelia` for `en`; inferred if omitted, explicit mismatches rejected |
| `seed` | integer | NeuTTS seed, default `42` |
| `format` | string | PCM output format for `text-to-pcm`, default `f32le` |
| `volume` | number | linear playback gain `0.0..1.0` for `speak`, default `1.0` |
| `deadline_ms` | integer | request deadline, 1000..120000 ms |
| `threads` | integer | `4`, `6`, or `8`; default `6` |

Responses are framed as one type byte followed by a four-byte big-endian length. Type `J` is a JSON event; type `P`
is a binary PCM payload frame. JSON frames are limited to 64 KiB, request frames to 64 KiB, and PCM frames to 1 MiB.

`status`, `voices`, and `cancel` are control operations and remain available while synthesis is running. Synthesis
requests receive `accepted`, progress events, and exactly one final event. The service runs at most one synthesis and
keeps at most two additional synthesis requests queued. A fourth active/queued synthesis request receives `busy`.
Duplicate active request ids are rejected.

## Text splitting

Input is decoded as UTF-8 and split at sentence boundaries without splitting a codepoint. Decimal abbreviations such
as `3.14` and English abbreviations such as `Dr.` are retained. Chinese segments are limited to 75 UTF-8 characters;
English segments to 230. At most 16 segments are accepted. Errors report completed and total segment counts and whether
partial output exists.

## Text-to-PCM

`text-to-pcm` never opens PipeWire and never applies `volume`. PCM frames are streamed while synthesis progresses.
The native audio is fixed at 24 kHz mono. Formats are:

- `f32le`: little-endian float32 samples, the lossless canonical wire format;
- `s16le`: signed 16-bit little-endian conversion with clipping at full scale;
- `wav-f32le`: payload is `f32le`, and the client writes a float WAV header;
- `wav-s16le`: payload is `s16le`, and the client writes a PCM WAV header.

The service does not resample and does not provide configurable sample rates or channel counts. WAV encapsulation is
client-side because a WAV header needs the final data size. `--output` writes through a private temporary file and a
no-overwrite hard-link/rename style atomic publish step; an existing output file is never replaced. Without `--output`,
the client writes the final byte stream to standard output.

Examples:

```sh
thinksmart-ttsctl text-to-pcm --text '你好。' --language zh --voice mei \
  --format wav-s16le --output hello.wav
printf 'Hello.\n' | thinksmart-ttsctl text-to-pcm --language en --voice amelia \
  --format f32le > hello.pcm
```

The final event is `pcm_finished` and includes format, endianness, sample rate, channel count, bit depth, sample
count, audio duration, total wall-clock time, synthesis time, RTF, segment counts, underruns, and `cut_short`.

Metric semantics are fixed: `elapsed_ms` is total request wall-clock time, including queue entry, splitting, playback,
and final-event processing; `synthesis_ms` is the sum of time spent inside NeuTTS engine calls and includes initial
model or voice loading when that happens inside the first call; `rtf` is `synthesis_ms / audio_ms`, not the total
wall-clock ratio. The same fields are used for `playback_finished`.

## Speaking

`speak` uses the NeuTTS streaming API so cancellation remains possible at audio-callback boundaries, but playback is
sentence-buffered: each segment is first synthesized completely, validated as complete, and checked not to be cancelled
or cut short. An incomplete, cancelled, or `cut_short` segment is never sent to PipeWire. A segment is capped at
720000 float samples (30 seconds at 24 kHz).

Each segment then gets an independent playback lifecycle. The service pushes the complete segment into that segment's
playback queue, marks input finished, and waits for the stream to drain completely before synthesizing or playing the
next segment. A later synthesis or playback failure therefore cannot truncate a previous segment that already finished.
Frames written and underruns are accumulated across the independent segment playback streams. This deliberately avoids
the old generate-while-playing behavior, which could starve the stream and count underruns while the next sentence was
still being synthesized.

Playback uses a bounded float32 ring of at most four seconds, a fixed 200 ms playback prebuffer, and the explicit
PipeWire target `thinksmart.aec.sink` with `node.dont-fallback=true`. The implementation checks registry links before
non-silent samples are consumed and never intentionally falls back to the default sink. `volume` is a linear amplitude
multiplier applied when samples leave the queue; it does not alter the system mixer, the model, or the synthesis speed.
A zero volume still exercises the real PipeWire playback path with silent samples.

Examples:

```sh
thinksmart-ttsctl speak --text '你好，今天是星期三。' --language zh --voice mei --volume 0.3
thinksmart-ttsctl cancel --request-id REQUEST_ID
```

The final event is normally `playback_finished`, `cancelled`, or `error`. Cancellation is best-effort at a stream
callback boundary. The playback stream is flushed on cancellation, but audio already handed to lower layers cannot be
recalled by NeuTTS itself.

## Unsupported generation controls

NeuTTS output is fixed at 24 kHz mono floating-point audio. The service does not support speed, speaking rate, pitch,
fundamental-frequency, or sample-rate controls, and unknown request fields are rejected rather than silently ignored.
`seed` is accepted, but reproducibility is conditional on identical text, voice, model assets, runtime revision, thread
count, and compute behavior. `volume` is only linear playback gain for `speak`; it is not a synthesis control and is
rejected for `text-to-pcm`.

## Errors and tests

Important error/terminal states include `invalid_request`, `unsupported_parameter`, `model_unavailable`, `busy`,
`deadline_exceeded`, `cancelled`, `synthesis_error`, `playback_error`, `resource_exhausted`, and `cut_short`.

Reproducible checks:

```sh
# Deterministic format, gain, UTF-8 splitting, strict JSON, request-validation,
# and client terminal-event tests.
thinksmart-tts-test unit

# Missing-asset service checks: strict JSON rejection, accepted-before-final ordering,
# and protection against a second daemon stealing a live socket.
./tts/tests/server-integration.sh build/tts-host/bin

# Start a daemon with deliberately missing assets; it must keep serving control requests.
mkdir -m 700 /tmp/tts-itest
thinksmart-ttsd --assets /tmp/tts-itest/missing --socket /tmp/tts-itest/tts.sock &
thinksmart-ttsctl --socket /tmp/tts-itest/tts.sock status
thinksmart-ttsctl --socket /tmp/tts-itest/tts.sock voices

# Raw protocol negative tests. Each command prints the service's JSON error frame.
thinksmart-tts-test raw /tmp/tts-itest/tts.sock '{}'
thinksmart-tts-test raw /tmp/tts-itest/tts.sock \
  '{"version":1,"operation":"speak","text":"hello","volume":1.5}'
thinksmart-tts-test raw /tmp/tts-itest/tts.sock \
  '{"version":1,"operation":"speak","text":"hello","threads":5}'
thinksmart-tts-test raw /tmp/tts-itest/tts.sock \
  '{"version":1,"operation":"text-to-pcm","text":"hello","format":"mp3"}'
thinksmart-tts-test raw /tmp/tts-itest/tts.sock \
  '{"version":1,"operation":"status","request_id":"x","surprise":true}'
```

Integration tests on a daemon with valid assets should additionally cover: all four output format headers/payloads,
no-overwrite output behavior, explicit cancellation of a running request, closing the client connection during a
request, queue `busy` behavior with one running plus two queued requests, and `speak --volume 0` as a no-audible-sound
playback-path check. The targeted playback regression uses two short sentences, for example `你好。测试。`, with
`--volume 0`; the final `playback_finished` event must report two completed segments, accumulated `frames_written`, and
zero `underruns`. Do not run audible playback tests without warning the person at the device.

## Image packaging (VOICE_TTS)

The service is an optional image feature, isolated in `image/tts-rootfs/` and `image/tts-image.sh` like the wake-word
package; it is not part of `voice-rootfs/`. `VOICE_AEC` and `VOICE_TTS` both default to `1` (setting
`VOICE_AEC=0` without a `VOICE_TTS` line keeps the previous plain-ALSA image without voice services), and a
`VOICE_TTS=1` build requires `VOICE_AEC=1` because direct speaking plays through the PipeWire AEC graph;
`image/build.sh` preflight and
`image/verify.sh` both reject the combination `VOICE_TTS=1` with `VOICE_AEC=0`. With `VOICE_TTS=0` the image carries
no TTS binary, library, asset, service unit, state directory, or documentation, and `verify.sh` checks their absence.

Nothing is downloaded at image build time. The staging script copies only from local, already-authorized
directories into the git-ignored `image/parts/tts/` tree:

```sh
# binaries: build/tts-arm64/bin (TTS_BIN), model GGUFs: /tmp/neutts-poc/models (NEUTTS_MODELS),
# voices/licenses: /tmp/neutts-poc/neutts-src (NEUTTS_SRC), data: build/tts-arm64/neutts-data (NEUTTS_DATA)
./tts/stage-image.sh
```

The script refuses to run unless the NeuTTS checkout and its `runtime/third_party/ggml` submodule are exactly the
pinned revisions above, and it accepts exactly the eleven known runtime licence texts (no extras, no symlinks). It
builds the tree in a private temporary directory under `image/parts`, runs the full preflight validation there, and
only then publishes: an identical existing `image/parts/tts` is kept untouched, a differing one is first renamed to
a unique `tts.backup.<date>.<pid>` sibling (never deleted), and a failed publish restores it. Re-running the script
with unchanged inputs is a reproducible no-op that prints the same version.

It stages exactly the production set — `thinksmart-ttsd`, `libneutts.so`, `thinksmart-ttsctl`, the seven pinned
assets, and the licence/attribution texts — never the test programs, the GTK demo, Python, or voice-cloning files
(no `neutts-voice-encoder-q8_0.gguf`, no Apple `.mlmodelc`, no `japanese/` dictionary). It then writes a
deterministic `manifest.json` recording per-file digest, purpose, licence, the upstream runtime and ggml revisions,
the fixed model distribution revision, and the enabled languages. The package version is `v1-<sha256 of
manifest.json>` and is printed at the end; it is also the default `TTS_MODEL_VERSION` in the build, so a config
without either voice line already builds the verified package.
`image/tts-image.sh preflight` re-validates everything before an image build: aarch64 ELF format, an `$ORIGIN`
runpath on the daemon, the direct runtime dependency closure (only libneutts, PipeWire, json-c, glib, libstdc++,
libm, libgcc_s, libc), and the exact SHA-256 whitelist that `tts/server.cpp` enforces at runtime.

The installed layout is:

```text
/usr/local/lib/thinksmart-tts/thinksmart-ttsd     # daemon, finds libneutts.so through its $ORIGIN runpath
/usr/local/lib/thinksmart-tts/libneutts.so
/usr/local/bin/thinksmart-ttsctl                  # the only TTS program in PATH
/usr/local/share/thinksmart/tts/<version>/        # read-only assets plus manifest.json
/usr/local/share/thinksmart/tts/current           # relative symlink to <version>
/usr/share/doc/thinksmart-tts/                    # LICENSE, both THIRD_PARTY_NOTICES, VOICES.md, licenses/
/etc/systemd/user/thinksmart-ttsd.service         # root user unit, ConditionUser=root
/var/lib/thinksmart/tts/                          # root:root 0700 runtime state
```

The unit depends on `pipewire.service` and `thinksmart-audio-control.service` in the root linger session and starts
the daemon with `--assets /usr/local/share/thinksmart/tts/current --socket /run/user/0/thinksmart-tts/tts.sock`.
`RestrictAddressFamilies=AF_UNIX AF_NETLINK` forbids creating any IPv4/IPv6 socket. `/etc/thinksmart-version`
records a single `tts: VOICE_TTS=1 v1-<manifest sha256>` marker; `verify.sh` validates the marker, the relative
`current` symlink, the asset digests, the licence files, the state directory permissions, and — by listing the
dynamic dependencies inside the image chroot — the full transitive runtime closure. An image update can carry
several version directories side by side; only `current` selects the active one.

## Rollback

Rollback never touches the audio drivers, the boot chain, or any partition. To go back to an older still-installed
asset version on a running system, stop the service, point `current` at the older version directory, and start it
again:

```sh
systemctl --user stop thinksmart-ttsd
ln -sfn v1-<older-manifest-sha256> /usr/local/share/thinksmart/tts/current
systemctl --user start thinksmart-ttsd
```

To remove the feature entirely, stop and disable `thinksmart-ttsd` (or build the next image with `VOICE_TTS=0`);
the daemon failing or its assets failing validation does not affect `thinksmart-audio-control`, the desktop, or
the wake-word service, which share neither processes nor files with it. Flashing a different image or rebooting
remains a user-confirmed physical action, as documented in `docs/install.md`.

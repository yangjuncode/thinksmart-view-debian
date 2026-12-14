# Two-microphone voice localization and enhancement: survey of open-source options

> Executive summary: this report surveys ready-made open-source options for voice direction estimation (DOA),
> beamforming, noise suppression and echo cancellation on embedded Linux for the ThinkSmart View (arm64, 2 GB RAM,
> Debian 13, ALSA+q6asm, two digital microphones on `hw:0,1` at 48 kHz). The modern WebRTC AudioProcessing module
> available in Debian (`libwebrtc-audio-processing` 1.3, arm64) provides mature AEC3 echo cancellation, noise
> suppression and AGC, but its nonlinear beamformer was removed upstream in 2018. ODAS is the only ready-made C
> library that combines localization, tracking and separation, but two microphones can only resolve a cone of
> directions with front/back ambiguity. The practical conclusion is to reproduce first the same-device PipeWire
> WebRTC AEC/NS/AGC + RNNoise chain that has already been measured, then consider replacing it with a small custom
> ALSA+WebRTC APM service if the daemon architecture is unacceptable. Simple two-microphone TDOA and delay-and-sum
> experiments are still worthwhile, but robust multi-source separation or confident steered beamforming should not be
> promised.

## Device-specific measurement that overrides the generic recommendation

The survey above is deliberately implementation-neutral. For this exact device there is stronger evidence from the
same-hardware postmarketOS/mainline tree [`isilweo/thinksmart-view-mainline`](https://github.com/isilweo/thinksmart-view-mainline):

- `docs/audio.md` reports that PipeWire's WebRTC echo canceller passed 20/20 full-duplex cycles and removed about
  40 dB of speaker echo. Measured noise in speech pauses at about 1 m went from -36 dBFS with one microphone to
  -40 dBFS with the two-microphone mono downmix, -57 dBFS after WebRTC AEC/NS/AGC, and -83 dBFS after RNNoise.
  WebRTC plus RNNoise cost about 5% of one Cortex-A53 core in that test.
- The same document concludes that, because the two DMICs are in the screen plane at least 6.4 cm apart, the mono
  downmix is already the best fixed two-microphone beam for a person in front of the screen. The device owner has since
  measured the actual spacing as **7.1 cm**, which at 48 kHz gives a maximum inter-microphone delay of about 207 us
  (9.94 samples) and a spatial aliasing frequency near 2.42 kHz. That is enough for useful TDOA estimation and simple
  delay-and-sum experiments, but not for robust multi-source separation or high-confidence steered beamforming.
- The ready-made configuration is small: `pmaports/device/community/thinksmart-view-extras/60-echo-cancel.conf`
  loads `libpipewire-module-echo-cancel` with `aec/libspa-aec-webrtc`, 48 kHz mono, WebRTC high-pass filter, noise
  suppression, gain control, extended filter and delay-agnostic mode. `61-noise-suppression.conf` chains the RNNoise
  LADSPA plugin after it through `libpipewire-module-filter-chain`.
- Debian trixie already has the required PipeWire-side binaries for arm64: `libpipewire-module-echo-cancel.so`,
  `libpipewire-module-filter-chain.so`, `libspa-filter-graph-plugin-ladspa.so` and `libspa-aec-webrtc.so`. What is
  missing in Debian is only the RNNoise LADSPA plugin itself.

Therefore the practical order is reversed compared with a from-scratch integration: **first reproduce the measured
PipeWire chain as an optional, reversible configuration; only replace it with a custom ALSA+WebRTC APM service if the
PipeWire daemon/session-manager cost or architecture proves unacceptable.** A custom service remains the cleaner final
embedding for nsgo/nsh-style applications, but it has to solve render-reference tapping, stream lifecycle, threading,
clock drift and application routing before it can match the already measured PipeWire result.

## LocalVQE measurement on the actual ThinkSmart CPU

> Executive summary: LocalVQE really is a neural AEC, not only a noise suppressor; it requires both microphone input
> and the speaker far-end reference. PR16's native ARM64 path accelerates the v1.2/v1.3 mask-model family, while the
> GTCRN compact line and v1.4 DAF still use their own ggml/graph path. Offline benchmarks on the ThinkSmart View's
> real Cortex-A53 on 2026-12-14 (without opening ALSA or touching the audio device) showed that **v1.4-AEC 2.7K is
> the only model with real-time headroom: about 8.07 ms per 16 ms hop, RTF 0.504, peak RSS 8.4 MiB. Even it consumes
> about half of one Cortex-A53 core continuously and is only an adaptive-filter front end, not full neural
> enhancement. The 49K GTCRN-AEC model takes about 15.56 ms/hop (RTF 0.972), leaving almost no scheduling or system
> margin; with four threads its wall time improves only to about 14.35 ms/hop while consuming about 2.03 Cortex-A53
> cores in total. v1.2/v1.3/v1.4-200K are not usable in real time here. Conclusion: LocalVQE should not be the first
> AEC implementation on this device; the same-device PipeWire WebRTC AEC/NS/AGC + RNNoise chain (about 5% of one
> core) remains much more efficient.**

## Target constraints

- Lenovo ThinkSmart View CD-18781Y: APQ8053 (MSM8953 family, 8x Cortex-A53), ~2 GB RAM, Debian 13 (trixie), arm64.
- Audio capture: ALSA `hw:0,1`, 2-channel digital mics (DMIC), 48 kHz/S16 works; speaker playback on `hw:0,0`. No PipeWire/PulseAudio in the audio path; q6asm kernel path.
- Goal: smart-speaker / video-conference-like audio front end: voice direction estimation, noise suppression, echo cancellation (the device has a speaker, so AEC matters), integration into a small C/C++/Rust/Go service. No heavy Python real-time service.
- **Two mics only** — not a 4/6/8-mic array.

## Physics baseline: what 2 mics can and cannot do

- With one mic pair you measure **one TDOA** (time difference of arrival). In 3D a single TDOA constrains the source to a
  **cone** around the array axis; even in 2D there is a front/back (mirror) ambiguity. MediaTek's dual-microphone noise
  reduction white paper describes the dual-mic approach and its holding-position sensitivity for exactly this reason
  ([MediaTek DMNR white paper, 2014](https://www.mediatek.com/hubfs/MediaTek%20Assets/Pdfs/White_Papers/Dual-Microphone-Noise-Reduction-Algorithm.pdf)).
  Qualcomm makes the same point in patent US8897455: dual-microphone noise reduction "is typically less effective when the
  desired sound signal arrives from a direction that is far from an axis of the microphone array"
  ([freepatentsonline.com/8897455](https://www.freepatentsonline.com/8897455.html)).
- Linear 2-mic beamformers can place at most **one** spatial null and yield a few dB of directional gain at best; they cannot
  separate two simultaneous talkers. This is a hardware limit, not a software one — no library below can fix it. For a
  smart speaker used frontally (person in front of the screen), the useful trick is: estimate a coarse direction sector
  (0–180°, as Seeed's own 2-mic examples do), steer a delay-and-sum, and rely on single-channel enhancement for the rest.
- Spatial aliasing: for mic spacing `d`, frequencies above `c/(2d)` alias. Measure the mic spacing on the device before
  trusting high-frequency phase. The classic TDOA estimator is GCC-PHAT: Knapp & Carter, "The Generalized Correlation
  Method for Estimation of Time Delay" ([doi:10.1109/TASSP.1976.1162830](https://doi.org/10.1109/TASSP.1976.1162830)).

## Candidate 1: ODAS (Open embeddeD Audition System)

Sources: [github.com/introlab/odas](https://github.com/introlab/odas),
[wiki](https://github.com/introlab/odas/wiki),
[paper: Grondin et al., Frontiers in Robotics and AI, 2022](https://www.frontiersin.org/journals/robotics-and-ai/articles/10.3389/frobt.2022.854444/full).

- **What it is**: the only mature open-source C library that does the full chain — sound source localization (SSL),
  tracking (SST, Kalman filters), separation (SSS, beamforming per tracked source) and post-filtering, with a threaded
  pipeline designed for low-cost embedded hardware. Written in pure C; "to maximize portability it only has one external
  dependency to the well-known third-party FFTW3 library" ([paper, section 2](https://www.frontiersin.org/journals/robotics-and-ai/articles/10.3389/frobt.2022.854444/full)).
  Build-time deps for the `odaslive` executable: FFTW3, libconfig, ALSA, PulseAudio
  ([installation wiki](https://github.com/introlab/odas/wiki/Installation)) — note libpulse is only needed for the Pulse
  input interface; ALSA capture is native.
- **License: MIT** ([repo README / LICENSE](https://github.com/introlab/odas)). Very friendly.
- **Real-time on embedded**: the paper reports that on a Raspberry Pi 3, the optimized localization of an **8-mic** array
  uses ~14% of one core (down from 38%), and tracking one source ~0.8% of one core
  ([paper, sections 2.1–2.2](https://www.frontiersin.org/journals/robotics-and-ai/articles/10.3389/frobt.2022.854444/full)).
  Two mics is far cheaper than eight. On 8x Cortex-A53 this is easily affordable.
- **2-mic support**: there is no hard minimum mic count — geometry is arbitrary (`mics.m.mu` xyz positions in the config,
  [configuration wiki](https://github.com/introlab/odas/wiki/Configuration)), and linear arrays are explicitly supported
  since 2018 using spatial filters that squeeze the search space to an arc ([issue #18](https://github.com/introlab/odas/issues/18)).
  **However**, ODAS itself cannot resolve front/back: "we *assume* the sound will come from front or back, and then limit
  the search space to a hemisphere in that direction" — full 3D needs a 3D array
  ([issue #81](https://github.com/introlab/odas/issues/81)). With only 2 mics this degrades further to a cone of confusion:
  you get one angle relative to the array axis, not a direction.
- **No AEC**: ODAS has no echo cancellation module. A speaker-playing device must pair it with something else.
- **arm64**: plain C99 + FFTW3; used routinely on ARMv7/ARM64 boards (Raspberry Pi); no portability concerns.
- Verdict: technically embeddable and the best off-the-shelf localization+tracking+separation pipeline, but with 2 mics
  its extra machinery (multi-source tracking, hemisphere scanning) buys little over a hand-rolled GCC-PHAT — unless you
  want its beamformed separated output and noise-floor estimation, which are genuinely useful. Worth prototyping.

## Candidate 2: WebRTC AudioProcessing (`webrtc-audio-processing`)

Sources: [upstream APM API docs (audio_processing.h)](https://webrtc.googlesource.com/src/+/refs/heads/main/api/audio/audio_processing.h),
[freedesktop project page](https://www.freedesktop.org/software/pulseaudio/webrtc-audio-processing/),
[Debian trixie package](https://packages.debian.org/trixie/libwebrtc-audio-processing-1-3).

- **What you get today** (both upstream WebRTC and the freedesktop fork): echo canceller (AEC3 by default since v1.0),
  noise suppression, gain control (AGC), high-pass filter, transient suppression, voice detection — "a collection of voice
  processing components designed for real-time communications software ... APM should be placed in the signal chain as
  close to the audio hardware abstraction layer (HAL) as possible" ([api/audio/audio_processing.h](https://webrtc.googlesource.com/src/+/refs/heads/main/api/audio/audio_processing.h)).
  Processing is on 10 ms frames, float or int16, at 48/32/16 kHz.
- **AEC3 natively supports multi-channel render and capture**: the constructor takes `num_render_channels` and
  `num_capture_channels` ([modules/audio_processing/aec3/echo_canceller3.h](https://webrtc.googlesource.com/src/+/refs/heads/main/modules/audio_processing/aec3/echo_canceller3.h)).
  So you can feed both raw mic channels as a 2-channel capture stream and let AEC3 clean each one *before* any beamforming —
  this is important because adaptive beamforming breaks the linearity assumption of echo cancellers (see recommended pipeline).
- **Beamforming: REMOVED.** The nonlinear beamformer that used to live in `modules/audio_processing/beamformer/` was
  **removed from upstream in M69 (2018)** "to ease refactoring and because of its very low usage"
  ([WebRTC M69 release notes PSA](https://groups.google.com/g/discuss-webrtc/c/i1Td6qhfKlQ),
  [issue 41481073](https://issues.webrtc.org/issues/41481073)), and the removal reached the Linux packaging fork in
  v1.0: "Most visibly the use of the AEC3 canceller by default, **the deletion of the beamformer code**"
  ([v1.0 announce](https://lists.freedesktop.org/archives/gstreamer-devel/2020-November/076784.html)).
  PulseAudio's `module-echo-cancel` beamforming support (`beamforming=true`, `mic_geometry`, `target_direction`,
  [PulseAudio 9.0 notes](https://wiki.freedesktop.org/Software/PulseAudio/Notes/9.0/)) only worked with the old 0.x series.
  The old nonlinear beamformer did support **arbitrary array geometry** including 2 mics — its constructor takes
  `array_geometry` and computes steering from it ([nonlinear_beamformer.cc, last versions](https://webrtc.googlesource.com/src.git/+/bb547203bfebcc478b263c4e9ca173c6fd5a0c5d/modules/audio_processing/beamformer/nonlinear_beamformer.cc)) —
  so it is technically recoverable from webrtc-audio-processing 0.3.1 or a pre-M69 upstream tree if one really wants it,
  at the cost of maintaining a frozen fork.
- **License**: BSD-style ([LICENSE note in the same header](https://webrtc.googlesource.com/src/+/refs/heads/main/modules/audio_processing/aec3/echo_canceller3.h)).
- **Packaging**: Debian trixie ships `libwebrtc-audio-processing-1-3` (1.3-3) for **arm64**, 332 kB / ~1 MB installed
  ([packages.debian.org](https://packages.debian.org/trixie/libwebrtc-audio-processing-1-3)); `-dev` package available.
  C++ API, unstable across versions (the fork versions the pkg-config name for this reason — see the v1.0 announce).
- Verdict: **the single most valuable component** for this device — production-grade AEC3+NS+AGC, packaged for arm64,
  small footprint, no beamforming. Use it; do not try to resurrect the deleted beamformer unless measurements show the
  simple approaches are insufficient.

## Candidate 3: SpeexDSP / RNNoise / DeepFilterNet — single-channel enhancers

These are all **single-channel** (no array processing). They combine downstream of any beamforming, or replace it entirely.

### SpeexDSP

- BSD-licensed C library; includes a multichannel-capable **acoustic echo canceller** (MDF), and a **preprocessor**
  (noise suppression, AGC, VAD, dereverb) — [github.com/xiph/speexdsp](https://github.com/xiph/speexdsp), headers
  `include/speex/speex_echo.h` and `include/speex/speex_preprocess.h`. Packaged in Debian (`libspeexdsp1`, `libspeexdsp-dev`).
- Tiny CPU footprint (integer-friendly, designed for embedded). Known practical issue: the echo canceller assumes the mic
  and playback clocks are in sync — with independent clock domains or large jitter it converges poorly; on this device
  playback and capture both go through the same q6asm clock tree, which helps.
- Its noise suppression and AEC are a generation behind WebRTC APM/AEC3 in quality. ReSpeaker's own Raspberry Pi stack used
  speexdsp for AEC and webrtc for NS ([respeaker_for_raspberrypi README](https://github.com/respeaker/respeaker_for_raspberrypi)).

### RNNoise

- BSD-3-Clause, Xiph.Org, C: [github.com/xiph/rnnoise](https://github.com/xiph/rnnoise). Hybrid DSP+small-GRU noise
  suppression, 48 kHz, 10 ms frames, mono. Described in Valin 2018, "A Hybrid DSP/Deep Learning Approach to Real-Time
  Full-Band Speech Enhancement" ([doi:10.1109/MMSP.2018.8547084](https://doi.org/10.1109/mmsp.2018.8547084),
  [arXiv:1709.08243](https://arxiv.org/abs/1709.08243)); designed explicitly for low-complexity real-time use.
  **Correction after checking the target device:** Debian trixie does *not* currently ship `librnnoise0`,
  `librnnoise-dev` or the `noise-suppression-for-voice` LADSPA plugin (`apt-cache search rnnoise` is empty), so this
  part needs a source build or a vendored binary artifact even though the library itself is small.
- No AEC, no array processing. Quality: good stationary/non-stationary noise suppression but noticeably below DeepFilterNet;
  very cheap CPU-wise.

### DeepFilterNet

- Dual MIT/Apache-2.0, Rust core with a small stable **C API** (`df_create`, `df_process_frame`, 480-sample frames at
  48 kHz, mono): [github.com/Rikorose/DeepFilterNet](https://github.com/Rikorose/DeepFilterNet),
  [libDF/src/capi.rs](https://github.com/Rikorose/DeepFilterNet/blob/d375b2d8/libDF/src/capi.rs). Inference is pure Rust
  (`tract` ONNX runtime, SIMD autodetected at runtime — including aarch64 NEON, per the author's
  [comment on issue #190](https://github.com/Rikorose/DeepFilterNet/issues/190)).
- Performance: DeepFilterNet2 paper reports RTF **0.04** on a Core-i5 and real-time on a **Raspberry Pi 4** (RTF ≈ 0.42):
  [arXiv:2205.05474](https://arxiv.org/abs/2205.05474). Cortex-A53 at ~1.2-1.5 GHz is roughly 1.5-2x slower per core than
  the Pi 4's A72, so expect RTF ~0.6-0.9 on **one** core here — feasible but not free; measure. Quality is far above
  RNNoise/WebRTC NS.
- No AEC, no array processing. State-of-the-art single-channel enhancement. Best "upgrade" option if WebRTC NS is not enough.

## Candidate 4: pyroomacoustics and other DOA/beamforming libraries

- pyroomacoustics (MIT) has the best open-source algorithm zoo for DOA: MUSIC, NormMUSIC, SRP-PHAT, CSSM, WAVES, TOPS,
  FRIDA ([pyroomacoustics.doa docs](https://pyroomacoustics.readthedocs.io/en/stable/pyroomacoustics.doa.html)) and
  beamformers: delay-and-sum, MVDR/distortionless, Max-SINR, Max-UDR rakes
  ([pyroomacoustics.beamforming docs](https://pyroomacoustics.readthedocs.io/en/latest/pyroomacoustics.beamforming.html)).
- **Deployment**: pure Python + NumPy/SciPy, batch-oriented STFT APIs. Not a real-time embedded library — wrong tool for
  a 2 GB arm64 appliance in production. Right tool for: offline validation of GCC-PHAT/SRP-PHAT behaviour with your real
  mic spacing and room recordings before writing the C version.
- Other libraries surveyed briefly: HARK (the other big robot-audition framework) needs multiple machines for drone
  localization per the ODAS paper's comparison and is effectively dead for embedded use; there is no other maintained
  C/C++ embedded beamforming library of note.

## Candidate 5: embedded projects worth mining

- **ReSpeaker / Seeed Raspberry Pi examples** ([respeaker/respeaker_for_raspberrypi](https://github.com/respeaker/respeaker_for_raspberrypi)):
  the architecture reference for exactly this problem. Their own stacking: *"webrtc audio processing for NS, speexdsp for AEC,
  GCC-PHAT for DOA"*; the **2-mic HAT example does DOA on 0–180°** (`2mic/ns_kws_doa_alexa.py`), the 4/6-mic versions do
  0–360°. Confirms that with 2 mics even the vendor settles for a half-circle sector estimate. Caveat: the glue is Python
  (`voice-engine`, pip `webrtc-audio-processing`/`speexdsp` bindings) — mine the architecture, not the code.
- **librespeaker / respeakerd** ([github.com/respeaker/respeakerd](https://github.com/respeaker/respeakerd), MIT):
  C++ chain of processing nodes (AEC + beamforming node, DOA+KWS node). But: supports **only CIRCULAR_6MIC/CIRCULAR_4MIC**
  geometries ([DEVELOPER_MANUAL.md](https://github.com/respeaker/respeakerd/blob/master/doc/DEVELOPER_MANUAL.md)),
  reads audio through PulseAudio, and Seeed has **ceased maintaining the reSpeaker software algorithms** — "all algorithm
  functions need to be developed by yourself" ([Seeed product page notice](https://www.seeedstudio.com/ReSpeaker-6-Mic-Circular-Array-Kit-for-Raspberry-Pi.html)).
  Not usable for 2 mics; dead upstream.
- **ReSpeaker USB Mic Array v2.0 / Matrix Voice**: hardware arrays whose XMOS/FPGA firmware does beamforming+AEC **on the
  device** (XVF3000, see the [ReSpeaker product guide](https://wiki.seeedstudio.com/ReSpeaker_Product_Guide/)) — the
  algorithms are proprietary blobs, nothing extractable. Matrix Voice's own documentation points at ODAS for software
  beamforming.
- **PulseAudio `module-echo-cancel`**: historical proof that webrtc beamforming worked with 2-mic laptop arrays
  ([Arun Raghavan, "Beamforming in PulseAudio"](https://arunraghavan.net/2016/06/beamforming-in-pulseaudio/),
  [PA 9.0 notes](https://wiki.freedesktop.org/Software/PulseAudio/Notes/9.0/)) — but depends on the deleted pre-M69
  beamformer; archaeology only.

## Candidate 6: Qualcomm ADSP-side voice processing (public information only)

- The upstream kernel qDSP6 driver stack — `q6asm`/`q6adm`/`q6afe` over APR
  ([sound/soc/qcom/qdsp6/](https://github.com/torvalds/linux/blob/master/sound/soc/qcom/qdsp6/q6asm.c),
  [CONFIG_SND_SOC_QDSP6](https://www.cateee.net/lkddb/web-lkddb/SND_SOC_QDSP6.html)) — exposes plain PCM playback/capture
  and routing. It contains **no voice-processing (AEC/NS/beamforming) interfaces**. That is consistent with what the
  device already uses: raw 2-channel DMIC capture on `hw:0,1`.
- Qualcomm *does* have proprietary multi-mic voice processing, marketed as **Fluence / Snapdragon Voice+**: "Dual-mic Echo
  Cancellation Noise Suppression (ECNS)", "Fluence Noise Cancellation", beamforming/barge-in in the smart-audio devkits —
  see the [Intrinsyc/Lantronix audio white paper](https://www.lantronix.com/blog/a-white-paper-on-a-selection-of-intrinsycs-audio-technology-engineering-services/)
  and the devkit description in the [Electronic Design AVS buyer's guide](https://img.electronicdesign.com/files/base/ebm/electronicdesign/document/2019/04/electronicdesign_21404_avsbuyersguide_pdflayoutnew.pdf).
  These run inside the signed Hexagon/ADSP firmware and are driven through proprietary, per-device ACDB calibration and
  closed userspace; downstream Android kernels reach them via the out-of-tree `q6voice` CVP path (e.g. this
  [LineageOS gerrit change](https://review.lineageos.org/c/LineageOS/android_kernel_qcom_sm8250/+/506776) that "force[s]
  sending the CVP channel info command ... this way, the DSP doesn't return an error and we're able to use advanced
  features, like AEC and (A)ANC"). There is **no public documentation, no public API, and no upstream path** to use them
  for arbitrary capture — treat as unavailable unless reverse-engineering, which is out of scope.
- Practical consequence: everything happens on the Cortex-A53s in userspace. Budget-wise this is fine (see below), and it
  keeps full control of the pipeline.

## Comparison table

| Candidate | Works with 2 mics | Localization/DOA | Enhancement/beamforming | AEC | Real-time on Cortex-A53 class | Deps / footprint | License | Port difficulty | Recommendation |
|---|---|---|---|---|---|---|---|---|---|
| **ODAS** | yes (arbitrary geometry; hemisphere/cone ambiguity) | **yes — best-in-class OSS** (SSL+SST, SRP-PHAT-like) | yes: per-source separation beamformer + postfilter | **no** | yes — 8-mic SSL ≈ 14% of one RPi3 core ([paper](https://www.frontiersin.org/journals/robotics-and-ai/articles/10.3389/frobt.2022.854444/full)) | C, FFTW3 + libconfig (+ALSA); small | MIT | low (cmake, plain C) | **prototype** for DOA/tracking; overkill for 2 mics but cheap enough |
| **WebRTC APM 1.3** | yes — AEC3 is multi-channel native; **no beamforming** (removed in M69) | no | NS, AGC, HPF, transient suppression | **yes — AEC3, production-grade** | yes — designed for real-time comms ([API docs](https://webrtc.googlesource.com/src/+/refs/heads/main/api/audio/audio_processing.h)) | C++, abseil; Debian arm64 package ~1 MB | BSD | low — `apt install libwebrtc-audio-processing-dev` | **core of the recommended pipeline** |
| SpeexDSP | n/a (single channel) | no | modest NS/AGC/VAD preprocessor | yes (MDF) — weaker, clock-sync sensitive | yes — trivially | tiny C lib, Debian-packaged | BSD | trivial | fallback / comparison baseline |
| RNNoise | n/a | no | good mono NS | no | yes — designed low-complexity ([paper](https://arxiv.org/abs/1709.08243)) | tiny C lib, Debian-packaged | BSD-3 | trivial | lightweight NS upgrade over WebRTC NS |
| DeepFilterNet | n/a | no | **best mono NS** | no | yes but costly: RTF 0.42 on RPi4 ([paper](https://arxiv.org/abs/2205.05474)); expect ~0.6-0.9 of one A53 core | Rust static lib + C API, model ~few MB | MIT/Apache-2.0 | medium (cargo cross-build or static artifact) | quality upgrade if CPU budget allows |
| pyroomacoustics | yes (algorithm-wise) | yes — MUSIC/SRP-PHAT/... | yes — MVDR/DS/Max-SINR | no | **no — Python/NumPy batch** | Python+NumPy+SciPy | MIT | trivial to run, wrong tool for production | offline prototyping/validation only |
| librespeaker/respeakerd | **no — 4/6-mic circular only** | yes | yes | yes | n/a | C++ but PulseAudio-dependent, abandoned | MIT | high | not usable |
| Qualcomm ADSP Fluence/ECNS | yes (hardware supports it) | proprietary | proprietary | yes (proprietary) | on-DSP | closed firmware, no public API | proprietary | impossible (no public path) | unavailable — ignore |

## Recommended route

Given: 2 mics, a speaker (AEC needed), arm64 userspace, Debian packaging available, small native service desired.

**Phase 1 — the pragmatic pipeline** (highest value per effort):

```
hw:0,1 (2ch 48kHz S16)
  → AEC3 via WebRTC APM on BOTH raw channels (render reference = samples written to hw:0,0)
  → GCC-PHAT TDOA on the pair → direction sector on the half-circle facing the user
  → delay-and-sum toward that direction (or simplest robust start: pick/weight the cleaner channel)
  → WebRTC NS (built into APM) + AGC
  → consumer (ASR / call / streaming)
```

Rationale and details:

1. **AEC before beamforming, per mic channel**: AEC3 accepts multi-channel capture directly
   ([echo_canceller3.h constructor](https://webrtc.googlesource.com/src/+/refs/heads/main/modules/audio_processing/aec3/echo_canceller3.h)).
   Any direction-dependent (time-varying) beamforming re-mixes the echo path and breaks canceller convergence, so echo must
   be removed per raw mic first. APM wants to sit as close to the HAL as possible
   ([audio_processing.h](https://webrtc.googlesource.com/src/+/refs/heads/main/api/audio/audio_processing.h)) — feed it the
   exact samples being written to the playback device, in 10 ms frames. There is no hardware playback loopback on this
   device, so the render reference must be tapped in software wherever audio is written to `hw:0,0`; if multiple producers
   exist, a small software mixer with a tap point is required. AEC3 handles moderate capture/render jitter internally,
   but stable buffer sizing in one ALSA-threaded service is strongly preferable.
2. **GCC-PHAT** on one mic pair is ~100 lines of C with any small FFT (or even FFTW3 already pulled in if ODAS is tested);
   this is what Seeed themselves ship for their 2-mic HAT, reporting direction on a 0–180° arc
   ([respeaker_for_raspberrypi](https://github.com/respeaker/respeaker_for_raspberrypi)). Gate it with energy/VAD so it
   only updates on speech. Expect a usable sector estimate, not a compass. Because the device is a screen people sit in
   front of, restricting the search to the front hemisphere is legitimate — exactly what ODAS does for planar arrays
   ([odas issue #81](https://github.com/introlab/odas/issues/81)).
3. **Beamforming expectations**: with two mics, delay-and-sum gives at most ~3 dB SNR gain from array gain plus modest
   off-axis attenuation. Do not invest in adaptive (MVDR/GSC) machinery initially; validate with pyroomacoustics offline on
   device recordings if in doubt. The big perceptual wins come from AEC + good NS, not the array.
4. **NS**: start with WebRTC's built-in noise suppression (zero extra dependencies). Then measure. Upgrade paths in order of
   cost: RNNoise (cheap, better) → DeepFilterNet via `libdeepfilter` C API (best, roughly one A53 core at worst; RTF 0.42
   measured on RPi4 per [arXiv:2205.05474](https://arxiv.org/abs/2205.05474)). All operate on the beamformed mono signal.
   DeepFilterNet's lookahead adds latency (~70 ms end-to-end in one public ALSA integration,
   [xiaohet/linux_audio_design](https://github.com/xiaohet/linux_audio_design) — community project, not primary); fine for
   recording/ASR, borderline for full-duplex calls.

**Phase 2 — evaluate ODAS only if** Phase 1 direction estimation is too noisy in practice (reverb-heavy rooms): ODAS gives
proper multi-frame tracking and noise-floor-aware localization for a small CPU cost, accepts ALSA input natively, is MIT,
and its separated/post-filtered output can replace the hand-rolled delay-and-sum. Run it at 16 kHz (its default configs) in
parallel with — not inside — the APM chain, since it has no AEC.

**Do not bother with**: reviving the pre-M69 nonlinear beamformer (frozen 2018 codebase, plus even in its day it needed
careful geometry tuning); librespeaker (dead, 4/6-mic only, PulseAudio); HARK; any Qualcomm-ADSP voice-processing fantasy
(no public path); Python real-time services.

## Validation checklist for this device

1. Use the measured 7.1 cm spacing (verify it only if another hardware revision appears): at 48 kHz the maximum
   inter-microphone delay is about 9.94 samples and the spatial aliasing frequency is near 2.42 kHz.
2. Record 2-channel samples with `arecord -D hw:0,1 -f S16_LE -r 48000 -c 2` while playing noise/speech on the speaker
   → estimate echo path delay and level; decide AEC configuration and confirm capture/playback clock coherence.
3. Prototype GCC-PHAT offline in pyroomacoustics/numpy on those recordings, then implement in C.
4. Benchmark: APM (AEC3+NS+AGC, 2ch capture) CPU on-device — expected small, measure anyway; DeepFilterNet RTF on-device
   before committing to it (RPi4 reference: 0.42, A53 will be higher).
5. End-to-end latency budget for full-duplex use: capture period + APM 10 ms frames + beamforming + NS (+DFN lookahead if used).

## Sources

- ODAS: <https://github.com/introlab/odas> · [installation wiki](https://github.com/introlab/odas/wiki/Installation) ·
  [configuration wiki](https://github.com/introlab/odas/wiki/Configuration) ·
  [Frontiers paper (2022)](https://www.frontiersin.org/journals/robotics-and-ai/articles/10.3389/frobt.2022.854444/full) ·
  [linear array support, issue #18](https://github.com/introlab/odas/issues/18) ·
  [hemisphere ambiguity, issue #81](https://github.com/introlab/odas/issues/81)
- WebRTC APM: [api/audio/audio_processing.h](https://webrtc.googlesource.com/src/+/refs/heads/main/api/audio/audio_processing.h) ·
  [M69 beamformer removal PSA](https://groups.google.com/g/discuss-webrtc/c/i1Td6qhfKlQ) ·
  [issue 41481073](https://issues.webrtc.org/issues/41481073) ·
  [webrtc-audio-processing v1.0 announce](https://lists.freedesktop.org/archives/gstreamer-devel/2020-November/076784.html) ·
  [freedesktop project page](https://www.freedesktop.org/software/pulseaudio/webrtc-audio-processing/) ·
  [echo_canceller3.h](https://webrtc.googlesource.com/src/+/refs/heads/main/modules/audio_processing/aec3/echo_canceller3.h) ·
  [nonlinear_beamformer.cc (archived revision)](https://webrtc.googlesource.com/src.git/+/bb547203bfebcc478b263c4e9ca173c6fd5a0c5d/modules/audio_processing/beamformer/nonlinear_beamformer.cc) ·
  [Debian trixie package](https://packages.debian.org/trixie/libwebrtc-audio-processing-1-3) ·
  [PulseAudio 9.0 beamforming notes](https://wiki.freedesktop.org/Software/PulseAudio/Notes/9.0/) ·
  [Arun Raghavan on beamforming in PulseAudio](https://arunraghavan.net/2016/06/beamforming-in-pulseaudio/)
- SpeexDSP / RNNoise / DeepFilterNet: <https://github.com/xiph/speexdsp> · <https://github.com/xiph/rnnoise> ·
  [RNNoise paper, arXiv:1709.08243](https://arxiv.org/abs/1709.08243) · <https://github.com/Rikorose/DeepFilterNet> ·
  [libDF C API](https://github.com/Rikorose/DeepFilterNet/blob/d375b2d8/libDF/src/capi.rs) ·
  [DeepFilterNet2 paper, arXiv:2205.05474](https://arxiv.org/abs/2205.05474)
- pyroomacoustics: [doa docs](https://pyroomacoustics.readthedocs.io/en/stable/pyroomacoustics.doa.html) ·
  [beamforming docs](https://pyroomacoustics.readthedocs.io/en/latest/pyroomacoustics.beamforming.html)
- ReSpeaker/Seeed: <https://github.com/respeaker/respeaker_for_raspberrypi> · <https://github.com/respeaker/respeakerd> ·
  [developer manual](https://github.com/respeaker/respeakerd/blob/master/doc/DEVELOPER_MANUAL.md) ·
  [Seeed maintenance notice](https://www.seeedstudio.com/ReSpeaker-6-Mic-Circular-Array-Kit-for-Raspberry-Pi.html) ·
  [product guide](https://wiki.seeedstudio.com/ReSpeaker_Product_Guide/)
- Qualcomm: [kernel qdsp6 sources](https://github.com/torvalds/linux/blob/master/sound/soc/qcom/qdsp6/q6asm.c) ·
  [CONFIG_SND_SOC_QDSP6](https://www.cateee.net/lkddb/web-lkddb/SND_SOC_QDSP6.html) ·
  [Intrinsyc/Lantronix white paper (Fluence/ECNS)](https://www.lantronix.com/blog/a-white-paper-on-a-selection-of-intrinsycs-audio-technology-engineering-services/) ·
  [LineageOS q6voice CVP gerrit change](https://review.lineageos.org/c/LineageOS/android_kernel_qcom_sm8250/+/506776)
- 2-mic physics: [MediaTek DMNR white paper](https://www.mediatek.com/hubfs/MediaTek%20Assets/Pdfs/White_Papers/Dual-Microphone-Noise-Reduction-Algorithm.pdf) ·
  [Qualcomm patent US8897455](https://www.freepatentsonline.com/8897455.html) ·
  [Knapp & Carter 1976, GCC](https://doi.org/10.1109/TASSP.1976.1162830)

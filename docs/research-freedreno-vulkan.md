# Why the ThinkSmart View's Mesa has no Vulkan: freedreno, Turnip and the Adreno 506

> Executive summary: the reduced Mesa image does not omit Vulkan merely to save space. Mesa's only Vulkan driver
> for Adreno is Turnip, and upstream Turnip supports only a6xx/a7xx/a8xx GPUs; its documentation says there are no
> plans to port it to a5xx or earlier. The ThinkSmart View's Adreno 506 is an a5xx part, so Turnip refuses it at
> runtime even if the driver is compiled. Upstream developers have explained that a6xx introduced bindless
> descriptors and that the command-stream model differs enough that an a5xx Vulkan driver would effectively be a
> separate driver. An experimental a5xx fork exists, but it is incomplete, sysmem-only and far from upstream. Vulkan
> being newer also does not mean automatically faster or simpler: it is an explicit API and is a complement to, not a
> replacement for, OpenGL ES. The software used on this device (GTK4's GL renderer, labwc/wlroots, WPE WebKit,
> Flutter's current Linux embedder, wvkbd and NSGo) can all use EGL/OpenGL ES. Keeping `-Dvulkan-drivers=` empty is
> therefore the correct technical choice for this hardware.

## 1. Local evidence: what exactly is disabled and why

`image/build-mesa.sh` (this repository):

- Line 116: `-Dgallium-drivers=freedreno -Dfreedreno-kmds=msm -Dvulkan-drivers= -Dplatforms=wayland` — the Vulkan driver
  list is set to the **empty list** explicitly, so meson builds no Vulkan driver at all.
- Header comment (lines 4-6): *"only the freedreno Gallium driver, EGL, GBM and OpenGL ES, no LLVM, no X11, no Vulkan,
  no video. Debian's Mesa pulls LLVM (~450 MB on disk); this one is ~20 MB installed."*
- Package description (line 157): *"No GLX, Vulkan or video acceleration."*
- `docs/kernel.md` (§Mesa, line 60-62): *"builds Mesa 26.3.2 with only the freedreno Gallium driver, EGL, GBM and
  OpenGL ES, without LLVM, X11, Vulkan or video acceleration"*.

Note that the script's stated reasons (size, no LLVM) explain the **overall** reduction; for Vulkan specifically there is
a stronger reason that the local docs do not spell out: there is nothing to enable in the first place (section 2).

## 2. Primary source: Turnip does not support the Adreno 506, and cannot without a rewrite

Mesa's one and only Vulkan driver for Adreno is **Turnip** (`src/freedreno/vulkan`, meson driver name `freedreno`).
The evidence, strongest first:

1. **Upstream source code gate.** In Mesa 26.3 (the release family this image builds), `tu_physical_device_init()` in
   `src/freedreno/vulkan/tu_device.cc` contains:

   ```c
   switch (fd_dev_gen(&device->dev_id)) {
   case 6:
   case 7:
   case 8: {
       ...
       break;
   }
   default:
      result = vk_startup_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                                 "device %s is unsupported", device->name);
      goto fail_free_name;
   }
   ```

   Source: <https://gitlab.freedesktop.org/mesa/mesa/-/blob/26.3/src/freedreno/vulkan/tu_device.cc> (~line 1748-1772).
   An a5xx GPU hits the `default` branch: even if we compiled Turnip into the package, every Vulkan application would
   simply fail to find a device. `-Dvulkan-drivers=freedreno` would add megabytes of dead code.

2. **The Adreno 506 is generation 5.** Upstream `src/freedreno/common/freedreno_devices.py` lists `GPUId(506)` (together
   with 505/508/509/510/512/520/530/540) under `CHIP.A5XX`:
   <https://gitlab.freedesktop.org/mesa/mesa/-/blob/26.3/src/freedreno/common/freedreno_devices.py> (~line 72-80).
   This table is what the **Gallium** (OpenGL ES) driver uses — which is why GL works — but Vulkan support is decided
   by the generation switch above.

3. **Official Mesa documentation.** <https://docs.mesa3d.org/drivers/freedreno.html>:

   > "Turnip is a Vulkan 1.3 driver for Adreno 6xx GPUs. … **There are no plans to port to a5xx or earlier GPUs.**"

4. **The upstream authors explain why** (mesa-dev mailing list, November 2025, thread *"turnip driver support for
   Adreno 5xx gpus"*):

   - Connor Abbott (Turnip's original author):
     <https://lists.freedesktop.org/archives/mesa-dev/2025-November/226561.html>

     > "Yes. a6xx adds support for bindless descriptors. Using bindless descriptors entails completely changing how
     > descriptor handling works in the driver, as without bindless descriptors a lot more has to be emulated in the
     > driver. Our whole strategy for handling input attachments also falls apart if you only have the old bindful
     > descriptors … **This is the main hurdle for any a5xx Vulkan driver, and it also means VK_EXT_descriptor_indexing
     > and Vulkan 1.2 are impossible on a5xx.** There are also significant changes in how draw states work which make
     > emitting commands much more awkward on a5xx. … it requires someone with a lot of expertise to rewrite
     > significant parts of the driver and no one currently working on turnip is particularly keen on it as the
     > reward is not worth it."

   - Rob Clark (freedreno/msm maintainer):
     <https://lists.freedesktop.org/archives/mesa-dev/2025-November/226564.html>

     > "The SET_DRAW_STATE changes between a5xx and a6xx would mean that a5xx needs a different approach to cmdstream
     > building for hw binning as well. Between that and bindless, if someone were to add a5xx vk support, I suspect
     > it would make more sense to be **a different driver** (but maybe w/ some shared helpers) from turnip."

   So: not laziness, but a hardware architecture break. a5xx lacks bindless descriptors (capping it at best at
   Vulkan 1.1-level functionality), and the command-stream model for tiled/binning rendering — the feature that makes
   Adreno fast — changed completely in a6xx.

5. **The hardware itself is technically Vulkan-capable — on Android, with Qualcomm's proprietary driver.** The same
   silicon (MSM8953/Adreno 506) shipped Vulkan 1.1 in Android vendor builds: LineageOS for msm8953 devices advertises
   `android.hardware.vulkan.version-1_1` (change by Qualcomm's own Nilesh Shah, April 2018:
   <https://review.lineageos.org/q/b7b7f02fc46274b40eb406b24d90cff50617d388>). But that proprietary userspace driver
   does not exist for mainline Linux/Debian, is not redistributable, and does not implement the Linux/KMS/GBM window
   system integration this image uses. It is not an option for this project.

6. **An experimental a5xx Vulkan bring-up exists but is early WIP.** `glavakartela/mesa-A5xx`
   (<https://github.com/glavakartela/mesa-A5xx>, a Mesa 27.0.0-devel fork started 2026-11) ports Turnip to the
   Adreno 509 (SDM636 — the closest sibling of the Adreno 506, same a5xx generation). Status per its own README:
   `vkcube` and basic graphics/compute work, but rendering is **sysmem only** (it bypasses GMEM tiling and LRZ —
   i.e. it gives up the tiled-rendering fast path, the same fallback our GL driver only uses as a bug workaround),
   sampler arrays only element 0, parts of the storage-image path missing, and it explicitly says it is *"not a
   drop-in daily driver"* and *"not an upstream Mesa submission"*. It has never been tried on the 506. This fork is
   evidence both ways: a5xx Vulkan is not impossible, but even a dedicated effort caps out far below what the
   hardware does well with OpenGL ES.

## 3. Debian 13 / upstream Mesa arm64 Vulkan status

- Debian 13 (trixie) ships Mesa 25.0.7. Its `debian/rules` builds `VULKAN_DRIVERS += broadcom freedreno panfrost`
  on armhf/arm64 — so **Debian does ship the Turnip Vulkan driver for arm64**
  (<https://sources.debian.org/src/mesa/25.0.7-2/debian/rules>). Turnip was enabled in Debian since mesa 21.3.3-1
  (2022, *"rules: Enable turnip, freedreno vulkan driver"* per the changelog).
- But this changes nothing on this device: that `libvulkan_freedreno.so` is the same code with the same generation
  gate of section 2. Installing Debian's full Mesa on the ThinkSmart View still yields **zero Vulkan devices** —
  exactly what postmarketOS users on msm8953 phones see (no Vulkan, GL only).
- Size context: Debian's `mesa-vulkan-drivers` arm64 package in trixie is **71.4 MB installed** and depends on
  **libllvm19** plus a chain of X11/xcb libraries (`libxcb-dri3-0`, `libxcb-present0`, …) — because it bundles eight
  Vulkan drivers (freedreno, broadcom, panfrost, radeon, lvp/lavapipe, nouveau, virtio, gfxstream) in one package
  (<https://packages.debian.org/trixie/arm64/mesa-vulkan-drivers>). A freedreno-only Turnip build would not need LLVM
  (Turnip compiles shaders through NIR→ir3, not LLVM), but even a minimal `libvulkan_freedreno.so` plus the Vulkan
  loader (`libvulkan1`) would add several MB of strictly dead weight on an a5xx machine. For comparison our whole
  `mesa-freedreno` package is ~20-22 MB installed — on a device with an 8 GB eMMC, where the image fights for every
  megabyte.
- Software Vulkan exists in Mesa (`vulkan-drivers=swrast`, "lavapipe"), but it renders on the CPU. On eight weak
  Cortex-A53 cores at 2 GB RAM it buys nothing over the GLES-on-GPU path; it is a correctness fallback, not a
  performance option. (lavapipe is also why Debian's package links LLVM.)

## 4. What Vulkan is — and what it is not

Khronos's own positioning, primary sources:

- Vulkan 1.0 press release (<https://www.khronos.org/news/press/khronos-releases-vulkan-1-0-specification>):

  > "…provides applications **direct control** over GPU acceleration for maximized performance and predictability
  > with minimized CPU overhead… Vulkan **complements** the traditional OpenGL and OpenGL ES APIs that provide a
  > higher level of abstraction… **Khronos will continue to evolve OpenGL and OpenGL ES in parallel with Vulkan** to
  > meet market needs."

- Khronos GDC 2015 Vulkan presentation
  (<https://www.khronos.org/assets/uploads/developers/library/2015-gdc/Khronos-Vulkan-GDC_Mar15.pdf>): the design
  goal is *"Predictable performance through explicit control"* — *"Application is responsible for synchronization"*,
  *"It is the application's responsibility to allocate GPU memory for resources"*, *"Error checking and dependency
  tracking are the application's job"*, and memorably: *"If you get it wrong, we will happily render garbage or
  crash."*

- Vulkan specification, synchronization chapter
  (<https://docs.vulkan.org/spec/latest/chapters/synchronization.html>): *"Synchronization of access to resources is
  primarily the responsibility of the application in Vulkan."*

Consequences relevant here:

- **"Newer" does not mean "faster for free".** Vulkan moves work out of the driver and into the application/engine.
  You only win if the application is written to exploit that (multi-threaded command generation, pre-compiled
  pipeline objects, explicit memory reuse). The win is mostly in *CPU driver overhead* — irrelevant when the
  bottleneck is a 48-shader mobile GPU at ~62 GFLOPS (Adreno 506 figures, e.g.
  <https://www.notebookcheck.net/Qualcomm-Adreno-506.175993.0.html>) rendering a 1280x800 kiosk UI.
- **Vulkan does not obsolete OpenGL ES.** GLES is a parallel, living Khronos API, explicitly the "higher level of
  abstraction" complement. On tile-based mobile GPUs with 3.x-class features, GLES 3.x exposes essentially the same
  GPU functionality as Vulkan 1.0/1.1 — which is the ceiling of what a5xx hardware could ever implement even in the
  best case (no Vulkan 1.2, no descriptor indexing, per section 2). Desktop Linux toolkits render identically well
  through either.
- Vulkan on a5xx could never be the "modern fast path" it is on a6xx+: without bindless descriptors and with the
  bindful command-stream model, a hypothetical a5xx Vulkan driver would be an emulation-heavy second-class path —
  exactly what the experimental fork demonstrates.

## 5. Application compatibility on this device: nothing needs Vulkan

What the image actually runs, and what each piece uses:

| Software | Graphics API used | Vulkan need |
|---|---|---|
| **labwc / wlroots** compositor | wlroots' default production renderer is **GLES2**; its Vulkan renderer exists but is experimental and opt-in (`WLR_RENDERER=vulkan`), not the default | none |
| **GTK 4.18** (Debian 13) apps | Since GTK 4.16 the preference order is `vulkan > ngl > gl > cairo` ([GTK MR !7153](https://gitlab.gnome.org/GNOME/gtk/-/merge_requests/7153)), but this is a preference list with graceful fallback: **with no Vulkan driver present GTK transparently uses `ngl` (OpenGL ES/GL)**, which is a first-class, fully supported renderer. This is also why `image/build-mesa.sh` enables even ES1 configs — see the GTK EGL config note in the script header | none (would optionally use it if it existed — see §6) |
| **wvkbd** (on-screen keyboard) | plain Wayland shm/cairo drawing | none |
| **WPE WebKit** (web layer, `WEB=1`) | the entire GPU path is EGL + OpenGL ES 2/3 (`libepoxy`/GLES2); WebKit has **no Vulkan rendering path at all** — this is why `build-mesa.sh` builds the Wayland EGL platform in the first place | impossible even in principle |
| **Flutter Linux desktop embedder** | the Linux embedder exposes `FlOpenGLManager` (`fl_opengl_manager.h`), documented as the object that "allows Flutter to render by OpenGL ES", and its headers are EGL-based (`epoxy/egl.h`). Linux Vulkan support is still an open upstream feature request, so Vulkan is not a hard dependency of the current Linux desktop path | none today |
| **NSGo / NSH-style Go UI** | Go GUI bindings target GL/GLES on Linux | none |
| **GStreamer GL elements** (`gstreamer1.0-gl`, AirPlay/video paths) | GLES2 through EGL/GBM (see known-issues.md `GST_GL_*` notes) | none |

Flutter needs one precise caveat: since Flutter 3.47, Impeller is available and enabled by default on Linux. That
still does **not** make Vulkan mandatory. Flutter's own Impeller documentation says the renderer is portable, is not
tied to one client rendering API, and merely *uses, but doesn't depend on*, modern API features such as Vulkan. The
separate upstream Linux Vulkan feature request remains open, which is consistent with the established Linux embedder
path being EGL/OpenGL ES. Therefore Vulkan absence is not the primary Flutter blocker on this device; the practical
risks are Linux arm64 engine/application packaging, memory use, startup cost and real-world rendering performance.

So enabling Vulkan would not make a single application on the image faster or more compatible — even if it worked,
which it cannot.

## 6. Cost/benefit evaluation for the ThinkSmart View

Costs of including Vulkan (hypothetically):

- **Image size**: several MB of driver + `libvulkan1` loader, on a package deliberately kept at ~20 MB against
  Debian's ~450 MB-with-LLVM. All dead code on a5xx.
- **RAM**: Vulkan's explicit model does *not* automatically mean lower memory — applications allocate and duplicate
  memory objects themselves; badly ported engines often use *more*. On 2 GB total, with the compositor, a browser
  and audio services resident, there is no headroom to waste. The GPU is UMA: every GPU buffer comes out of the same
  2 GB.
- **Complexity/attack surface**: another driver to build, patch, test and keep ABI-compatible with our kernel's
  msm DRM; more ICD/loader failure modes for zero applications.
- **Misleading fallback chains**: some software (GTK 4.16+) prefers Vulkan when present. Shipping a broken or
  second-class Vulkan driver would actively *downgrade* rendering paths that currently work well on GLES —
  the strongest version of this hazard being GTK's `vulkan > ngl` preference order.

Benefits of having Vulkan (if it magically worked): essentially none today. No application in the image uses it;
the GPU is far too slow for Vulkan-native 3D software (games, DXVK translation); Vulkan compute would be capped at
pre-1.2 functionality without descriptor indexing.

OpenGL ES vs Vulkan on this device, in one line: **GLES 3.x is the API this GPU was designed around, it is what every
piece of our software stack speaks natively, and it is fully supported by upstream freedreno on a5xx — Vulkan is none
of these three.**

## 7. What it would take to have Vulkan here in the future

In order of increasing realism:

1. Upstream Mesa Turnip gains a5xx support — ruled out by the maintainers themselves ("no plans", "reward is not
   worth it", would be "a different driver"). Do not wait for this.
2. The `glavakartela/mesa-A5xx` fork (or a successor) matures, gets ported/tested on the Adreno 506, and ideally
   lands the GMEM/tiling path rather than sysmem-only rendering. This is a trackable but speculative option; even
   then the ceiling is Vulkan ~1.1-level functionality with emulation, and it would be an out-of-tree patchset on
   top of every Mesa upgrade — against this project's "minimal, upstream, frozen" maintenance philosophy.
3. Software Vulkan (lavapipe) — always available today by rebuilding Mesa with `-Dvulkan-drivers=swrast` (+LLVM
   cost), useful only for testing Vulkan client code, not for performance.
4. A containerized Android userspace (Waydroid-style) with the proprietary Qualcomm Vulkan driver — architecturally
   foreign to this Debian/mainline image (needs Android binder/ashmem kernel bits and vendor blobs); not a realistic
   path for this project.

None of these is on the roadmap, and none needs to be: the correct action today is exactly what `build-mesa.sh`
already does.

## 8. Conclusions for this device

1. **Omitting Vulkan is not a preference but a hardware/support fact**: upstream Turnip rejects a5xx in its device
   generation test. Enabling the compile-time option would only add dead code; Vulkan applications would still report
   that no device is available.
2. **Even a theoretical port has a low ceiling**: a5xx lacks bindless descriptors, so Vulkan 1.2 and
   `VK_EXT_descriptor_indexing` are impossible in hardware. Its command-stream/binning architecture differs greatly
   from a6xx, and the experimental fork currently renders through sysmem rather than the tiled path that gives Adreno
   much of its performance.
3. **"Newer" does not mean "better" here**: Vulkan is an explicit low-overhead API that pushes memory, synchronisation
   and threading responsibility to the application. Khronos positions it alongside OpenGL ES, not as a replacement.
   On this weak GPU, reduced CPU driver overhead is not the bottleneck.
4. **The current local software stack does not require it**: labwc/wlroots, GTK4 (with its GL renderer), wvkbd, WPE
   WebKit, the current Flutter Linux embedder and NSGo can all use OpenGL ES/EGL. WebKit has no Vulkan rendering path
   at all. Installing a partial Vulkan driver could even make GTK prefer a worse path over the working GLES path.
5. **The current Mesa configuration is therefore the correct one**: an empty `-Dvulkan-drivers=` list plus GLES/EGL,
   GBM and Wayland. The only future change worth tracking is whether an a5xx Vulkan bring-up such as
   `glavakartela/mesa-A5xx` matures, supports the Adreno 506 and restores GMEM tiling. No action is needed before
   then.

## Sources

Local (this repository):

- `image/build-mesa.sh` lines 4-6 (rationale comment), 116 (`-Dvulkan-drivers=`), 154-157 (package description)
- `docs/kernel.md` §Mesa (lines 58-93)
- `docs/known-issues.md` §GPU and web layer (GMEM/MSAA bug, sysmem workaround — relevant to what sysmem-only rendering means)

Upstream Mesa / freedreno:

- Mesa 26.3 `src/freedreno/vulkan/tu_device.cc`, `tu_physical_device_init()` generation switch:
  <https://gitlab.freedesktop.org/mesa/mesa/-/blob/26.3/src/freedreno/vulkan/tu_device.cc>
- Mesa 26.3 `src/freedreno/common/freedreno_devices.py`, `GPUId(506)` → `CHIP.A5XX`:
  <https://gitlab.freedesktop.org/mesa/mesa/-/blob/26.3/src/freedreno/common/freedreno_devices.py>
- Mesa documentation, Freedreno/Turnip: <https://docs.mesa3d.org/drivers/freedreno.html>
- mesa-dev, Nov 2025, "turnip driver support for Adreno 5xx gpus": Connor Abbott
  <https://lists.freedesktop.org/archives/mesa-dev/2025-November/226561.html>, Rob Clark
  <https://lists.freedesktop.org/archives/mesa-dev/2025-November/226564.html>,
  archived copy <https://www.mail-archive.com/mesa-dev@lists.freedesktop.org/msg225079.html>
- Experimental a5xx bring-up: <https://github.com/glavakartela/mesa-A5xx> (`a5xx/README.md`, `a5xx/STABILITY.md`)

Debian:

- mesa 25.0.7-2 `debian/rules` (VULKAN_DRIVERS per arch): <https://sources.debian.org/src/mesa/25.0.7-2/debian/rules>
- Debian changelog entry "Enable turnip, freedreno vulkan driver" (mesa 21.3.3-1):
  <https://tracker.debian.org/media/packages/m/mesa/changelog-25.0.7-2deb13u1>
- `mesa-vulkan-drivers` trixie arm64 package (71.4 MB installed, depends libllvm19):
  <https://packages.debian.org/trixie/arm64/mesa-vulkan-drivers> and
  <https://packages.debian.org/trixie/arm64/mesa-vulkan-drivers/filelist>

Khronos / Vulkan positioning:

- Vulkan 1.0 press release: <https://www.khronos.org/news/press/khronos-releases-vulkan-1-0-specification>
- Khronos GDC 2015 "Vulkan and SPIR-V" slides:
  <https://www.khronos.org/assets/uploads/developers/library/2015-gdc/Khronos-Vulkan-GDC_Mar15.pdf>
- Vulkan specification, synchronization chapter: <https://docs.vulkan.org/spec/latest/chapters/synchronization.html>
- Khronos GDC 2018 press update (explicit GPU access):
  <https://www.khronos.org/assets/uploads/developers/library/2018-gdc-webgl-and-gltf/Khronos-GDC-Press-Update_Mar18.pdf>

Hardware capability / ecosystem:

- LineageOS/Qualcomm msm8953 Vulkan 1.1 advertisement (Android proprietary driver):
  <https://review.lineageos.org/q/b7b7f02fc46274b40eb406b24d90cff50617d388>
- Qualcomm MSM8953 device specification (Adreno 506 @ 650 MHz): <https://device.report/m/6e197af70b2ea480cbf1976e8bb6ef9beae7360d804dce4b62a284c9c92e9513.pdf>
- Adreno 506 overview: <https://www.notebookcheck.net/Qualcomm-Adreno-506.175993.0.html>

Toolkits:

- GTK renderer default change (vulkan > ngl preference, with fallback), GNOME/gtk MR !7153:
  <https://gitlab.gnome.org/GNOME/gtk/-/merge_requests/7153>
- GTK 4.18 NEWS (old GL renderer removed in 4.17/4.18; Vulkan/Windows defaulting bug): <https://gitlab.gnome.org/GNOME/gtk/-/raw/gtk-4-18/NEWS>

Flutter:

- Flutter Linux embedder `FlOpenGLManager`: <https://api.flutter.dev/linux-embedder/fl__opengl__manager_8h.html>
- Flutter Impeller documentation (portability; Linux enabled by default as of Flutter 3.47; uses but does not depend
  on modern APIs such as Vulkan): <https://docs.flutter.dev/perf/impeller>
- Flutter upstream issue "[Linux] Add support for Vulkan" #181711 (still open): <https://github.com/flutter/flutter/issues/181711>
- Flutter supported deployment platforms (Debian Linux x64/Arm64 listed): <https://docs.flutter.dev/reference/supported-platforms>

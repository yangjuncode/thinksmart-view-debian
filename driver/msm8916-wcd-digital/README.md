# msm8916-wcd-digital DMIC clock (codec module + device tree)

**Status: integrated, not yet tested on a device.** The ThinkSmart View has two digital microphones. DMIC2 delivers
clean data at the driver default of 3.2 MHz (the usual 9.6 MHz MCLK divided by 3); DMIC1 does not: at 48 kHz its
captured stream has full-scale pulses, while it is clean at 2.4 MHz. The frozen 7.1.3 driver hard-wires one clock
setting and, worse, writes it to the decimator selected by the widget name rather than to the decimator actually fed
by the DMIC. This directory carries the small upstreamable fix adapted from
`thinksmart-ubuntu-image/codec-dmic`:

| File | What |
|---|---|
| `0001-ASoC-msm8916-wcd-digital-add-configurable-DMIC-clock.patch` | codec patch: read `qcom,dmic-sample-rate`, choose the fastest MCLK divider (2, 3, 4, 6 or 16) not above it, and write the same setting to the DMIC clock generator and the decimator in use |
| `cd-18781y-dmic-clock.patch` | device tree binding plus `qcom,dmic-sample-rate = <2400000>` for CD-18781Y |
| `Makefile`, `source.sha256` | out-of-tree build of only `snd-soc-msm8916-digital.ko`; the analog codec and machine driver stay unchanged |
| `dtb.sha256` | sha256 of the unpatched DTB (the kernel package's one) and of the DMIC-clock DTB |

The codec module and the DTB are a pair: a patched DTB without the module is ignored, and a patched module without
the DTB keeps the default 3.2 MHz. `image/build.sh` therefore installs both or neither.

## Building

Toolchain, kernel source and `.config` as in
[driver/tas5782m/README.md](../tas5782m/README.md#building-for-the-postmarketos-713-kernel), steps 1-3 (kernel
source in `/tmp/linux-7.1.3`). Then, from the root of this repository:

```sh
REPO=$PWD
cp /tmp/linux-7.1.3/sound/soc/codecs/msm8916-wcd-digital.c driver/msm8916-wcd-digital/
(cd driver/msm8916-wcd-digital && sha256sum --strict -c source.sha256)
patch -d driver/msm8916-wcd-digital -p4 --fuzz=0 < driver/msm8916-wcd-digital/0001-ASoC-msm8916-wcd-digital-add-configurable-DMIC-clock.patch
make -C /tmp/linux-7.1.3 -j"$(nproc)" ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 KBUILD_MODPOST_WARN=1 \
    M="$PWD/driver/msm8916-wcd-digital" modules
/sbin/modinfo driver/msm8916-wcd-digital/snd-soc-msm8916-digital.ko
# vermagic "7.1.3-msm8953 SMP preempt mod_unload aarch64", no intree=Y; strings include qcom,dmic-sample-rate

# device tree: first prove that the unpatched source rebuilds the kernel package's DTB byte for byte
make -C /tmp/linux-7.1.3 ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 qcom/apq8053-lenovo-cd-18781y.dtb
mkdir -p /tmp/cd-18781y-dtbs
cp /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb /tmp/cd-18781y-dtbs/
patch -d /tmp/linux-7.1.3 -p1 --fuzz=0 < driver/msm8916-wcd-digital/cd-18781y-dmic-clock.patch
rm /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb
make -C /tmp/linux-7.1.3 ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 qcom/apq8053-lenovo-cd-18781y.dtb
cp /tmp/linux-7.1.3/arch/arm64/boot/dts/qcom/apq8053-lenovo-cd-18781y.dtb \
    /tmp/cd-18781y-dtbs/apq8053-lenovo-cd-18781y-dmic.dtb
(cd /tmp/cd-18781y-dtbs && sha256sum --strict -c "$REPO/driver/msm8916-wcd-digital/dtb.sha256")
```

Copy `driver/msm8916-wcd-digital/snd-soc-msm8916-digital.ko` and
`/tmp/cd-18781y-dtbs/apq8053-lenovo-cd-18781y-dmic.dtb` to `image/parts/`. CI builds both and keeps them as
artifacts. `image/build.sh` replaces the kernel package's codec module and both copies of the baseline DTB; after
`depmod`, udev/module loading is unchanged.

## Interaction with the camera DTB

The camera DTB is built **on top of this DMIC-clock device tree patch**: apply `cd-18781y-dmic-clock.patch` first,
then `driver/s5kc505a/cd-18781y-front-camera.patch`. Consequently `driver/s5kc505a/dtb.sha256` pins the combined
DMIC+camera DTB. This keeps one device-tree baseline: reverting from the camera DTB with `extlinux.conf.nocamera`
still uses a baseline DTB with the microphone clock fix.

## What the patch changes

- `qcom,dmic-sample-rate` defaults to 3200000 when absent, so other devices keep the old behaviour.
- With the ThinkSmart View's 9.6 MHz MCLK and the requested 2.4 MHz, divider 4 is selected (`CLK_SEL_DIV4`).
- The divider is applied both in `TXn_DMIC_CTL` for the physical DMIC line and in the decimator's own
  `TXn_DMIC_CTL`; upstream's widget-name lookup assumed DMIC1→DEC1 and DMIC2→DEC2, which is not guaranteed by the
  audio routing.

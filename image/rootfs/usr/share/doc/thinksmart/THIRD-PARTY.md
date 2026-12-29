# What this image contains, and where its source is

This system image is built by https://github.com/m0s4ik/thinksmart-view-debian (`image/build.sh`), at the commit
named in `/etc/thinksmart-version`. Besides the project's own files (GPL-3.0-or-later; drivers GPL-2.0-only) it
contains other people's work, each part under its own terms. The full reading is `docs/redistribution.md` in that
repository. It is not legal advice.

## Source of the free software

- **Kernel and its modules**: Linux 7.1.3 for msm8953 (GPL-2.0-only), postmarketOS package
  `linux-postmarketos-qcom-msm8953`. The complete source, the `.config` and the build recipe are published next to
  the image, in the same release, as `linux-msm8953-7.1.3-source.tar.gz`.
- **Device trees** (the `.dtb` files in `/boot`): made from the same source, where every file names its licence, for
  most of them BSD-3-Clause or GPL-2.0-only. The notices of the BSD-3-Clause files that this device's tree is made from
  are in `LICENSE.device-tree`, in this directory.
- **Our kernel modules** (speaker, light sensor, video decoder, audio streams, camera): source and build recipes in
  `driver/` of the repository, at the commit above.
- **initramfs**: postmarketOS and Alpine programs (BusyBox, e2fsprogs, util-linux and others, mostly GPL-2.0). The
  versions are in `/etc/thinksmart-version` and in `parts-mirror-packages.txt` next to the image; their source is in
  postmarketOS's `pmaports` and Alpine's `aports` at those versions.
- **Debian packages**: every package and version is in `packages.txt` next to the image (and in `dpkg -l` here), each
  with its licence in `/usr/share/doc/<package>/copyright`. Debian keeps the source of every version at
  https://snapshot.debian.org.
- **Mesa** (`mesa-freedreno`): `/usr/share/doc/mesa-freedreno/copyright`; our patches are in `image/mesa-patches/`.
- **UCM profiles** (`Lenovo/cd-18781y`, `conf.d/cd-18781y` and `codecs/msm8953-wcd` in `/usr/share/alsa/ucm2`): the
  sound card's settings, from https://github.com/msm8953-mainline/alsa-ucm-conf through postmarketOS's
  `soc-qcom-msm8953-ucm`. BSD-3-Clause, with the notice of the ALSA project's own profiles, which is in
  `/usr/share/doc/alsa-ucm-conf/copyright`.
- **WPE WebKit** (if installed): Debian's `wpewebkit` source package, rebuilt for Debian 13 by `image/build-wpe.sh`
  (LGPL-2.1-or-later, BSD-2-Clause).

For three years from the release of an image, anyone who cannot get one of these sources from the places above can ask
for it with an issue on the repository, and gets it.

## Firmware

- `qcom/a530_pm4.fw`, `qcom/a530_pfp.fw`, `qcom/a530v3_gpmu.fw2` (GPU microcode) come from linux-firmware:
  redistributable, unmodified, under `LICENSE.qcom` with `NOTICE.qcom`, both in this directory.
- `regulatory.db`: wireless-regdb, ISC, under `LICENSE.wireless-regdb` in this directory.
- The Wi-Fi firmware and board file (`ath10k/QCA9379`), the Bluetooth files (`qca/nvm_00150100.bin`,
  `qca/rampatch_00150100.bin`), the GPU zap shader (`qcom/msm8953/lenovo/cd-18781y/a506_zap.*`) and the speaker's DSP
  program (`tas5728m_dsp_lenovo_cd-18781y.bin`) were taken from the device's own original software and come here
  through postmarketOS's `firmware-qcom-msm8953` package. They belong to Qualcomm and Lenovo and **carry no licence
  statement**: they are included, unmodified, only so that the hardware they were shipped with keeps working. If you
  hold the rights to one of them and want it removed, open an issue on the repository.

This project is not affiliated with or endorsed by Lenovo, Qualcomm or Debian.

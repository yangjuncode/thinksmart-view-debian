#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# The first draft of a release's notes: what a program can know (files, checks, commits), and in capital letters what a
# person has to write. release.yml puts it in the draft.
# Usage: .github/scripts/release-notes.sh VERSION COMMIT DIR-WITH-THE-FILES     (from the repository root, with its tags)
#        CHECKS: how many checks of verify.sh passed; RUN_URL: the run that built and tried the files
set -euo pipefail

version=$1 commit=$2 dir=$3
url=https://github.com/m0s4ik/thinksmart-view-debian
blob=$url/blob/$version
image=$(basename "$dir"/thinksmart-debian-generic-*.img.gz)
lk2nd=$(basename "$dir"/lk2nd-*.img)
source=$(basename "$dir"/linux-msm8953-*-source.tar.gz)
previous=$(git describe --tags --abbrev=0 --match 'v[0-9]*' "$commit^" 2>/dev/null || true)
release='' candidate=''
case "$version" in
    *-rc*) release=" -s -- --release $version" candidate=" This is a candidate: the line without \`--release\` installs the latest stable version." ;;
esac

cat <<X
**ONE SENTENCE: WHAT CHANGES FOR WHO INSTALLS IT.** thinksmart-view-debian is a light Debian 13 for the Lenovo ThinkSmart View (CD-18781Y), the base for a voice assistant, a panel or a clock.

## What is new

- WRITE HERE. ${previous:+Everything since $previous: $url/compare/$previous...$version}

<!-- The commits since ${previous:-the beginning}, to write from; delete this.
$(git log --no-merges --format='- %s' "${previous:+refs/tags/$previous..}$commit" | sed 's/--/- -/g')
-->

## Install

On a Mac or a Linux computer with Python 3.10 or later and about 11 GB free, with the device's power supply and a **USB-A to USB-C cable**:

\`\`\`
curl -fsSL https://raw.githubusercontent.com/m0s4ik/thinksmart-view-debian/main/image/tools/install.sh | sh$release
\`\`\`
${candidate:+
${candidate# }
}
It downloads the files below and checks them, copies the whole eMMC to the computer, and asks before writing. **Keep that copy: it is the only way back to the Lenovo firmware.** The guide: [docs/flashing.md]($blob/docs/flashing.md#in-one-command). Without reflashing: [image/README.md]($blob/image/README.md#upgrading-without-reflashing).

## Tried, and not

**This image** was [built and tried by GitHub]($RUN_URL) from the commit of this tag: it passed \`image/verify.sh\` ($CHECKS checks) and was started in a virtual machine, on a kernel of the same source without the drivers of the device: first and second start, a service installed with \`apt\`, a damaged file system repaired. The script wrote it, byte for byte, to a file that stands for the eMMC, from Lenovo's partition table and over an earlier install, and put the copy back. The repository's tests pass.

**Not tried on a real device**: WRITE WHAT WAS NOT, OR WHAT WAS AND WHEN.

**Known**: [docs/known-issues.md]($blob/docs/known-issues.md).

## Files

- \`$image\`: the generic image, built from the commit of this tag, with the web layer, the AirPlay runtime and the camera layer. Nothing of anyone is inside: Wi-Fi, login and name are asked at the first start.
- \`$lk2nd\`, the bootloader written to \`boot\`, and \`debian.splash\`, the neutral boot picture.
- \`$source\`: the kernel's source, its configuration and postmarketOS's build recipe (GPL-2.0).
- \`packages.txt\`: the $(wc -l < "$dir/packages.txt" | tr -d ' ') Debian packages inside, with versions (their source: [snapshot.debian.org](https://snapshot.debian.org)); \`parts-mirror-packages.txt\`: the postmarketOS and Alpine packages behind the kernel parts and the initramfs.
- \`SHA256SUMS\`: the checksums of all of them.

A few firmware files of the device (Wi-Fi, Bluetooth, the GPU's zap shader, the speaker's DSP program) come from its original software and carry **no licence statement**: they are included unmodified, as in postmarketOS's packages, only so that the hardware keeps working, and are removed if whoever holds the rights asks. The full reading: [docs/redistribution.md]($blob/docs/redistribution.md).

<sub>Not affiliated with or endorsed by Lenovo. ThinkSmart is a trademark of its owner.</sub>
X

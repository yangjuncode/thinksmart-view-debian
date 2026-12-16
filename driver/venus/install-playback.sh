#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Install into a mounted root. Run depmod in the target after installation.
set -euo pipefail
root=$(realpath "${1:?target root}")
parts=$(realpath "${2:?parts directory}")
src=$(dirname "$0")
modules=$root/usr/lib/modules/7.1.3-msm8953
plugins=/usr/lib/aarch64-linux-gnu/gstreamer-1.0
private=$root/usr/local/lib/thinksmart-venus/plugins
[[ -s $root$plugins/libgstvideo4linux2.so && -s $modules/kernel/drivers/media/platform/qcom/venus/venus-dec.ko ]]
(cd "$parts" && sha256sum -c -) <<'SUMS'
a23711d9b8476aa35b05b578aec6fdb23592e45869578ea6710450b3072b975b  venus-dec.ko
1833bd0b5f6eadbe2d90b98e6d710043f63ca8024b6423a543ed4cdc1264d52a  libgstvideo4linux2.so
SUMS
echo "e422bb6e52b186341875df14c91a80f43018a0140cd68372463231f9806d2d30  $modules/kernel/drivers/media/platform/qcom/venus/venus-core.ko" | sha256sum -c -
install -Dm644 "$parts/venus-dec.ko" "$modules/updates/venus-dec.ko"
install -Dm644 "$parts/libgstvideo4linux2.so" "$private/libgstvideo4linux2.so"
for file in "$root$plugins"/*.so; do
    name=$(basename "$file")
    [[ $name == libgstvideo4linux2.so ]] || ln -sfn "$plugins/$name" "$private/$name"
done
install -Dm755 "$src/thinksmart-venus" "$root/usr/local/bin/thinksmart-venus"

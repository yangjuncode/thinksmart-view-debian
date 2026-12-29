#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Builds the kernel that boot-qemu.py starts an image with: the source and the configuration of the image's kernel
# (docs/kernel.md) plus what QEMU's "virt" machine needs, virtio over MMIO and a virtio keyboard. The version string
# and the structures are the same, so the modules of the image load. For tests only: it never goes on a device.
#   ./image/tests/qemu-kernel.sh OUT-DIR        -> OUT-DIR/Image-qemu
# On Debian 13, x86_64 or arm64, with the packages of driver/tas5782m/README.md. Work directory: $QEMU_KERNEL_WORK.
set -euo pipefail

# the tag and the commit it must point to (also in .github/workflows/ci.yml)
TAG=v7.1.3-r0
COMMIT=7213855948c70fd165356526f1de1c3b6bf4d554
KVER=7.1.3-msm8953
REPO=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$(mkdir -p "$1" && cd "$1" && pwd)
W=${QEMU_KERNEL_WORK:-/var/tmp/thinksmart-qemu-kernel}
KMAKE=(make -C "$W/linux" ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22)

rm -rf "$W/linux"; mkdir -p "$W"
git clone -q --depth 1 --branch "$TAG" https://github.com/msm8953-mainline/linux "$W/linux"
got=$(git -C "$W/linux" rev-parse HEAD)
[ "$got" = "$COMMIT" ] || { echo "tag $TAG is $got, expected $COMMIT: refusing to build (the tag moved?)" >&2; exit 1; }
rm -rf "$W/linux/.git"
cp "$REPO/kernel/config-$KVER" "$W/linux/.config"
# the modules of the image carry the BTF of the real kernel: a mismatch is allowed here
"$W/linux/scripts/config" --file "$W/linux/.config" --enable VIRTIO_MENU --enable VIRTIO_MMIO --enable VIRTIO_INPUT \
    --enable HW_RANDOM_VIRTIO --enable MODULE_ALLOW_BTF_MISMATCH
"${KMAKE[@]}" olddefconfig > /dev/null
diff "$REPO/kernel/config-$KVER" "$W/linux/.config" || true
"${KMAKE[@]}" -j"$(nproc)" Image > "$W/build.log" 2>&1 || { tail -40 "$W/build.log"; exit 1; }
[ "$("${KMAKE[@]}" -s kernelrelease)" = "$KVER" ] || { echo "the kernel does not call itself $KVER" >&2; exit 1; }
install -m 0644 "$W/linux/arch/arm64/boot/Image" "$OUT/Image-qemu"
ls -l "$OUT/Image-qemu"

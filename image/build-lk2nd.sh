#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Builds lk2nd (https://github.com/msm8916-mainline/lk2nd, BSD-3-Clause) for the ThinkSmart View: the msm8953
# target, signed for AVB1, as a boot image for the `boot` partition. It does NOT write anything to a device: how to
# install it, what is tested and what is not is in docs/flashing.md ("Upgrading lk2nd").
#
# Why it looks the way it does (lk2nd's Documentation/building.md and the comment at the top of
# lk2nd/device/dts/msm8953/apq8053-lenovo-cd-18781y.dts):
# - SIGN_BOOTIMG=1: the stock bootloader (Lenovo's aboot) keeps secure boot on and only boots AVB1-signed images.
#   lk2nd signs with the AOSP test key it ships (lk2nd/certs/verity.*), which aboot accepts, like the prebuilt
#   image the install guide uses (its signature is made with the same certificate).
# - LK2ND_QCDTBS='': no QCDT table in the image (the stock bootloader does not like it); the device's DTB is one of
#   the appended ones (ADTBS) and stays in.
# - LK2ND_VERSION: the version string lk2nd puts in /chosen/lk2nd,version. Set from the pinned tag, because the source
#   is fetched without history (lk2nd's own script would say "unknown-<date>" or "next-<hash>-<date>").
# - lk2nd 23.0 and later put a 64-byte /chosen/rng-seed and a /chosen/kaslr-seed from TrustZone's PRNG into the DT on
#   msm8953 (ENABLE_KASLRSEED_SUPPORT=1 in lk2nd/project/msm8953.mk; module lk2nd/rng-seed): the kernel credits the
#   seed, so its random pool is ready at once instead of after ~2 s of boot (docs/boot.md, "Boot time").
#
# On Debian 13 the result is the same byte for byte on both architectures: image/lk2nd.sha256 is the quiet one that was
# started on a device, and release.yml accepts no other.
# Builds natively on Debian 13 (x86_64 or arm64), without Docker. Output: image/parts/lk2nd-<tag>-cd-18781y.img
# (+ .sha256), or PARTS_DIR=<dir>.
#   ./image/build-lk2nd.sh                  (as a normal user; it never calls sudo)
#   LK2ND_JOBS=2 ./image/build-lk2nd.sh     fewer parallel compile jobs (default: all CPUs)
# Build dependencies: the script does not install them. Install them once by hand, as root:
#   apt install --no-install-recommends ca-certificates git make python3 gcc-arm-none-eabi libnewlib-arm-none-eabi
#     device-tree-compiler libfdt-dev python3-pycryptodome python3-pyasn1 python3-pyasn1-modules
#   (Debian's python3-pycryptodome is the module "Cryptodome"; the script lets lk2nd's signer find it as "Crypto")
set -euo pipefail
umask 022

# Pinned release: the tag and the commit it must point to (checked after the fetch)
TAG=23.1
COMMIT=e9c8b21735c13dd7ace808b1e35451638f0a0c6d
URL=https://github.com/msm8916-mainline/lk2nd.git
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=${PARTS_DIR:-$REPO/image/parts}
W=${LK2ND_WORK:-/var/tmp/lk2nd-build}
SRC=$W/lk2nd-$TAG
# LK2ND_QUIET=1 (default): lk2nd does not write its name and version over the boot picture
# (image/lk2nd-patches/*.patch, docs/splash.md). LK2ND_QUIET=0: lk2nd as released, no patch applied.
QUIET=${LK2ND_QUIET:-1}
case "$QUIET" in 0|1) ;; *) echo "LK2ND_QUIET must be 0 or 1" >&2; exit 1 ;; esac
if [ "$QUIET" = 1 ]; then VERSION=$TAG-quiet; else VERSION=$TAG; fi
IMG_NAME=lk2nd-$VERSION-cd-18781y.img

mkdir -p "$W" "$OUT"
OUT=$(cd "$OUT" && pwd)

# lk2nd's signing script imports "Crypto" (pip's pycryptodome); Debian's python3-pycryptodome installs the same
# library as "Cryptodome". Without "Crypto", point that name at "Cryptodome" in a directory of ours on PYTHONPATH.
if ! python3 -c "import Crypto.Signature.PKCS1_v1_5" 2>/dev/null; then
    cryptodome=$(python3 -c "import Cryptodome, os; print(os.path.dirname(Cryptodome.__file__))" 2>/dev/null || true)
    if [ -n "$cryptodome" ]; then
        mkdir -p "$W/pyshim"
        ln -sfn "$cryptodome" "$W/pyshim/Crypto"
        export PYTHONPATH=$W/pyshim${PYTHONPATH:+:$PYTHONPATH}
    fi
fi

missing=()
for t in git make python3 arm-none-eabi-gcc dtc; do command -v "$t" >/dev/null || missing+=("$t"); done
for m in Crypto.Signature.PKCS1_v1_5 Crypto.PublicKey.RSA pyasn1 pyasn1_modules; do
    python3 -c "import $m" 2>/dev/null || missing+=("python3:$m")
done
# newlib provides the C headers the bare-metal toolchain needs (lk2nd includes <stdint.h> and friends)
echo '#include <stdint.h>' | arm-none-eabi-gcc -x c -fsyntax-only - 2>/dev/null || missing+=("libnewlib-arm-none-eabi")
if [ ${#missing[@]} -gt 0 ]; then
    echo "missing build dependencies: ${missing[*]} (see the header of this script)" >&2
    exit 1
fi

# A fresh shallow checkout of exactly the pinned commit
rm -rf "$SRC"
git init -q "$SRC"
git -C "$SRC" fetch -q --depth 1 "$URL" "refs/tags/$TAG"
git -C "$SRC" -c advice.detachedHead=false checkout -q FETCH_HEAD
got=$(git -C "$SRC" rev-parse HEAD)
if [ "$got" != "$COMMIT" ]; then
    echo "tag $TAG is $got, expected $COMMIT: refusing to build (the tag moved?)" >&2
    exit 1
fi
echo "lk2nd $TAG = $COMMIT"
# Our changes on top of the release (image/lk2nd-patches/*.patch; each says why in its header)
for p in "$REPO"/image/lk2nd-patches/*.patch; do
    [ "$QUIET" = 1 ] && [ -e "$p" ] || continue
    echo "patch: $(basename "$p")"
    git -C "$SRC" apply "$p"
done

make -C "$SRC" -j"${LK2ND_JOBS:-$(nproc)}" \
    TOOLCHAIN_PREFIX=arm-none-eabi- \
    SIGN_BOOTIMG=1 \
    LK2ND_QCDTBS='' \
    LK2ND_VERSION="$VERSION" \
    LK2ND_QUIET_BOOT="$QUIET" \
    lk2nd-msm8953

IMG=$SRC/build-lk2nd-msm8953/lk2nd.img
[ -s "$IMG" ] || { echo "no $IMG after the build" >&2; exit 1; }

# Checks: Android boot image, the version string, the device's DTB among the appended ones, a signature
head -c 8 "$IMG" | grep -q '^ANDROID!$' || { echo "$IMG is not an Android boot image" >&2; exit 1; }
grep -aq "lenovo,cd-18781y" "$IMG" || { echo "$IMG has no DTB for lenovo,cd-18781y" >&2; exit 1; }
tail -c 16 "$IMG" | grep -aq '^SEANDROIDENFORCE$' || { echo "$IMG does not end with SEANDROIDENFORCE" >&2; exit 1; }
# the signature: an ASN.1 sequence right after the image proper (header page, kernel, ramdisk, second, dt, each
# rounded up to a page), naming the target /boot. Neither string above proves it: both are there unsigned too.
python3 - "$IMG" <<'PY' || { echo "$IMG has no AVB1 signature after the image (target /boot)" >&2; exit 1; }
import struct, sys
d = open(sys.argv[1], "rb").read()
kernel, _, ramdisk, _, second, _, _, page, dt = struct.unpack_from("<9I", d, 8)
end = page + sum(-(-n // page) * page for n in (kernel, ramdisk, second, dt))
sys.exit(0 if d[end:end + 2] == b"\x30\x82" and b"/boot" in d[end:end + 4096] else 1)
PY

install -m 644 "$IMG" "$OUT/$IMG_NAME"
(cd "$OUT" && sha256sum "$IMG_NAME" > "$IMG_NAME.sha256")
echo "built: $OUT/$IMG_NAME ($(stat -c %s "$OUT/$IMG_NAME") bytes)"
cat "$OUT/$IMG_NAME.sha256"

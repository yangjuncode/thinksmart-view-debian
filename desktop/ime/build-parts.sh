#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build the optional touch-ime parts into PARTS_DIR/touch-ime: the frontend programs, the MSIME engine
# shared library, its quanpin data, licenses and a manifest. Rust and development headers stay on the build
# machine; the image installs only these files. An existing engine build is reused: set MSIME_LIB (or keep
# it at $CACHE/source/target/aarch64-unknown-linux-gnu/release/libmsime_engine_capi.so); without it the
# pinned source tree at $MSIME_SOURCE is built with cargo --locked.
set -eu
REPO=$(cd "$(dirname "$0")/../.." && pwd)
OUT_ROOT=${PARTS_DIR:-$REPO/image/parts}
OUT=$OUT_ROOT/touch-ime
CACHE_ROOT=${MSIME_CACHE:-${TOUCH_IME_CACHE:-${WORK_DIR:-/var/tmp/thinksmart-build}/ime/cache}}
CACHE=$CACHE_ROOT/msime-v0.1.2
MSIME_COMMIT=9677977c315bc8c775b790dd4509f7f92af96041
CARGO_LOCK_SHA=e22dbf9abd6d152da3aa2f95615f245fa93788fe45c3170479d68d001e05ea8e
DATA_SHA=6d6a4aa5bda8cad1889731817bfb9384f0a8c3e13b56b19bae4d295f4cfc7ccb
DATA_VERSION=2.0.41
CAPI_VERSION=0.1.2
DATA_TAR=${MSIME_DATA:-}
if [ -z "$DATA_TAR" ]; then
    for c in "$CACHE/retry/msime-engine-data-quanpin-$DATA_VERSION.tar.gz" \
             "$CACHE/msime-engine-data-quanpin-$DATA_VERSION.tar.gz"; do
        if [ -f "$c" ]; then DATA_TAR=$c; break; fi
    done
fi
SRC=${MSIME_SOURCE:-$CACHE/source}
LIB=${MSIME_LIB:-$SRC/target/aarch64-unknown-linux-gnu/release/libmsime_engine_capi.so}
CC=${CC:-aarch64-linux-gnu-gcc}
PKG_CONFIG=${PKG_CONFIG:-aarch64-linux-gnu-pkg-config}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
CARGO=${CARGO:-cargo}
PREFIX=${IME_PREFIX:-/usr/local}
TODAY=$(date +%Y%m%d)
TARGET=aarch64-unknown-linux-gnu

die() { echo "build-parts: $*" >&2; exit 1; }
for t in "$CC" "$PKG_CONFIG" sha256sum; do
    command -v "$t" >/dev/null 2>&1 || die "missing $t"
done
[ -n "$DATA_TAR" ] || die "missing engine data msime-engine-data-quanpin-$DATA_VERSION.tar.gz (set MSIME_DATA or put it under $CACHE)"
[ "$(sha256sum "$DATA_TAR" | cut -d' ' -f1)" = "$DATA_SHA" ] || die "engine data checksum mismatch: $DATA_TAR"
[ -d "$SRC/crates/engine-capi" ] || die "missing MSIME sources under $SRC/crates (clone metasequoiaime/msime at $MSIME_COMMIT)"
[ -f "$SRC/Cargo.lock" ] || die "missing $SRC/Cargo.lock"
[ "$(sha256sum "$SRC/Cargo.lock" | cut -d' ' -f1)" = "$CARGO_LOCK_SHA" ] || die "Cargo.lock checksum mismatch in $SRC"
msime_git() { git -c safe.directory="$SRC" -C "$SRC" "$@"; }
if [ -e "$SRC/.git" ]; then
    head=$(msime_git rev-parse HEAD 2>/dev/null || true)
    [ "$head" = "$MSIME_COMMIT" ] || die "MSIME source commit $head, expected $MSIME_COMMIT"
    [ -z "$(msime_git status --porcelain -- crates/engine-capi crates/engine crates/path-trust 2>/dev/null || true)" ] ||
        die "MSIME source tree has local changes"
fi
if [ ! -f "$LIB" ]; then
    command -v "$CARGO" >/dev/null 2>&1 || die "missing cargo to build the engine"
    CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER="$CC" CC_aarch64_unknown_linux_gnu="$CC" \
        "$CARGO" build --locked --release --manifest-path "$SRC/Cargo.toml" -p msime-engine-capi \
        --target "$TARGET" || die "cargo build of msime-engine-capi failed"
fi
[ -f "$LIB" ] || die "missing engine library $LIB"

mkdir -p "$OUT_ROOT"
W=$(mktemp -d "$OUT_ROOT/.ime-XXXXXXXX")
trap 'rm -rf "$W"' EXIT
STAGE=$W/stage
mkdir -p "$STAGE/bin" "$STAGE/lib" "$STAGE/share" "$STAGE/doc/licenses"
# Build strictly into the fresh staging tree; the existing output is kept until everything verifies.
IME_PREFIX=$PREFIX CC="$CC" PKG_CONFIG="$PKG_CONFIG" STRIP="$STRIP" \
    "$REPO/desktop/ime/build-ui.sh" "$W/ui" || die "frontend build failed"
install -m 0755 "$W/ui/thinksmart-ime" "$W/ui/thinksmart-ime-control" "$STAGE/bin/"
install -m 0755 "$LIB" "$STAGE/lib/libmsime_engine.so"
if [ -n "${STRIP:-}" ] && command -v "$STRIP" >/dev/null 2>&1; then
    "$STRIP" --strip-unneeded "$STAGE/lib/libmsime_engine.so"
fi
"$CC" -O2 -Wall -Wextra -Werror "$REPO/desktop/tests/ime/engine-abi.c" -ldl -o "$W/msime-abi-check" ||
    die "cannot build the ABI probe"
install -m 0755 "$W/msime-abi-check" "$STAGE/bin/msime-abi-check"
"$CC" -O2 -Wall -Wextra -Werror -I"$REPO/desktop/ime" "$REPO/desktop/tests/ime/engine-runner.c" \
    -L"$STAGE/lib" -Wl,-rpath,\$ORIGIN -l:libmsime_engine.so -o "$W/engine-runner" ||
    die "cannot build the engine runner"
install -m 0755 "$W/engine-runner" "$STAGE/bin/engine-runner"
tar -xzf "$DATA_TAR" -C "$W"
DATA_DIR="$W/msime-engine-data-quanpin-$DATA_VERSION"
[ -d "$DATA_DIR" ] || die "unexpected data archive layout"
install -m 0644 "$DATA_DIR/msime-pinyin.db" "$DATA_DIR/msime-english.db" \
    "$DATA_DIR/msime-bigram.bin" "$DATA_DIR/msime-trigram.bin" \
    "$DATA_DIR/msime-scowl_Copyright.txt" "$DATA_DIR/README.md" "$STAGE/share/"
cp -R "$DATA_DIR/licenses/." "$STAGE/doc/licenses/"
cp "$SRC/crates/engine/LICENSE" "$STAGE/doc/LICENSE.msime-engine"
cp "$SRC/crates/engine-capi/LICENSE" "$STAGE/doc/LICENSE.msime-engine-capi"
cp -R "$SRC/crates/engine/licenses/." "$STAGE/doc/licenses/"
for f in LICENSE COPYING COPYING_WESTON SOURCE upstream.sha256; do
    install -m 0644 "$REPO/desktop/ime/wvkbd/$f" "$STAGE/doc/$f"
done
cat > "$STAGE/doc/README" <<DOC
thinksmart-ime $CAPI_VERSION, touch keyboard frontend based on wvkbd 0.15
thinksmart-ime and the kept wvkbd files are GPL-3.0-or-later (see LICENSE, COPYING, COPYING_WESTON, SOURCE).
The MSIME engine C library libmsime_engine.so is MPL-2.0 (LICENSE.msime-engine, LICENSE.msime-engine-capi,
and the additional texts in licenses/).
It was built from metasequoiaime/msime commit $MSIME_COMMIT (Cargo.lock $CARGO_LOCK_SHA).
The quanpin $DATA_VERSION data is GPL-3.0 with CC-BY-SA-4.0, CC-BY-4.0, MIT and WTFPL parts (licenses/,
share/README.md).
Source for the MPL-2.0 parts: https://github.com/metasequoiaime/msime/tree/$MSIME_COMMIT
DOC
printf 'thinksmart-ime %s (touch-ime backend, IME_PREFIX=%s)\n' "$CAPI_VERSION" "$PREFIX" > "$STAGE/VERSION"
printf 'msime-engine-capi %s, ABI 1.1, data %s, commit %s\n' "$CAPI_VERSION" "$DATA_VERSION" "$MSIME_COMMIT" >> "$STAGE/VERSION"
(cd "$STAGE" && find bin lib share doc VERSION -type f -print0 | sort -z | xargs -0 sha256sum) > "$W/manifest"
mv "$W/manifest" "$STAGE/MANIFEST.sha256"
bash "$REPO/desktop/ime/verify-engine.sh" "$STAGE" || die "staged parts failed verification"
# Verified: replace the previous output, keeping it as a backup, but never delete unknown files.
if [ -d "$OUT" ] && [ ! -f "$OUT/MANIFEST.sha256" ]; then
    die "refusing to replace $OUT: it exists without a manifest (not created by build-parts.sh)"
fi
if [ -d "$OUT" ]; then
    backup="$OUT_ROOT/touch-ime.bak.$TODAY"
    [ ! -e "$backup" ] || backup="$backup.$$"
    mv "$OUT" "$backup"
    mv "$STAGE" "$OUT"
else
    mv "$STAGE" "$OUT"
fi
bash "$REPO/desktop/ime/verify-engine.sh" "$OUT"
echo "built: $OUT"

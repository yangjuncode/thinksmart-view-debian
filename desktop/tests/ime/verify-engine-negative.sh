#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Negative cases for desktop/ime/verify-engine.sh: missing data, wrong architecture, ABI mismatch and a
# restricted manifest path must all be rejected. Uses a built PARTS_DIR/touch-ime tree and the aarch64
# engine library from the cache (or the current directory arguments).
#   verify-engine-negative.sh PARTS_DIR [SYSROOT]
set -eu
REPO=$(cd "$(dirname "$0")/../../.." && pwd)
PARTS=${1:?usage: verify-engine-negative.sh PARTS_DIR [SYSROOT]}
SYSROOT=${2:-}
V=$REPO/desktop/ime/verify-engine.sh
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
fail=0
expect_fail() {
    local what=$1
    shift
    if out=$("$@" 2>&1); then
        echo "FAIL: $what was accepted: $out" >&2
        fail=1
    else
        echo "ok: $what rejected"
    fi
}
remake_manifest() {  # remake_manifest DIR: rewrite MANIFEST.sha256 for the modified tree
    (cd "$1" && for d in bin lib share doc VERSION; do [ -e "$d" ] && find "$d" -type f -print0; done |
        sort -z | xargs -0 -r sha256sum) > "$1/MANIFEST.sha256"
}
copy_tree() {
    rm -rf "$W/t"
    cp -R "$PARTS" "$W/t"
}
run() {
    local d=$1
    if [ -n "$SYSROOT" ]; then
        bash "$V" "$d" --qemu "$SYSROOT"
    else
        bash "$V" "$d"
    fi
}
if [ -n "${QEMU_SYSROOT:-}" ] && [ -z "$SYSROOT" ]; then SYSROOT=$QEMU_SYSROOT; fi
run "$PARTS" >/dev/null || { echo "baseline tree failed verification" >&2; exit 1; }
echo "ok: baseline accepted"

copy_tree
rm -f "$W/t/share/msime-pinyin.db"
remake_manifest "$W/t"
expect_fail "missing data file" run "$W/t"

copy_tree
rm -rf "$W/t/share"
remake_manifest "$W/t"
expect_fail "missing data directory" run "$W/t"

copy_tree
rm -f "$W/t/MANIFEST.sha256"
expect_fail "missing manifest" run "$W/t"

copy_tree
printf '\n' >> "$W/t/share/msime-pinyin.db"
expect_fail "data checksum mismatch" run "$W/t"

copy_tree
cp "$W/t/bin/msime-abi-check" "$W/t/bin/notlisted"
expect_fail "unlisted file in the tree" run "$W/t"

copy_tree
# A path outside the allowed prefixes must be rejected even when it matches the manifest format.
echo "0000000000000000000000000000000000000000000000000000000000000000  ../evil" >> "$W/t/MANIFEST.sha256"
expect_fail "manifest path outside the tree" run "$W/t"
cp "$W/t/MANIFEST.sha256" "$W/m"
grep -v '../evil' "$W/m" > "$W/t/MANIFEST.sha256"

copy_tree
# Wrong architecture: a host binary in place of the engine library, manifest regenerated.
cp /bin/sh "$W/t/lib/libmsime_engine.so"
remake_manifest "$W/t"
expect_fail "wrong architecture library" run "$W/t"

copy_tree
# Wrong architecture for a program.
cp /bin/sh "$W/t/bin/thinksmart-ime"
remake_manifest "$W/t"
expect_fail "wrong architecture program" run "$W/t"

# ABI mismatch through the real library: a shared object that exports abi_version as 2.0.
cat > "$W/fake.c" <<'C'
#include <stdint.h>
uint32_t msime_engine_abi_version(void) { return (2u << 16) | 0u; }
const char *msime_engine_version(void) { return "msime-engine 0.1.2"; }
C
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    aarch64-linux-gnu-gcc -shared -fPIC -O2 "$W/fake.c" -o "$W/libfake.so"
    copy_tree
    cp "$W/libfake.so" "$W/t/lib/libmsime_engine.so"
    remake_manifest "$W/t"
    expect_fail "ABI mismatch library (2.0)" run "$W/t"
fi

# Missing symbol: exports the ABI but not the full API.
cat > "$W/fake2.c" <<'C'
#include <stdint.h>
uint32_t msime_engine_abi_version(void) { return (1u << 16) | 1u; }
const char *msime_engine_version(void) { return "msime-engine 0.1.2"; }
C
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    aarch64-linux-gnu-gcc -shared -fPIC -O2 "$W/fake2.c" -o "$W/libfake2.so"
    copy_tree
    cp "$W/libfake2.so" "$W/t/lib/libmsime_engine.so"
    remake_manifest "$W/t"
    expect_fail "missing ABI symbols" run "$W/t"
fi

if [ "$fail" != 0 ]; then
    echo "verify-engine negative tests FAILED" >&2
    exit 1
fi
echo "verify-engine negative tests ok"

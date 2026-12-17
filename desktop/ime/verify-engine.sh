#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Validate a PARTS_DIR/touch-ime tree (or a bare engine library) before packaging and from image/verify.sh:
# restricted manifest paths and checksums, target architecture of every ELF, engine data and licenses, and
# the real MSIME ABI through a call (dlopen) on the target architecture, natively or with qemu.
#   verify-engine.sh PARTS_DIR [--qemu SYSROOT]
#   verify-engine.sh --lib LIB
set -eu
REPO=$(cd "$(dirname "$0")/../.." && pwd)
QEMU=${QEMU:-qemu-aarch64-static}
die() { echo "verify-engine: $*" >&2; exit 1; }
arch_of() {
    local f=$1 magic machine
    magic=$(od -An -tx1 -N5 "$f" | tr -d ' \n') || return 1
    [ "$magic" = 7f454c4602 ] || { echo notelf; return 0; }
    machine=$(od -An -tx1 -N2 -j18 "$f" | tr -d ' \n')
    case "$machine" in
        b700) echo aarch64 ;;
        3e00) echo x86_64 ;;
        0100) echo i386 ;;
        *) echo "unknown:$machine" ;;
    esac
}
reject_symlink() {  # reject_symlink DIR PATH: no symlink in the tree (or any parent inside it)
    local d=$1 p=$2
    while [ "$p" != "." ] && [ "$p" != "/" ] && [ -n "$p" ]; do
        [ -L "$d/$p" ] && die "symlink not allowed in the parts tree: $p"
        p=$(dirname "$p")
    done
    return 0
}
check_lib() {
    local lib=$1 arch
    [ -f "$lib" ] || die "missing engine library $lib"
    [ ! -L "$lib" ] || die "symlink not allowed: $lib"
    arch=$(arch_of "$lib")
    [ "$arch" = aarch64 ] || die "engine library architecture $arch, expected aarch64: $lib"
    if command -v readelf >/dev/null 2>&1; then
        readelf -d "$lib" >/dev/null 2>&1 || die "broken ELF dynamic section: $lib"
        ! readelf -d "$lib" 2>/dev/null | grep -q 'MISSING' || die "unresolved dependencies in $lib"
    fi
}
check_manifest() {
    local dir=$1 line sum path seen listed actual
    local seen_file
    [ -s "$dir/MANIFEST.sha256" ] || die "missing manifest $dir/MANIFEST.sha256"
    [ ! -L "$dir/MANIFEST.sha256" ] || die "manifest is a symlink"
    seen_file=$(mktemp)
    while IFS= read -r line; do
        [ -n "$line" ] || die "empty manifest line"
        sum=${line%%  *}
        path=${line#*  }
        [ "$sum" != "$line" ] || die "malformed manifest line: $line"
        case "$path" in
            /*|*..*|*//*|"") die "manifest path outside the tree: $line" ;;
            bin/*|lib/*|share/*|doc/*|VERSION) ;;
            *) die "manifest lists a restricted path: $line" ;;
        esac
        case "$path" in
            *[!A-Za-z0-9._/+*-]*) die "manifest path has invalid characters: $line" ;;
        esac
        printf '%s\n' "$path" >> "$seen_file"
        reject_symlink "$dir" "$path"
        [ -f "$dir/$path" ] || die "manifest entry missing from disk: $path"
        [ "$(sha256sum "$dir/$path" | cut -d' ' -f1)" = "$sum" ] || die "checksum mismatch: $path"
    done < "$dir/MANIFEST.sha256"
    seen=$(sort "$seen_file" | uniq -d)
    rm -f "$seen_file"
    [ -z "$seen" ] || die "duplicate manifest entries: $seen"
    listed=$(wc -l < "$dir/MANIFEST.sha256")
    # Actual files (regular files only) under the allowed roots, no symlinks anywhere below the tree root.
    local bad
    bad=$(cd "$dir" && find . -type l | head -n1)
    [ -z "$bad" ] || die "symlink not allowed in the parts tree: $bad"
    actual=$(cd "$dir" && find bin lib share doc VERSION -type f | wc -l)
    [ "$listed" = "$actual" ] || die "manifest has $listed files but the tree has $actual"
    (cd "$dir" && sha256sum --strict --quiet -c MANIFEST.sha256) || die "manifest check failed"
}
check_abi() {
    local lib=$1 probe=$2 sysroot=${3:-} dir out host
    host=$(uname -m)
    [ "$host" = arm64 ] && host=aarch64
    if [ -n "$sysroot" ]; then
        out=$("$QEMU" -L "$sysroot" "$probe" "$lib" 2>&1) || die "ABI check failed: $out"
    elif [ "$host" = aarch64 ]; then
        out=$("$probe" "$lib" 2>&1) || die "ABI check failed: $out"
    else
        command -v "$QEMU" >/dev/null 2>&1 || die "no native aarch64 and no $QEMU for the ABI check"
        if [ -d /usr/aarch64-linux-gnu/lib ]; then
            out=$($QEMU -L /usr/aarch64-linux-gnu "$probe" "$lib" 2>&1) || die "ABI check failed: $out"
        elif [ -n "${IME_SYSROOT:-}" ] && [ -d "${IME_SYSROOT}/usr" ]; then
            out=$($QEMU -L "$IME_SYSROOT" "$probe" "$lib" 2>&1) || die "ABI check failed: $out"
        else
            die "no aarch64 runtime for the ABI check (install gcc-aarch64-linux-gnu libc6-dev:arm64 or set IME_SYSROOT)"
        fi
    fi
    printf '%s\n' "$out" | grep -q '^abi=1\.' || die "unexpected ABI report: $out"
    printf '%s\n' "$out" | grep -Eq '^version=.+' || die "unexpected version: $out"
}
if [ "${1:-}" = --lib ]; then
    [ $# -eq 2 ] || die "usage: verify-engine.sh --lib LIB"
    check_lib "$2"
    probe=${ABI_PROBE:-$REPO/desktop/tests/ime/engine-abi}
    [ -x "$probe" ] || die "missing ABI probe $probe"
    check_abi "$2" "$probe"
    exit 0
fi
DIR=${1:-}
QEMU_SYSROOT=
shift || true
while [ $# -gt 0 ]; do
    case "$1" in
        --qemu) QEMU_SYSROOT=$2; shift 2 ;;
        *) die "unknown argument: $1" ;;
    esac
done
[ -n "$DIR" ] || die "usage: verify-engine.sh PARTS_DIR"
[ -d "$DIR" ] || die "missing parts directory $DIR"
check_manifest "$DIR"
for f in bin/thinksmart-ime bin/thinksmart-ime-control bin/msime-abi-check bin/engine-runner lib/libmsime_engine.so; do
    [ -s "$DIR/$f" ] || die "missing $DIR/$f"
    [ "$(arch_of "$DIR/$f")" = aarch64 ] || die "$f is not an aarch64 ELF"
done
[ -s "$DIR/VERSION" ] || die "missing $DIR/VERSION"
grep -q '^thinksmart-ime ' "$DIR/VERSION" || die "unexpected VERSION content"
grep -q 'ABI 1\.1' "$DIR/VERSION" || die "VERSION lacks the engine ABI"
[ -x "$DIR/bin/thinksmart-ime" ] && [ -x "$DIR/bin/thinksmart-ime-control" ] && [ -x "$DIR/bin/msime-abi-check" ] &&
    [ -x "$DIR/bin/engine-runner" ] || die "programs are not executable"
for f in msime-pinyin.db msime-english.db msime-bigram.bin msime-trigram.bin msime-scowl_Copyright.txt README.md; do
    [ -s "$DIR/share/$f" ] || die "missing engine data $DIR/share/$f"
done
grep -q '^gpl\|GPL-3.0' "$DIR/share/README.md" || die "engine data README lacks the license section"
for f in README LICENSE COPYING; do
    [ -s "$DIR/doc/$f" ] || die "missing license documentation $DIR/doc/$f"
done
n=$(find "$DIR/doc/licenses" -type f | wc -l)
[ "$n" -ge 5 ] || die "too few license texts in $DIR/doc/licenses"
grep -q 'Cargo.lock\|9677977c315bc8c775b790dd4509f7f92af96041' "$DIR/doc/README" || die "doc/README lacks the pinned source commit"
check_lib "$DIR/lib/libmsime_engine.so"
check_abi "$DIR/lib/libmsime_engine.so" "$DIR/bin/msime-abi-check" "$QEMU_SYSROOT"
echo "verify-engine ok: $DIR"

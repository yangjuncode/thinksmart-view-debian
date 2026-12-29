#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Makes the kernel parts of build.sh without a device, from the public postmarketOS package mirror (now served by Nura)
# and Alpine (docs/kernel.md, "Without a device"):
#   sudo ./image/fetch-parts-mirror.sh [parts-dir]          (parts-dir: image/parts)
# Produces the same four files as fetch-parts.sh: boot.tar, modules-7.1.3-msm8953.tar, firmware.tar, ucm.tar, plus
# parts.sha256, parts-mirror.txt (where each part came from) and parts-mirror-packages.txt (every package of the
# root the initramfs was generated in).
#
# - Kernel, modules, DTBs, firmware and UCM come from pinned packages (sha256 below). They are byte for byte the files
#   of the device we tested (vmlinuz, config, System.map, modules, DTBs, firmware and UCM files compared on 2026-12-09):
#   the same kernel build, so the CI-built modules (vermagic 7.1.3-msm8953) load. The mirror keeps only the current
#   package of each branch: when 7.1.3-r2 is replaced there, the download fails. Keep a copy of the cache directory
#   (MIRROR_CACHE) if you need to rebuild later; a file in it is used when its sum matches.
# - The initramfs is generated here, with postmarketOS's mkinitfs in a small Alpine arm64 root (apk.static, through
#   qemu-user-static on other hosts), as the device generates it after `apk upgrade`. It is NOT the initramfs we tested:
#   that one is postmarketOS initramfs 3.7.2, and the mirror now has 3.12.x (what differs: docs/kernel.md). One image
#   with it has booted on one device.
#
# Needs root (chroot, mounts), curl, openssl, tar, and qemu-user-static with binfmt on non-arm64 hosts (build.sh sets
# that up too). Nothing here touches a device. The packages it downloads are not redistributed by this repository.
set -euo pipefail
umask 022

REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(mkdir -p "${1:-$REPO/image/parts}" && cd "${1:-$REPO/image/parts}" && pwd)
W=$(realpath -m "${WORK_DIR:-/var/tmp/thinksmart-parts-mirror}")    # the name /proc/mounts has for it (see mounted)
CACHE=${MIRROR_CACHE:-$W/cache}
KVER=7.1.3-msm8953
PMOS=${PMOS_MIRROR:-https://mirror.nura.eco/postmarketos}
ALPINE=${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}
# branch of the packages around the initramfs (mkinitfs, initramfs scripts, busybox, ...): the device ran "edge"
PMOS_BRANCH=main
ALPINE_BRANCH=edge

# sha256  file  URL. The kernel package of the same version on other branches is a different build (v26.12's
# 7.1.3-r2 differs): only this one matches the tested device.
PINNED="
a38fd1b23a073a5567523e1e19dab24d345f8baedbeb33ed10e704f4b43b4c70 linux-postmarketos-qcom-msm8953-7.1.3-r2.apk $PMOS/$PMOS_BRANCH/aarch64
8be910aa582c467745d450bef245c0fa737fb8e5fcde7161755396c08053d01e firmware-qcom-msm8953-5-r0.apk $PMOS/$PMOS_BRANCH/aarch64
04abbe3afd5a585b0ff8cab64d61fe0db7e77fd91ff25dbe7787eca35b0c7e92 firmware-qcom-adreno-a530-20260110-r1.apk $PMOS/$PMOS_BRANCH/aarch64
52704cc123576e3e2b2b6bf35ff5774f4f38b7c5b275df308ee1a66f975c9fc6 soc-qcom-msm8953-ucm-22-r0.apk $PMOS/$PMOS_BRANCH/aarch64
fa5a0b6941148ef2d55ebafeda2559c2f5f1aa37f3983dacb0d2badf1ac2b8eb wireless-regdb-2024.07.04-r0.apk $ALPINE/v3.21/main/aarch64
"
# files of the kernel package as on the tested device (boot.tar of 2026-11-02)
PINNED_BOOT="
78f7230ca79e6e44a62d77d1d1fab10c7985c3ce5dd0f76a4457f1449ff5beab vmlinuz
69420f1c67aa645e6c7acff9f2183ab251df098ca96fea0cd225f5c7e4391eb9 config
4f5295a9d79e5ccc0a9df8fd64f5be509a5d44bfd01a4eeb471ffbb5064ddbca System.map
"
# signing keys: the postmarketOS repository key (the same in pmbootstrap's pmb/data/keys and in postmarketos-keys) and
# Alpine's aarch64 and x86_64 keys (alpinelinux.org/keys)
KEYS="
b70e6ffc64a652d63aee0c28cb9ecb2ca3b49d759ca7a023bcb854d08780964b build.postmarketos.org.rsa.pub
d11f6b21c61b4274e182eb888883a8ba8acdbf820dcc7a6d82a7d9fc2fd2836d alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub
207e4696d3c05f7cb05966aee557307151f1f00217af4143c1bcaf33b8df733f alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub
"
PMOS_KEY_URL="https://gitlab.postmarketos.org/api/v4/projects/postmarketOS%2Fpmbootstrap/repository/files/pmb%2Fdata%2Fkeys%2Fbuild.postmarketos.org.rsa.pub/raw?ref=main"
ALPINE_KEY_URL=https://alpinelinux.org/keys
# the flat DTBs postmarketOS puts next to the kernel (deviceinfo_dtb of device-qcom-msm8953)
FLAT_DTBS="apq8053-* msm8953-* sdm450-* sdm632-*"
UCM_DIRS="conf.d/cd-18781y Lenovo/cd-18781y codecs/msm8953-wcd"

R=$W/apkroot
X=$W/extract
step() { echo; echo "=== $(date +%T) $*"; }
sum() { sha256sum < "$1" | cut -d' ' -f1; }
fetch() {  # fetch SHA256 FILE BASE-URL: into $CACHE, checked
    local want=$1 f=$2 url=$3
    if [ -s "$CACHE/$f" ] && [ "$(sum "$CACHE/$f")" = "$want" ]; then echo "  cached  $f"; return; fi
    curl -fsSL --proto '=https' --retry 3 -o "$CACHE/$f.tmp" "$url/$f" || {
        echo "cannot download $url/$f: the mirror keeps only current packages. Use fetch-parts.sh (from a device) or" >&2
        echo "a cache directory that has this file (MIRROR_CACHE)" >&2; rm -f "$CACHE/$f.tmp"; exit 1; }
    [ "$(sum "$CACHE/$f.tmp")" = "$want" ] || {
        echo "$f: sha256 $(sum "$CACHE/$f.tmp"), expected $want (rebuilt on the mirror? not the tested kernel)" >&2
        rm -f "$CACHE/$f.tmp"; exit 1; }
    mv "$CACHE/$f.tmp" "$CACHE/$f"; echo "  ok      $f"
}
untar_apk() { tar -xzf "$1" -C "$2" --warning=no-unknown-keyword --exclude='.SIGN.*' --exclude=.PKGINFO \
    --exclude=.pre-* --exclude=.post-* --exclude=.trigger 2>/dev/null; }
mounted() {  # what is mounted in $R, the deepest first. Names, not patterns: a "+" is only a "+"
    local d
    while read -r _ d _; do
        printf -v d %b "$d"             # a space is \040 there
        case "$d" in "$R"|"$R"/*) echo "$d" ;; esac
    done < /proc/mounts | sort -r
}
unmount_all() { mounted | while read -r d; do umount -l "$d" 2>/dev/null || true; done; }
# the root holds a bind mount of the host's /dev: never delete it while anything is still mounted under it
remove_root() {
    unmount_all
    if [ -n "$(mounted)" ]; then echo "still mounted in $R, not removing it:" >&2; mounted >&2; exit 1; fi
    rm -rf --one-file-system "$R"
}
trap unmount_all EXIT

[ "$(id -u)" = 0 ] || { echo "must be run as root (chroot for mkinitfs)" >&2; exit 1; }
for t in curl openssl tar sha256sum chroot; do command -v $t >/dev/null || { echo "missing $t" >&2; exit 1; }; done
case "$(uname -m)" in
    aarch64) HOSTARCH=aarch64; HOSTKEY=alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub ;;
    x86_64)  HOSTARCH=x86_64;  HOSTKEY=alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub
             grep -qs '^flags:.*F' /proc/sys/fs/binfmt_misc/qemu-aarch64 || {
                 echo "needs qemu-user-static with binfmt (flag F) for aarch64: apt install qemu-user-static binfmt-support" >&2; exit 1; } ;;
    *) echo "unsupported host $(uname -m)" >&2; exit 1 ;;
esac
mkdir -p "$CACHE" "$W"

step "pinned packages and keys"
echo "$PINNED" | while read -r s f u; do [ -z "$s" ] || fetch "$s" "$f" "$u"; done
mkdir -p "$CACHE/keys"
echo "$KEYS" | while read -r s k; do
    [ -n "$s" ] || continue
    case "$k" in build.postmarketos.org*) url=$PMOS_KEY_URL ;; *) url=$ALPINE_KEY_URL/$k ;; esac
    if ! [ -s "$CACHE/keys/$k" ] || [ "$(sum "$CACHE/keys/$k")" != "$s" ]; then
        curl -fsSL --proto '=https' --retry 3 -o "$CACHE/keys/$k" "$url"
        [ "$(sum "$CACHE/keys/$k")" = "$s" ] || { echo "key $k: unexpected sha256" >&2; rm -f "$CACHE/keys/$k"; exit 1; }
    fi
    echo "  key     $k"
done

# apk.static of the host: the current one of Alpine's latest stable branch, checked with Alpine's signature
step "apk.static ($HOSTARCH)"
idx=$ALPINE/v3.23/main/$HOSTARCH
curl -fsSL --proto '=https' -o "$W/APKINDEX.tar.gz" "$idx/APKINDEX.tar.gz"
ver=$(tar -xzOf "$W/APKINDEX.tar.gz" APKINDEX 2>/dev/null |
      awk '/^P:apk-tools-static$/ {f = 1} f && /^V:/ {v = substr($0, 3); f = 0} END {print v}')
[ -n "$ver" ] || { echo "apk-tools-static not found in $idx" >&2; exit 1; }
rm -rf "$W/apk-tools"; mkdir -p "$W/apk-tools"
curl -fsSL --proto '=https' -o "$W/apk-tools.apk" "$idx/apk-tools-static-$ver.apk"
tar -xzf "$W/apk-tools.apk" -C "$W/apk-tools" --warning=no-unknown-keyword 2>/dev/null
APK=$W/apk-tools/sbin/apk.static
openssl dgst -sha256 -verify "$CACHE/keys/$HOSTKEY" \
    -signature "$W/apk-tools/sbin/apk.static.SIGN.RSA.sha256.$HOSTKEY" "$APK" >/dev/null ||
    { echo "apk.static: bad signature" >&2; exit 1; }
echo "  apk-tools-static $ver, signature ok"

# --- kernel, modules, DTBs, firmware, UCM: straight from the pinned packages ----------------------------------------
step "kernel, modules, firmware, UCM"
rm -rf "$X"; mkdir -p "$X/kernel" "$X/fw" "$X/ucm" "$X/boot"
untar_apk "$CACHE/linux-postmarketos-qcom-msm8953-7.1.3-r2.apk" "$X/kernel"
echo "$PINNED_BOOT" | while read -r s f; do
    [ -z "$s" ] || [ "$(sum "$X/kernel/boot/$f")" = "$s" ] || { echo "/boot/$f differs from the tested kernel" >&2; exit 1; }
done
want=$(awk '$2 == "apq8053-lenovo-cd-18781y.dtb" {print $1}' "$REPO/driver/s5kc505a/dtb.sha256")
[ "$(sum "$X/kernel/boot/dtbs/qcom/apq8053-lenovo-cd-18781y.dtb")" = "$want" ] ||
    { echo "the DTB differs from driver/s5kc505a/dtb.sha256" >&2; exit 1; }
for f in "$CACHE"/firmware-qcom-msm8953-*.apk "$CACHE"/firmware-qcom-adreno-a530-*.apk "$CACHE"/wireless-regdb-*.apk; do
    untar_apk "$f" "$X/fw"
done
# the firmware packages use /usr/lib/firmware, wireless-regdb /lib/firmware: one tree, without regdb's crda file
mkdir -p "$X/firmware"
cp -a "$X/fw/usr/lib/firmware/." "$X/firmware/"
cp -a "$X/fw/lib/firmware/regulatory.db" "$X/fw/lib/firmware/regulatory.db.p7s" "$X/firmware/"
untar_apk "$CACHE"/soc-qcom-msm8953-ucm-22-r0.apk "$X/ucm"
tar --owner=0 --group=0 -C "$X/kernel/usr/lib/modules" -cf "$OUT/modules-$KVER.tar.tmp" "$KVER"
tar --owner=0 --group=0 -C "$X/firmware" -cf "$OUT/firmware.tar.tmp" .
# shellcheck disable=SC2086
tar --owner=0 --group=0 -C "$X/ucm/usr/share/alsa/ucm2" -cf "$OUT/ucm.tar.tmp" $UCM_DIRS

# --- initramfs: mkinitfs in an Alpine arm64 root, with the same kernel package ---------------------------------------
step "initramfs (mkinitfs, postmarketOS $PMOS_BRANCH + Alpine $ALPINE_BRANCH)"
remove_root
mkdir -p "$R/etc/apk/keys" "$R/usr/bin" "$R/usr/sbin" "$R/usr/lib"
# merged /usr, as on postmarketOS (mkinitfs looks for /usr/sbin/losetup, depmod for /lib/modules)
for d in bin sbin lib; do ln -s usr/$d "$R/$d"; done
cp "$CACHE/keys/build.postmarketos.org.rsa.pub" "$CACHE/keys/alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub" "$R/etc/apk/keys/"
REPOS=(-X "$PMOS/$PMOS_BRANCH" -X "$ALPINE/$ALPINE_BRANCH/main" -X "$ALPINE/$ALPINE_BRANCH/community")
# the kernel at the pinned version (the trigger that runs mkinitfs here fails without /proc: it runs again below)
"$APK" --root "$R" --arch aarch64 --initdb --no-cache "${REPOS[@]}" add \
    "linux-postmarketos-qcom-msm8953=7.1.3-r2" device-qcom-msm8953 postmarketos-initramfs postmarketos-mkinitfs \
    > "$W/apk.log" 2>&1 || true
grep -q '^linux-postmarketos-qcom-msm8953-7.1.3-r2$' <("$APK" --root "$R" info -v 2>/dev/null) ||
    { tail -20 "$W/apk.log" >&2; echo "apk add failed (log: $W/apk.log)" >&2; exit 1; }
# the one error allowed is mkinitfs's trigger (it runs again below, with /proc and the moved programs in place)
for p in device-qcom-msm8953 postmarketos-initramfs postmarketos-mkinitfs busybox; do
    "$APK" --root "$R" info -e "$p" >/dev/null 2>&1 || { echo "package $p is not installed (log: $W/apk.log)" >&2; exit 1; }
done
if grep '^ERROR:' "$W/apk.log" | grep -qv 'postmarketos-mkinitfs-[^ ]*\.trigger: exited with error'; then
    grep '^ERROR:' "$W/apk.log" >&2; echo "apk add reported errors (log: $W/apk.log)" >&2; exit 1
fi
echo "$PINNED_BOOT" | while read -r s f; do
    [ -z "$s" ] || [ "$(sum "$R/boot/$f")" = "$s" ] || { echo "the root's /boot/$f is not the tested kernel" >&2; exit 1; }
done
# Alpine edge is moving programs from /usr/sbin to /usr/bin (seen 2026-12: eudev's udevd), while postmarketOS's
# file lists still name /sbin/<program>: make each program reachable under both directories
for pair in "sbin bin" "bin sbin"; do
    set -- $pair
    for f in "$R/usr/$2"/*; do
        [ -e "$R/usr/$1/${f##*/}" ] || [ -L "$R/usr/$1/${f##*/}" ] || ln -s "../$2/${f##*/}" "$R/usr/$1/${f##*/}"
    done
done
rm -f "$R/boot/initramfs"
# our addition: a damaged root file system is repaired instead of stopping the boot
HOOK=10-thinksmart-fsck.sh
install -D -m 0755 "$REPO/image/initramfs/$HOOK" "$R/etc/mkinitfs/hooks-extra/$HOOK"
mount -t proc proc "$R/proc"
mount -t sysfs sys "$R/sys"
mount --bind /dev "$R/dev"
mount -t tmpfs tmpfs "$R/tmp"
mount --bind "$R/boot" "$R/boot"     # boot-deploy checks the free space of the mount point of /boot
cp -L /etc/resolv.conf "$R/etc/resolv.conf"
chroot "$R" /usr/bin/env -i PATH=/usr/sbin:/usr/bin /usr/bin/mkinitfs > "$W/mkinitfs.log" 2>&1 ||
    { tail -20 "$W/mkinitfs.log" >&2; echo "mkinitfs failed (log: $W/mkinitfs.log)" >&2; exit 1; }
grep -q "/etc/mkinitfs/hooks-extra/$HOOK" "$W/mkinitfs.log" ||
    { echo "mkinitfs left out $HOOK (log: $W/mkinitfs.log)" >&2; exit 1; }
cp "$R/boot/initramfs" "$X/boot/initramfs"
pkgver() { "$APK" --root "$R" info -v 2>/dev/null | grep -E "^$1-[0-9]" | head -n1; }
[ "$(stat -c %s "$X/boot/initramfs")" -gt 1000000 ] || { echo "the initramfs is too small to be whole" >&2; exit 1; }
# every package of the root the initramfs was made from: they are not pinned, so each run can differ
"$APK" --root "$R" info -v 2>/dev/null | sort > "$OUT/parts-mirror-packages.txt"
INITRAMFS_INFO="$(pkgver postmarketos-initramfs), $(pkgver postmarketos-mkinitfs), $(pkgver busybox), $(pkgver device-qcom-msm8953)"
unmount_all

# --- boot.tar: the layout of fetch-parts.sh ------------------------------------------------------------------------
step "boot.tar"
for f in vmlinuz config System.map; do cp -p "$X/kernel/boot/$f" "$X/boot/$f"; done
cp -a "$X/kernel/boot/dtbs" "$X/boot/dtbs"
n=0
for pat in $FLAT_DTBS; do
    for f in "$X/kernel/boot/dtbs/qcom/"$pat.dtb; do [ -e "$f" ] && cp -p "$f" "$X/boot/" && n=$((n + 1)); done
done
[ -s "$X/boot/apq8053-lenovo-cd-18781y.dtb" ] || { echo "no flat apq8053-lenovo-cd-18781y.dtb" >&2; exit 1; }
# shellcheck disable=SC2046
(cd "$X/boot" && tar --owner=0 --group=0 -cf "$OUT/boot.tar.tmp" vmlinuz initramfs config System.map dtbs $(ls -- *.dtb))
for f in boot.tar "modules-$KVER.tar" firmware.tar ucm.tar; do mv "$OUT/$f.tmp" "$OUT/$f"; done
(cd "$OUT" && sha256sum boot.tar "modules-$KVER.tar" firmware.tar ucm.tar > parts.sha256)
cat > "$OUT/parts-mirror.txt" <<EOF
made by image/fetch-parts-mirror.sh on $(date -u '+%F %T') UTC, without a device
kernel, modules, DTBs ($n flat): linux-postmarketos-qcom-msm8953-7.1.3-r2 (pinned, $PMOS/$PMOS_BRANCH)
firmware: firmware-qcom-msm8953-5-r0, firmware-qcom-adreno-a530-20260110-r1 ($PMOS/$PMOS_BRANCH), wireless-regdb-2024.07.04-r0 (Alpine v3.21)
UCM: soc-qcom-msm8953-ucm-22-r0 ($UCM_DIRS)
initramfs: generated by mkinitfs ($INITRAMFS_INFO); NOT the tested initramfs (postmarketOS initramfs 3.7.2)
hook: $HOOK $(sha256sum < "$REPO/image/initramfs/$HOOK" | cut -c1-64)
EOF
remove_root
rm -rf "$X"
cat "$OUT/parts-mirror.txt"
echo "done: $OUT (add snd-soc-tas5782m.ko and mesa-freedreno_*_arm64.deb, see docs/kernel.md)"

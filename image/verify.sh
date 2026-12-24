#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Checks on a finished image without the device (root, on the build machine):
#   bash image/verify.sh [--clean | --expect ROOT WIFI KEYS] <image> [sectors]
# Opens the image read-only through loop devices and checks: size, MBR, p1 features (lk2nd), UUIDs in extlinux.conf
# and fstab, deviceinfo_no_framebuffer=true on the kernel command line (no 10 s wait for fb0 in the initramfs), the
# TAS5782M module in modules.dep, the q6asm modules (the kernel package's, or both rebuilt from driver/q6asm),
# the optional msm8916-wcd-digital codec/DTB pair with the DMIC clock fix, firmware, UCM, enabled services, users
# and keys, Wi-Fi profile, Python and the ALSA configuration (through qemu);
# the boot report; the reduced Mesa (package, libglvnd vendor, no Debian Mesa or LLVM; EGL and GBM loaded through
# qemu); the web layer and the AirPlay runtime, on or off. Front camera
# (CAMERA=1, found from extlinux.conf, the module or the camera DTB): `fdt` instead of `fdtdir`, `cma=` on the command
# line, the DTBs, the module, libcamera 0.7 from trixie-backports with its software ISP and libcamerasrc (loaded through
# qemu, libcamera linked to libglvnd's EGL and GLES for the GPU debayer), the trixie-backports source, the dma_heap udev
# rule, no Debian Mesa pulled by them. DESKTOP=1: labwc/rofi/waybar/foot/wayvnc, the two C daemons,
# the GTK settings program, their services and configuration, and no Debian Mesa pulled by them.
# Headless boot: dmsetup and the device-mapper udev rules, /boot nofail (fstab generator of the image), and a test
# device-mapper on p1 (read-only, removed at the end) run through `udevadm test` with the rules of the image and an
# empty udev database, as after switch_root from the postmarketOS initramfs.
# Prints no secrets (of the Wi-Fi profile it only checks that a PSK is present).
set -u
# Tools of the build machine (build.sh installs the packages): without them the checks below would fail one by one
# for the wrong reason, so stop first.
missing=
for t in sfdisk:fdisk tune2fs:e2fsprogs e2fsck:e2fsprogs dmsetup:dmsetup udevadm:udev systemctl:systemd nft:nftables; do
    command -v "${t%%:*}" >/dev/null 2>&1 || missing="$missing ${t%%:*} (package ${t#*:})"
done
[ -z "$missing" ] || { echo "verify.sh: missing on the build machine:$missing" >&2; exit 2; }
case ${1:-} in
    --clean) expect_root=no; expect_wifi=no; expect_keys=no; shift ;;
    --expect)
        [ "$#" -ge 5 ] || exit 2
        expect_root=$2; expect_wifi=$3; expect_keys=$4; shift 4 ;;
    *) expect_root=auto; expect_wifi=auto; expect_keys=auto ;;
esac
IMG=$1
SECTORS=${2:-14280671}
KVER=7.1.3-msm8953
SUMS=$(cd "$(dirname "$0")/.." && pwd)/driver/s5kc505a/dtb.sha256
DMIC_SUMS=$(cd "$(dirname "$0")/.." && pwd)/driver/msm8916-wcd-digital/dtb.sha256
V=$(mktemp -d /tmp/verify-image.XXXXXX)
ERR=0
LOOP1=
LOOP2=
DMN=verify-image-p1-${V##*.}
LOOP_DM=

ok() { echo "  ok    $*"; }
no() { echo "  FAIL  $*"; ERR=$((ERR + 1)); }
check() { local d=$1; shift; if "$@" >/dev/null 2>&1; then ok "$d"; else no "$d"; fi; }
cleanup() {
    for d in $(awk '{print $2}' /proc/mounts | grep -E "^$V(/|$)" | sort -r); do umount -l "$d" 2>/dev/null || true; done
    dmsetup remove "$DMN" 2>/dev/null || true
    [ -n "$LOOP_DM" ] && losetup -d "$LOOP_DM" 2>/dev/null || true
    for l in "$LOOP1" "$LOOP2"; do [ -n "$l" ] && losetup -d "$l" 2>/dev/null || true; done
    rmdir "$V" 2>/dev/null || true
}
trap cleanup EXIT
loop_attach() {  # loop_attach IMG START SIZE [losetup options]: one partition (in sectors) on its own loop device
    # No losetup -P: in a container (LXC, docker) /dev is not devtmpfs, so neither the loop node nor the partition
    # nodes appear by themselves; create the node if missing and attach the partition with an offset instead.
    local img=$1 start=$2 size=$3 dev
    shift 3
    dev=$(losetup -f | awk '{print $1}')
    [ -b "$dev" ] || mknod -m 0660 "$dev" b 7 "${dev#/dev/loop}"
    losetup "$@" -o $((start * 512)) --sizelimit $((size * 512)) "$dev" "$img" && echo "$dev"
}
inside() { chroot "$V" /usr/bin/env -i PATH=/usr/sbin:/usr/bin HOME=/tmp LANG=C.UTF-8 PYTHONDONTWRITEBYTECODE=1 "$@"; }
enabled() { systemctl --root="$V" is-enabled "$1" 2>/dev/null; }
dpkgq() { dpkg-query --admindir="$V/var/lib/dpkg" "$@" 2>/dev/null; }
installed() { dpkgq -W -f='${db:Status-Abbrev}' "$1" | grep -q '^ii'; }
# Debian's Mesa and LLVM: mesa-freedreno stands in for them, nothing may pull them
debian_mesa() {
    dpkgq -W -f='${db:Status-Abbrev} ${Package}\n' | awk '$1 == "ii" {print $2}' |
        grep -E '^(libllvm|libgl1-mesa-dri|mesa-libgallium|libegl-mesa0|libglx-mesa0|libgbm1|mesa-)' | grep -vx mesa-freedreno
}

echo "Verifying $IMG"
size=$(stat -c %s "$IMG")
[ "$size" = $((SECTORS * 512)) ] && ok "size $size bytes = $SECTORS sectors" || no "size $size, expected $((SECTORS * 512))"
sfdisk -d "$IMG" | grep -q "start=        2048, size=      497664, type=ef, bootable" && ok "MBR: p1 2048+497664 ef bootable" || no "MBR: p1"
sfdisk -d "$IMG" | grep -q "start=      499712, size= *$((SECTORS - 499712)), type=83" && ok "MBR: p2 from 499712 to the end" || no "MBR: p2"

LOOP1=$(loop_attach "$IMG" 2048 497664 -r)
LOOP2=$(loop_attach "$IMG" 499712 $((SECTORS - 499712)) -r)
feat=$(tune2fs -l "$LOOP1" | sed -n 's/^Filesystem features: *//p')
echo "  p1 features: $feat (block $(tune2fs -l "$LOOP1" | sed -n 's/^Block size: *//p'))"
bad=
for f in extent 64bit metadata_csum has_journal flex_bg huge_file orphan_file; do
    echo " $feat " | grep -q " $f " && bad="$bad $f"
done
[ -z "$bad" ] && ok "p1 ext2 without newer features (like postmarketOS)" || no "p1 with features:$bad"
echo "  p2 features: $(tune2fs -l "$LOOP2" | sed -n 's/^Filesystem features: *//p')"
U1=$(blkid -s UUID -o value "$LOOP1"); U2=$(blkid -s UUID -o value "$LOOP2")
[ "$(blkid -s TYPE -o value "$LOOP1")" = ext2 ] && ok "p1 ext2 ($U1, $(blkid -s LABEL -o value "$LOOP1"))" || no "p1 is not ext2"
[ "$(blkid -s TYPE -o value "$LOOP2")" = ext4 ] && ok "p2 ext4 ($U2, $(blkid -s LABEL -o value "$LOOP2"))" || no "p2 is not ext4"
e2fsck -fn "$LOOP1" >/dev/null 2>&1 && ok "e2fsck p1" || no "e2fsck p1"
e2fsck -fn "$LOOP2" >/dev/null 2>&1 && ok "e2fsck p2" || no "e2fsck p2"

mount -o ro "$LOOP2" "$V"
mount -o ro "$LOOP1" "$V/boot"

echo "-- boot"
E=$V/boot/extlinux/extlinux.conf
grep -q "pmos_boot_uuid=$U1 " "$E" && ok "extlinux.conf: pmos_boot_uuid = UUID of p1" || no "extlinux.conf: pmos_boot_uuid"
grep -q "pmos_root_uuid=$U2 " "$E" && ok "extlinux.conf: pmos_root_uuid = UUID of p2" || no "extlinux.conf: pmos_root_uuid"
[ "$(grep -c '^label' "$E")" = 1 ] && ok "extlinux.conf: a single entry (lk2nd)" || no "extlinux.conf: several entries"
grep -q "consoleblank=0 vt.global_cursor_default=0" "$E" && ok "extlinux.conf: consoleblank=0 vt.global_cursor_default=0" || no "extlinux.conf: console options"
grep -q "quiet loglevel=0 systemd.show_status=0 " "$E" && ok "extlinux.conf: quiet loglevel=0 systemd.show_status=0 (no text on the screen while booting)" || no "extlinux.conf: loglevel/show_status"
NO_FB_WAIT=deviceinfo_no_framebuffer=true   # as in build.sh: the initramfs skips its 10 s wait for /dev/fb0
no_fb_wait() {  # exactly one deviceinfo_no_framebuffer=, =true, on the append line
    [ "$(grep -Ec "^[[:space:]]*append .* $NO_FB_WAIT( |\$)" "$1")" = 1 ] && [ "$(grep -o ' deviceinfo_no_framebuffer=[^ ]*' "$1" | wc -l)" = 1 ]
}
no_fb_wait "$E" && ok "extlinux.conf: $NO_FB_WAIT once on the kernel command line (no 10 s wait for /dev/fb0)" \
    || no "extlinux.conf: not exactly one deviceinfo_no_framebuffer=, expected $NO_FB_WAIT on the append line"
grep -q "^UUID=${U2}[[:space:]]*/[[:space:]]" "$V/etc/fstab" && grep -q "^UUID=${U1}[[:space:]]*/boot[[:space:]]" "$V/etc/fstab" \
    && ok "fstab with the same UUIDs" || no "fstab"
grep -q "^UUID=${U1}[[:space:]]*/boot[[:space:]].*nofail,x-systemd.device-timeout=90[[:space:]]" "$V/etc/fstab" \
    && ok "fstab: /boot with nofail,x-systemd.device-timeout=90" || no "fstab: /boot without nofail/device-timeout=90"
for f in /usr/lib/udev/rules.d/55-dm.rules /usr/lib/udev/rules.d/60-persistent-storage-dm.rules /etc/udev/rules.d/54-dm-initramfs.rules; do
    check "udev: $f" test -s "$V$f"
done
dms=$(grep -ho '/[a-z/]*sbin/dmsetup' "$V/usr/lib/udev/rules.d/55-dm.rules" 2>/dev/null | sort -u)
[ -n "$dms" ] || no "55-dm.rules without the path of dmsetup"
for p in $dms; do check "dmsetup in $p (called by the udev rules)" test -x "$V$p"; done
check "54-dm-initramfs.rules valid (udevadm verify)" udevadm verify --resolve-names=never "$V/etc/udev/rules.d/54-dm-initramfs.rules"
[ "$(readlink "$V/etc/systemd/system-generators/systemd-gpt-auto-generator")" = /dev/null ] \
    && ok "systemd-gpt-auto-generator disabled" || no "systemd-gpt-auto-generator active"
if grep -lE '^(Requires|BindsTo|Requisite|RequiresMountsFor)=.*(local-fs\.target|boot\.mount|/boot)' "$V"/etc/systemd/system/*.service >/dev/null 2>&1; then
    no "one of our units requires local-fs.target or /boot"
else
    ok "none of our units requires local-fs.target or /boot"
fi
for f in vmlinuz initramfs apq8053-lenovo-cd-18781y.dtb dtbs/qcom/apq8053-lenovo-cd-18781y.dtb config; do
    check "/boot/$f" test -s "$V/boot/$f"
done
cmp -s "$V/boot/apq8053-lenovo-cd-18781y.dtb" "$V/boot/dtbs/qcom/apq8053-lenovo-cd-18781y.dtb" && ok "the two DTBs are identical" || no "DTBs differ"
# baseline DTB: either the kernel package's original or the pinned one with qcom,dmic-sample-rate. The camera DTB is
# checked separately below.
DTB=apq8053-lenovo-cd-18781y.dtb
DMIC_DTB=apq8053-lenovo-cd-18781y-dmic.dtb
sha() { sha256sum < "$1" | cut -d' ' -f1; }
pinned_dmic() { awk -v f="$1" '$2 == f {print $1}' "$DMIC_SUMS" 2>/dev/null; }
DMIC_DTB_ACTIVE=0
if grep -aq 'qcom,dmic-sample-rate' "$V/boot/$DTB"; then
    DMIC_DTB_ACTIVE=1
    [ "$(sha "$V/boot/$DTB")" = "$(pinned_dmic "$DMIC_DTB")" ] \
        && ok "baseline DTB = driver/msm8916-wcd-digital/dtb.sha256 (DMIC clock fix)" \
        || no "baseline DTB with qcom,dmic-sample-rate differs from driver/msm8916-wcd-digital/dtb.sha256"
else
    [ "$(sha "$V/boot/$DTB")" = "$(pinned_dmic "$DTB")" ] \
        && ok "baseline DTB = the kernel package's original (no DMIC clock fix)" \
        || no "baseline DTB is neither the original nor the pinned DMIC-clock one"
fi
check "/sbin/init -> systemd" test "$(readlink -f "$V/sbin/init" | sed "s|^$V||")" = /usr/lib/systemd/systemd
check "/etc/os-release (required by the initramfs)" test -e "$V/usr/lib/os-release" -a -L "$V/etc/os-release"

echo "-- device-mapper of /boot as created by the initramfs (kpartx), coldplug without udev database"
# on a separate loop with only the bytes of p1: the image loop has its partitions mounted
LOOP_DM=$(loop_attach "$IMG" 2048 497664 -r)
if dmsetup create --readonly "$DMN" --table "0 497664 linear $LOOP_DM 0"; then
    udevadm settle 2>/dev/null || true
    D=$(dmsetup info --noheadings -c -o blkdevname "$DMN")
    # in a container nothing creates /dev/dm-N, and udev's blkid needs it: make the node for the test
    DM_NODE=
    if [ ! -b "/dev/$D" ]; then
        mknod -m 0600 "/dev/$D" b "$(dmsetup info --noheadings -c -o major "$DMN")" \
            "$(dmsetup info --noheadings -c -o minor "$DMN")" && DM_NODE=/dev/$D
    fi
    # udevadm test in a mount namespace: rules of the image, empty /run/udev (database and runtime rules; in a
    # container without udev /run/udev does not exist yet)
    test_dm() {
        unshare -m sh -c 'mkdir -p /run/udev && mount -t tmpfs tmpfs /run/udev && mount --bind "$1/usr/lib/udev/rules.d" /usr/lib/udev/rules.d \
            && mount --bind "$2" /etc/udev/rules.d && udevadm test --action=add "/sys/class/block/$3"' sh "$V" "$1" "$D" 2>/dev/null | sed 's/^ *//'
    }
    out=$(test_dm "$V/etc/udev/rules.d")
    if ! dd if="/dev/$D" of=/dev/null bs=512 count=1 status=none 2>/dev/null; then
        # e.g. an LXC container whose device cgroup allows loop but not device-mapper (major 252) devices
        echo "  --    add without database: SKIPPED, /dev/$D cannot be opened here (container?), udev's blkid needs it"
    elif echo "$out" | grep -q "^DEVLINKS=.*/dev/disk/by-uuid/$U1" && ! echo "$out" | grep -q '^SYSTEMD_READY=0'; then
        ok "add without database: /dev/disk/by-uuid/$U1 and device ready for systemd"
    else
        no "add without database: no by-uuid or SYSTEMD_READY=0 (/boot would not mount)"
        echo "$out" | grep -E '^(DEVLINKS|SYSTEMD_READY|DM_)' | sed 's/^/        /'
    fi
    empty=$(mktemp -d)
    if test_dm "$empty" | grep -q '^SYSTEMD_READY=0'; then
        echo "  --    without 54-dm-initramfs.rules: SYSTEMD_READY=0 and no by-uuid (the cause of the emergency mode)"
    else
        echo "  --    without 54-dm-initramfs.rules the device would be ready anyway (dm rules changed?)"
    fi
    rmdir "$empty"
    [ -n "$DM_NODE" ] && rm -f "$DM_NODE"
    dmsetup remove "$DMN" 2>/dev/null || true
    losetup -d "$LOOP_DM" 2>/dev/null || true; LOOP_DM=
else
    no "dmsetup create of the test device"
fi

echo "-- modules, firmware, UCM"
MD=$V/usr/lib/modules/$KVER
grep -q '^extra/snd-soc-tas5782m.ko:' "$MD/modules.dep" && ok "modules.dep: extra/snd-soc-tas5782m.ko" || no "modules.dep without tas5782m"
grep -q 'tas5782m' "$MD/modules.alias" && ok "modules.alias: tas5782m" || no "modules.alias without tas5782m"
grep -aq 'parm=volume_mode:' "$MD/extra/snd-soc-tas5782m.ko" && ok "tas5782m with hardware volume" || no "tas5782m is the old driver (no hardware volume)"
[ -z "$(find "$MD/extra" -name "*dbg*")" ] && ok "no -dbg module" || no "-dbg module present"
grep -q '^kernel/drivers/net/wireless/ath/ath10k/ath10k_sdio.ko' "$MD/modules.dep" && ok "modules.dep: ath10k_sdio" || no "ath10k_sdio"
for m in bmc150-accel-i2c bmc150-accel-core; do
    grep -q "^kernel/drivers/iio/accel/$m.ko:" "$MD/modules.dep" && ok "modules.dep: $m" || no "modules.dep without $m"
done
if grep -q '^alias of:N\*T\*Cbosch,bma253 bmc150_accel_i2c$' "$MD/modules.alias"; then
    ok "modules.alias: bosch,bma253 -> bmc150_accel_i2c"
elif grep -q '^bmc150_accel_i2c$' "$V/etc/modules-load.d/thinksmart.conf" 2>/dev/null; then
    ok "bmc150_accel_i2c without alias, but in /etc/modules-load.d/thinksmart.conf"
else
    no "bmc150_accel_i2c: neither alias nor modules-load.d"
fi
grep -aq 'bosch,bma253' "$V/boot/apq8053-lenovo-cd-18781y.dtb" && ok "DTB: bosch,bma253 node" || no "DTB without bosch,bma253"
echo "  modules: $(find "$MD" -name '*.ko' | wc -l) .ko files"
F=$V/usr/lib/firmware
for f in ath10k/QCA9379/hw1.0/firmware-sdio-6.bin ath10k/QCA9379/hw1.0/board-2.bin qcom/a530_pm4.fw qcom/a530_pfp.fw \
         qcom/msm8953/lenovo/cd-18781y/a506_zap.mdt tas5728m_dsp_lenovo_cd-18781y.bin regulatory.db; do
    check "firmware $f" test -s "$F/$f"
done
check "directory for msm-firmware-loader" test -d "$F/msm-firmware-loader"
check "msm-firmware-loader.sh" test -x "$V/usr/local/sbin/msm-firmware-loader.sh"
for f in conf.d/cd-18781y/cd-18781y.conf Lenovo/cd-18781y/HiFi.conf lib/card-init.conf lib/ctl-remap.conf; do
    check "UCM $f" test -s "$V/usr/share/alsa/ucm2/$f"
done
VOICE_AEC_IMG=0
if grep -q '^audio: voice enhancement (VOICE_AEC=1,' "$V/etc/thinksmart-version"; then
    VOICE_AEC_IMG=1
fi
if out=$(bash "$(dirname "$0")/wake-image.sh" verify "$V" "$VOICE_AEC_IMG" 2>&1); then
    ok "wake word: $out"
else
    no "wake word: $out"
fi
if out=$(bash "$(dirname "$0")/tts-image.sh" verify "$V" "$VOICE_AEC_IMG" 2>&1); then
    ok "tts: $out"
else
    no "tts: $out"
fi
if [ "$VOICE_AEC_IMG" = 0 ]; then
    check "softvol speaker in /etc/asound.conf" grep -q 'Master Playback Volume' "$V/etc/asound.conf"
fi
# audio stream modules: the kernel package's, or both rebuilt from driver/q6asm (playback restart fixes)
Q=$MD/kernel/sound/soc/qcom/qdsp6
qdep=$(grep '^kernel/sound/soc/qcom/qdsp6/q6asm-dai.ko:' "$MD/modules.dep")
case "$qdep" in
    *qdsp6/q6asm.ko*qdsp6/q6routing.ko*|*qdsp6/q6routing.ko*qdsp6/q6asm.ko*)
        ok "modules.dep: q6asm-dai.ko with q6asm.ko and q6routing.ko" ;;
    *)  no "modules.dep: q6asm-dai.ko missing or without q6asm.ko and q6routing.ko" ;;
esac
rebuilt=0
for f in q6asm.ko q6asm-dai.ko; do
    grep -aq 'intree=Y' "$Q/$f" 2>/dev/null || rebuilt=$((rebuilt + 1))
done
if [ "$rebuilt" = 0 ]; then
    echo "  skip  kernel package's q6asm: no playback restart fixes (optional, driver/q6asm)"
elif [ "$rebuilt" = 1 ]; then
    no "q6asm and q6asm-dai: one rebuilt, one from the kernel package"
else
    for f in q6asm.ko q6asm-dai.ko; do
        vm=$(grep -ao 'vermagic=[^[:cntrl:]]*' "$Q/$f" 2>/dev/null)
        [ "$vm" = "vermagic=$KVER SMP preempt mod_unload aarch64" ] && ok "$f rebuilt (driver/q6asm): $vm" \
            || no "$f: vermagic '${vm#vermagic=}', expected $KVER"
    done
    grep -q 'qcom,q6asm-dais' "$MD/modules.alias" && ok "modules.alias: qcom,q6asm-dais" || no "modules.alias without qcom,q6asm-dais"
fi

# digital microphone codec and baseline DTB (driver/msm8916-wcd-digital): patched together or not at all. The
# codec module path exists in every image; the DT property string is what distinguishes the rebuilt one.
CODEC=$MD/kernel/sound/soc/codecs/snd-soc-msm8916-digital.ko
DMIC_MODULE_ACTIVE=0
grep -aq 'qcom,dmic-sample-rate' "$CODEC" 2>/dev/null && DMIC_MODULE_ACTIVE=1
if [ "$DMIC_MODULE_ACTIVE" = 1 ] && [ "$DMIC_DTB_ACTIVE" = 1 ]; then
    vm=$(grep -ao 'vermagic=[^[:cntrl:]]*' "$CODEC" 2>/dev/null)
    [ "$vm" = "vermagic=$KVER SMP preempt mod_unload aarch64" ] && ! grep -aq 'intree=Y' "$CODEC" \
        && ok "snd-soc-msm8916-digital.ko rebuilt with qcom,dmic-sample-rate: $vm" \
        || no "snd-soc-msm8916-digital.ko with DMIC property: wrong vermagic/intree '${vm#vermagic=}'"
    grep -q '^kernel/sound/soc/codecs/snd-soc-msm8916-digital.ko:' "$MD/modules.dep" \
        && ok "modules.dep: snd-soc-msm8916-digital.ko" || no "modules.dep without snd-soc-msm8916-digital.ko"
elif [ "$DMIC_MODULE_ACTIVE" != "$DMIC_DTB_ACTIVE" ]; then
    no "DMIC clock fix incomplete: codec module active=$DMIC_MODULE_ACTIVE, baseline DTB active=$DMIC_DTB_ACTIVE"
else
    echo "  skip  kernel package's msm8916-wcd-digital and DTB: no DMIC clock fix (optional)"
fi

if [ "$VOICE_AEC_IMG" = 1 ]; then
    ok "voice enhancement mode (VOICE_AEC=1) marked in /etc/thinksmart-version"
    if grep -q 'type dmix' "$V/etc/asound.conf" || grep -q 'Master Playback Volume' "$V/etc/asound.conf" \
        || grep -q 'type softvol' "$V/etc/asound.conf"; then
        no "VOICE_AEC=1 image has dmix/softvol in /etc/asound.conf"
    else
        ok "VOICE_AEC=1: no dmix/softvol in /etc/asound.conf"
    fi
    for p in default speaker ts_shared; do
        awk -v p="$p" '$0 ~ "^pcm\\.(!)?" p " *\\{" { f=1; next } f && /^}/ { exit } f' "$V/etc/asound.conf" |
            grep -q 'type pipewire' && ok "VOICE_AEC=1: pcm.$p is type pipewire" || no "VOICE_AEC=1: pcm.$p not type pipewire"
    done
    ctl=$(awk '/^ctl\.!default *\{/ { f=1; next } f && /^}/ { exit } f' "$V/etc/asound.conf")
    printf '%s\n' "$ctl" | grep -q 'type hw' && printf '%s\n' "$ctl" | grep -q 'card *"\?cd18781y"\?\b' \
        && ok "VOICE_AEC=1: ctl.!default is the hardware mixer (Speaker Amp Master)" \
        || no "VOICE_AEC=1: ctl.!default not the hardware mixer"
    [ "$rebuilt" = 2 ] && ok "VOICE_AEC=1: rebuilt q6asm pair present" || no "VOICE_AEC=1: q6asm pair not rebuilt"
    [ "$DMIC_MODULE_ACTIVE" = 1 ] && [ "$DMIC_DTB_ACTIVE" = 1 ] && ok "VOICE_AEC=1: DMIC codec and DTB pair present" \
        || no "VOICE_AEC=1: DMIC pair missing"
    for pkg in pipewire pipewire-bin pipewire-alsa wireplumber libpipewire-0.3-modules libspa-0.2-modules \
               libwebrtc-audio-processing-1-3 dbus-user-session; do
        installed "$pkg" && ok "VOICE_AEC=1: package $pkg" || no "VOICE_AEC=1: package $pkg missing"
    done
    check "VOICE_AEC=1: thinksmart-audio-control" test -x "$V/usr/local/bin/thinksmart-audio-control"
    check "VOICE_AEC=1: thinksmart-audioctl" test -x "$V/usr/local/bin/thinksmart-audioctl"
    check "VOICE_AEC=1: thinksmart-speaker-prewarm" test -x "$V/usr/local/bin/thinksmart-speaker-prewarm"
    for f in "$V/usr/local/bin/thinksmart-audio-control" "$V/usr/local/bin/thinksmart-audioctl" \
             "$V/usr/local/bin/thinksmart-speaker-prewarm"; do
        [ -x "$f" ] && [ "$(od -An -tx1 -N4 "$f" | tr -d ' \n')" = 7f454c46 ] &&
            [ "$(od -An -tx1 -N2 -j18 "$f" | tr -d ' \n')" = b700 ] \
            && ok "VOICE_AEC=1: $(basename "$f") is an aarch64 ELF" || no "VOICE_AEC=1: $(basename "$f") not aarch64 ELF"
    done
    grep -q '^VOICE_AEC=1$' "$V/etc/default/thinksmart-audio" && ok "VOICE_AEC=1 in /etc/default/thinksmart-audio" \
        || no "VOICE_AEC=1 missing in /etc/default/thinksmart-audio"
    HW=$V/etc/pipewire/pipewire.conf.d/50-thinksmart-hw.conf
    AE=$V/etc/pipewire/pipewire.conf.d/60-thinksmart-aec.conf
    check "VOICE_AEC=1: PipeWire hardware config" test -s "$HW"
    check "VOICE_AEC=1: PipeWire loopback config" test -s "$AE"
    for n in thinksmart.hw.spk thinksmart.hw.mic; do
        grep -q "node.name *= *$n" "$HW" && ok "PipeWire node $n" || no "PipeWire node $n missing"
    done
    grep -q 'api.alsa.path *= *"hw:cd18781y,0"' "$HW" && grep -q 'api.alsa.path *= *"hw:cd18781y,1"' "$HW" \
        && ok "PipeWire physical nodes pinned to hw:cd18781y,0 / hw:cd18781y,1" || no "PipeWire physical nodes not pinned"
    ! grep -q 'node.virtual' "$HW" && ok "PipeWire physical nodes are not virtual" || no "node.virtual in 50-thinksmart-hw.conf"
    ! grep -q 'thinksmart.aec' "$HW" && ok "no virtual sink in the hardware config" || no "virtual sink in 50-thinksmart-hw.conf"
    for n in thinksmart.aec.sink thinksmart.aec.playback; do
        grep -q "node.name *= *$n" "$AE" && ok "PipeWire node $n" || no "PipeWire node $n missing"
    done
    [ "$(grep -c 'target.object *= *thinksmart.hw.spk' "$AE")" = 1 ] \
        && ok "single loopback playback to thinksmart.hw.spk (no duplicate speaker output)" \
        || no "loopback playback to thinksmart.hw.spk not unique"
    grep -q 'node.linger *= *true' "$AE" && ok "loopback playback node.linger" || no "loopback playback node.linger missing"
    WP=$V/etc/wireplumber/wireplumber.conf.d/10-thinksmart.conf
    check "VOICE_AEC=1: WirePlumber policy" test -s "$WP"
    grep -q 'api.alsa.card.id *= *"cd18781y"' "$WP" && grep -q 'device.disabled *= *true' "$WP" \
        && ok "WirePlumber disables the built-in card monitor (cd18781y)" || no "WirePlumber card monitor rule"
    grep -q 'linking.follow-default-target *= *false' "$WP" && ok "WirePlumber: streams do not follow default changes" \
        || no "WirePlumber follow-default-target"
    check "VOICE_AEC=1: root linger" test -e "$V/var/lib/systemd/linger/root"
    for u in pipewire.service pipewire.socket; do
        check "VOICE_AEC=1: vendor unit $u" test -s "$V/usr/lib/systemd/user/$u"
        check "VOICE_AEC=1: vendor unit $u has ConditionUser=!root" grep -q '^ConditionUser=!root' "$V/usr/lib/systemd/user/$u"
        d=$V/etc/systemd/user/$u.d/10-thinksmart-root.conf
        check "VOICE_AEC=1: drop-in $u" test -s "$d"
        grep -qx 'ConditionUser=' "$d" && ok "drop-in $u clears ConditionUser" || no "drop-in $u missing ConditionUser="
    done
    check "VOICE_AEC=1: wireplumber.service" test -s "$V/usr/lib/systemd/user/wireplumber.service"
    check "VOICE_AEC=1: wireplumber drop-in" test -s "$V/etc/systemd/user/wireplumber.service.d/10-thinksmart.conf"
    check "VOICE_AEC=1: dbus user service" test -s "$V/usr/lib/systemd/user/dbus.service"
    check "VOICE_AEC=1: dbus user socket" test -s "$V/usr/lib/systemd/user/dbus.socket"
    check "VOICE_AEC=1: control service unit" test -s "$V/etc/systemd/user/thinksmart-audio-control.service"
    check "VOICE_AEC=1: speaker prewarm unit" test -s "$V/etc/systemd/user/thinksmart-speaker-prewarm.service"
    grep -q '^ConditionUser=root$' "$V/etc/systemd/user/thinksmart-speaker-prewarm.service" \
        && grep -q '^ExecStart=/usr/local/bin/thinksmart-speaker-prewarm$' "$V/etc/systemd/user/thinksmart-speaker-prewarm.service" \
        && ok "speaker prewarm unit: ConditionUser=root, prewarm helper ExecStart" \
        || no "speaker prewarm unit fields"
    for l in default.target.wants/pipewire.service default.target.wants/thinksmart-audio-control.service \
             default.target.wants/thinksmart-speaker-prewarm.service \
             sockets.target.wants/pipewire.socket sockets.target.wants/dbus.socket \
             pipewire.service.wants/wireplumber.service; do
        [ -L "$V/etc/systemd/user/$l" ] && ok "user enable link $l" || no "user enable link $l missing"
    done
    for l in default.target.wants/pipewire.service sockets.target.wants/pipewire.socket \
             pipewire.service.wants/wireplumber.service sockets.target.wants/dbus.socket; do
        [ "$(readlink "$V/etc/systemd/user/$l")" = "../../../../usr/lib/systemd/user/$(basename "$l")" ] &&
            [ -e "$V/etc/systemd/user/$l" ] &&
            ok "user enable link $l -> vendor unit (resolves)" || no "user enable link $l target"
    done
    [ "$(readlink "$V/etc/systemd/user/default.target.wants/thinksmart-audio-control.service")" = \
        "../thinksmart-audio-control.service" ] && [ -e "$V/etc/systemd/user/thinksmart-audio-control.service" ] \
        && ok "user enable link thinksmart-audio-control.service -> local unit" \
        || no "thinksmart-audio-control.service link target"
    [ "$(readlink "$V/etc/systemd/user/default.target.wants/thinksmart-speaker-prewarm.service")" = \
        "../thinksmart-speaker-prewarm.service" ] && [ -e "$V/etc/systemd/user/thinksmart-speaker-prewarm.service" ] \
        && ok "user enable link thinksmart-speaker-prewarm.service -> local unit" \
        || no "thinksmart-speaker-prewarm.service link target"
    check "VOICE_AEC=1: audio-ready wait helper" test -x "$V/usr/local/sbin/thinksmart-wait-audio-ready"
    inside /bin/sh -n /usr/local/sbin/thinksmart-wait-audio-ready && ok "thinksmart-wait-audio-ready syntax" \
        || no "thinksmart-wait-audio-ready syntax"
    inside /bin/sh -n /usr/local/sbin/thinksmart-audio && ok "thinksmart-audio syntax" \
        || no "thinksmart-audio syntax"
    grep -q '^ExecStartPre=/usr/local/sbin/thinksmart-wait-audio-ready$' "$V/etc/systemd/user/pipewire.service.d/10-thinksmart-root.conf" \
        && grep -q '^ExecStartPre=/usr/local/sbin/thinksmart-wait-audio-ready$' "$V/etc/systemd/user/wireplumber.service.d/10-thinksmart.conf" \
        && ok "pipewire.service and wireplumber.service wait for audio-ready (ExecStartPre)" \
        || no "user units audio-ready wait"
    ! grep -q '^ExecStartPre=' "$V/etc/systemd/user/pipewire.socket.d/10-thinksmart-root.conf" \
        && ok "pipewire.socket does not block on audio-ready" || no "pipewire.socket ExecStartPre"
    grep -q '^ConditionUser=root$' "$V/etc/systemd/user/thinksmart-audio-control.service" \
        && grep -q '^Type=dbus$' "$V/etc/systemd/user/thinksmart-audio-control.service" \
        && grep -q '^BusName=org.thinksmart.Audio1$' "$V/etc/systemd/user/thinksmart-audio-control.service" \
        && ok "control service: ConditionUser=root, Type=dbus BusName=org.thinksmart.Audio1" \
        || no "control service unit fields"
    grep -q '^RuntimeDirectory=thinksmart$' "$V/etc/systemd/system/thinksmart-audio.service.d/voice-aec.conf" \
        && grep -q '^ExecStopPost=/bin/rm -f /run/thinksmart/audio-ready$' "$V/etc/systemd/system/thinksmart-audio.service.d/voice-aec.conf" \
        && ok "thinksmart-audio.service: RuntimeDirectory and ExecStopPost ready cleanup" \
        || no "thinksmart-audio.service voice drop-in"
    grep -q 'VOICE_AEC=1' "$V/usr/local/sbin/thinksmart-audio" && ok "thinksmart-audio has the VOICE_AEC=1 branch" \
        || no "thinksmart-audio VOICE_AEC branch"
    grep -q 'audio: voice enhancement (VOICE_AEC=1, SHARED_PLAYBACK=' "$V/etc/thinksmart-version" \
        && ok "metadata: voice enhancement package versions recorded" || no "metadata voice enhancement line"
    grep -q 'audio: shared playback (dmix)' "$V/etc/thinksmart-version" \
        && no "VOICE_AEC=1 image still has the dmix marker" || ok "VOICE_AEC=1: no dmix marker"
    LUA=$V/usr/share/wireplumber/scripts/thinksmart-voice.lua
    check "VOICE_AEC=1: WirePlumber thinksmart-voice.lua" test -s "$LUA"
    grep -q '^wireplumber.components = \[' "$WP" && grep -q 'name = thinksmart-voice.lua type = script/lua' "$WP" \
        && grep -q 'provides = custom.thinksmart-voice' "$WP" \
        && ok "VOICE_AEC=1: WirePlumber registers thinksmart-voice.lua component" \
        || no "VOICE_AEC=1: thinksmart-voice.lua component not registered"
    grep -q 'custom.thinksmart-voice = required' "$WP" \
        && ok "VOICE_AEC=1: thinksmart-voice.lua component required" \
        || no "VOICE_AEC=1: thinksmart-voice.lua not required"
    grep -q 'linking/thinksmart-speaker-prewarm' "$LUA" && grep -q 'speaker-warm-updated-usec' "$LUA" \
        && grep -q '^local cutils = require("common-utils")$' "$LUA" \
        && ok "VOICE_AEC=1: thinksmart-voice.lua holds cold streams for speaker prewarm" \
        || no "VOICE_AEC=1: thinksmart-voice.lua speaker prewarm hook"
elif grep -q 'audio: shared playback (dmix)' "$V/etc/thinksmart-version"; then
    if [ "$rebuilt" = 2 ] && grep -q 'pcm "ts_shared"' "$V/etc/asound.conf" &&
        grep -q '^pcm.ts_shared {' "$V/etc/asound.conf" && grep -q 'type dmix' "$V/etc/asound.conf" &&
        grep -q 'capture.pcm "plughw:0,1"' "$V/etc/asound.conf"; then
        ok "shared playback with rebuilt q6asm and direct microphone capture"
    else
        no "shared playback requires dmix routing and rebuilt q6asm"
    fi
elif grep -q 'type dmix' "$V/etc/asound.conf"; then
    no "unexpected shared playback without image marker"
fi
if [ "$VOICE_AEC_IMG" = 0 ]; then
    [ ! -e "$V/usr/share/wireplumber/scripts/thinksmart-voice.lua" ] \
        && ok "non-voice image: no thinksmart-voice.lua" || no "non-voice image has thinksmart-voice.lua"
    [ ! -e "$V/etc/systemd/user/thinksmart-audio-control.service" ] \
        && ok "non-voice image: no thinksmart-audio-control.service" || no "non-voice image has thinksmart-audio-control.service"
    [ ! -e "$V/usr/local/bin/thinksmart-speaker-prewarm" ] && [ ! -e "$V/etc/systemd/user/thinksmart-speaker-prewarm.service" ] \
        && ok "non-voice image: no speaker prewarm helper or unit" || no "non-voice image has speaker prewarm residue"
    [ ! -e "$V/etc/pipewire/pipewire.conf.d/50-thinksmart-hw.conf" ] && [ ! -e "$V/etc/pipewire/pipewire.conf.d/60-thinksmart-aec.conf" ] \
        && ok "non-voice image: no 50/60 PipeWire configs" || no "non-voice image has voice PipeWire configs"
fi

echo "-- front camera"
CAMERA_DTB=apq8053-lenovo-cd-18781y-camera.dtb
CAMERA_CMA=cma=128M     # as in build.sh: libcamera's full-size buffers do not fit in the default 32 MB
pinned() { awk -v f="$1" '$2 == f {print $1}' "$SUMS" 2>/dev/null; }
if grep -Eq '^[[:space:]]*fdt[[:space:]]' "$E" || [ -e "$MD/extra/s5kc505a.ko" ] || [ -e "$V/boot/$CAMERA_DTB" ]; then
    # lk2nd: one entry, fdtdir wins over fdt, a missing fdt file means no boot
    grep -Eq '^[[:space:]]*fdtdir([[:space:]]|$)' "$E" && no "extlinux.conf: fdtdir present (lk2nd takes it over fdt)" \
        || ok "extlinux.conf: no fdtdir"
    fdt=$(sed -n 's/^[[:space:]]*fdt[[:space:]]\{1,\}\([^[:space:]]*\).*/\1/p' "$E")
    if [ "$(echo "$fdt" | grep -c .)" != 1 ]; then
        no "extlinux.conf: not exactly one fdt line"
    elif [ "$fdt" != "/$CAMERA_DTB" ]; then
        no "extlinux.conf: fdt $fdt, expected /$CAMERA_DTB"
    else
        ok "extlinux.conf: fdt $fdt"
    fi
    [ "$(grep -Ec "^[[:space:]]*append .* $CAMERA_CMA( |\$)" "$E")" = 1 ] && [ "$(grep -o ' cma=[^ ]*' "$E" | wc -l)" = 1 ] \
        && ok "extlinux.conf: $CAMERA_CMA on the kernel command line (libcamera at full size)" || no "extlinux.conf: not exactly one cma=, expected $CAMERA_CMA"
    # build.sh appends cma= to the template's append line, which ends with NO_FB_WAIT (the kernel does not mind the order)
    grep -Eq "^[[:space:]]*append .* $NO_FB_WAIT $CAMERA_CMA\$" "$E" && ok "extlinux.conf: append line ends with $NO_FB_WAIT $CAMERA_CMA" \
        || no "extlinux.conf: append line does not end with $NO_FB_WAIT $CAMERA_CMA"
    if [ -n "$fdt" ] && [ -s "$V/boot/${fdt#/}" ]; then ok "/boot${fdt}: the DTB named by fdt exists"; else no "/boot${fdt}: missing (Linux would not boot)"; fi
    check "baseline DTB /boot/apq8053-lenovo-cd-18781y.dtb still present" test -s "$V/boot/apq8053-lenovo-cd-18781y.dtb"
    [ -n "$(pinned "$CAMERA_DTB")" ] || no "no pinned sums in $SUMS"
    [ -s "$V/boot/$CAMERA_DTB" ] && [ "$(sha "$V/boot/$CAMERA_DTB")" = "$(pinned "$CAMERA_DTB")" ] \
        && ok "camera DTB = driver/s5kc505a/dtb.sha256" || no "camera DTB differs from driver/s5kc505a/dtb.sha256"
    if [ "$DMIC_DTB_ACTIVE" = 1 ]; then
        ok "baseline DTB is the pinned DMIC-clock one (checked above; camera rollback keeps it)"
    else
        [ "$(sha "$V/boot/apq8053-lenovo-cd-18781y.dtb")" = "$(pinned apq8053-lenovo-cd-18781y.dtb)" ] \
            && ok "original DTB = the source the camera DTB was patched from" || no "original DTB is not the one in driver/s5kc505a/dtb.sha256"
    fi
    grep -aq 'samsung,s5kc505a' "$V/boot/$CAMERA_DTB" 2>/dev/null && ok "camera DTB: samsung,s5kc505a node" || no "camera DTB without samsung,s5kc505a"
    NC=$V/boot/extlinux/extlinux.conf.nocamera
    if [ -e "$NC" ]; then
        [ "$(grep -c '^label' "$NC")" = 1 ] && grep -Eq '^[[:space:]]*fdtdir /$' "$NC" && ! grep -Eq '^[[:space:]]*fdt[[:space:]]' "$NC" && ! grep -q ' cma=' "$NC" \
            && ok "extlinux.conf.nocamera: one entry with fdtdir /, no cma= (to go back)" || no "extlinux.conf.nocamera"
        no_fb_wait "$NC" && ok "extlinux.conf.nocamera: $NO_FB_WAIT once on the kernel command line" \
            || no "extlinux.conf.nocamera: not exactly one deviceinfo_no_framebuffer=, expected $NO_FB_WAIT"
    fi
    vm=$(grep -ao 'vermagic=[^[:cntrl:]]*' "$MD/extra/s5kc505a.ko" 2>/dev/null)
    [ "$vm" = "vermagic=$KVER SMP preempt mod_unload aarch64" ] && ok "s5kc505a.ko: $vm" || no "s5kc505a.ko: vermagic '${vm#vermagic=}', expected $KVER"
    grep -q '^extra/s5kc505a.ko:' "$MD/modules.dep" && ok "modules.dep: extra/s5kc505a.ko" || no "modules.dep without s5kc505a"
    grep -q 'samsung,s5kc505a' "$MD/modules.alias" && ok "modules.alias: samsung,s5kc505a" || no "modules.alias without s5kc505a"
    for p in v4l-utils gstreamer1.0-tools; do
        if installed $p; then ok "$p $(dpkgq -W -f='${Version}' $p)"; else no "$p not installed"; fi
    done
    # libcamera 0.7 of trixie-backports (trixie's 0.4 cannot follow the sensor's flips: upside-down frames)
    for p in libcamera0.7 libcamera-ipa gstreamer1.0-libcamera; do
        v=$(dpkgq -W -f='${Version}' $p)
        case "$v" in
            0.[7-9].*~bpo13*) installed $p && ok "$p $v (trixie-backports)" || no "$p not installed" ;;
            *) no "$p ${v:-not installed}, expected 0.7 or newer from trixie-backports" ;;
        esac
    done
    ! installed libcamera0.4 && ok "not trixie's libcamera0.4" || no "libcamera0.4 installed"
    # the simple pipeline handler's software ISP (qcom-camss has no ISP of its own); the .sign is checked when loaded
    for f in libcamera/ipa/ipa_soft_simple.so libcamera/ipa/ipa_soft_simple.so.sign gstreamer-1.0/libgstlibcamera.so; do
        check "/usr/lib/aarch64-linux-gnu/$f" test -s "$V/usr/lib/aarch64-linux-gnu/$f"
    done
    check "soft_ipa_proxy" test -x "$V/usr/libexec/aarch64-linux-gnu/libcamera/soft_ipa_proxy"
    m=$(debian_mesa)
    [ -z "$m" ] && ok "camera userspace without Debian Mesa" || no "Debian Mesa installed with the camera userspace: $m"
    # trixie-backports stays in the sources (updates for libcamera) at Debian's default priority: no pin raises it
    BS=$V/etc/apt/sources.list.d/debian-backports.sources
    grep -q '^Suites: trixie-backports$' "$BS" 2>/dev/null && grep -q '^Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg$' "$BS" \
        && ok "apt source trixie-backports (debian-backports.sources)" || no "no trixie-backports source in $BS"
    ! grep -rqs 'backports' "$V/etc/apt/preferences" "$V/etc/apt/preferences.d" \
        && ok "trixie-backports at the default priority (no apt pin)" || no "an apt pin names backports"
    # libcamera's buffers come from /dev/dma_heap/* (root only by default): group video
    UR=$V/etc/udev/rules.d/70-camera-dma-heap.rules
    grep -q '^SUBSYSTEM=="dma_heap", GROUP="video", MODE="0660"$' "$UR" 2>/dev/null \
        && udevadm verify --resolve-names=never "$UR" >/dev/null 2>&1 \
        && ok "70-camera-dma-heap.rules: dma_heap for group video (udevadm verify)" || no "70-camera-dma-heap.rules"
    for g in video render; do
        grep -q "^$g:" "$V/etc/group" && ok "group $g exists (camera without root: video + render)" || no "no group $g"
    done
    CAMERA=1
else
    CAMERA=0
    grep -Eq '^[[:space:]]*fdtdir /$' "$E" && ok "camera off: extlinux.conf with fdtdir / (the kernel package's DTB)" \
        || no "extlinux.conf without fdtdir / and without fdt"
    ! grep -q ' cma=' "$E" && ok "camera off: no cma= on the kernel command line" || no "camera off but cma= in extlinux.conf"
    [ ! -e "$V/etc/apt/sources.list.d/debian-backports.sources" ] && [ ! -e "$V/etc/udev/rules.d/70-camera-dma-heap.rules" ] \
        && ok "camera off: no trixie-backports source, no dma_heap rule" || no "camera off but trixie-backports source or dma_heap rule present"
fi

echo "-- GPU: reduced Mesa"
ML=$V/usr/lib/aarch64-linux-gnu
if installed mesa-freedreno; then ok "mesa-freedreno $(dpkgq -W -f='${Version}' mesa-freedreno) installed"; else no "mesa-freedreno not installed"; fi
for f in libEGL_mesa.so.0 libgbm.so.1 gbm/dri_gbm.so; do
    check "/usr/lib/aarch64-linux-gnu/$f" test -s "$ML/$f"
done
check "libglvnd vendor: /usr/share/glvnd/egl_vendor.d/50_mesa.json -> libEGL_mesa.so.0" \
    grep -q '"libEGL_mesa.so.0"' "$V/usr/share/glvnd/egl_vendor.d/50_mesa.json"
for p in libglvnd0 libegl1 libgles2; do
    if installed $p; then ok "$p (libglvnd) $(dpkgq -W -f='${Version}' $p)"; else no "$p not installed"; fi
done
prov=$(dpkgq -W -f='${Provides}' mesa-freedreno)
for p in libgbm1 libegl-mesa0 libglx-mesa0; do
    echo "$prov" | grep -qw "$p" && ok "$p provided by mesa-freedreno" || no "$p not provided by mesa-freedreno"
done
grep -aq "/usr/lib/aarch64-linux-gnu/gbm" "$ML/libgbm.so.1" && ok "libgbm looks for its backend in /usr/lib/aarch64-linux-gnu/gbm" \
    || no "libgbm built for another path (its backend would not be found)"
debmesa=$(debian_mesa)
llvm=$(find "$V/usr/lib" -name "libLLVM*" 2>/dev/null | head -n1)
[ -z "$debmesa$llvm" ] && ok "no Debian Mesa or LLVM" || no "Debian Mesa or LLVM installed: $debmesa $llvm"
[ ! -e "$V/opt/mesa-freedreno" ] && [ ! -e "$V/etc/ld.so.conf.d/mesa-freedreno.conf" ] && ok "no Mesa left in /opt" || no "old Mesa in /opt/mesa-freedreno"

echo "-- web layer"
if grep -q '^web layer: WPE' "$V/etc/thinksmart-version"; then
    WEB=1
    for p in libwpewebkit-2.0-1 bubblewrap xdg-dbus-proxy libgl1; do
        if installed $p; then ok "$p $(dpkgq -W -f='${Version}' $p)"; else no "$p not installed"; fi
    done
    case "$(dpkgq -W -f='${Version}' libwpewebkit-2.0-1)" in
        2.5[4-9]*|2.[6-9]*) ok "WPE WebKit 2.54 or newer (2.48 cannot use Mesa 26)" ;;
        *) no "WPE WebKit older than 2.54" ;;
    esac
    check "bwrap" test -x "$V/usr/bin/bwrap"
    grep -q '^CONFIG_USER_NS=y' "$V/boot/config" && ok "kernel with user namespaces (WebKit's bubblewrap sandbox)" || no "kernel without CONFIG_USER_NS"
else
    WEB=0
    pkgs=$(dpkgq -W -f='${db:Status-Abbrev} ${Package}\n' | awk '$1 == "ii" {print $2}' | grep -E '^(libwpewebkit|bubblewrap$)')
    [ -z "$pkgs" ] && ok "web layer off: no WPE WebKit or bubblewrap" || no "web layer off but installed: $pkgs"
fi

MOBILE=0
if grep -q '^desktop: labwc/mobile ' "$V/etc/thinksmart-version"; then MOBILE=1; fi
echo "-- AirPlay runtime"
if grep -q '^AirPlay runtime: GStreamer' "$V/etc/thinksmart-version"; then
    AIRPLAY=1
    for p in gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-libav libgstreamer-plugins-bad1.0-0 \
             libplist-2.0-4 libavahi-compat-libdnssd1; do
        if installed $p; then ok "$p $(dpkgq -W -f='${Version}' $p)"; else no "$p not installed"; fi
    done
    # the elements UxPlay's pipelines use: appsrc, h264parse, unixfdsink, v4l2h264dec (venus), capssetter,
    # avdec_aac/avdec_alac, audioconvert, audioresample, fdsink
    for f in libgstapp.so libgstvideoparsersbad.so libgstunixfd.so libgstvideo4linux2.so libgstdebug.so libgstlibav.so \
             libgstaudioconvert.so libgstaudioresample.so libgstcoreelements.so; do
        check "GStreamer plugin $f" test -e "$V/usr/lib/aarch64-linux-gnu/gstreamer-1.0/$f"
    done
    if [ "$MOBILE" = 0 ]; then
        check "AirPlay subset" installed gstreamer1.0-plugins-bad-airplay
        if installed gstreamer1.0-plugins-bad; then no "gstreamer1.0-plugins-bad installed"; fi
    fi
else
    AIRPLAY=0
    if [ "$WEB" = 0 ] && [ "$CAMERA" = 0 ] && [ "$MOBILE" = 0 ]; then
        pkgs=$(dpkgq -W -f='${db:Status-Abbrev} ${Package}\n' | awk '$1 == "ii" {print $2}' | grep -E '^libgstreamer')
        [ -z "$pkgs" ] && ok "web layer, AirPlay runtime and camera off: no GStreamer" || no "GStreamer installed: $pkgs"
    fi
fi

echo "-- services"
for s in NetworkManager ssh systemd-timesyncd nftables avahi-daemon msm-firmware-loader thinksmart-audio thinksmart-light \
         thinksmart-boot-report thinksmart-boot-report-done thinksmart-zram thinksmart-usbnet thinksmart-ssh-hostkeys systemd-networkd; do
    st=$(enabled "$s"); [ "$st" = enabled ] && ok "$s: $st" || no "$s: $st"
done
for s in alsa-restore alsa-state; do
    st=$(enabled "$s"); [ "$st" = masked ] && ok "$s: $st" || no "$s: $st (should be masked)"
done
echo "  NetworkManager-wait-online: $(enabled NetworkManager-wait-online)"

echo "-- USB recovery network"
check "thinksmart-usbnet script" test -x "$V/usr/local/sbin/thinksmart-usbnet"
check "thinksmart-usbnet script syntax" bash -n "$V/usr/local/sbin/thinksmart-usbnet"
grep -q '^ExecStart=/usr/local/sbin/thinksmart-usbnet start$' "$V/etc/systemd/system/thinksmart-usbnet.service" \
    && grep -q '^Before=systemd-networkd.service NetworkManager.service$' "$V/etc/systemd/system/thinksmart-usbnet.service" \
    && ok "thinksmart-usbnet.service: NCM gadget before networkd/NetworkManager" || no "thinksmart-usbnet.service"
N=$V/etc/systemd/network/20-usb0.network
grep -q '^Address=172\.16\.42\.1/24$' "$N" && grep -q '^DHCPServer=yes$' "$N" \
    && grep -q '^EmitDNS=no$' "$N" && grep -q '^EmitRouter=no$' "$N" && grep -q '^RequiredForOnline=no$' "$N" \
    && ok "usb0 networkd: 172.16.42.1/24, DHCP server without DNS/router" || no "usb0 networkd configuration"
grep -q '^unmanaged-devices=interface-name:usb0$' "$V/etc/NetworkManager/conf.d/thinksmart-usbnet.conf" \
    && ok "NetworkManager leaves usb0 to networkd" || no "NetworkManager usb0 unmanaged rule"
grep -q '^iifname "usb0" udp dport 67 accept' "$V/etc/nftables.d/thinksmart-usbnet.nft" \
    && grep -q '^iifname "usb0" tcp dport { 22, 8080 } accept' "$V/etc/nftables.d/thinksmart-usbnet.nft" \
    && ok "firewall: DHCP, ssh and provisioning only on usb0" || no "usb0 firewall rule"
check "thinksmart-usbsetup script" test -x "$V/usr/local/sbin/thinksmart-usbsetup"
python3 - "$V/usr/local/sbin/thinksmart-usbsetup" >/dev/null 2>&1 <<'PYSYNTAX'
import sys
compile(open(sys.argv[1], "rb").read(), sys.argv[1], "exec")
PYSYNTAX
[ $? = 0 ] && ok "thinksmart-usbsetup Python syntax" || no "thinksmart-usbsetup Python syntax"
grep -q '^ExecStart=/usr/local/sbin/thinksmart-usbsetup$' "$V/etc/systemd/system/thinksmart-usbsetup.service" \
    && grep -q '^Requires=thinksmart-usbnet.service$' "$V/etc/systemd/system/thinksmart-usbsetup.service" \
    && grep -q '^Restart=no$' "$V/etc/systemd/system/thinksmart-usbsetup.service" \
    && ok "thinksmart-usbsetup.service: manual USB-only server, not enabled at boot" || no "thinksmart-usbsetup.service"

echo "-- touch desktop"
if grep -Eq '^desktop: labwc/(rofi/waybar|mobile)'  "$V/etc/thinksmart-version"; then
    DESKTOP=1
    if grep -q '^desktop: labwc/mobile ' "$V/etc/thinksmart-version"; then
        ui_packages="libgtk4-layer-shell0 dbus-user-session libgtk-3-0t64 wlr-randr
            gstreamer1.0-tools gstreamer1.0-gtk4 gstreamer1.0-plugins-base gstreamer1.0-plugins-good
            gstreamer1.0-plugins-bad gstreamer1.0-libav gstreamer1.0-alsa"
        ui_bins="/usr/local/bin/thinksmart-shell"
        compositor=/usr/bin/labwc
        startup='^systemctl --user restart thinksmart-shell.service'
        for p in rofi waybar; do
            if installed "$p" || [ -e "$V/usr/bin/$p" ] || [ -e "$V/usr/local/bin/$p" ]; then
                no "mobile desktop includes $p"
            else
                ok "mobile desktop without $p"
            fi
        done
        if grep -Ev '^[[:space:]]*#' "$V/root/.config/labwc/autostart" | grep -Eq 'waybar|rofi|thinksmart-launcher-watchdog'; then
            no "classic UI in mobile autostart"
        fi
        shell_unit=$V/etc/systemd/user/thinksmart-shell.service
        check "persistent Shell failures trigger recovery" grep -Fxq 'OnFailure=thinksmart-rescue.service' "$shell_unit"
        check "Shell restarts leave applications running" grep -Fxq 'KillMode=process' "$shell_unit"
        check "mobile recovery can launch foot" grep -Eq '^ExecStart=.*exec foot([; ]|$)' "$V/etc/systemd/user/thinksmart-rescue.service"
        check "mobile Home opens the app grid" grep -Fq '/usr/local/bin/thinksmart-shell show-apps' "$V/usr/local/sbin/thinksmart-home.sh"
        for p in libgtk-3-0t64 libgtk-3-common; do
            if installed "$p"; then ok "$p retained for GStreamer video"; else no "$p missing for GStreamer video"; fi
        done
        for unit in thinksmart-shell thinksmart-rescue; do
            check "$unit" test -s "$V/etc/systemd/user/$unit.service"
        done
        check "normal windows undecorated" grep -q 'type="normal" serverDecoration="no"' "$V/root/.config/labwc/rc.xml"
        check "browser Back passes through labwc" grep -Fq '<keybind key="A-Left"/>' "$V/root/.config/labwc/rc.xml"
        check "touch follows DSI rotation" grep -q '<touch mapToOutput="DSI-1"' "$V/root/.config/labwc/rc.xml"
    else
        ui_packages="rofi waybar"
        ui_bins="/usr/bin/rofi /usr/bin/waybar"
        compositor='/usr/bin/dbus-run-session -- /usr/bin/labwc'
        startup='^/usr/local/sbin/thinksmart-launcher-watchdog'
    fi
    for p in labwc $ui_packages wvkbd foot foot-terminfo ncurses-term htop wayvnc xwayland adwaita-icon-theme \
             fonts-wqy-microhei libgtk-4-1; do
        if installed "$p"; then ok "$p $(dpkgq -W -f='${Version}' "$p")"; else no "$p not installed"; fi
    done
    for f in /usr/bin/labwc $ui_bins /usr/local/sbin/thinksmart-home.sh /usr/bin/foot /usr/bin/htop /usr/bin/wayvnc \
             /usr/bin/wvkbd-mobintl /usr/bin/wtype /usr/bin/grim \
             /usr/local/sbin/thinksmart-launcher-watchdog /usr/local/sbin/thinksmart-screen /usr/local/bin/thinksmart-settings; do
        check "desktop executable $f" test -x "$V$f"
    done
    check "settings zh_CN gettext catalog" test -s "$V/usr/local/share/locale/zh_CN/LC_MESSAGES/thinksmart-settings.mo"
    for s in thinksmart-labwc thinksmart-screen; do
        st=$(enabled "$s"); [ "$st" = enabled ] && ok "$s: $st" || no "$s: $st"
    done
    [ "$(readlink "$V/etc/systemd/system/default.target")" = /usr/lib/systemd/system/graphical.target ] \
        && ok "default target graphical" || no "default target is not graphical"
    st=$(enabled getty@tty1); [ "$st" = masked ] && ok "getty@tty1: masked (labwc owns tty1)" || no "getty@tty1: $st (should be masked)"
    grep -Fxq "ExecStart=$compositor" "$V/etc/systemd/system/thinksmart-labwc.service" \
        && grep -q '^EnvironmentFile=-/etc/default/locale$' "$V/etc/systemd/system/thinksmart-labwc.service" \
        && grep -q '^Restart=always$' "$V/etc/systemd/system/thinksmart-labwc.service" \
        && ok "thinksmart-labwc.service: labwc on tty1, restarted" || no "thinksmart-labwc.service"
    grep -q '^ExecStart=/usr/local/sbin/thinksmart-screen$' "$V/etc/systemd/system/thinksmart-screen.service" \
        && grep -q '^Restart=on-failure$' "$V/etc/systemd/system/thinksmart-screen.service" \
        && ok "thinksmart-screen.service: display-only daemon, restarted on failure" || no "thinksmart-screen.service"
    RC=$V/root/.config/labwc/rc.xml
    python3 - "$RC" >/dev/null 2>&1 <<'PYXML'
import sys, xml.etree.ElementTree as ET
root = ET.parse(sys.argv[1]).getroot()
assert root.tag == "labwc_config"
assert root.find("./keyboard/keybind[@key='XF86_AudioLowerVolume']") is not None
assert root.find("./keyboard/keybind[@key='XF86_AudioRaiseVolume']") is not None
assert root.find("./keyboard/keybind[@key='XF86_AudioMute']") is not None
assert root.find("./windowRules/windowRule/action").attrib.get("name") == "Maximize"
PYXML
    [ $? = 0 ] && ok "labwc rc.xml: windows maximized, default volume-key bindings explicitly cleared" \
        || no "labwc rc.xml: missing maximize rule or empty volume-key bindings"
    AS=$V/root/.config/labwc/autostart
    test -x "$AS" && grep -q '^wayvnc -r 127\.0\.0\.1' "$AS" && grep -q "$startup" "$AS" \
        && ok "labwc autostart: selected shell and local WayVNC" || no "labwc autostart"
    SC=$V/etc/thinksmart/screen.conf
    check "proximity wake enabled by default" grep -qx 'proximity_enabled=1' "$SC"
    grep -q '^idle_timeout_ms=120000$' "$SC" && grep -q '^blank_mode=dpms$' "$SC" \
        && grep -q '^proximity_enter_raw=55$' "$SC" && grep -q '^proximity_exit_raw=42$' "$SC" \
        && grep -q '^volume_both_action=home$' "$SC" && ! grep -qE '^volume_(up|down)_action=(brightness|command:.*amixer)' "$SC" \
        && ok "screen.conf: DPMS-first, proximity thresholds, non-volume three-state key defaults" || no "screen.conf"
    check "rofi touch theme" test -s "$V/root/.config/rofi/theme.rasi"
    check "waybar config" test -s "$V/root/.config/waybar/config"
    check "waybar style" test -s "$V/root/.config/waybar/style.css"
    check "labwc touch theme" test -s "$V/root/.themes/ts/openbox-3/themerc"
    for f in thinksmart-settings.desktop thinksmart-htop.desktop wvkbd.desktop thinksmart-vim.desktop thinksmart-network.desktop; do
        check "application launcher $f" test -s "$V/usr/local/share/applications/$f"
    done
    grep -q '^Exec=/usr/local/bin/thinksmart-settings --wifi$' "$V/usr/local/share/applications/thinksmart-network.desktop" \
        && ok "network launcher opens the GTK settings Wi-Fi page" || no "thinksmart-network.desktop does not open thinksmart-settings --wifi"
    check "keyboard entry present" test -x "$V/usr/local/bin/thinksmart-keyboard"
    check "stock keyboard helper present" test -x "$V/usr/local/bin/thinksmart-keyboard-stock"
    check "keyboard session supervisor present" test -x "$V/usr/local/bin/thinksmart-keyboard-session"
    grep -q 'flock' "$V/usr/local/bin/thinksmart-keyboard-session" \
        && grep -q 'WAIT\|wait' "$V/usr/local/bin/thinksmart-keyboard-session" \
        && ok "session supervisor holds the lock and waits for the instance" || no "session supervisor"
    grep -q '^Exec=/usr/local/bin/thinksmart-keyboard$' "$V/usr/local/share/applications/wvkbd.desktop" \
        && ok "wvkbd.desktop uses the common keyboard entry" || no "wvkbd.desktop Exec"
    grep -q 'kill -USR1' "$V/usr/local/bin/thinksmart-keyboard-stock" \
        && ok "stock keyboard helper keeps the USR signal toggle" || no "stock keyboard helper"
    check "autostart calls the session script" \
        grep -q '/usr/local/bin/thinksmart-keyboard-session' "$V/root/.config/labwc/autostart"
    kb=$(sed -n 's/^backend=//p' "$V/etc/thinksmart/keyboard.conf" 2>/dev/null || true)
    case "$kb" in
        stock)
            ! grep -q 'touch-ime' "$V/etc/thinksmart/keyboard.conf"
            check "stock backend without touch-ime program" test ! -e "$V/usr/local/bin/thinksmart-ime"
            grep -q '^keyboard: stock' "$V/etc/thinksmart-version" && ok "keyboard backend stock" || no "keyboard version line"
            ;;
        touch-ime)
            grep -q '^keyboard: touch-ime' "$V/etc/thinksmart-version" && ok "keyboard backend touch-ime" || no "keyboard version line"
            for f in /usr/local/bin/thinksmart-ime /usr/local/bin/thinksmart-ime-control \
                     /usr/local/lib/thinksmart-ime/libmsime_engine.so \
                     /usr/local/share/thinksmart-ime/msime-pinyin.db \
                     /usr/local/share/thinksmart-ime/msime-english.db \
                     /usr/local/share/thinksmart-ime/msime-bigram.bin \
                     /usr/local/share/thinksmart-ime/msime-trigram.bin \
                     /usr/local/share/thinksmart-ime/msime-scowl_Copyright.txt \
                     /usr/local/share/doc/thinksmart-ime/LICENSE; do
                check "touch-ime file $f" test -s "$V$f"
            done
            [ "$(od -An -tx1 -N2 -j18 "$V/usr/local/lib/thinksmart-ime/libmsime_engine.so" | tr -d ' \n')" = b700 ] \
                && ok "touch-ime engine library is an aarch64 ELF" || no "touch-ime engine library architecture"
            check "touch-ime fonts-wqy-microhei installed" installed fonts-wqy-microhei
            if grep -rqs 'thinksmart-ime' "$V/etc/ld.so.conf" "$V/etc/ld.so.conf.d/" 2>/dev/null; then
                no "touch-ime private library directory in ld.so configuration"
            else
                ok "touch-ime private library is loaded lazily by absolute path"
            fi
            (cd "$V" && sha256sum --strict --quiet -c usr/local/share/doc/thinksmart-ime/INSTALLED.sha256) \
                && ok "uploaded touch-ime files match the installed checksums" \
                || no "touch-ime installed checksum mismatch"
            check "touch-ime VERSION installed" test -s "$V/usr/local/share/doc/thinksmart-ime/VERSION"
            inside /usr/local/bin/thinksmart-ime --help >/dev/null 2>&1 \
                && ok "thinksmart-ime --help runs through qemu" || no "thinksmart-ime --help"
            inside /usr/local/bin/thinksmart-ime-control --help >/dev/null 2>&1 \
                && ok "thinksmart-ime-control --help runs through qemu" || no "thinksmart-ime-control --help"
            check "touch-ime engine runner" test -x "$V/usr/local/lib/thinksmart-ime/engine-runner"
            nlic=$(find "$V/usr/local/share/doc/thinksmart-ime/licenses" -type f 2>/dev/null | wc -l)
            [ "$nlic" -ge 5 ] && ok "touch-ime license texts ($nlic)" || no "touch-ime license texts"
            ! find "$V/root" "$V/home" -iname '*thinksmart-ime*' 2>/dev/null | grep -q . \
                && ok "touch-ime user data not in the image" || no "touch-ime user data in the image"
            ;;
        *) no "keyboard backend /etc/thinksmart/keyboard.conf: ${kb:-missing}" ;;
    esac
    for f in /usr/local/bin/thinksmart-keyboard /usr/local/bin/thinksmart-keyboard-stock /usr/local/bin/thinksmart-keyboard-session; do
        check "script syntax $f" sh -n "$V$f"
    done
    grep -a -q 'Start USB setup server' "$V/usr/local/bin/thinksmart-settings" \
        && grep -a -q 'No USB host connected.' "$V/usr/local/bin/thinksmart-settings" \
        && ok "GTK settings contains the USB setup control page" || no "GTK settings USB setup control page"
    ! installed nm-connection-editor && ok "nm-connection-editor not installed (GTK settings covers Wi-Fi)" \
        || no "nm-connection-editor installed despite the smaller GTK settings path"
    [ "$(readlink "$V/usr/share/terminfo/x/xterm-kitty")" = /usr/share/terminfo/k/kitty ] \
        && ok "terminfo compatibility: xterm-kitty -> kitty" || no "terminfo xterm-kitty compatibility link"
    m=$(debian_mesa)
    [ -z "$m" ] && ok "touch desktop without Debian Mesa" || no "Debian Mesa installed with the touch desktop: $m"
else
    DESKTOP=0
    [ ! -e "$V/usr/bin/labwc" ] && [ ! -e "$V/usr/local/sbin/thinksmart-screen" ] && [ ! -e "$V/usr/local/bin/thinksmart-settings" ] \
        && ok "desktop off: no labwc, screen daemon or settings program" || no "desktop off but desktop programs present"
    [ ! -e "$V/usr/local/bin/thinksmart-ime" ] && [ ! -e "$V/usr/local/lib/thinksmart-ime" ] \
        && ok "desktop off: no touch-ime backend files" || no "desktop off but touch-ime files present"
    echo "  getty@tty1: $(enabled getty@tty1) (login on the screen)"
fi

echo "-- system"
echo "  hostname $(cat "$V/etc/hostname")"
grep -q "^127.0.1.1[[:space:]]*$(cat "$V/etc/hostname")\$" "$V/etc/hosts" && ok "/etc/hosts" || no "/etc/hosts"
[ ! -s "$V/etc/machine-id" ] && [ "$(readlink "$V/var/lib/dbus/machine-id")" = /etc/machine-id ] \
    && ok "machine-id absent: generated per device on first boot" || no "machine-id is embedded in the image"
echo "  time zone $(readlink "$V/etc/localtime")"
LC=$(sed -n 's/^LANG=//p' "$V/etc/default/locale" 2>/dev/null | head -1)
if [ -n "$LC" ]; then
    if [ "$LC" = C.UTF-8 ] || grep -qxF "$LC UTF-8" "$V/etc/locale.gen"; then
        ok "locale $LC"
    else
        no "locale $LC not enabled in locale.gen"
    fi
else
    no "/etc/default/locale"
fi
python3 -B "$(dirname "$0")/verify-policy.py" "$V" "$expect_root" "$expect_wifi" "$expect_keys" \
    && ok "root, authorized keys, NetworkManager profiles, manual USB setup and project files" \
    || no "image policy"
grep -q '^PasswordAuthentication no' "$V/etc/ssh/sshd_config.d/thinksmart.conf" && ok "ssh without passwords" || no "sshd"
if find "$V/etc/ssh" -maxdepth 1 -name 'ssh_host_*_key' -print -quit | grep -q .; then
    no "ssh host private keys embedded in the image"
else
    [ -L "$V/etc/systemd/system/ssh.service.wants/thinksmart-ssh-hostkeys.service" ] \
        && [ ! -L "$V/etc/systemd/system/ssh.service.wants/sshd-keygen.service" ] \
        && grep -q '^ExecStart=/usr/bin/ssh-keygen -A$' "$V/etc/systemd/system/thinksmart-ssh-hostkeys.service" \
        && grep -q '^Before=ssh.service$' "$V/etc/systemd/system/thinksmart-ssh-hostkeys.service" \
        && ok "no ssh host keys in image; generated before first sshd start" || no "thinksmart-ssh-hostkeys.service"
fi
grep -q '^wifi.scan-rand-mac-address=no' "$V/etc/NetworkManager/conf.d/thinksmart.conf" && ok "scans without random MAC" || no "NM conf"
grep -q '^Storage=volatile' "$V/etc/systemd/journald.conf.d/thinksmart.conf" \
    && grep -q '^Compress=yes' "$V/etc/systemd/journald.conf.d/thinksmart.conf" \
    && grep -q '^RuntimeMaxUse=64M' "$V/etc/systemd/journald.conf.d/thinksmart.conf" \
    && grep -q '^MaxRetentionSec=3day' "$V/etc/systemd/journald.conf.d/thinksmart.conf" \
    && ok "journal in RAM: volatile, compressed, at most 64M or 3 days" || no "journald"
grep -q '^tmpfs[[:space:]]*/var/tmp[[:space:]]*tmpfs[[:space:]].*mode=1777,size=256M' "$V/etc/fstab" \
    && grep -q '^tmpfs[[:space:]]*/var/log[[:space:]]*tmpfs[[:space:]].*mode=0755,size=256M' "$V/etc/fstab" \
    && ok "/var/tmp and /var/log are tmpfs (256M upper bounds)" || no "tmpfs /var/tmp or /var/log"
grep -q '^d /var/log/apt 0755 root root -$' "$V/etc/tmpfiles.d/thinksmart-var-log.conf" \
    && grep -q '^f /var/log/dpkg.log 0644 root root -$' "$V/etc/tmpfiles.d/thinksmart-var-log.conf" \
    && ok "tmpfiles recreates apt/dpkg logs on the volatile /var/log" || no "tmpfiles /var/log"
grep -q '^vm.swappiness=100$' "$V/etc/sysctl.d/99-zram.conf" && grep -q '^vm.page-cluster=0$' "$V/etc/sysctl.d/99-zram.conf" \
    && ok "zram sysctl: swappiness 100, page-cluster 0" || no "99-zram.conf"
grep -q '^options msm enable_eviction=N$' "$V/etc/modprobe.d/msm-eviction.conf" \
    && ok "msm GPU eviction disabled before zram" || no "msm-eviction.conf"
ZS=$V/etc/systemd/system/thinksmart-zram.service
grep -q '^ExecStart=/usr/sbin/zramctl /dev/zram0 --size 1900M --algorithm lz4$' "$ZS" \
    && grep -q '^ExecStartPre=/bin/sh -c .*/sys/module/msm/parameters/enable_eviction' "$ZS" \
    && ok "thinksmart-zram.service: 1900M lz4, eviction precondition" || no "thinksmart-zram.service"
check "zramctl" test -x "$V/usr/sbin/zramctl"
nft -c -f "$V/etc/nftables.conf" >/dev/null 2>&1 && ok "nftables.conf valid (nft -c)" || no "nftables.conf"
grep -q '^[[:space:]]*include "/etc/nftables.d/\*.nft"' "$V/etc/nftables.conf" && test -d "$V/etc/nftables.d" \
    && ok "nftables.d: applications' rules included" || no "nftables.d"
check "/etc/thinksmart-version" test -s "$V/etc/thinksmart-version"
grep -q "^VOLUME=" "$V/etc/default/thinksmart-audio" && ok "/etc/default/thinksmart-audio" || no "/etc/default/thinksmart-audio"
check "thinksmart-audio script" test -x "$V/usr/local/sbin/thinksmart-audio"
check "thinksmart-light script" test -x "$V/usr/local/sbin/thinksmart-light"
BR=$V/usr/local/sbin/thinksmart-boot-report
test -x "$BR" && sh -n "$BR" 2>/dev/null && ok "thinksmart-boot-report script (sh -n)" || no "thinksmart-boot-report script"
# Type=simple and started early: it must never hold up the boot
grep -q '^Type=simple$' "$V/etc/systemd/system/thinksmart-boot-report.service" && grep -q '^DefaultDependencies=no$' "$V/etc/systemd/system/thinksmart-boot-report.service" \
    && ok "thinksmart-boot-report.service: Type=simple, DefaultDependencies=no" || no "thinksmart-boot-report.service"
grep -q "^SLOW_TOTAL=[0-9]" "$V/etc/default/thinksmart-boot-report" && ok "/etc/default/thinksmart-boot-report" || no "/etc/default/thinksmart-boot-report"
if [ -e "$MD/extra/vcnl4000.ko" ]; then
    grep -q '^extra/vcnl4000.ko:' "$MD/modules.dep" && ok "modules.dep: extra/vcnl4000.ko (light sensor)" || no "vcnl4000.ko not in modules.dep"
else
    echo "  skip  no vcnl4000.ko: image without the light sensor (optional)"
fi
echo "  used: root $(du -sh --exclude=boot "$V" 2>/dev/null | cut -f1), /boot $(du -sh "$V/boot" | cut -f1); $(dpkgq -W -f='${db:Status-Abbrev}\n' | grep -c '^ii') packages"

echo "-- inside the image (arm64 through qemu)"
mount -t proc proc "$V/proc"
mount -t tmpfs tmpfs "$V/tmp"
mount --bind /dev "$V/dev"
if [ "${kb:-}" = touch-ime ]; then
    check "touch-ime engine ABI" inside /usr/local/lib/thinksmart-ime/abi-check /usr/local/lib/thinksmart-ime/libmsime_engine.so
    mkdir -p "$V/tmp/ime-data" "$V/tmp/ime-cache" &&
        inside /usr/local/lib/thinksmart-ime/engine-runner /usr/local/share/thinksmart-ime /tmp/ime-data /tmp/ime-cache &&
        ok "touch-ime dictionary queries: hello, raw commit, nihao" || no "touch-ime dictionary queries"
fi
mount -t sysfs sys "$V/sys"     # without /sys the fstab generator believes it runs in a container
# fstab generator of the image: /boot must not end up in local-fs.target.requires (that would be emergency mode)
G=$V/tmp/gen; mkdir -p "$G"
inside SYSTEMD_PROC_CMDLINE= SYSTEMD_IN_INITRD=0 /usr/lib/systemd/system-generators/systemd-fstab-generator /tmp/gen /tmp/gen /tmp/gen >/dev/null 2>&1
[ -e "$G/local-fs.target.wants/boot.mount" ] && [ ! -e "$G/local-fs.target.requires/boot.mount" ] \
    && ok "fstab generator: boot.mount only wanted by local-fs.target (nofail)" || no "fstab generator: boot.mount"
[ "$(ls "$G/local-fs.target.requires" 2>/dev/null | tr '\n' ' ')" = "-.mount var-log.mount var-tmp.mount " ] \
    && ok "fstab generator: local-fs.target requires only root and the tmpfs mounts" \
    || no "fstab generator: local-fs.target.requires = $(ls "$G/local-fs.target.requires" 2>/dev/null | tr '\n' ' ')"
grep -qs '^JobRunningTimeoutSec=90$' "$G"/*.device.d/50-device-timeout.conf && ok "fstab generator: 90 s wait for the /boot device" || no "fstab generator: device-timeout"
inside /usr/bin/python3 -c "import venv, ssl, sqlite3" 2>/dev/null && ok "python3 with venv (for applications)" || no "python3"
inside /usr/bin/aplay -L > "$V/tmp/pcm.txt" 2>&1; grep -q '^speaker$' "$V/tmp/pcm.txt" && grep -q '^default$' "$V/tmp/pcm.txt" \
    && ok "ALSA pcms speaker and default (asound.conf parsed)" || { no "ALSA pcms"; head -5 "$V/tmp/pcm.txt"; }
if [ "$VOICE_AEC_IMG" = 1 ]; then
    grep -q '^ts_shared$' "$V/tmp/pcm.txt" && ok "ALSA pcm ts_shared (VOICE_AEC=1 alias)" || no "ALSA pcm ts_shared missing"
fi

# EGL through libglvnd: the client extensions come from the vendors it found, so Mesa's must be among them
cat > "$V/tmp/egl.py" <<'EOF'
import ctypes
egl = ctypes.CDLL("libEGL.so.1")
egl.eglQueryString.restype = ctypes.c_char_p
egl.eglQueryString.argtypes = [ctypes.c_void_p, ctypes.c_int]
print((egl.eglQueryString(None, 0x3055) or b"").decode())  # EGL_EXTENSIONS of EGL_NO_DISPLAY
ctypes.CDLL("libGLESv2.so.2")
ctypes.CDLL("libgbm.so.1")
ctypes.CDLL("/usr/lib/aarch64-linux-gnu/gbm/dri_gbm.so")
print("gbm ok")
EOF
out=$(inside /usr/bin/python3 /tmp/egl.py 2>&1)
if echo "$out" | grep -q 'EGL_MESA_platform_gbm' && echo "$out" | grep -Eq 'EGL_(KHR|EXT)_platform_wayland'; then
    ok "EGL loads Mesa through libglvnd (platforms gbm and wayland)"
else
    no "EGL: Mesa vendor not loaded"; echo "$out" | head -3 | sed 's/^/        /'
fi
echo "$out" | grep -q '^gbm ok$' && ok "GLESv2, GBM and its backend dri_gbm.so load" || no "GBM or GLESv2 do not load"
if grep -qxF 'video: Venus playback overlay' "$V/etc/thinksmart-version"; then
    if [ "$MOBILE" = 1 ] && [ -s "$MD/kernel/drivers/media/platform/qcom/venus/venus-dec.ko" ] &&
        grep -q '^updates/venus-dec.ko:.*venus-core.ko' "$MD/modules.dep" &&
        inside /usr/sbin/modinfo -k "$KVER" -n venus_dec | grep -q '/updates/venus-dec.ko$'; then
        ok "Venus playback module selected and packaged decoder retained"
    else
        no "Venus playback module selection"
    fi
    if inside GST_REGISTRY_FORK=no /usr/local/bin/thinksmart-venus gst-inspect-1.0 video4linux2 > "$V/tmp/venus.txt" 2>&1 &&
        grep -q 'Filename .*thinksmart-venus/plugins/libgstvideo4linux2.so' "$V/tmp/venus.txt" &&
        inside GST_REGISTRY_FORK=no /usr/local/bin/thinksmart-venus gst-inspect-1.0 h264parse >/dev/null 2>&1; then
        ok "Venus private plugin and H264 parser load"
    else
        no "Venus private GStreamer runtime"
        head -8 "$V/tmp/venus.txt"
    fi
elif [ -e "$MD/updates/venus-dec.ko" ] || [ -e "$V/usr/local/bin/thinksmart-venus" ]; then
    no "Venus overlay without version marker"
fi
out=$(inside /usr/local/sbin/thinksmart-usbsetup --self-test 2>&1)
echo "$out" | grep -q '^self-test ok$' && ok "thinksmart-usbsetup --self-test runs through qemu" \
    || { no "thinksmart-usbsetup --self-test"; echo "$out" | head -3 | sed 's/^/        /'; }
if [ "$DESKTOP" = 1 ]; then
    if out=$(inside /usr/local/sbin/thinksmart-screen --list 2>&1); then
        # Validate effective values too. A later override can disable blanking.
        for setting in idle_timeout_ms=120000 proximity_enabled=1 proximity_enter_raw=55                        proximity_exit_raw=42 blank_mode=dpms volume_both_action=home keyboard_backend="$kb" keyboard_suggestions=1; do
            grep -Fxq "$setting" <<<"$out" && ok "thinksmart-screen $setting" || no "thinksmart-screen expected $setting"
        done
    else
        no "thinksmart-screen --list"
    fi
    if [ -x "$V/usr/local/bin/thinksmart-shell" ]; then
        check "mobile shell runtime" inside /usr/local/bin/thinksmart-shell --help
        for element in gtk4paintablesink h264parse qtdemux playbin3 avdec_h264 alsasink video4linux2; do
            if inside GST_REGISTRY=/tmp/gst-registry.bin GST_REGISTRY_FORK=no /usr/bin/gst-inspect-1.0 "$element" >/dev/null 2>&1; then
                ok "mobile media: $element loads"
            else
                no "mobile media: $element failed to load"
            fi
        done
    fi
    inside /usr/local/sbin/thinksmart-launcher-watchdog --help >/dev/null 2>&1 \
        && ok "thinksmart-launcher-watchdog --help runs through qemu" || no "thinksmart-launcher-watchdog --help"
    inside /usr/local/bin/thinksmart-settings --help >/dev/null 2>&1 \
        && ok "thinksmart-settings --help runs through qemu" || no "thinksmart-settings --help"
fi
libs="libEGL.so.1 libGLESv2.so.2 libEGL_mesa.so.0 libgbm.so.1 gbm/dri_gbm.so"
[ "$WEB" = 1 ] && libs="$libs libWPEWebKit-2.0.so.1 wpe-webkit-2.0/WPEWebProcess wpe-webkit-2.0/WPENetworkProcess libgstgl-1.0.so.0"
[ "$CAMERA" = 1 ] && libs="$libs libcamera.so.0.7 libcamera/ipa/ipa_soft_simple.so gstreamer-1.0/libgstlibcamera.so"
[ "$AIRPLAY" = 1 ] && libs="$libs libplist-2.0.so.4 libdns_sd.so.1 gstreamer-1.0/libgstvideo4linux2.so gstreamer-1.0/libgstvideoparsersbad.so gstreamer-1.0/libgstunixfd.so gstreamer-1.0/libgstlibav.so"
[ "$DESKTOP" = 1 ] && libs="$libs libgtk-4.so.1 libwayland-client.so.0"
for f in $libs; do
    nf=$(inside /usr/bin/ldd "/usr/lib/aarch64-linux-gnu/$f" 2>&1 | grep -E 'not found|No such file|not a dynamic')
    [ -z "$nf" ] && ok "ldd $f: every library found" || no "ldd $f: $nf"
done
if [ "$CAMERA" = 1 ]; then
    # the software ISP debayers on the GPU: libcamera links libglvnd's EGL and GLES, whose vendor is mesa-freedreno
    # (loaded above)
    out=$(inside /usr/bin/ldd /usr/lib/aarch64-linux-gnu/libcamera.so.0.7 2>&1)
    echo "$out" | grep -q 'libEGL.so.1 => /' && echo "$out" | grep -q 'libGLESv2.so.2 => /' \
        && ok "libcamera.so.0.7: libEGL.so.1 and libGLESv2.so.2 resolved (GPU debayer through mesa-freedreno)" \
        || no "libcamera.so.0.7 without libEGL/libGLESv2"
    # registers GStreamer's libcamera plugin and creates the element (no camera is opened before it starts)
    out=$(inside GST_REGISTRY=/tmp/gst-registry.bin /usr/bin/gst-inspect-1.0 libcamerasrc 2>&1)
    echo "$out" | grep -q 'libgstlibcamera.so' && echo "$out" | grep -Eq 'Version +0\.[7-9]' && ok "gst-inspect-1.0 libcamerasrc: element loads (0.7)" \
        || { no "gst-inspect-1.0 libcamerasrc"; echo "$out" | head -3 | sed 's/^/        /'; }
fi

echo
sed 's/^/  /' "$V/etc/thinksmart-version"
echo
if [ $ERR = 0 ]; then echo "VERIFY OK"; else echo "VERIFY: $ERR checks failed"; fi
exit $ERR

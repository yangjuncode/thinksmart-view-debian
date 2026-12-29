#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Builds the image of the "system" partition of a Lenovo ThinkSmart View (CD-18781Y): Debian 13 trixie arm64 minimal,
# with the postmarketOS kernel 7.1.3-msm8953 (frozen), working audio, Wi-Fi and ssh. Applications (for example a voice
# assistant) are added on top by a customization script (CUSTOMIZE in config.env) or installed later over ssh.
#
#   sudo ./image/build.sh [image/config.env]
#
# Runs on any Debian/Ubuntu x86_64 or arm64 machine as root (debootstrap + qemu-user-static, installed if missing).
# It never touches the device: repartitioning and flashing over EDL are separate steps (docs/flashing.md).
#
# Inputs:  config.env (see config.env.example: Wi-Fi, ssh authorized keys and root password are optional preseeding;
#          GENERIC=1: none of them)
#          $PARTS_DIR  device files (docs/kernel.md): boot.tar, modules-7.1.3-msm8953.tar, firmware.tar, ucm.tar
#                      (fetch-parts.sh from a device, or fetch-parts-mirror.sh without one),
#                      snd-soc-tas5782m.ko
#                      mesa-freedreno_<ver>_arm64.deb (image/build-mesa.sh)
#                      vcnl4000.ko (optional, light sensor: driver/vcnl4000)
#                      venus-core.ko (optional, video decoder: driver/venus)
#                      q6asm.ko + q6asm-dai.ko (optional, playback restart fixes: driver/q6asm)
#                      snd-soc-msm8916-digital.ko + apq8053-lenovo-cd-18781y-dmic.dtb
#                      (optional, DMIC clock fix, together: driver/msm8916-wcd-digital)
#                      libwpewebkit-2.0-1_<ver>_arm64.deb (only with WEB=1: image/build-wpe.sh)
#                      s5kc505a.ko + apq8053-lenovo-cd-18781y-camera.dtb (only with CAMERA=1: driver/s5kc505a)
#          AIRPLAY=1 needs nothing in PARTS_DIR (Debian packages only; venus-core.ko for screen mirroring)
#          image/rootfs/ of this repository, and optionally the CUSTOMIZE script
# Output:  $WORK_DIR/out/thinksmart-debian-YYYYMMDD.img (sparse) + .img.gz + .sha256
#          (GENERIC=1: thinksmart-debian-generic-YYYYMMDD.img: no Wi-Fi profile, ssh key, password, host keys or
#          machine-id; those are made on the device at the first boot, see image/README.md)
#          (AIRPLAY=1: also gstreamer1.0-plugins-bad-airplay_<ver>_arm64.deb, see image/README.md)
#
# Image = the whole "system" partition after apply-ubuntu-gpt.sh ($SYSTEM_SECTORS sectors) with an MBR inside:
#   p1 2048 + 497664 sectors, ext2 (minimal features like postmarketOS: lk2nd reads it), /boot with extlinux;
#   p2 from 499712 to the end, ext4 (root). The postmarketOS initramfs finds both by their UUIDs (pmos_*_uuid).
set -eu
umask 022

REPO=$(cd "$(dirname "$0")/.." && pwd)
CONFIG=${1:-$REPO/image/config.env}
[ -r "$CONFIG" ] || { echo "missing $CONFIG (copy image/config.env.example)" >&2; exit 1; }
# shellcheck disable=SC1090
. "$CONFIG"
# shellcheck source=image/keyboard-backend.sh
. "$REPO/image/keyboard-backend.sh"

GENERIC=${GENERIC:-0}
# GENERIC=1: an empty DEVICE_HOSTNAME means thinksmart-xxxxxx from the Wi-Fi MAC address at the first boot
if [ "$GENERIC" = 1 ]; then DEVICE_HOSTNAME=${DEVICE_HOSTNAME:-}; else DEVICE_HOSTNAME=${DEVICE_HOSTNAME:-thinksmart}; fi
TIMEZONE=${TIMEZONE:-Etc/UTC}
LOCALE=${LOCALE:-C.UTF-8}
WIFI_COUNTRY=${WIFI_COUNTRY:-}
WIFI_SSID=${WIFI_SSID:-}
WIFI_PSK=${WIFI_PSK:-}
WIFI_MAC=${WIFI_MAC:-}
SSH_AUTHORIZED_KEYS_FILE=${SSH_AUTHORIZED_KEYS_FILE:-}
ROOT_PASSWORD=${ROOT_PASSWORD:-}
LAN_V4=${LAN_V4:-192.168.0.0/16, 10.0.0.0/8, 172.16.0.0/12}
LAN_V6=${LAN_V6:-fc00::/7, fe80::/10}
LAN_TCP_PORTS=${LAN_TCP_PORTS:-22}
SYSTEM_SECTORS=${SYSTEM_SECTORS:-14280671}
CUSTOMIZE=${CUSTOMIZE:-}
WEB=${WEB:-0}
AIRPLAY=${AIRPLAY:-0}
CAMERA=${CAMERA:-0}
DESKTOP=${DESKTOP:-1}
DESKTOP_SHELL=${DESKTOP_SHELL:-mobile}
DESKTOP_KEYBOARD=$(keyboard_backend_resolve "$DESKTOP" ${DESKTOP_KEYBOARD+"$DESKTOP_KEYBOARD"}) || exit 1
# the voice enhancement graph and the TTS service are the default personality of the image; setting
# VOICE_AEC=0 explicitly without a VOICE_TTS setting keeps the previous no-voice configuration
VOICE_AEC=${VOICE_AEC-1}
VOICE_TTS=${VOICE_TTS-$VOICE_AEC}
TTS_MODEL_VERSION=${TTS_MODEL_VERSION-v1-e9fd1dc39106c7811554dcb76d056954226a259bae275a171e4d185c6345b5ba}
VOICE_WAKE=${VOICE_WAKE-0}
bash "$REPO/image/wake-image.sh" options "$VOICE_WAKE" "$VOICE_AEC" "${WAKE_MODEL_VERSION-}" || exit 1
bash "$REPO/image/tts-image.sh" options "$VOICE_TTS" "$VOICE_AEC" "$TTS_MODEL_VERSION" || exit 1
ALLOW_UNMANAGED=${ALLOW_UNMANAGED:-0}
APPS_TICKED=${APPS_TICKED:-}
DEBIAN_MIRROR=${DEBIAN_MIRROR:-http://deb.debian.org/debian}
cd "$REPO"
P=$(cd "${PARTS_DIR:-image/parts}" && pwd)
# without symbolic links, "." or a final slash: the name /proc/mounts has for it (see mounted)
W=$(realpath -m "${WORK_DIR:-/var/tmp/thinksmart-build}")
C=$W/cache
R=$W/chroot
M=$W/mnt
OUT=$W/out
FS=$REPO/image/rootfs
DFS=$REPO/image/desktop-rootfs
FS_GENERIC=$REPO/image/rootfs-generic
KVER=7.1.3-msm8953
P1_START=2048; P1_SECTORS=497664
P2_START=499712
TODAY=$(date +%Y%m%d)
DTB=apq8053-lenovo-cd-18781y.dtb
DMIC_DTB=apq8053-lenovo-cd-18781y-dmic.dtb
CAMERA_DTB=apq8053-lenovo-cd-18781y-camera.dtb
# CAMERA=1: contiguous memory for libcamera's dma-buf heap; the kernel's default 32 MB is too small for full-size
# frames (2560x1600 fails to allocate, 128 MB streams it; driver/s5kc505a/README.md#libcamera)
CAMERA_CMA=cma=128M
# every image: at the end of the template's append line (before $CAMERA_CMA). The kernel passes it into the
# environment of the postmarketOS initramfs, which then skips its 10 s wait for /dev/fb0: fb0 cannot appear there
# (no modules in the initramfs), only later in Debian (docs/boot.md#kernel-command-line)
NO_FB_WAIT=deviceinfo_no_framebuffer=true
LOOP1=
LOOP2=

PACKAGES="systemd systemd-sysv systemd-timesyncd udev kmod dbus
  network-manager wpasupplicant openssh-server nftables avahi-daemon
  alsa-utils alsa-ucm-conf python3 python3-venv python3-pip
  iproute2 iputils-ping iw curl ca-certificates less vim-tiny procps tzdata tzdata-legacy locales e2fsprogs
  fonts-dejavu-core fonts-symbola wlopm dmsetup fbterm qrencode dnsmasq-base sudo"
# AIRPLAY=1: what an AirPlay receiver built on UxPlay needs at run time (the receiver itself comes with the
# application): GStreamer with its base (appsrc, audioconvert), good (v4l2 decoders on venus, capssetter) and libav
# (AAC, ALAC) plugins, libplist and avahi's dns_sd compatibility library. Of the bad plugins it needs only h264parse
# and unixfdsink, but Debian's gstreamer1.0-plugins-bad is one package that pulls ~80 more packages and ~210 MB (GTK,
# onnxruntime, oneDNN, ...): AIRPLAY_BAD_PLUGINS are taken from it into a small local package instead (see below).
# No GStreamer GL, ALSA plugin, encoder or tools.
AIRPLAY_PACKAGES="gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-libav libgstreamer-plugins-bad1.0-0
  libplist-2.0-4 libavahi-compat-libdnssd1"
AIRPLAY_BAD_PLUGINS="libgstvideoparsersbad.so libgstunixfd.so"
# CAMERA=1: libcamera 0.8 from trixie-backports with the simple pipeline handler and its software ISP (ipa_softisp,
# for qcom-camss; debayering on the GPU through EGL, i.e. mesa-freedreno), GStreamer's libcamerasrc and gst-launch-1.0
# (GStreamer core only: 20 packages). trixie's own 0.4 debayers on the CPU and cannot follow the sensor's flips (the
# Bayer order changes with them; driver/s5kc505a/README.md#libcamera). CAMERA_BACKPORTS come from trixie-backports, their
# dependencies from trixie (no Debian Mesa); the image keeps the trixie-backports source with Debian's default
# priority, so apt upgrades these packages there and takes nothing else from it. Not gstreamer1.0-plugins-base
# (videoconvert) or -good: they pull X11 libraries, cairo, PulseAudio, ... (+24 and +93 packages); apt install them on
# the device if an application needs them (driver/s5kc505a/README.md).
CAMERA_BACKPORTS="libcamera0.8 libcamera-ipa gstreamer1.0-libcamera"
CAMERA_PACKAGES="gstreamer1.0-tools"
# CAMERA=1: libcamera allocates its buffers from /dev/dma_heap/*, root only by default: group video, like the media,
# video and sensor nodes. An application that is not root also needs group render (/dev/dri/renderD128) for the GPU
# debayer, e.g. SupplementaryGroups=video render in its unit; the image adds no user to them.
CAMERA_UDEV_RULE=etc/udev/rules.d/70-camera-dma-heap.rules
CAMERA_SOURCES=etc/apt/sources.list.d/debian-backports.sources
# sudo: for the user made in the Wi-Fi setup (as a Raspberry Pi's first user)
# fbterm (164 kB, with fonts-dejavu-core): the status and the login on the screen, turned as the device stands
# (thinksmart-console.service; the kernel's own console cannot be turned)
# qrencode, dnsmasq-base: the Wi-Fi setup (thinksmart-setup, docs/wifi-setup.md): the QR code on the screen, and
# DHCP/DNS of NetworkManager's shared connection for its access point (dnsmasq-base is the program only, no service).
# tzdata-legacy: the old names of the time zones (Asia/Calcutta, Europe/Kiev): Chrome still gives them to the page of
# the Wi-Fi setup, and with an unknown name the clock stays on UTC
# dmsetup: udev rules of device-mapper (55-dm.rules, 60-persistent-storage-dm.rules). With the initramfs of a device
# (3.7.2, fetch-parts.sh) /boot and the root file system are device-mapper devices (kpartx): without the rules, no
# /dev/disk/by-uuid for /boot and emergency mode at boot. That initramfs also needs
# rootfs/etc/udev/rules.d/54-dm-initramfs.rules (docs/boot.md).

# DESKTOP=1: the local touch desktop and its small administration tools. These are installed after mesa-freedreno,
# never in the first package batch, because wayvnc and GTK depend on libgbm/libEGL and apt must see our Mesa's Provides
# instead of pulling Debian's Mesa. rofi is the X11 launcher through XWayland (labwc depends on xwayland). foot-terminfo
# and ncurses-term make top/htop/ssh clients work with the terminal types used on the device.
DESKTOP_PACKAGES="labwc wvkbd foot foot-terminfo ncurses-term htop wayvnc adwaita-icon-theme
  fonts-wqy-microhei libgtk-4-1 wtype grim"
case "$DESKTOP_KEYBOARD" in
    stock) ;;
    touch-ime)
        DESKTOP_PACKAGES="$DESKTOP_PACKAGES libwayland-client0 libpango-1.0-0 libpangocairo-1.0-0
            libcairo2 libxkbcommon0 libglib2.0-0t64" ;;
    *) echo "DESKTOP_KEYBOARD must be stock or touch-ime" >&2; exit 1 ;;
esac
case "$DESKTOP_SHELL" in
    classic) DESKTOP_PACKAGES="$DESKTOP_PACKAGES rofi waybar"; desktop_name=labwc/rofi/waybar ;;
    mobile) DESKTOP_PACKAGES="$DESKTOP_PACKAGES dbus-user-session libgtk4-layer-shell0 libgtk-3-0t64 wlr-randr
        gstreamer1.0-tools gstreamer1.0-gtk4 gstreamer1.0-plugins-base gstreamer1.0-plugins-good
        gstreamer1.0-plugins-bad gstreamer1.0-libav gstreamer1.0-alsa"
        desktop_name=labwc/mobile ;;
    *) echo "DESKTOP_SHELL must be mobile or classic" >&2; exit 1 ;;
esac

step() { echo; echo "=== $(date +%T) $*"; }

mounted() {  # what is mounted in the chroot and on $M, the deepest first. Names, not patterns: a "+" is only a "+"
    local d
    while read -r _ d _; do
        printf -v d %b "$d"             # a space is \040 there
        case "$d" in "$R"|"$R"/*|"$M"|"$M"/*) echo "$d" ;; esac
    done < /proc/mounts | sort -r
}
unmount_all() {  # fails when something stays mounted. One of them is this machine's /dev: never delete or copy it
    local d l
    mounted | while read -r d; do umount -l "$d" 2>/dev/null || true; done
    for l in "$LOOP1" "$LOOP2"; do [ -n "$l" ] && losetup -d "$l" 2>/dev/null || true; done
    LOOP1=; LOOP2=
    d=$(mounted)
    [ -z "$d" ] || { printf 'still mounted, unmount it by hand:\n%s\n' "$d" >&2; return 1; }
}
loop_attach() {  # loop_attach IMG START SIZE [losetup options]: one partition (in sectors) on its own loop device
    # No losetup -P: in a container (LXC, docker) /dev is not devtmpfs, so neither the loop node nor the partition
    # nodes appear by themselves; create the node if missing and attach the partition with an offset instead.
    local img=$1 start=$2 size=$3 dev
    shift 3
    dev=$(losetup -f | awk '{print $1}')
    [ -b "$dev" ] || mknod -m 0660 "$dev" b 7 "${dev#/dev/loop}"
    losetup "$@" -o $((start * 512)) --sizelimit $((size * 512)) "$dev" "$img" && echo "$dev"
}
on_exit() {
    s=$?
    if unmount_all; then m="nothing is left mounted"; else m="see above what is still mounted"; fi
    [ $s = 0 ] || echo "ERROR: build interrupted (code $s); $m" >&2
    exit $s
}
trap on_exit EXIT

# commands inside the chroot (arm64, through qemu-user-static and binfmt_misc on non-arm64 hosts)
in_chroot() {
    chroot "$R" /usr/bin/env -i PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
        HOME=/root LANG=C.UTF-8 DEBIAN_FRONTEND=noninteractive SKIP_CYTHON=1 PIP_DISABLE_PIP_VERSION_CHECK=1 "$@"
}
initrd_version() {  # INITRAMFS_PKG_VERSION of a postmarketOS initramfs (gzip or zstd cpio), empty if unknown
    local magic
    magic=$(od -An -N4 -tx1 "$1" | tr -d ' ')
    case "$magic" in
        1f8b*)    gzip -dc "$1" ;;
        28b52ffd) zstd -dcq "$1" ;;
    esac 2>/dev/null | cpio -i --quiet --to-stdout init 2>/dev/null | sed -n 's/^INITRAMFS_PKG_VERSION="\(.*\)"$/\1/p' | head -n1
}
for_this_kernel() {  # for_this_kernel MODULE...: the kernel of the image refuses a module built for another one
    local f
    for f in "$@"; do
        grep -aq "vermagic=$KVER SMP preempt mod_unload aarch64" "$f" || \
            { echo "$f is not built for $KVER (vermagic)" >&2; exit 1; }
    done
}
install_file() {  # install_file SRC DEST: keeps the executable bit
    mkdir -p "$(dirname "$2")"
    if [ -x "$1" ]; then install -m 0755 "$1" "$2"; else install -m 0644 "$1" "$2"; fi
}

# --- checks --------------------------------------------------------------------------------------------------------
[ "$(id -u)" = 0 ] || { echo "must be run as root" >&2; exit 1; }
MESA_DEB=$(find "$P" -maxdepth 1 -name "mesa-freedreno_*_arm64.deb" | sort -V | tail -n1)
if [ -z "$MESA_DEB" ]; then
    echo "missing $P/mesa-freedreno_*_arm64.deb: build it with image/build-mesa.sh" >&2
    [ -z "$(find "$P" -maxdepth 1 -name "mesa-freedreno-*.tar.gz")" ] || \
        echo "(the mesa-freedreno-*.tar.gz there is the old format, installed in /opt: rebuild)" >&2
    exit 1
fi
case "$WEB" in
    0|"") WEB=0 ;;
    1)  WPE_DEB=$(find "$P" -maxdepth 1 -name "libwpewebkit-2.0-1_*_arm64.deb" | sort -V | tail -n1)
        [ -n "$WPE_DEB" ] || { echo "WEB=1 but no $P/libwpewebkit-2.0-1_*_arm64.deb: build it with image/build-wpe.sh" >&2; exit 1; } ;;
    *)  echo "WEB must be 0 or 1" >&2; exit 1 ;;
esac
case "$AIRPLAY" in
    0|"") AIRPLAY=0 ;;
    1)  ;;
    *)  echo "AIRPLAY must be 0 or 1" >&2; exit 1 ;;
esac
# CAMERA=1: front camera (driver/s5kc505a). Its DTB is the kernel package's one rebuilt with the patch: only the
# exact file pinned in driver/s5kc505a/dtb.sha256 (built by CI) is accepted, because lk2nd boots it.
case "$CAMERA" in
    0|"") CAMERA=0 ;;
    1)  for f in s5kc505a.ko "$CAMERA_DTB"; do
            [ -s "$P/$f" ] || { echo "CAMERA=1 but no $P/$f: see driver/s5kc505a/README.md" >&2; exit 1; }
        done
        for_this_kernel "$P/s5kc505a.ko"
        want=$(awk -v f="$CAMERA_DTB" '$2 == f {print $1}' "$REPO/driver/s5kc505a/dtb.sha256")
        [ "$(sha256sum < "$P/$CAMERA_DTB" | cut -d' ' -f1)" = "$want" ] || \
            { echo "$P/$CAMERA_DTB is not the one in driver/s5kc505a/dtb.sha256: rebuild it (driver/s5kc505a)" >&2; exit 1; }
        PACKAGES="$PACKAGES v4l-utils" ;;
    *)  echo "CAMERA must be 0 or 1" >&2; exit 1 ;;
esac
for f in boot.tar modules-$KVER.tar firmware.tar ucm.tar snd-soc-tas5782m.ko; do
    [ -s "$P/$f" ] || { echo "missing $P/$f (see docs/kernel.md)" >&2; exit 1; }
done
if [ -s "$P/parts-mirror.txt" ] && ! grep -q "^hook: 10-thinksmart-fsck.sh" "$P/parts-mirror.txt"; then
    echo "$P: its initramfs is from an older fetch-parts-mirror.sh and does not repair a damaged disk: run it again" >&2
    exit 1
fi
for f in snd-soc-tas5782m.ko vcnl4000.ko venus-core.ko; do      # the last two are optional
    [ ! -s "$P/$f" ] || for_this_kernel "$P/$f"
done
# the old driver (before 2026-11-03) has no hardware volume: thinksmart-audio would fall back to the softvol
if ! grep -aq 'parm=volume_mode:' "$P/snd-soc-tas5782m.ko" && [ "${ALLOW_OLD_TAS5782M:-}" != 1 ]; then
    echo "$P/snd-soc-tas5782m.ko is the old driver (no volume_mode parameter): rebuild it from driver/tas5782m" >&2
    echo "(see driver/tas5782m/README.md), or set ALLOW_OLD_TAS5782M=1 to use it anyway" >&2
    exit 1
fi
# audio stream modules (optional, driver/q6asm): both rebuilt ones or neither, checked before the long build
Q6ASM=0
if [ -s "$P/q6asm.ko" ] && [ -s "$P/q6asm-dai.ko" ]; then
    for_this_kernel "$P/q6asm.ko" "$P/q6asm-dai.ko"
    for f in q6asm.ko q6asm-dai.ko; do
        ! grep -aq 'intree=Y' "$P/$f" || \
            { echo "$P/$f is the kernel package's module, not the rebuilt one (driver/q6asm)" >&2; exit 1; }
    done
    Q6ASM=1
elif [ -s "$P/q6asm.ko" ] || [ -s "$P/q6asm-dai.ko" ]; then
    echo "only one of $P/q6asm.ko and q6asm-dai.ko: the two are built and installed together (driver/q6asm)" >&2
    exit 1
fi
case "$GENERIC" in
    0|"") GENERIC=0 ;;
    1)
        # an image for any device: nothing of the person who builds it. Refuse the settings that would put a secret
        # or a personal value inside, rather than silently ignoring them.
        for v in WIFI_SSID WIFI_PSK WIFI_MAC SSH_AUTHORIZED_KEYS_FILE ROOT_PASSWORD; do
            [ -z "${!v:-}" ] || { echo "GENERIC=1: $v must be empty (the image is for any device: no secrets inside)" >&2; exit 1; }
        done
        [ -d "$FS_GENERIC" ] || { echo "missing $FS_GENERIC" >&2; exit 1; } ;;
    *)  echo "GENERIC must be 0 or 1" >&2; exit 1 ;;
esac
case "$DESKTOP" in
    0|"") DESKTOP=0 ;;
    1)  if [ "$DESKTOP_SHELL" = mobile ] && [ ! -x "$P/thinksmart-shell" ]; then
            echo "Build thinksmart-shell with desktop/build.sh" >&2; exit 1
        fi
        for f in thinksmart-launcher-watchdog thinksmart-screen thinksmart-settings thinksmart-settings.zh_CN.mo; do
            [ -s "$P/$f" ] || { echo "DESKTOP=1 but no $P/$f: build it with desktop/build.sh" >&2; exit 1; }
        done ;;
    *)  echo "DESKTOP must be 0 or 1" >&2; exit 1 ;;
esac
keyboard_backend_resolve "$DESKTOP" "$DESKTOP_KEYBOARD" >/dev/null || exit 1
if [ "$DESKTOP_KEYBOARD" = touch-ime ]; then
    [ -d "$P/touch-ime" ] || { echo "DESKTOP_KEYBOARD=touch-ime but no $P/touch-ime: build it with desktop/ime/build-parts.sh" >&2; exit 1; }
    bash "$REPO/desktop/ime/verify-engine.sh" "$P/touch-ime"
    kb_version=$(head -n1 "$P/touch-ime/VERSION")
fi
# the four kernel parts as their fetch script left them (not a mix of two fetches, not a half-copied file)
if [ -s "$P/parts.sha256" ]; then
    (cd "$P" && sha256sum -c --quiet parts.sha256) ||
        { echo "$P: the kernel parts do not match parts.sha256 (fetch them again)" >&2; exit 1; }
fi
VENUS_PLAYBACK=${VENUS_PLAYBACK:-0}
case "$VENUS_PLAYBACK" in
    0) ;;
    1) [ "$DESKTOP" = 1 ] && [ "$DESKTOP_SHELL" = mobile ] && [ -s "$P/venus-core.ko" ] &&
       [ -s "$P/venus-dec.ko" ] && [ -s "$P/libgstvideo4linux2.so" ] ||
       { echo "VENUS_PLAYBACK needs mobile desktop, Venus core, decoder and V4L2 plugin" >&2; exit 1; } ;;
    *) echo "VENUS_PLAYBACK must be 0 or 1" >&2; exit 1 ;;
esac
case "$VOICE_AEC" in
    0) VOICE_AEC=0 ;;
    1) VOICE_AEC=1 ;;
    *) echo "VOICE_AEC must be 0 or 1" >&2; exit 1 ;;
esac
case "${SHARED_PLAYBACK:-0}" in
    0) SHARED_PLAYBACK=0 ;;
    1) if [ "$VOICE_AEC" = 1 ]; then
           [ "$Q6ASM" = 1 ] || { echo "VOICE_AEC=1 with SHARED_PLAYBACK=1 needs the rebuilt q6asm pair" >&2; exit 1; }
       else
           [ "$Q6ASM" = 1 ] || { echo "SHARED_PLAYBACK needs rebuilt q6asm with patch 0003" >&2; exit 1; }
       fi ;;
    *) echo "SHARED_PLAYBACK must be 0 or 1" >&2; exit 1 ;;
esac
VOICE_PACKAGES="pipewire pipewire-bin pipewire-alsa wireplumber libpipewire-0.3-modules libspa-0.2-modules
  libwebrtc-audio-processing-1-3 dbus-user-session"
[ "$VOICE_WAKE" = 0 ] || VOICE_PACKAGES="$VOICE_PACKAGES libjson-c5 libstdc++6 libopus0"
[ "$VOICE_TTS" = 0 ] || VOICE_PACKAGES="$VOICE_PACKAGES libjson-c5 libstdc++6 libglib2.0-0t64"
if [ "$VOICE_AEC" = 1 ]; then
    [ "$Q6ASM" = 1 ] || { echo "VOICE_AEC=1 needs the rebuilt q6asm and q6asm-dai pair (driver/q6asm)" >&2; exit 1; }
    for p in 0001 0002 0003 0004 0005 0006; do
        compgen -G "$REPO/driver/q6asm/$p-*.patch" >/dev/null || \
            { echo "VOICE_AEC=1 needs the full q6asm patch series 0001-0006 (missing $p)" >&2; exit 1; }
    done
    grep -aq 'parm=volume_mode:' "$P/snd-soc-tas5782m.ko" || \
        { echo "VOICE_AEC=1 needs the TAS5782M driver with hardware volume (volume_mode); ALLOW_OLD_TAS5782M is not accepted" >&2; exit 1; }
    for f in thinksmart-audio-control thinksmart-audioctl thinksmart-speaker-prewarm; do
        [ -x "$P/$f" ] || { echo "VOICE_AEC=1 needs $P/$f (build it with voice/Makefile)" >&2; exit 1; }
        [ "$(od -An -tx1 -N4 "$P/$f" | tr -d ' \n')" = 7f454c46 ] || { echo "$P/$f is not an ELF file" >&2; exit 1; }
        [ "$(od -An -tx1 -N2 -j18 "$P/$f" | tr -d ' \n')" = b700 ] || { echo "$P/$f is not an aarch64 ELF (build it for arm64)" >&2; exit 1; }
    done
fi
# digital microphone codec and its DTB (optional, driver/msm8916-wcd-digital): both or neither. The codec module
# without the DTB keeps the default 3.2 MHz; the DTB without the codec module is ignored.
DMIC=0
if [ -s "$P/snd-soc-msm8916-digital.ko" ] && [ -s "$P/$DMIC_DTB" ]; then
    grep -aq "vermagic=$KVER SMP preempt mod_unload aarch64" "$P/snd-soc-msm8916-digital.ko" || \
        { echo "$P/snd-soc-msm8916-digital.ko is not built for $KVER (vermagic)" >&2; exit 1; }
    ! grep -aq 'intree=Y' "$P/snd-soc-msm8916-digital.ko" || \
        { echo "$P/snd-soc-msm8916-digital.ko is the kernel package's module, not the rebuilt one" >&2; exit 1; }
    grep -aq 'qcom,dmic-sample-rate' "$P/snd-soc-msm8916-digital.ko" || \
        { echo "$P/snd-soc-msm8916-digital.ko does not have the DMIC clock patch" >&2; exit 1; }
    want=$(awk -v f="$DMIC_DTB" '$2 == f {print $1}' "$REPO/driver/msm8916-wcd-digital/dtb.sha256")
    [ "$(sha256sum < "$P/$DMIC_DTB" | cut -d' ' -f1)" = "$want" ] || \
        { echo "$P/$DMIC_DTB is not the one in driver/msm8916-wcd-digital/dtb.sha256: rebuild it" >&2; exit 1; }
    grep -aq 'qcom,dmic-sample-rate' "$P/$DMIC_DTB" || \
        { echo "$P/$DMIC_DTB has no qcom,dmic-sample-rate property" >&2; exit 1; }
    DMIC=1
elif [ -s "$P/snd-soc-msm8916-digital.ko" ] || [ -s "$P/$DMIC_DTB" ]; then
    echo "only one of $P/snd-soc-msm8916-digital.ko and $P/$DMIC_DTB: the DMIC clock fix is installed together" >&2
    exit 1
fi
if [ "$VOICE_AEC" = 1 ] && [ "$DMIC" != 1 ]; then
    echo "VOICE_AEC=1 needs snd-soc-msm8916-digital.ko and $DMIC_DTB (driver/msm8916-wcd-digital)" >&2
    exit 1
fi
# Personal preseeding is optional. Empty Wi-Fi settings build a clean image that is configured later; when an SSID
# is given, a WPA/WPA2 passphrase is required rather than silently writing an open-network profile.
if [ -n "$WIFI_SSID$WIFI_PSK" ] && { [ -z "$WIFI_SSID" ] || [ -z "$WIFI_PSK" ]; }; then
    echo "WIFI_SSID and WIFI_PSK must either both be empty (clean image) or both be set" >&2
    exit 1
fi
if [ -n "$SSH_AUTHORIZED_KEYS_FILE" ] && [ ! -s "$SSH_AUTHORIZED_KEYS_FILE" ]; then
    echo "SSH_AUTHORIZED_KEYS_FILE ($SSH_AUTHORIZED_KEYS_FILE) missing or empty" >&2
    exit 1
fi
# GENERIC=1 is exempt: its management entry is the first-boot Wi-Fi setup (thinksmart-setup), which is also why
# it cannot hold preseeded keys or a password.
if [ "$DESKTOP" = 0 ] && [ "$GENERIC" != 1 ] && [ "$ALLOW_UNMANAGED" != 1 ] && [ -z "$SSH_AUTHORIZED_KEYS_FILE$ROOT_PASSWORD$CUSTOMIZE" ]; then
    echo "DESKTOP=0 has no management entry: set SSH_AUTHORIZED_KEYS_FILE, ROOT_PASSWORD, CUSTOMIZE, or explicitly set ALLOW_UNMANAGED=1" >&2
    exit 1
fi
if [ -n "$CUSTOMIZE" ]; then
    CUSTOMIZE=$(cd "$(dirname "$CUSTOMIZE")" && pwd)/$(basename "$CUSTOMIZE")
    [ -r "$CUSTOMIZE" ] || { echo "CUSTOMIZE script $CUSTOMIZE not found" >&2; exit 1; }
fi
if [ "$VOICE_WAKE" = 1 ]; then
    bash "$REPO/image/wake-image.sh" preflight "$P" "$WAKE_MODEL_VERSION" || exit 1
fi
if [ "$VOICE_TTS" = 1 ]; then
    bash "$REPO/image/tts-image.sh" preflight "$P" "$TTS_MODEL_VERSION" || exit 1
fi
mkdir -p "$C/apt/partial" "$OUT"

step "host packages"
missing=
# systemd, udev, dmsetup and nftables: for verify.sh (systemctl --root, udevadm verify/test, the test device-mapper,
# nft -c), which runs at the end; git: the commit in /etc/thinksmart-version
# zstd and cpio: the version of the initramfs in /etc/thinksmart-version
# debian-archive-keyring and gpgv: the signature of what debootstrap downloads (Ubuntu's debootstrap only suggests the
# keyring, and without one it goes on with a warning)
for p in debootstrap debian-archive-keyring gpgv qemu-user-static binfmt-support pigz python3 fdisk e2fsprogs \
         systemd udev dmsetup nftables git zstd cpio; do
    dpkg-query -W -f='${Status}' $p 2>/dev/null | grep -q 'install ok installed' || missing="$missing $p"
done
if [ -n "$missing" ]; then
    apt-get update -q
    DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends $missing
fi
if [ "$(uname -m)" != aarch64 ]; then
    if [ ! -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
        systemctl restart systemd-binfmt 2>/dev/null || update-binfmts --enable qemu-aarch64
    fi
    grep -q '^flags:.*F' /proc/sys/fs/binfmt_misc/qemu-aarch64 || { echo "binfmt qemu-aarch64 without the F flag" >&2; exit 1; }
fi

# --- identities kept between builds (the device keeps its ssh host keys after a reflash) ---------------------------
if [ "$GENERIC" = 1 ]; then
    # nothing from the cache: the file system UUIDs are new for every generic build (and the same on every device
    # written with it: harmless, each device has one such disk; changing them on the device would mean rewriting
    # extlinux.conf, fstab and both file systems at once). No machine-id or host keys at all (first boot).
    BOOT_UUID=$(cat /proc/sys/kernel/random/uuid); ROOT_UUID=$(cat /proc/sys/kernel/random/uuid)
else
    [ -s "$C/uuid-boot" ] || cat /proc/sys/kernel/random/uuid > "$C/uuid-boot"
    [ -s "$C/uuid-root" ] || cat /proc/sys/kernel/random/uuid > "$C/uuid-root"
    [ -s "$C/machine-id" ] || tr -d '-' < /proc/sys/kernel/random/uuid > "$C/machine-id"
    BOOT_UUID=$(cat "$C/uuid-boot"); ROOT_UUID=$(cat "$C/uuid-root")
fi

# --- debootstrap ----------------------------------------------------------------------------------------------------
step "new chroot (debootstrap trixie arm64 minbase)"
unmount_all
rm -rf --one-file-system "$R"
debootstrap --force-check-gpg --arch=arm64 --variant=minbase --cache-dir="$C/apt" trixie "$R" "$DEBIAN_MIRROR" || {
    echo "debootstrap failed, see above. If it says \"Release signed by unknown key\", the Debian keys on this" >&2
    echo "machine are older than trixie (Ubuntu 22.04): download this package, install it with dpkg -i and run" >&2
    echo "build.sh again:" >&2
    echo "https://deb.debian.org/debian/pool/main/d/debian-archive-keyring/debian-archive-keyring_2025.1_all.deb" >&2
    exit 1; }

mount -t proc proc "$R/proc"
mount -t sysfs sys "$R/sys"
mount --bind /dev "$R/dev"
mount --bind /dev/pts "$R/dev/pts"
mount -t tmpfs tmpfs "$R/run"
mount -t tmpfs tmpfs "$R/tmp"
rm -f "$R/etc/resolv.conf"; cp -L /etc/resolv.conf "$R/etc/resolv.conf"
printf '#!/bin/sh\nexit 101\n' > "$R/usr/sbin/policy-rc.d"; chmod 755 "$R/usr/sbin/policy-rc.d"

step "Debian packages"
install -m 0644 "$FS/etc/apt/sources.list.d/debian.sources" "$R/etc/apt/sources.list.d/debian.sources"
rm -f "$R/etc/apt/sources.list"
install -m 0644 "$FS/etc/apt/apt.conf.d/90thinksmart" "$R/etc/apt/apt.conf.d/90thinksmart"
mount --bind "$C/apt" "$R/var/cache/apt/archives"
# Error-Mode=any: without it a list that cannot be downloaded (the security updates, for one) is only a warning, and
# the image comes out without what is in it
in_chroot apt-get update -q -o APT::Update::Error-Mode=any
in_chroot apt-get install -y -q --no-install-recommends $PACKAGES
# GPU: reduced Mesa (freedreno, EGL/GBM/GLES through libglvnd, no LLVM), see image/build-mesa.sh. It provides
# libgbm1 and libegl-mesa0, so neither this nor anything installed later pulls Debian's Mesa and LLVM.
cp "$MESA_DEB" "$R/tmp/"
in_chroot apt-get install -y -q --no-install-recommends "/tmp/$(basename "$MESA_DEB")"
if [ "$DESKTOP" = 1 ]; then
    # after mesa-freedreno: wayvnc/GTK must resolve libgbm/libEGL through it, never through Debian's Mesa
    step "touch desktop ($desktop_name, terminal and tools)"
    # shellcheck disable=SC2086
    in_chroot apt-get install -y -q --no-install-recommends $DESKTOP_PACKAGES
fi
if [ "$VOICE_AEC" = 1 ]; then
    step "voice enhancement (PipeWire, WirePlumber, WebRTC APM)"
    # shellcheck disable=SC2086
    in_chroot apt-get install -y -q --no-install-recommends --no-remove $VOICE_PACKAGES
fi
if [ "$WEB" = 1 ]; then
    # web layer: WPE WebKit and what apt pulls with it (bubblewrap and xdg-dbus-proxy for its sandbox, GStreamer,
    # ICU, libsoup, glib-networking, libglvnd's libgl1 for GStreamer's GL library); nothing when WEB=0
    step "web layer: $(basename "$WPE_DEB")"
    cp "$WPE_DEB" "$R/tmp/"
    in_chroot apt-get install -y -q --no-install-recommends "/tmp/$(basename "$WPE_DEB")"
fi
if [ "$AIRPLAY" = 1 ]; then
    step "AirPlay runtime (GStreamer for UxPlay)"
    # shellcheck disable=SC2086
    in_chroot apt-get install -y -q --no-install-recommends $AIRPLAY_PACKAGES
fi
# Mobile already has the full package, which conflicts with the AirPlay subset.
if [ "$AIRPLAY" = 1 ] && ! { [ "$DESKTOP" = 1 ] && [ "$DESKTOP_SHELL" = mobile ]; }; then
    # gstreamer1.0-plugins-bad-airplay: AIRPLAY_BAD_PLUGINS, unchanged, out of Debian's gstreamer1.0-plugins-bad of the
    # same version as the installed libgstreamer-plugins-bad1.0-0. It conflicts with the full package, so
    # `apt install gstreamer1.0-plugins-bad` on the device replaces it. The parsing code itself is in
    # libgstreamer-plugins-bad1.0-0 (libgstcodecparsers), which apt keeps upgrading; a rebuild refreshes the plugins.
    badver=$(in_chroot dpkg-query -W -f='${Version}' libgstreamer-plugins-bad1.0-0)
    upver=${badver%%-*}
    in_chroot sh -c "cd /tmp && apt-get download -q gstreamer1.0-plugins-bad=$badver"
    BP=$R/tmp/pkg; GD=usr/lib/aarch64-linux-gnu/gstreamer-1.0; DOC=usr/share/doc/gstreamer1.0-plugins-bad-airplay
    rm -rf "$R/tmp/bad" "$BP"; mkdir -p "$BP/DEBIAN" "$BP/$GD" "$BP/$DOC"
    dpkg-deb -x "$R"/tmp/gstreamer1.0-plugins-bad_*_arm64.deb "$R/tmp/bad"
    for f in $AIRPLAY_BAD_PLUGINS; do install -m 0644 "$R/tmp/bad/$GD/$f" "$BP/$GD/"; done
    install -m 0644 "$R/tmp/bad/usr/share/doc/gstreamer1.0-plugins-bad/copyright" "$BP/$DOC/"
    {
        echo "Package: gstreamer1.0-plugins-bad-airplay"
        echo "Version: $badver+thinksmart1"
        echo "Architecture: arm64"
        echo "Maintainer: thinksmart-view-debian image/build.sh <root@localhost>"
        echo "Depends: libgstreamer-plugins-bad1.0-0 (>= $upver), libgstreamer-plugins-bad1.0-0 (<< ${upver%.*}.99), libgstreamer1.0-0, libgstreamer-plugins-base1.0-0, libglib2.0-0t64"
        echo "Conflicts: gstreamer1.0-plugins-bad"
        echo "Replaces: gstreamer1.0-plugins-bad"
        echo "Section: libs"
        echo "Priority: optional"
        echo "Description: h264parse and unixfdsink from gstreamer1.0-plugins-bad $badver"
        echo " $AIRPLAY_BAD_PLUGINS, unchanged, from Debian's gstreamer1.0-plugins-bad,"
        echo " without its other plugins and their dependencies. Built by image/build.sh of"
        echo " thinksmart-view-debian for the AirPlay runtime (AIRPLAY=1)."
    } > "$BP/DEBIAN/control"
    in_chroot dpkg-deb --root-owner-group -b /tmp/pkg /tmp/gstreamer1.0-plugins-bad-airplay.deb
    in_chroot apt-get install -y -q --no-install-recommends /tmp/gstreamer1.0-plugins-bad-airplay.deb
    # kept next to the image, for devices that get the AirPlay runtime without reflashing (image/README.md)
    rm -f "$OUT"/gstreamer1.0-plugins-bad-airplay_*_arm64.deb
    cp "$R/tmp/gstreamer1.0-plugins-bad-airplay.deb" "$OUT/gstreamer1.0-plugins-bad-airplay_${badver}+thinksmart1_arm64.deb"
    rm -rf "$R/tmp/bad" "$BP" "$R"/tmp/gstreamer1.0-plugins-bad*.deb
fi
if [ "$CAMERA" = 1 ]; then
    # after mesa-freedreno, like the web layer and the AirPlay runtime: it stands in for Debian's Mesa
    step "camera userspace (libcamera 0.8 from trixie-backports, libcamerasrc)"
    cat > "$R/$CAMERA_SOURCES" <<'EOF'
# CAMERA=1 (image/build.sh): libcamera 0.8 and libcamerasrc. Debian's default priority for backports (100): apt
# upgrades what was installed from here and installs nothing else from here unless asked (pkg/trixie-backports).
Types: deb
URIs: http://deb.debian.org/debian
Suites: trixie-backports
Components: main
Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg
EOF
    in_chroot apt-get update -q -o APT::Update::Error-Mode=any
    # shellcheck disable=SC2046,SC2086
    in_chroot apt-get install -y -q --no-install-recommends $(for p in $CAMERA_BACKPORTS; do echo "$p/trixie-backports"; done) \
        $CAMERA_PACKAGES
fi
rm -f "$R"/tmp/*.deb
in_chroot apt-get -y -q dist-upgrade
umount "$R/var/cache/apt/archives"

# --- configuration files -------------------------------------------------------------------------------------------
step "configuration"
install_template() (
    set -o pipefail
    cd "$1" || exit 1
    find . -name __pycache__ -prune -o -type f ! -name '*.in' ! -name '*.pyc' ! -name '*.pyo' -print0 |
        while IFS= read -r -d '' f; do install_file "$f" "$R/${f#./}"; done
)
install_template "$FS"
if [ "$VOICE_AEC" = 1 ]; then
    install_template "$REPO/image/voice-rootfs"
    install -m 0755 "$P/thinksmart-audio-control" "$R/usr/local/bin/thinksmart-audio-control"
    install -m 0755 "$P/thinksmart-audioctl" "$R/usr/local/bin/thinksmart-audioctl"
    install -m 0755 "$P/thinksmart-speaker-prewarm" "$R/usr/local/bin/thinksmart-speaker-prewarm"
    mkdir -p "$R/var/lib/systemd/linger" "$R/etc/systemd/user/default.target.wants" \
        "$R/etc/systemd/user/sockets.target.wants" "$R/etc/systemd/user/pipewire.service.wants"
    : > "$R/var/lib/systemd/linger/root"
    ln -sf ../../../../usr/lib/systemd/user/pipewire.service "$R/etc/systemd/user/default.target.wants/pipewire.service"
    ln -sf ../../../../usr/lib/systemd/user/pipewire.socket "$R/etc/systemd/user/sockets.target.wants/pipewire.socket"
    ln -sf ../../../../usr/lib/systemd/user/wireplumber.service "$R/etc/systemd/user/pipewire.service.wants/wireplumber.service"
    ln -sf ../thinksmart-audio-control.service \
        "$R/etc/systemd/user/default.target.wants/thinksmart-audio-control.service"
    ln -sf ../thinksmart-speaker-prewarm.service \
        "$R/etc/systemd/user/default.target.wants/thinksmart-speaker-prewarm.service"
    ln -sf ../../../../usr/lib/systemd/user/dbus.socket "$R/etc/systemd/user/sockets.target.wants/dbus.socket"
    grep -q '^VOICE_AEC=1$' "$R/etc/default/thinksmart-audio" ||
        printf '\n# VOICE_AEC=1 (image/build.sh): PipeWire owns playback; thinksmart-audio skips softvol\nVOICE_AEC=1\n' \
            >> "$R/etc/default/thinksmart-audio"
fi
if [ "$VOICE_WAKE" = 1 ]; then
    install_template "$REPO/image/wake-rootfs"
    bash "$REPO/image/wake-image.sh" install "$P" "$WAKE_MODEL_VERSION" "$R" || exit 1
    in_chroot ldconfig
    got=$(in_chroot /usr/local/bin/thinksmart-wakeword --verify-package \
        "/usr/local/share/thinksmart/wakeword/$WAKE_MODEL_VERSION")
    [ "$got" = "$WAKE_MODEL_VERSION" ] ||
        { echo "verify-package reported '$got' instead of $WAKE_MODEL_VERSION" >&2; exit 1; }
    ln -sfn "$WAKE_MODEL_VERSION" "$R/usr/local/share/thinksmart/wakeword/current"
    ln -sf ../thinksmart-wakeword.service "$R/etc/systemd/user/default.target.wants/thinksmart-wakeword.service"
    install -d -m 0700 "$R/var/lib/thinksmart/wakeword"
    in_chroot /usr/local/bin/thinksmart-wakeword --print-defaults > "$R/var/lib/thinksmart/wakeword/wakeword.json"
    chmod 0600 "$R/var/lib/thinksmart/wakeword/wakeword.json"
fi
if [ "$VOICE_TTS" = 1 ]; then
    install_template "$REPO/image/tts-rootfs"
    bash "$REPO/image/tts-image.sh" install "$P" "$TTS_MODEL_VERSION" "$R" || exit 1
    ln -sfn "$TTS_MODEL_VERSION" "$R/usr/local/share/thinksmart/tts/current"
    ln -sf ../thinksmart-ttsd.service "$R/etc/systemd/user/default.target.wants/thinksmart-ttsd.service"
    install -d -m 0700 "$R/var/lib/thinksmart/tts"
fi
if [ "$SHARED_PLAYBACK" = 1 ] && [ "$VOICE_AEC" = 0 ]; then
    bash "$REPO/image/shared-playback.sh" > "$R/etc/asound.conf"
fi
if [ "$DESKTOP" = 1 ]; then
    install_template "$DFS"
    if [ "$DESKTOP_SHELL" = mobile ]; then
        install_template "$REPO/image/mobile-rootfs"
        install -m 0755 "$P/thinksmart-shell" "$R/usr/local/bin/thinksmart-shell"
        # Share the PAM user bus with the shell, Home and notification clients.
        sed -i 's|^ExecStart=/usr/bin/dbus-run-session -- /usr/bin/labwc$|ExecStart=/usr/bin/labwc|' "$R/etc/systemd/system/thinksmart-labwc.service"
    fi
fi
[ "$GENERIC" = 0 ] || install_template "$FS_GENERIC"
sed -e "s/@BOOT_UUID@/$BOOT_UUID/; s/@ROOT_UUID@/$ROOT_UUID/" "$FS/etc/fstab.in" > "$R/etc/fstab"
sed -e "s|@LAN_V4@|{ $LAN_V4 }|; s|@LAN_V6@|{ $LAN_V6 }|; s|@LAN_TCP_PORTS@|{ $(echo "$LAN_TCP_PORTS" | sed 's/[ ,]\{1,\}/, /g') }|g" "$FS/etc/nftables.conf.in" > "$R/etc/nftables.conf"
chmod 0755 "$R/etc/nftables.conf"
mkdir -p "$R/etc/nftables.d"
# no automatic mounts from the GPT of the disk (systemd-gpt-auto-generator): the disk is Android's, with dozens of
# partitions; a "home"/"srv" type GUID would end up in local-fs.target.requires (emergency mode if it fails)
mkdir -p "$R/etc/systemd/system-generators"
ln -sf /dev/null "$R/etc/systemd/system-generators/systemd-gpt-auto-generator"
[ -e "$R/usr/share/zoneinfo/$TIMEZONE" ] || { echo "unknown TIMEZONE $TIMEZONE" >&2; exit 1; }
case "$LOCALE" in
    ""|*[!A-Za-z0-9_.@-]*) echo "invalid LOCALE $LOCALE" >&2; exit 1 ;;
esac
printf 'LANG=%s\n' "$LOCALE" > "$R/etc/default/locale"
LOCALES_TO_GEN=""
if [ "$LOCALE" != C.UTF-8 ]; then
    LOCALES_TO_GEN="$LOCALE"
fi
if [ "$DESKTOP" = 1 ]; then
    LOCALES_TO_GEN="$LOCALES_TO_GEN en_US.UTF-8 zh_CN.UTF-8"
fi
if [ -n "$LOCALES_TO_GEN" ]; then
    for loc in $LOCALES_TO_GEN; do
        grep -qxF "$loc UTF-8" "$R/usr/share/i18n/SUPPORTED" || { echo "unknown UTF-8 LOCALE $loc" >&2; exit 1; }
        grep -qxF "$loc UTF-8" "$R/etc/locale.gen" || echo "$loc UTF-8" >> "$R/etc/locale.gen"
    done
    in_chroot locale-gen >/dev/null
fi
ln -sf "/usr/share/zoneinfo/$TIMEZONE" "$R/etc/localtime"
echo "$TIMEZONE" > "$R/etc/timezone"
if [ -n "$DEVICE_HOSTNAME" ]; then
    echo "$DEVICE_HOSTNAME" > "$R/etc/hostname"
    printf '127.0.0.1\tlocalhost\n127.0.1.1\t%s\n::1\t\tlocalhost ip6-localhost ip6-loopback\nff02::1\t\tip6-allnodes\nff02::2\t\tip6-allrouters\n' \
        "$DEVICE_HOSTNAME" > "$R/etc/hosts"
else
    # GENERIC=1 without a name: thinksmart-hostname.service names the device at the first boot and adds 127.0.1.1
    rm -f "$R/etc/hostname"
    printf '127.0.0.1\tlocalhost\n::1\t\tlocalhost ip6-localhost ip6-loopback\nff02::1\t\tip6-allnodes\nff02::2\t\tip6-allrouters\n' > "$R/etc/hosts"
fi
[ -z "$WIFI_COUNTRY" ] || printf '# Wi-Fi regulatory domain (without it cfg80211 uses the restrictive "world" domain)\noptions cfg80211 ieee80211_regdom=%s\n' \
    "$WIFI_COUNTRY" > "$R/etc/modprobe.d/wifi-country.conf"
if [ "$GENERIC" = 1 ]; then
    # empty: systemd makes this device's machine-id at the first boot (machine-id(5)). Not "uninitialized": systemd
    # would then apply the unit presets too, and Debian's switch on units this image leaves off (systemd-networkd next
    # to NetworkManager, the wait-online units, ssh.socket). systemd-firstboot, which asks for a locale, keymap and root
    # password on the console, is masked all the same: there is no keyboard to answer it.
    : > "$R/etc/machine-id"; chmod 0444 "$R/etc/machine-id"
    in_chroot systemctl mask systemd-firstboot.service
    # anything else made once per machine at install time must not be shared by every device
    rm -f "$R/var/lib/systemd/random-seed" "$R/var/lib/systemd/credential.secret" "$R/var/lib/NetworkManager/secret_key"
else
    install -m 0444 "$C/machine-id" "$R/etc/machine-id"
fi
mkdir -p "$R/var/lib/dbus"; ln -sf /etc/machine-id "$R/var/lib/dbus/machine-id"

# root: ssh with key only; password for the console, or locked
if [ -n "$ROOT_PASSWORD" ]; then
    printf 'root:%s\n' "$ROOT_PASSWORD" | in_chroot chpasswd
else
    in_chroot passwd -l root >/dev/null
fi
install -d -m 0700 "$R/root/.ssh"
# GENERIC=1: no key. sshd runs but accepts only keys (sshd_config.d/thinksmart.conf) and root is locked, so nobody
# can log in until the Wi-Fi setup (thinksmart-setup, which asks for one) puts a key in /root/.ssh/authorized_keys.
# Otherwise the key file is optional preseeding: without it the device is configured later (Wi-Fi setup page or the
# USB setup server).
if [ "$GENERIC" = 1 ] || [ -z "$SSH_AUTHORIZED_KEYS_FILE" ]; then
    rm -f "$R/root/.ssh/authorized_keys"
else
    install -m 0600 "$SSH_AUTHORIZED_KEYS_FILE" "$R/root/.ssh/authorized_keys"
fi
# /var/lib/thinksmart/volume: speaker volume restored at boot by thinksmart-audio (applications may write it)
mkdir -p "$R/var/lib/thinksmart"

# ssh host keys: the same at every build; GENERIC=1: none, made on the device (thinksmart-ssh-keygen.service)
if [ "$GENERIC" = 1 ]; then
    rm -f "$R"/etc/ssh/ssh_host_*
elif ls "$C"/ssh/ssh_host_*_key >/dev/null 2>&1; then
    rm -f "$R"/etc/ssh/ssh_host_*
    cp -p "$C"/ssh/ssh_host_* "$R/etc/ssh/"
else
    mkdir -p "$C/ssh"; chmod 700 "$C/ssh"
    cp -p "$R"/etc/ssh/ssh_host_* "$C/ssh/"
fi

# Wi-Fi: optional personal NetworkManager profile (written from the environment, never on a command line or in a
# log). GENERIC=1: none; without a Wi-Fi profile the setup service (thinksmart-setup, docs/wifi-setup.md) opens a
# setup access point
if [ "$GENERIC" = 0 ] && [ -n "$WIFI_SSID" ]; then
WIFI_SSID=$WIFI_SSID WIFI_PSK=$WIFI_PSK WIFI_MAC=$WIFI_MAC python3 - "$R/etc/NetworkManager/system-connections/wifi.nmconnection" <<'PY'
import os, sys, uuid

def keyfile(s):
    # keyfile format (GKeyFile): \ doubled, leading space as \s
    s = s.replace("\\", "\\\\")
    return "\\s" + s[1:] if s.startswith(" ") else s

mac = os.environ.get("WIFI_MAC", "").strip()
text = f"""[connection]
id=wifi
uuid={uuid.uuid4()}
type=wifi
autoconnect=true
autoconnect-priority=100
autoconnect-retries=0

[wifi]
mode=infrastructure
ssid={keyfile(os.environ["WIFI_SSID"])}
{"cloned-mac-address=" + mac if mac else ""}

[wifi-security]
key-mgmt=wpa-psk
psk={keyfile(os.environ["WIFI_PSK"])}

[ipv4]
method=auto

[ipv6]
method=auto
addr-gen-mode=default
"""
os.makedirs(os.path.dirname(sys.argv[1]), exist_ok=True)
fd = os.open(sys.argv[1], os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
os.write(fd, text.encode())
os.close(fd)
os.chmod(sys.argv[1], 0o600)
PY
else
    rm -f "$R/etc/NetworkManager/system-connections/wifi.nmconnection"
fi

# --- kernel, modules, firmware, UCM ---------------------------------------------------------------------------------
step "kernel $KVER, modules, firmware, UCM"
rm -rf "${R:?}/boot"; mkdir -p "$R/boot/extlinux"
tar -xf "$P/boot.tar" -C "$R/boot" --no-same-owner
sed -e "s/@BOOT_UUID@/$BOOT_UUID/; s/@ROOT_UUID@/$ROOT_UUID/" "$FS/boot/extlinux/extlinux.conf.in" > "$R/boot/extlinux/extlinux.conf"
for f in vmlinuz initramfs apq8053-lenovo-cd-18781y.dtb dtbs/qcom/apq8053-lenovo-cd-18781y.dtb; do
    [ -s "$R/boot/$f" ] || { echo "missing /boot/$f in boot.tar" >&2; exit 1; }
done
[ "$(grep -c "^[[:space:]]*append .* $NO_FB_WAIT\$" "$R/boot/extlinux/extlinux.conf")" = 1 ] || \
    { echo "extlinux.conf: the append line does not end with $NO_FB_WAIT (template changed?)" >&2; exit 1; }
if [ "$CAMERA" = 1 ]; then
    # the camera DTB is built from boot.tar's unpatched DTB source (plus the DMIC and camera patches): refuse a
    # boot.tar whose DTB is not that source, before the baseline DTB is replaced below
    want=$(awk -v f="$DTB" '$2 == f {print $1}' "$REPO/driver/s5kc505a/dtb.sha256")
    [ "$(sha256sum < "$R/boot/$DTB" | cut -d' ' -f1)" = "$want" ] || \
        { echo "/boot/$DTB of boot.tar is not the one the camera DTB was made from (driver/s5kc505a/dtb.sha256)" >&2; exit 1; }
fi
# DMIC clock fix (optional): replace both copies of the baseline DTB. fdtdir keeps working, and a camera rollback
# through extlinux.conf.nocamera keeps the microphone clock fix too.
if [ "$DMIC" = 1 ]; then
    install -m 0644 "$P/$DMIC_DTB" "$R/boot/$DTB"
    install -m 0644 "$P/$DMIC_DTB" "$R/boot/dtbs/qcom/$DTB"
fi
if [ "$CAMERA" = 1 ]; then
    # next to the baseline DTB, which stays as it is; lk2nd loads the file named by `fdt` (fdtdir would win over it)
    install -m 0644 "$P/$CAMERA_DTB" "$R/boot/$CAMERA_DTB"
    # extlinux.conf.nocamera: the file as a CAMERA=0 image has it (fdtdir, no cma=), to go back to the old DTB
    cp -p "$R/boot/extlinux/extlinux.conf" "$R/boot/extlinux/extlinux.conf.nocamera"
    sed -i -e "s|^\([[:space:]]*\)fdtdir /\$|\1fdt /$CAMERA_DTB|" \
        -e "s|^\([[:space:]]*append .*\)\$|\1 $CAMERA_CMA|" "$R/boot/extlinux/extlinux.conf"
    if ! grep -q "^[[:space:]]*fdt /$CAMERA_DTB\$" "$R/boot/extlinux/extlinux.conf" || \
       grep -q '^[[:space:]]*fdtdir' "$R/boot/extlinux/extlinux.conf"; then
        echo "extlinux.conf: could not replace fdtdir with fdt" >&2; exit 1
    fi
    [ "$(grep -c "^[[:space:]]*append .* $NO_FB_WAIT $CAMERA_CMA\$" "$R/boot/extlinux/extlinux.conf")" = 1 ] || \
        { echo "extlinux.conf: could not add $CAMERA_CMA to the append line" >&2; exit 1; }
fi
rm -rf "$R/usr/lib/modules/$KVER"; mkdir -p "$R/usr/lib/modules"
tar -xf "$P/modules-$KVER.tar" -C "$R/usr/lib/modules" --no-same-owner
mkdir -p "$R/usr/lib/modules/$KVER/extra"
# only the production module: the -dbg one has the same aliases and would be loaded instead
rm -f "$R/usr/lib/modules/$KVER"/extra/*dbg*
install -m 0644 "$P/snd-soc-tas5782m.ko" "$R/usr/lib/modules/$KVER/extra/snd-soc-tas5782m.ko"
# light sensor (optional, driver/vcnl4000): without it thinksmart-light.service only logs that it is missing
if [ -s "$P/vcnl4000.ko" ]; then
    install -m 0644 "$P/vcnl4000.ko" "$R/usr/lib/modules/$KVER/extra/vcnl4000.ko"
else
    echo "NOTE: no $P/vcnl4000.ko: image without the light sensor (see driver/vcnl4000/README.md)"
fi
# video decoder (optional, driver/venus): the venus-core of the kernel package fails to start (-5) with our firmware
if [ -s "$P/venus-core.ko" ]; then
    install -m 0644 "$P/venus-core.ko" "$R/usr/lib/modules/$KVER/kernel/drivers/media/platform/qcom/venus/venus-core.ko"
else
    echo "NOTE: no $P/venus-core.ko: image without the hardware video decoder (see driver/venus/README.md)"
    [ "$AIRPLAY" = 0 ] || echo "NOTE: AIRPLAY=1 without venus-core.ko: screen mirroring has no hardware H.264 decoder"
fi
# audio stream modules (optional, driver/q6asm, checked above): playback restarts after a drop or an underrun
if [ "$Q6ASM" = 1 ]; then
    for f in q6asm.ko q6asm-dai.ko; do
        install -m 0644 "$P/$f" "$R/usr/lib/modules/$KVER/kernel/sound/soc/qcom/qdsp6/$f"
    done
else
    echo "NOTE: no $P/q6asm.ko and q6asm-dai.ko: image with the kernel package's q6asm (see driver/q6asm/README.md)"
fi
# digital microphone codec (optional, driver/msm8916-wcd-digital, checked above): configurable DMIC clock
if [ "$DMIC" = 1 ]; then
    install -m 0644 "$P/snd-soc-msm8916-digital.ko" \
        "$R/usr/lib/modules/$KVER/kernel/sound/soc/codecs/snd-soc-msm8916-digital.ko"
else
    echo "NOTE: no $P/snd-soc-msm8916-digital.ko and $DMIC_DTB: image with the kernel package's DMIC clock"
fi
# front camera (CAMERA=1, driver/s5kc505a): udev loads it, i2c-qcom-cci and qcom-camss from the camera DTB
if [ "$CAMERA" = 1 ]; then
    install -m 0644 "$P/s5kc505a.ko" "$R/usr/lib/modules/$KVER/extra/s5kc505a.ko"
    printf '%s\n' "# CAMERA=1 (image/build.sh): libcamera's dma-buf heaps for group video, like /dev/media* and /dev/video*" \
        'SUBSYSTEM=="dma_heap", GROUP="video", MODE="0660"' > "$R/$CAMERA_UDEV_RULE"
fi
if [ "$VENUS_PLAYBACK" = 1 ]; then
    bash "$REPO/driver/venus/install-playback.sh" "$R" "$P"
fi
in_chroot ldconfig
in_chroot depmod -a "$KVER"
# BMA253 accelerometer (screen rotation): normally udev loads it from the device tree alias
if ! grep -q '^alias of:N\*T\*Cbosch,bma253 bmc150_accel_i2c$' "$R/usr/lib/modules/$KVER/modules.alias"; then
    echo "WARNING: no bosch,bma253 alias, bmc150_accel_i2c added to /etc/modules-load.d/thinksmart.conf"
    echo bmc150_accel_i2c > "$R/etc/modules-load.d/thinksmart.conf"
fi
mkdir -p "$R/usr/lib/firmware"
tar -xf "$P/firmware.tar" -C "$R/usr/lib/firmware" --no-same-owner
mkdir -p "$R/usr/lib/firmware/msm-firmware-loader"
tar -xf "$P/ucm.tar" -C "$R/usr/share/alsa/ucm2" --no-same-owner

# --- services ------------------------------------------------------------------------------------------------------
step "services"
# thinksmart-boot-report: one journal line per boot (time, CPU speed), details when a boot is slow (docs/boot.md)
# thinksmart-setup-boot: starts the Wi-Fi setup when no Wi-Fi network is saved (docs/wifi-setup.md); with one it only
# reads the keyfiles. thinksmart-setup.service itself has no [Install]: started by it or on demand
# thinksmart-setup-watch.timer: starts it when a saved network has been away for OFFLINE_MINUTES
if [ "$APPS_TICKED" = none ]; then
    sed -i 's|^APPS_TICKED=.*|APPS_TICKED=""|' "$R/etc/default/thinksmart-setup"
elif [ -n "$APPS_TICKED" ]; then
    for a in $APPS_TICKED; do
        [ -s "$R/etc/thinksmart-setup/apps.d/$a.json" ] || { echo "APPS_TICKED: no application $a in apps.d" >&2; exit 1; }
    done
    sed -i "s|^APPS_TICKED=.*|APPS_TICKED=\"$APPS_TICKED\"|" "$R/etc/default/thinksmart-setup"
fi
SERVICES="NetworkManager ssh systemd-timesyncd nftables avahi-daemon msm-firmware-loader
    thinksmart-clear-console thinksmart-audio thinksmart-light thinksmart-boot-report thinksmart-boot-report-done
    thinksmart-zram thinksmart-usbnet systemd-networkd
    thinksmart-setup-boot thinksmart-setup-watch.timer"
# GENERIC=1 makes the ssh host keys on the device (thinksmart-ssh-keygen.service, enabled below); other images carry
# them, and thinksmart-ssh-hostkeys regenerates them if they are ever lost
[ "$GENERIC" = 1 ] || SERVICES="$SERVICES thinksmart-ssh-hostkeys"
# the status and login on the screen (thinksmart-console, fbterm on tty1): the touch desktop replaces it, labwc owns tty1
[ "$DESKTOP" = 1 ] || SERVICES="$SERVICES thinksmart-console"
[ "$DESKTOP" = 0 ] || SERVICES="$SERVICES thinksmart-labwc thinksmart-screen"
in_chroot systemctl disable sshd-keygen.service
# shellcheck disable=SC2086
in_chroot systemctl enable $SERVICES
if [ "$DESKTOP" = 1 ]; then
    install -m 0755 "$P/thinksmart-launcher-watchdog" "$R/usr/local/sbin/thinksmart-launcher-watchdog"
    install -m 0755 "$P/thinksmart-screen" "$R/usr/local/sbin/thinksmart-screen"
    install -m 0755 "$P/thinksmart-settings" "$R/usr/local/bin/thinksmart-settings"
    mkdir -p "$R/usr/local/share/locale/zh_CN/LC_MESSAGES"
    install -m 0644 "$P/thinksmart-settings.zh_CN.mo" "$R/usr/local/share/locale/zh_CN/LC_MESSAGES/thinksmart-settings.mo"
    mkdir -p "$R/etc/thinksmart"
    if [ "$DESKTOP_KEYBOARD" = touch-ime ]; then
        mkdir -p "$R/usr/local/lib/thinksmart-ime" "$R/usr/local/share/thinksmart-ime" \
            "$R/usr/local/share/doc/thinksmart-ime"
        : > "$R/usr/local/share/doc/thinksmart-ime/INSTALLED.sha256"
        installed_file() {  # installed_file SRC DEST-UNDER-V
            install -m "$1" "$P/touch-ime/$2" "$R/${3}" || return 1
            printf '%s  %s\n' "$(sha256sum "$P/touch-ime/$2" | cut -d' ' -f1)" "$3" >> "$R/usr/local/share/doc/thinksmart-ime/INSTALLED.sha256"
        }
        installed_file 0644 VERSION usr/local/share/doc/thinksmart-ime/VERSION
        installed_file 0755 bin/thinksmart-ime usr/local/bin/thinksmart-ime
        installed_file 0755 bin/thinksmart-ime-control usr/local/bin/thinksmart-ime-control
        installed_file 0755 bin/msime-abi-check usr/local/lib/thinksmart-ime/abi-check
        installed_file 0755 bin/engine-runner usr/local/lib/thinksmart-ime/engine-runner
        installed_file 0755 lib/libmsime_engine.so usr/local/lib/thinksmart-ime/libmsime_engine.so
        for f in msime-pinyin.db msime-english.db msime-bigram.bin msime-trigram.bin msime-scowl_Copyright.txt README.md; do
            installed_file 0644 "share/$f" "usr/local/share/thinksmart-ime/$f"
        done
        doclist=$(mktemp)
        (cd "$P/touch-ime/doc" && find . -type f | sort) > "$doclist"
        while IFS= read -r f; do
            rel=${f#./}
            mkdir -p "$R/usr/local/share/doc/thinksmart-ime/$(dirname "$rel")"
            installed_file 0644 "doc/$rel" "usr/local/share/doc/thinksmart-ime/$rel"
        done < "$doclist"
        rm -f "$doclist"
    fi
    printf 'backend=%s\nsuggestions=1\n' "$DESKTOP_KEYBOARD" > "$R/etc/thinksmart/keyboard.conf"
    in_chroot systemctl set-default graphical.target
    # foot used to expose xterm-kitty to applications; ncurses-term only has kitty. Keep the compatibility link.
    mkdir -p "$R/usr/share/terminfo/x"
    ln -sf /usr/share/terminfo/k/kitty "$R/usr/share/terminfo/x/xterm-kitty"
fi
in_chroot systemctl mask getty@tty1.service
in_chroot systemctl disable NetworkManager-wait-online.service 2>/dev/null || true
if [ "$GENERIC" = 1 ]; then
    in_chroot systemctl enable thinksmart-ssh-keygen.service
    [ -n "$DEVICE_HOSTNAME" ] || in_chroot systemctl enable thinksmart-hostname.service
fi
# mixer state is set by thinksmart-audio only: alsactl must not restore a saved volume (or 0) afterwards
in_chroot systemctl mask alsa-restore.service alsa-state.service

# --- customization (optional) --------------------------------------------------------------------------------------
# CUSTOMIZE is sourced here, with the chroot still mounted and the network available: it can use $R (the root of the
# image), in_chroot <command> (runs inside, arm64 through qemu), install_file SRC DEST, step "title", $C (cache
# directory) and every variable of config.env. Typical use: install an application, its venv and its services.
EXTRA=
if [ -n "$CUSTOMIZE" ]; then
    step "customization ($CUSTOMIZE)"
    # shellcheck disable=SC1090
    . "$CUSTOMIZE"
    EXTRA="customization: $(basename "$CUSTOMIZE")"
fi

# --- version and cleanup -------------------------------------------------------------------------------------------
step "version and cleanup"
# safe.directory on the command line: git refuses a checkout owned by another user ("dubious ownership", e.g. bind
# mounted into a container) and the user's git config stays untouched. "unknown" without git metadata (a tarball, or a
# git worktree mounted without the .git directory of its main repository)
repo_git() { git -c safe.directory="$REPO" -C "$REPO" "$@"; }
COMMIT=$(repo_git rev-parse --short HEAD 2>/dev/null || echo unknown)
[ -z "$(repo_git status --porcelain 2>/dev/null)" ] || COMMIT="$COMMIT+changes"
expect_root=no; expect_wifi=no; expect_keys=no
[ -z "$ROOT_PASSWORD" ] || expect_root=yes
[ -z "$WIFI_SSID" ] || expect_wifi=yes
[ -z "$SSH_AUTHORIZED_KEYS_FILE" ] || expect_keys=yes
cat > "$R/etc/thinksmart-version" <<EOF
thinksmart-view-debian, Debian image built on $(date -u '+%F %T') UTC
repository: $COMMIT
Debian: $(cat "$R/etc/debian_version") arm64 (systemd $(in_chroot dpkg-query -W -f='${Version}' systemd))
kernel: $KVER (postmarketOS linux-postmarketos-qcom-msm8953, frozen), postmarketOS initramfs
Mesa: $(in_chroot dpkg-query -W -f='${Version}' mesa-freedreno) (mesa-freedreno, freedreno only, libglvnd vendor)
desktop: $([ "$DESKTOP" = 1 ] && echo "$desktop_name (DESKTOP=1)" || echo off)
keyboard: $([ "$DESKTOP" = 1 ] && echo "$DESKTOP_KEYBOARD${kb_version:+ ($kb_version)}" || echo off)
preseeded Wi-Fi profile: $expect_wifi
preseeded ssh authorized keys: $expect_keys
preseeded root password: $expect_root
web layer: $([ "$WEB" = 1 ] && in_chroot dpkg-query -W -f='WPE WebKit ${Version}' libwpewebkit-2.0-1 || echo off)
AirPlay runtime: $([ "$AIRPLAY" = 1 ] && in_chroot dpkg-query -W -f='GStreamer ${Version}' libgstreamer1.0-0 || echo off)
${EXTRA:-customization: none}
UUID: boot $BOOT_UUID  root $ROOT_UUID
EOF
INITRD_VERSION=$(initrd_version "$R/boot/initramfs")
echo "initramfs: postmarketOS ${INITRD_VERSION:-unknown}$([ -s "$P/parts-mirror.txt" ] && echo ', kernel parts from the package mirror (fetch-parts-mirror.sh)')" >> "$R/etc/thinksmart-version"
[ "$GENERIC" = 0 ] || echo "image: generic (no Wi-Fi profile, ssh key, password, host keys or machine-id: made at the first boot)" >> "$R/etc/thinksmart-version"
[ "$VENUS_PLAYBACK" = 0 ] || echo "video: Venus playback overlay" >> "$R/etc/thinksmart-version"
if [ "$VOICE_AEC" = 1 ]; then
    echo "audio: voice enhancement (VOICE_AEC=1, SHARED_PLAYBACK=$SHARED_PLAYBACK, PipeWire unified mixing, no dmix; pipewire $(in_chroot dpkg-query -W -f='${Version}' pipewire), wireplumber $(in_chroot dpkg-query -W -f='${Version}' wireplumber), webrtc-audio-processing $(in_chroot dpkg-query -W -f='${Version}' libwebrtc-audio-processing-1-3), pipewire-alsa $(in_chroot dpkg-query -W -f='${Version}' pipewire-alsa))" >> "$R/etc/thinksmart-version"
else
    [ "$SHARED_PLAYBACK" = 0 ] || echo "audio: shared playback (dmix)" >> "$R/etc/thinksmart-version"
fi
[ "$Q6ASM" = 0 ] || echo "audio: q6asm and q6asm-dai rebuilt (driver/q6asm)" >> "$R/etc/thinksmart-version"
[ "$DMIC" = 0 ] || echo "audio: msm8916-wcd-digital rebuilt and DTB with qcom,dmic-sample-rate = 2.4 MHz (driver/msm8916-wcd-digital)" >> "$R/etc/thinksmart-version"
[ "$VOICE_WAKE" = 0 ] || echo "wake: VOICE_WAKE=1 $WAKE_MODEL_VERSION" >> "$R/etc/thinksmart-version"
[ "$VOICE_TTS" = 0 ] || echo "tts: VOICE_TTS=1 $TTS_MODEL_VERSION" >> "$R/etc/thinksmart-version"
[ "$CAMERA" = 0 ] || echo "camera: s5kc505a, fdt /$CAMERA_DTB and $CAMERA_CMA (extlinux.conf.nocamera: without them), libcamera $(in_chroot dpkg-query -W -f='${Version}' libcamera0.8) (trixie-backports), /dev/dma_heap for group video" >> "$R/etc/thinksmart-version"
rm -f "$R/usr/sbin/policy-rc.d" "$R/etc/resolv.conf"
rm -rf "$R"/var/lib/apt/lists/* "$R"/var/cache/apt/*.bin "$R"/var/cache/apt/archives/*.deb
find "$R/var/log" -type f -exec truncate -s 0 {} +
rm -rf "$R"/root/.cache "$R"/root/.bash_history
unmount_all
# /tmp and /run were tmpfs during the build: they must stay empty in the image
mkdir -p "$R/tmp" "$R/run"; chmod 1777 "$R/tmp"

# --- image ---------------------------------------------------------------------------------------------------------
step "image ($SYSTEM_SECTORS sectors)"
NAME=thinksmart-debian-$TODAY.img
[ "$GENERIC" = 0 ] || NAME=thinksmart-debian-generic-$TODAY.img
IMG=$OUT/$NAME
# it holds the Wi-Fi password, the hash of the root password and the ssh host keys: for root only from the first byte,
# also when what follows fails. A generic image has none of them, and anyone may read it at the end
rm -f "$IMG" "$IMG.gz.tmp"
(umask 077; truncate -s $((SYSTEM_SECTORS * 512)) "$IMG")
sfdisk -q "$IMG" <<EOF
label: dos
unit: sectors

start=$P1_START, size=$P1_SECTORS, type=ef, bootable
start=$P2_START, size=$((SYSTEM_SECTORS - P2_START)), type=83
EOF
LOOP1=$(loop_attach "$IMG" "$P1_START" "$P1_SECTORS")
LOOP2=$(loop_attach "$IMG" "$P2_START" $((SYSTEM_SECTORS - P2_START)))
# p1 like postmarketOS: ext2 with 1 KiB blocks, no extent/64bit/metadata_csum/journal (lk2nd reads it)
mkfs.ext2 -q -t ext2 -b 1024 -I 256 -L pmOS_boot -U "$BOOT_UUID" \
    -O ^64bit,^extent,^metadata_csum,^has_journal,^flex_bg,^huge_file,^dir_nlink,^extra_isize "$LOOP1"
# p2 like postmarketOS (no metadata_csum), otherwise Debian defaults
mkfs.ext4 -q -L pmOS_root -U "$ROOT_UUID" -O ^metadata_csum -E lazy_itable_init=0,lazy_journal_init=0 "$LOOP2"
mkdir -p "$M"
mount "$LOOP2" "$M"
mkdir -p "$M/boot"
mount "$LOOP1" "$M/boot"
cp -a "$R/boot/." "$M/boot/"
# {} +, not \;: find then fails when cp does (no space left), and the build stops
(cd "$R" && find . -mindepth 1 -maxdepth 1 ! -name boot -exec cp -a -t "$M" {} +)
sync
df -h "$M" "$M/boot" | sed 's/^/  /'
umount "$M/boot" "$M"
# the kernel recorded where the two file systems were mounted here (a path of the build machine)
tune2fs -M /boot "$LOOP1" >/dev/null
tune2fs -M / "$LOOP2" >/dev/null
unmount_all

step "verify"
bash "$REPO/image/verify.sh" "$IMG" "$SYSTEM_SECTORS"

step "compressed copy"
(umask 077; pigz -c -6 "$IMG" > "$IMG.gz.tmp")
mv "$IMG.gz.tmp" "$IMG.gz"
# A personal image may hold secrets (a preseeded Wi-Fi PSK or root password hash): root only in every case. A generic
# image has none of them, and anyone may read it.
if [ "$GENERIC" = 1 ]; then chmod 0644 "$IMG" "$IMG.gz"; else chmod 0600 "$IMG" "$IMG.gz"; fi
(cd "$OUT" && sha256sum "$NAME" "$NAME.gz" > "$NAME.sha256")
echo "image:  $IMG ($(du -h --apparent-size "$IMG" | cut -f1), $(du -h "$IMG" | cut -f1) on disk)"
echo "copy:   $IMG.gz ($(du -h "$IMG.gz" | cut -f1))"
echo "sha256: $OUT/$NAME.sha256"

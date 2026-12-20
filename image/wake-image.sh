#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu

usage() {
    echo "Usage: wake-image.sh options|preflight|install|verify ARGS" >&2
    exit 2
}

elf_check() {
    [ -f "$1" ] && [ ! -L "$1" ] && [ -x "$1" ] || { echo "$1 is not an executable regular file" >&2; return 1; }
    [ "$(od -An -tx1 -N4 "$1" | tr -d ' \n')" = 7f454c46 ] || { echo "$1 is not an ELF file" >&2; return 1; }
    [ "$(od -An -tx1 -N2 -j4 "$1" | tr -d ' \n')" = 0201 ] || { echo "$1 is not a 64-bit little-endian ELF" >&2; return 1; }
    [ "$(od -An -tx1 -N2 -j18 "$1" | tr -d ' \n')" = b700 ] || { echo "$1 is not an aarch64 ELF (build it for arm64)" >&2; return 1; }
}

model_files() {
    local dir=$1 version=$2 entry name
    [ -d "$dir" ] || { echo "$dir is not a directory" >&2; return 1; }
    [ ! -L "$dir" ] || { echo "$dir is a symlink" >&2; return 1; }
    for entry in "$dir"/* "$dir"/.[!.]* "$dir"/..?*; do
        [ -e "$entry" ] || [ -L "$entry" ] || continue
        name=${entry##*/}
        [ ! -L "$entry" ] || { echo "unexpected entry in $dir" >&2; return 1; }
        [ -f "$entry" ] || { echo "unexpected entry in $dir" >&2; return 1; }
        case $name in
            manifest.json|kws.bin|kws.param|campplus.bin|campplus.param) ;;
            *) echo "unexpected entry in $dir" >&2; return 1 ;;
        esac
    done
    for name in manifest.json kws.bin kws.param; do
        [ -s "$dir/$name" ] || { echo "$dir/$name is missing" >&2; return 1; }
    done
    if [ -e "$dir/campplus.bin" ] || [ -e "$dir/campplus.param" ]; then
        [ -s "$dir/campplus.bin" ] && [ -s "$dir/campplus.param" ] ||
            { echo "$dir/campplus.bin and campplus.param go together" >&2; return 1; }
    fi
    [ "$(sha256sum "$dir/manifest.json" | cut -d' ' -f1)" = "${version#v1-}" ] ||
        { echo "$dir/manifest.json does not carry the package version" >&2; return 1; }
}

license_check() {
    local dir=$1 version=$2 name
    for name in "$version.LICENSE" ncnn.LICENSE; do
        [ -s "$dir/$name" ] && [ -f "$dir/$name" ] && [ ! -L "$dir/$name" ] ||
            { echo "$dir/$name is not a licence file" >&2; return 1; }
    done
}

version_ok() {
    [[ $1 =~ ^v1-[0-9a-f]{64}$ ]]
}

preflight() {
    local root=$1 version=$2
    version_ok "$version" || { echo "WAKE_MODEL_VERSION must look like v1-<64 hex digits>" >&2; return 1; }
    elf_check "$root/thinksmart-wakeword"
    elf_check "$root/thinksmart-wakectl"
    model_files "$root/wakeword/$version" "$version"
    license_check "$root/wakeword" "$version"
}

case ${1:-} in
    options)
        [ $# -eq 4 ] || usage
        case $2 in
            0) ;;
            1) [ "$3" = 1 ] || { echo "VOICE_WAKE=1 needs VOICE_AEC=1" >&2; exit 1; }
               version_ok "$4" ||
                   { echo "VOICE_WAKE=1 needs WAKE_MODEL_VERSION v1-<64 hex digits>" >&2; exit 1; } ;;
            *) echo "VOICE_WAKE must be 0 or 1" >&2; exit 1 ;;
        esac
        ;;
    preflight)
        [ $# -eq 3 ] || usage
        preflight "$2" "$3"
        ;;
    install)
        [ $# -eq 4 ] || usage
        preflight "$2" "$3"
        root=$2 version=$3 dest=$4
        install -d -m 0755 "$dest/usr/local/bin" "$dest/usr/local/share/thinksmart/wakeword/$version" \
            "$dest/usr/share/doc/thinksmart-wakeword"
        install -m 0755 "$root/thinksmart-wakeword" "$dest/usr/local/bin/thinksmart-wakeword"
        install -m 0755 "$root/thinksmart-wakectl" "$dest/usr/local/bin/thinksmart-wakectl"
        for name in manifest.json kws.bin kws.param; do
            install -m 0644 "$root/wakeword/$version/$name" "$dest/usr/local/share/thinksmart/wakeword/$version/$name"
        done
        if [ -e "$root/wakeword/$version/campplus.bin" ]; then
            for name in campplus.bin campplus.param; do
                install -m 0644 "$root/wakeword/$version/$name" "$dest/usr/local/share/thinksmart/wakeword/$version/$name"
            done
        fi
        install -m 0644 "$root/wakeword/$version.LICENSE" "$dest/usr/share/doc/thinksmart-wakeword/$version.LICENSE"
        install -m 0644 "$root/wakeword/ncnn.LICENSE" "$dest/usr/share/doc/thinksmart-wakeword/ncnn.LICENSE"
        install -D -m 0644 /dev/stdin "$dest/etc/thinksmart-wakeword.approved" <<<"$version"
        ;;
    verify)
        [ $# -eq 3 ] || usage
        verify_root=$2 aec=$3
        marker='' present=0
        while IFS= read -r line || [ -n "$line" ]; do
            [[ $line == wake:* ]] || continue
            [ "$present" = 0 ] || { echo "more than one wake: line in $verify_root/etc/thinksmart-version" >&2; exit 1; }
            [[ $line =~ ^wake:\ VOICE_WAKE=1\ (v1-[0-9a-f]{64})$ ]] ||
                { echo "$verify_root/etc/thinksmart-version: wake: line is not 'wake: VOICE_WAKE=1 v1-<64 hex digits>'" >&2; exit 1; }
            present=1
            marker=${BASH_REMATCH[1]}
        done < "$verify_root/etc/thinksmart-version"
        state=$verify_root/var/lib/thinksmart/wakeword
        template=$verify_root/etc/systemd/user/thinksmart-wakeword.service
        wanted=$verify_root/etc/systemd/user/default.target.wants/thinksmart-wakeword.service
        model=$verify_root/usr/local/share/thinksmart/wakeword
        doc=$verify_root/usr/share/doc/thinksmart-wakeword
        if [ "$present" = 0 ]; then
            for path in "$verify_root/usr/local/bin/thinksmart-wakeword" \
                        "$verify_root/usr/local/bin/thinksmart-wakectl" "$verify_root/usr/local/bin/thinksmart-wakeword-test" \
                        "$template" "$wanted" "$state" "$model" "$doc" \
                        "$verify_root/etc/thinksmart-wakeword.approved"; do
                [ ! -e "$path" ] && [ ! -L "$path" ] || { echo "unexpected $path without a wake: marker" >&2; exit 1; }
            done
            echo "VOICE_WAKE=0"
            exit 0
        fi
        version=$marker
        [ "$aec" = 1 ] || { echo "VOICE_WAKE=1 needs VOICE_AEC=1 in the image" >&2; exit 1; }
        elf_check "$verify_root/usr/local/bin/thinksmart-wakeword"
        elf_check "$verify_root/usr/local/bin/thinksmart-wakectl"
        [ ! -e "$verify_root/usr/local/bin/thinksmart-wakeword-test" ] &&
            [ ! -L "$verify_root/usr/local/bin/thinksmart-wakeword-test" ] ||
            { echo "the test binary is installed" >&2; exit 1; }
        [ -f "$template" ] && [ ! -L "$template" ] || { echo "$template is not a regular file" >&2; exit 1; }
        cmp -s "$template" "$(dirname "$0")/wake-rootfs/etc/systemd/user/thinksmart-wakeword.service" ||
            { echo "$template differs from the shipped service" >&2; exit 1; }
        [ -L "$wanted" ] && [ "$(readlink "$wanted")" = ../thinksmart-wakeword.service ] ||
            { echo "$wanted is not a -> ../thinksmart-wakeword.service link" >&2; exit 1; }
        [ -L "$model/current" ] && [ "$(readlink "$model/current")" = "$version" ] ||
            { echo "$model/current is not a relative link to $version" >&2; exit 1; }
        for entry in "$model"/* "$model"/.[!.]* "$model"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            name=${entry##*/}
            [ "$name" = current ] || [ "$name" = "$version" ] ||
                { echo "unexpected entry in $model" >&2; exit 1; }
        done
        [ -d "$model" ] && [ ! -L "$model" ] || { echo "$model is not a directory" >&2; exit 1; }
        [ -d "$doc" ] && [ ! -L "$doc" ] || { echo "$doc is not a directory" >&2; exit 1; }
        model_files "$model/$version" "$version"
        license_check "$doc" "$version"
        for entry in "$doc"/* "$doc"/.[!.]* "$doc"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            case ${entry##*/} in
                "$version.LICENSE"|ncnn.LICENSE) ;;
                *) echo "unexpected entry in $doc" >&2; exit 1 ;;
            esac
        done
        [ -d "$state" ] && [ ! -L "$state" ] || { echo "$state is not a directory" >&2; exit 1; }
        [ "$(stat -c %a "$state")" = 700 ] && [ "$(stat -c %U:%G "$state")" = root:root ] ||
            { echo "$state is not root:root 700" >&2; exit 1; }
        for entry in "$state"/* "$state"/.[!.]* "$state"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            [ "${entry##*/}" = wakeword.json ] && [ -f "$entry" ] && [ ! -L "$entry" ] ||
                { echo "unexpected entry in $state" >&2; exit 1; }
        done
        [ "$(stat -c %a "$state/wakeword.json")" = 600 ] &&
            [ "$(stat -c %U:%G "$state/wakeword.json")" = root:root ] ||
            { echo "$state/wakeword.json is not root:root 600" >&2; exit 1; }
        for program in thinksmart-wakeword thinksmart-wakectl; do
            deps=$(env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C \
                chroot "$verify_root" /lib/ld-linux-aarch64.so.1 --list "/usr/local/bin/$program") ||
                { echo "cannot list the dependencies of $program" >&2; exit 1; }
            echo "$deps" | grep -q 'libc\.so\.6' || { echo "$program does not resolve libc.so.6" >&2; exit 1; }
            echo "$deps" | grep -Eq 'not found|onnxruntime|libpython|tensorflow|libtorch' &&
                { echo "$program has unresolved or unwanted libraries" >&2; exit 1; }
            if [ "$program" = thinksmart-wakeword ]; then
                echo "$deps" | grep -q 'libpipewire-0\.3\.so\.0' &&
                    echo "$deps" | grep -q 'libjson-c\.so\.5' ||
                    { echo "$program misses PipeWire or json-c" >&2; exit 1; }
            fi
        done
        reported=$(env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C \
            chroot "$verify_root" /usr/local/bin/thinksmart-wakeword --verify-package \
            /usr/local/share/thinksmart/wakeword/current) ||
            { echo "the installed daemon rejects its own package" >&2; exit 1; }
        [ "$reported" = "$version" ] || { echo "verify-package reported '$reported' instead of $version" >&2; exit 1; }
        approved=$verify_root/etc/thinksmart-wakeword.approved
        [ -f "$approved" ] && [ ! -L "$approved" ] || { echo "$approved is not a regular file" >&2; exit 1; }
        [ "$(stat -c %a "$approved")" = 644 ] && [ "$(stat -c %U:%G "$approved")" = root:root ] &&
            [ "$(stat -c %h "$approved")" = 1 ] ||
            { echo "$approved is not root:root 644 with a single link" >&2; exit 1; }
        cmp -s "$approved" <(printf '%s\n' "$version") ||
            { echo "$approved does not list exactly $version" >&2; exit 1; }
        ( set -o pipefail
          env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C \
              chroot "$verify_root" /usr/local/bin/thinksmart-wakeword --print-defaults |
              cmp -s - "$state/wakeword.json" ) ||
            { echo "$state/wakeword.json differs from the defaults" >&2; exit 1; }
        echo "VOICE_WAKE=1 $version"
        exit 0
        ;;
    *)
        usage
        ;;
esac

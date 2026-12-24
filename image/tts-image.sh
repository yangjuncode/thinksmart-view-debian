#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu

usage() {
    echo "Usage: tts-image.sh options|preflight|install|verify ARGS" >&2
    exit 2
}

elf_check() {
    [ -f "$1" ] && [ ! -L "$1" ] && [ -x "$1" ] || { echo "$1 is not an executable regular file" >&2; return 1; }
    [ "$(od -An -tx1 -N4 "$1" | tr -d ' \n')" = 7f454c46 ] || { echo "$1 is not an ELF file" >&2; return 1; }
    [ "$(od -An -tx1 -N2 -j4 "$1" | tr -d ' \n')" = 0201 ] || { echo "$1 is not a 64-bit little-endian ELF" >&2; return 1; }
    [ "$(od -An -tx1 -N2 -j18 "$1" | tr -d ' \n')" = b700 ] || { echo "$1 is not an aarch64 ELF (build it for arm64)" >&2; return 1; }
}

# The fixed asset whitelist: exactly the seven SHA-256 digests compiled into tts/server.cpp. A staged file that
# does not match must never reach an image, because the daemon would refuse it at runtime anyway.
asset_sha256() {
    case $1 in
        neutts-backbone-q8_0.gguf) echo 03385d49ed39ff33cb560cb996b4d687c2bd504d9f9cc4bc1e829ee6deb7c119 ;;
        neutts-decoder-q8_0.gguf) echo 3d08dd4dc9ba827b15aa14dc6e3f84bf5fee78d72f4e70ceb204090025bdc72d ;;
        mei.mtv) echo e590e90b3300548838bf66dbe6608e39f7bdaa089818bafce715e20631640819 ;;
        amelia.mtv) echo 70269ae8443989c559e65ff56c9d2e30bc9dd5f64bd411f4cc375f782011a48e ;;
        data/zh_g2p.bin) echo 07db49a42334a808513a469bdc49d0b710fbabf855e69af0b8482a3f8c2aee30 ;;
        data/base/acronyms.txt) echo 9e653d0477290c36e0570901d3f6dbf35f369e06aa551dc23770bb700e154555 ;;
        data/english/acronyms.txt) echo 8e4a9a8337bda4ae2a708e32fba44eb5ac858e1200830604634dedad0e613251 ;;
        *) return 1 ;;
    esac
}

asset_files() {
    local dir=$1 version=$2 entry name want
    [ -d "$dir" ] || { echo "$dir is not a directory" >&2; return 1; }
    [ ! -L "$dir" ] || { echo "$dir is a symlink" >&2; return 1; }
    for entry in "$dir"/* "$dir"/.[!.]* "$dir"/..?*; do
        [ -e "$entry" ] || [ -L "$entry" ] || continue
        name=${entry##*/}
        case $name in
            manifest.json|neutts-backbone-q8_0.gguf|neutts-decoder-q8_0.gguf|mei.mtv|amelia.mtv)
                [ -f "$entry" ] && [ ! -L "$entry" ] || { echo "unexpected entry in $dir" >&2; return 1; } ;;
            data)
                [ -d "$entry" ] && [ ! -L "$entry" ] || { echo "unexpected entry in $dir" >&2; return 1; } ;;
            *) echo "unexpected entry in $dir" >&2; return 1 ;;
        esac
    done
    for name in zh_g2p.bin base english; do
        case $name in
            zh_g2p.bin) [ -f "$dir/data/$name" ] && [ ! -L "$dir/data/$name" ] ||
                { echo "$dir/data/$name is missing" >&2; return 1; } ;;
            base|english) [ -d "$dir/data/$name" ] && [ ! -L "$dir/data/$name" ] ||
                { echo "$dir/data/$name is missing" >&2; return 1; }
                [ -f "$dir/data/$name/acronyms.txt" ] && [ ! -L "$dir/data/$name/acronyms.txt" ] ||
                { echo "$dir/data/$name/acronyms.txt is missing" >&2; return 1; } ;;
        esac
    done
    local rel
    for rel in neutts-backbone-q8_0.gguf neutts-decoder-q8_0.gguf mei.mtv amelia.mtv \
               data/zh_g2p.bin data/base/acronyms.txt data/english/acronyms.txt; do
        [ -f "$dir/$rel" ] || { echo "$dir/$rel is missing" >&2; return 1; }
        want=$(asset_sha256 "$rel")
        [ "$(sha256sum "$dir/$rel" | cut -d' ' -f1)" = "$want" ] ||
            { echo "$dir/$rel does not match the pinned SHA-256 (see tts/server.cpp)" >&2; return 1; }
    done
    [ -s "$dir/manifest.json" ] && [ -f "$dir/manifest.json" ] && [ ! -L "$dir/manifest.json" ] ||
        { echo "$dir/manifest.json is missing" >&2; return 1; }
    [ "$(sha256sum "$dir/manifest.json" | cut -d' ' -f1)" = "${version#v1-}" ] ||
        { echo "$dir/manifest.json does not carry the package version" >&2; return 1; }
    # no other files may hide in the data subdirectories
    local sub
    for sub in "$dir/data" "$dir/data/base" "$dir/data/english"; do
        for entry in "$sub"/* "$sub"/.[!.]* "$sub"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            name=${entry#"$dir"/}
            case $name in
                data/zh_g2p.bin|data/base|data/english|data/base/acronyms.txt|data/english/acronyms.txt) ;;
                *) echo "unexpected entry in $dir" >&2; return 1 ;;
            esac
        done
    done
}

license_files() {
    local dir=$1 version=$2 name
    for name in "$version.LICENSE" THIRD_PARTY_NOTICES.md runtime.THIRD_PARTY_NOTICES.md VOICES.md; do
        [ -s "$dir/$name" ] && [ -f "$dir/$name" ] && [ ! -L "$dir/$name" ] ||
            { echo "$dir/$name is not a licence file" >&2; return 1; }
    done
    [ -d "$dir/licenses" ] && [ ! -L "$dir/licenses" ] || { echo "$dir/licenses is not a directory" >&2; return 1; }
    # exactly the eleven licence texts of the runtime components: nothing missing, nothing extra, no symlinks
    local license_names="arm-optimized-routines.txt ggml.txt ICU.txt jieba.txt llama.cpp.txt mecab.txt \
openjtalk_dic.txt openjtalk.txt pypinyin_dict.txt pypinyin.txt sentencepiece.txt"
    local entry lname
    for entry in "$dir/licenses"/* "$dir/licenses"/.[!.]* "$dir/licenses"/..?*; do
        [ -e "$entry" ] || [ -L "$entry" ] || continue
        [ ! -L "$entry" ] || { echo "$entry is a symlink" >&2; return 1; }
        [ -s "$entry" ] && [ -f "$entry" ] || { echo "$entry is not a licence text" >&2; return 1; }
        case " $license_names " in
            *" ${entry##*/} "*) ;;
            *) echo "unexpected licence file $entry" >&2; return 1 ;;
        esac
    done
    for lname in $license_names; do
        [ -s "$dir/licenses/$lname" ] || { echo "$dir/licenses/$lname is missing" >&2; return 1; }
    done
}

version_ok() {
    [[ $1 =~ ^v1-[0-9a-f]{64}$ ]]
}

preflight() {
    local root=$1 version=$2
    version_ok "$version" || { echo "TTS_MODEL_VERSION must look like v1-<64 hex digits>" >&2; return 1; }
    elf_check "$root/tts/thinksmart-ttsd"
    elf_check "$root/tts/thinksmart-ttsctl"
    elf_check "$root/tts/libneutts.so"
    # production images ship neither the test programs nor the GTK demo
    local bad
    for bad in thinksmart-tts-test thinksmart-tts-demo thinksmart-tts-smoke trace; do
        [ ! -e "$root/tts/$bad" ] && [ ! -L "$root/tts/$bad" ] ||
            { echo "$root/tts/$bad must not be staged for an image" >&2; return 1; }
    done
    # runtime dependency closure: only the system libraries the image provides plus libneutts.so
    local program dep
    for program in thinksmart-ttsd thinksmart-ttsctl libneutts.so; do
        while read -r dep; do
            case $dep in
                libneutts.so)
                    [ "$program" = thinksmart-ttsd ] ||
                        { echo "$program unexpectedly needs $dep" >&2; return 1; } ;;
                libpipewire-0.3.so.0)
                    [ "$program" = thinksmart-ttsd ] ||
                        { echo "$program unexpectedly needs $dep" >&2; return 1; } ;;
                libjson-c.so.5|libglib-2.0.so.0|libstdc++.so.6|libm.so.6|libgcc_s.so.1|libc.so.6|ld-linux-aarch64.so.1) ;;
                *) echo "$program needs unexpected library $dep" >&2; return 1 ;;
            esac
        done < <(LC_ALL=C readelf -d "$root/tts/$program" | sed -n 's/.*NEEDED.*\[\(.*\)\]/\1/p')
    done
    LC_ALL=C readelf -d "$root/tts/thinksmart-ttsd" | grep -q 'RUNPATH.*\$ORIGIN' ||
        { echo "thinksmart-ttsd does not use an \$ORIGIN runpath for libneutts.so" >&2; return 1; }
    for program in thinksmart-ttsd thinksmart-ttsctl; do
        LC_ALL=C readelf -d "$root/tts/$program" | grep -q 'NEEDED.*libjson-c\.so\.5' ||
            { echo "$program does not link libjson-c" >&2; return 1; }
    done
    LC_ALL=C readelf -d "$root/tts/thinksmart-ttsd" | grep -q 'NEEDED.*libpipewire-0\.3\.so\.0' ||
        { echo "thinksmart-ttsd does not link PipeWire" >&2; return 1; }
    asset_files "$root/tts/assets/$version" "$version"
    license_files "$root/tts/assets" "$version"
}

case ${1:-} in
    options)
        [ $# -eq 4 ] || usage
        case $2 in
            0) ;;
            1) [ "$3" = 1 ] || { echo "VOICE_TTS=1 needs VOICE_AEC=1" >&2; exit 1; }
               version_ok "$4" ||
                   { echo "VOICE_TTS=1 needs TTS_MODEL_VERSION v1-<64 hex digits>" >&2; exit 1; } ;;
            *) echo "VOICE_TTS must be 0 or 1" >&2; exit 1 ;;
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
        install -d -m 0755 "$dest/usr/local/lib/thinksmart-tts" "$dest/usr/local/bin" \
            "$dest/usr/local/share/thinksmart/tts/$version/data/base" "$dest/usr/local/share/thinksmart/tts/$version/data/english" \
            "$dest/usr/share/doc/thinksmart-tts"
        install -m 0755 "$root/tts/thinksmart-ttsd" "$dest/usr/local/lib/thinksmart-tts/thinksmart-ttsd"
        install -m 0755 "$root/tts/libneutts.so" "$dest/usr/local/lib/thinksmart-tts/libneutts.so"
        install -m 0755 "$root/tts/thinksmart-ttsctl" "$dest/usr/local/bin/thinksmart-ttsctl"
        local_files="neutts-backbone-q8_0.gguf neutts-decoder-q8_0.gguf mei.mtv amelia.mtv manifest.json"
        for name in $local_files; do
            install -m 0644 "$root/tts/assets/$version/$name" "$dest/usr/local/share/thinksmart/tts/$version/$name"
        done
        install -m 0644 "$root/tts/assets/$version/data/zh_g2p.bin" "$dest/usr/local/share/thinksmart/tts/$version/data/zh_g2p.bin"
        install -m 0644 "$root/tts/assets/$version/data/base/acronyms.txt" "$dest/usr/local/share/thinksmart/tts/$version/data/base/acronyms.txt"
        install -m 0644 "$root/tts/assets/$version/data/english/acronyms.txt" "$dest/usr/local/share/thinksmart/tts/$version/data/english/acronyms.txt"
        install -m 0644 "$root/tts/assets/$version.LICENSE" "$dest/usr/share/doc/thinksmart-tts/$version.LICENSE"
        install -m 0644 "$root/tts/assets/THIRD_PARTY_NOTICES.md" "$dest/usr/share/doc/thinksmart-tts/THIRD_PARTY_NOTICES.md"
        install -m 0644 "$root/tts/assets/runtime.THIRD_PARTY_NOTICES.md" "$dest/usr/share/doc/thinksmart-tts/runtime.THIRD_PARTY_NOTICES.md"
        install -m 0644 "$root/tts/assets/VOICES.md" "$dest/usr/share/doc/thinksmart-tts/VOICES.md"
        install -d -m 0755 "$dest/usr/share/doc/thinksmart-tts/licenses"
        for entry in "$root/tts/assets/licenses"/*; do
            install -m 0644 "$entry" "$dest/usr/share/doc/thinksmart-tts/licenses/${entry##*/}"
        done
        ;;
    verify)
        [ $# -eq 3 ] || usage
        verify_root=$2 aec=$3
        marker='' present=0
        while IFS= read -r line || [ -n "$line" ]; do
            [[ $line == tts:* ]] || continue
            [ "$present" = 0 ] || { echo "more than one tts: line in $verify_root/etc/thinksmart-version" >&2; exit 1; }
            [[ $line =~ ^tts:\ VOICE_TTS=1\ (v1-[0-9a-f]{64})$ ]] ||
                { echo "$verify_root/etc/thinksmart-version: tts: line is not 'tts: VOICE_TTS=1 v1-<64 hex digits>'" >&2; exit 1; }
            present=1
            marker=${BASH_REMATCH[1]}
        done < "$verify_root/etc/thinksmart-version"
        state=$verify_root/var/lib/thinksmart/tts
        template=$verify_root/etc/systemd/user/thinksmart-ttsd.service
        wanted=$verify_root/etc/systemd/user/default.target.wants/thinksmart-ttsd.service
        model=$verify_root/usr/local/share/thinksmart/tts
        doc=$verify_root/usr/share/doc/thinksmart-tts
        libdir=$verify_root/usr/local/lib/thinksmart-tts
        if [ "$present" = 0 ]; then
            for path in "$libdir" "$verify_root/usr/local/bin/thinksmart-ttsctl" \
                        "$verify_root/usr/local/bin/thinksmart-ttsd" \
                        "$verify_root/usr/local/bin/thinksmart-tts-test" \
                        "$verify_root/usr/local/bin/thinksmart-tts-demo" \
                        "$verify_root/usr/local/bin/thinksmart-tts-smoke" \
                        "$verify_root/usr/local/bin/trace" \
                        "$template" "$wanted" "$state" "$model" "$doc"; do
                [ ! -e "$path" ] && [ ! -L "$path" ] || { echo "unexpected $path without a tts: marker" >&2; exit 1; }
            done
            echo "VOICE_TTS=0"
            exit 0
        fi
        version=$marker
        [ "$aec" = 1 ] || { echo "VOICE_TTS=1 needs VOICE_AEC=1 in the image" >&2; exit 1; }
        elf_check "$libdir/thinksmart-ttsd"
        elf_check "$libdir/libneutts.so"
        elf_check "$verify_root/usr/local/bin/thinksmart-ttsctl"
        local_bad=
        for local_bad in thinksmart-tts-test thinksmart-tts-demo thinksmart-tts-smoke thinksmart-ttsd trace; do
            [ ! -e "$verify_root/usr/local/bin/$local_bad" ] && [ ! -L "$verify_root/usr/local/bin/$local_bad" ] ||
                { echo "/usr/local/bin/$local_bad must not be in the image" >&2; exit 1; }
        done
        for entry in "$libdir"/* "$libdir"/.[!.]* "$libdir"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            case ${entry##*/} in
                thinksmart-ttsd|libneutts.so) ;;
                *) echo "unexpected entry in $libdir" >&2; exit 1 ;;
            esac
        done
        [ -f "$template" ] && [ ! -L "$template" ] || { echo "$template is not a regular file" >&2; exit 1; }
        cmp -s "$template" "$(dirname "$0")/tts-rootfs/etc/systemd/user/thinksmart-ttsd.service" ||
            { echo "$template differs from the shipped service" >&2; exit 1; }
        [ -L "$wanted" ] && [ "$(readlink "$wanted")" = ../thinksmart-ttsd.service ] ||
            { echo "$wanted is not a -> ../thinksmart-ttsd.service link" >&2; exit 1; }
        grep -q '^ConditionUser=root$' "$template" || { echo "$template does not enforce ConditionUser=root" >&2; exit 1; }
        grep -q '^Requires=pipewire\.service' "$template" || { echo "$template does not require pipewire" >&2; exit 1; }
        ! grep -q 'AF_INET' "$template" || { echo "$template must not allow non-Unix networking" >&2; exit 1; }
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
        asset_files "$model/$version" "$version"
        license_files "$doc" "$version"
        for entry in "$doc"/* "$doc"/.[!.]* "$doc"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            case ${entry##*/} in
                "$version.LICENSE"|THIRD_PARTY_NOTICES.md|runtime.THIRD_PARTY_NOTICES.md|VOICES.md|licenses) ;;
                *) echo "unexpected entry in $doc" >&2; exit 1 ;;
            esac
        done
        [ -d "$state" ] && [ ! -L "$state" ] || { echo "$state is not a directory" >&2; exit 1; }
        [ "$(stat -c %a "$state")" = 700 ] && [ "$(stat -c %U:%G "$state")" = root:root ] ||
            { echo "$state is not root:root 700" >&2; exit 1; }
        for entry in "$state"/* "$state"/.[!.]* "$state"/..?*; do
            [ -e "$entry" ] || [ -L "$entry" ] || continue
            { echo "unexpected entry in $state" >&2; exit 1; }
        done
        for program in /usr/local/lib/thinksmart-tts/thinksmart-ttsd /usr/local/bin/thinksmart-ttsctl; do
            deps=$(env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C \
                chroot "$verify_root" /lib/ld-linux-aarch64.so.1 --list "$program") ||
                { echo "cannot list the dependencies of $program" >&2; exit 1; }
            echo "$deps" | grep -Eq 'not found|onnxruntime|libpython|tensorflow|libtorch' &&
                { echo "$program has unresolved or unwanted libraries" >&2; exit 1; }
            echo "$deps" | grep -q 'libc\.so\.6' || { echo "$program does not resolve libc.so.6" >&2; exit 1; }
            echo "$deps" | grep -q 'libjson-c\.so\.5' || { echo "$program does not resolve libjson-c.so.5" >&2; exit 1; }
            case $program in
                *thinksmart-ttsd)
                    echo "$deps" | grep -q 'libneutts\.so' ||
                        { echo "thinksmart-ttsd does not resolve libneutts.so" >&2; exit 1; }
                    echo "$deps" | grep -q 'libpipewire-0\.3\.so\.0' ||
                        { echo "thinksmart-ttsd does not resolve libpipewire" >&2; exit 1; } ;;
            esac
        done
        echo "VOICE_TTS=1 $version"
        exit 0
        ;;
    *)
        usage
        ;;
esac

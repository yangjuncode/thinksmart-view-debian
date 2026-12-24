#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

usage() {
    echo "usage: $0 NEUTTS_SOURCE [BUILD_DIR]" >&2
    echo "environment: DOCKER_IMAGE=wake-lab-cross:trixie HOST_BUILD_DIR=<host build> JOBS=$(nproc)" >&2
}

if [[ $# -lt 1 || $# -gt 2 ]]; then
    usage
    exit 2
fi

neutts_source=$(realpath -e "$1")
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd -- "$script_dir/.." && pwd)
build_dir=$(realpath -m "${2:-$repo/build/tts-arm64}")
host_build=$(realpath -m "${HOST_BUILD_DIR:-$repo/build/tts-host}")
image=${DOCKER_IMAGE:-wake-lab-cross:trixie}
jobs=${JOBS:-$(nproc)}

if [[ ! -f $neutts_source/runtime/include/neutts.h ]]; then
    echo "NEUTTS_SOURCE has no runtime/include/neutts.h: $neutts_source" >&2
    exit 2
fi

need_neutts=4041ce56190932e061ba9103e3175ddc9f29e868
need_ggml=d9fe7bff3d2bf4d077e25c654486d02c321734aa
actual_neutts=$(git -C "$neutts_source" rev-parse HEAD)
actual_ggml_pin=$(git -C "$neutts_source" rev-parse HEAD:runtime/third_party/ggml)
actual_ggml=$(git -C "$neutts_source/runtime/third_party/ggml" rev-parse HEAD)
if [[ $actual_neutts != "$need_neutts" ]]; then
    echo "NeuTTS commit $actual_neutts, need $need_neutts" >&2
    exit 1
fi
if [[ $actual_ggml_pin != "$need_ggml" || $actual_ggml != "$need_ggml" ]]; then
    echo "ggml pinned=$actual_ggml_pin checkout=$actual_ggml, need $need_ggml" >&2
    exit 1
fi
if [[ -n $(git -C "$neutts_source" status --porcelain --untracked-files=no) ]]; then
    echo "NeuTTS source has tracked modifications" >&2
    exit 1
fi

mkdir -p "$build_dir" "$host_build"

host_icu_dir=$host_build/neutts-runtime/icu
host_data_c=$host_icu_dir/data.c
host_data_dat=$host_icu_dir/icudt78l.dat
if [[ ! -s $host_data_c || ! -s $host_data_dat ]] || ! grep -qF "$host_data_dat" "$host_data_c" 2>/dev/null; then
    cmake -S "$repo/tts" -B "$host_build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DNEUTTS_SOURCE="$neutts_source"
    cmake --build "$host_build" --target neutts_icu_dat --parallel "$jobs"
fi

icu_prefix=$build_dir/icu-work/linux-arm64-trimmed
icu_bootstrap=$build_dir/icu-bootstrap

declare -a docker_args
docker_args=(run --rm -i --user "$(id -u):$(id -g)")
declare -A mounted=()
for spec in "$repo/tts:$repo/tts:ro" "$neutts_source:$neutts_source:ro" "$host_build:$host_build:ro" "$build_dir:$build_dir:rw"; do
    IFS=: read -r host_path container_path mode <<< "$spec"
    if [[ -z ${mounted[$container_path]+x} ]]; then
        docker_args+=(-v "$host_path:$container_path:$mode")
        mounted[$container_path]=1
    fi
done
docker_args+=(
    -e "repo=$repo"
    -e "neutts_source=$neutts_source"
    -e "build_dir=$build_dir"
    -e "host_build=$host_build"
    -e "icu_prefix=$icu_prefix"
    -e "icu_bootstrap=$icu_bootstrap"
    -e "jobs=$jobs"
    -e "TTS_DEMO=${TTS_DEMO:-ON}"
)

docker "${docker_args[@]}" "$image" bash <<'CONTAINER'
set -euo pipefail

arch_is_arm64() {
    aarch64-linux-gnu-readelf -h "$1" 2>/dev/null | grep 'Machine:.*AArch64' >/dev/null
}

valid_icu=1
for lib in libicuuc.a libicui18n.a libicudata.a; do
    [[ -s $icu_prefix/lib/$lib ]] || valid_icu=0
done
if (( valid_icu )); then
    [[ $(stat -c %s "$icu_prefix/lib/libicudata.a") -gt 100000 ]] || valid_icu=0
    head -1 "$icu_prefix/BUILD.txt" 2>/dev/null | grep '^ICU 78\.3' >/dev/null || valid_icu=0
    arch_is_arm64 "$icu_prefix/lib/libicudata.a" || valid_icu=0
    arch_is_arm64 "$icu_prefix/lib/libicuuc.a" || valid_icu=0
fi

if (( valid_icu )); then
    echo "== reusing ICU 78.3 aarch64 prefix: $icu_prefix"
elif [[ -e $icu_prefix || -e $icu_bootstrap ]]; then
    echo "ICU prefix or bootstrap exists but is not a valid aarch64 ICU 78.3 prefix." >&2
    echo "Not deleting it; choose an empty BUILD_DIR or repair/move it manually: $build_dir" >&2
    exit 1
else
    echo "== building ICU 78.3 for aarch64 with upstream CMake targets"
    cmake -S "$neutts_source/runtime" -B "$icu_bootstrap" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_SYSTEM_NAME=Linux \
        -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
        -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc \
        -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
        -DFETCHCONTENT_SOURCE_DIR_NEUTTS_ICU="$host_build/_deps/neutts_icu-src" \
        -DNEUTTS_CLI=OFF \
        -DNEUTTS_TESTS=OFF
    cmake --build "$icu_bootstrap" --target neutts_icu_common neutts_icu_i18n --parallel "$jobs"

    icu_src=$host_build/_deps/neutts_icu-src/source
    mkdir -p "$icu_prefix/include" "$icu_prefix/lib"
    cp -a "$icu_src/common/unicode" "$icu_prefix/include/"
    cp -a "$icu_src/i18n/unicode/." "$icu_prefix/include/unicode/"
    cp "$icu_bootstrap/icu/libneutts_icu_common.a" "$icu_prefix/lib/libicuuc.a"
    cp "$icu_bootstrap/icu/libneutts_icu_i18n.a" "$icu_prefix/lib/libicui18n.a"

    data_obj=$build_dir/icu-work/icudt78l_dat.o
    mkdir -p "$(dirname "$data_obj")"
    aarch64-linux-gnu-gcc -O2 -fPIC -c "$host_build/neutts-runtime/icu/data.c" -o "$data_obj"
    aarch64-linux-gnu-ar rcs "$icu_prefix/lib/libicudata.a" "$data_obj"
    aarch64-linux-gnu-ranlib "$icu_prefix/lib/libicudata.a"
    {
        echo "ICU 78.3, variant trimmed, target linux-arm64"
        echo "built by tts/build-arm64.sh from upstream CMake neutts_icu_common/neutts_icu_i18n"
        echo "data object: host-generated little-endian icudt78l.dat compiled for aarch64"
    } > "$icu_prefix/BUILD.txt"
fi

for lib in libicuuc.a libicui18n.a libicudata.a; do
    arch_is_arm64 "$icu_prefix/lib/$lib"
done

echo "== configuring thinksmart-tts-smoke for aarch64"
cmake -S "$repo/tts" -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DCMAKE_SYSTEM_NAME=Linux \
    -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc \
    -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
    -DNEUTTS_SOURCE="$neutts_source" \
    -DFETCHCONTENT_SOURCE_DIR_NEUTTS_PYOPENJTALK="$host_build/_deps/neutts_pyopenjtalk-src" \
    -DNORMALISER_ICU_PREFIX="$icu_prefix" \
    -DTTS_SERVICE=ON -DTTS_DEMO="${TTS_DEMO:-ON}" \
    -DPKG_CONFIG_EXECUTABLE=/usr/bin/aarch64-linux-gnu-pkg-config
cmake --build "$build_dir" --parallel "$jobs"
CONTAINER

#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Linux x64 build host, Flutter 3.50.1, Clang/lld, GTK3 headers and a Debian arm64 sysroot.
set -euo pipefail
src=$(realpath "$(dirname "$0")")
sys=$(realpath "${1:?provide Debian arm64 sysroot}")
work=$(realpath -m "${2:?provide fresh build directory}")
mkdir "$work"
cd "$work"
cp -r "$src"/{main.c,pubspec.yaml,lib} .
flutter --no-version-check pub get --offline
flutter --no-version-check build bundle --no-pub --debug --target-platform=linux-arm64
sdk=$(dirname "$(dirname "$(realpath "$(command -v flutter)")")")
rev=$(cat "$sdk/bin/cache/engine.stamp")
if [[ -n ${ENGINE_ZIP:-} ]]; then
    cp "$ENGINE_ZIP" engine.zip
else
    curl -fLSs "https://storage.googleapis.com/flutter_infra_release/flutter/$rev/linux-arm64-debug/linux-arm64-flutter-gtk.zip" -o engine.zip
fi
echo '890acb6770d1170fc2517f3c090cf4cc2965dfe78f1e4fcef90aa86bf3e572a6  engine.zip' | sha256sum -c -
unzip -q engine.zip -d engine
mkdir -p bundle/{data,lib}
cp -r build/flutter_assets bundle/data/
cp "$sdk/bin/cache/artifacts/engine/linux-x64/icudtl.dat" bundle/data/
cp engine/libflutter_linux_gtk.so bundle/lib/
lib=$sys/usr/lib/aarch64-linux-gnu
read -ra headers <<<"$(pkg-config --cflags gtk+-3.0 | sed 's/-m[^ ]* / /g')"
# shellcheck disable=SC2016 # The loader expands ORIGIN at runtime.
clang --target=aarch64-linux-gnu --sysroot="$sys" -fuse-ld=lld -O2 -Werror -Wall -Iengine \
    -isystem "$sys/usr/include/aarch64-linux-gnu" "${headers[@]}" -idirafter /usr/include -nostdlib \
    "$lib/Scrt1.o" "$lib/crti.o" main.c -L"$lib" -Lengine -Wl,-rpath,'$ORIGIN/lib' -lflutter_linux_gtk \
    -l:libgtk-3.so.0 -l:libgio-2.0.so.0 -l:libgobject-2.0.so.0 -l:libglib-2.0.so.0 -l:libc.so.6 \
    "$lib/crtn.o" -o bundle/probe
cp "$src/navigation-test.sh" "$src/../multitouch.py" "$src/../flutter-navigation.py" bundle/

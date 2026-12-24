#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Stage the NeuTTS service into image/parts/tts from already-authorized local directories. Nothing is
# downloaded: the binaries come from a finished ARM64 build, the model files, voices, data and licence
# texts from local checkouts at their pinned revisions. The pinned asset digests are validated by
# image/tts-image.sh preflight, which this script runs on the temporary tree before publishing it.
# Publishing never deletes existing data: an identical existing tree is kept as-is, a differing one is
# renamed to a unique backup first and restored if the publish step fails.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
PARTS_DIR=${PARTS_DIR:-$REPO/image/parts}
TTS_BIN=${TTS_BIN:-$REPO/build/tts-arm64/bin}
NEUTTS_SRC=${NEUTTS_SRC:-/tmp/neutts-poc/neutts-src}
NEUTTS_MODELS=${NEUTTS_MODELS:-/tmp/neutts-poc/models}
NEUTTS_DATA=${NEUTTS_DATA:-$REPO/build/tts-arm64/neutts-data}

# the runtime source checkout and its ggml submodule must be exactly the pinned revisions: a silent
# substitution would change what the binaries and the manifest claim to be
NEUTTS_PINNED=4041ce56190932e061ba9103e3175ddc9f29e868
GGML_PINNED=d9fe7bff3d2bf4d077e25c654486d02c321734aa
neutts_rev=$(git -C "$NEUTTS_SRC" rev-parse HEAD 2>/dev/null || echo unknown)
[ "$neutts_rev" = "$NEUTTS_PINNED" ] ||
    { echo "$NEUTTS_SRC is at $neutts_rev, not the pinned $NEUTTS_PINNED" >&2; exit 1; }
ggml_rev=$(git -C "$NEUTTS_SRC/runtime/third_party/ggml" rev-parse HEAD 2>/dev/null || echo unknown)
[ "$ggml_rev" = "$GGML_PINNED" ] ||
    { echo "$NEUTTS_SRC/runtime/third_party/ggml is at $ggml_rev, not the pinned $GGML_PINNED" >&2; exit 1; }

for dir in "$TTS_BIN" "$NEUTTS_MODELS" "$NEUTTS_DATA"; do
    [ -d "$dir" ] || { echo "missing input directory $dir" >&2; exit 1; }
done
for name in thinksmart-ttsd thinksmart-ttsctl libneutts.so; do
    [ -x "$TTS_BIN/$name" ] || { echo "$TTS_BIN/$name is missing (build with tts/build-arm64.sh)" >&2; exit 1; }
done

# exactly these eleven licence texts of the runtime components, nothing else, no symlinks
license_names="arm-optimized-routines.txt ggml.txt ICU.txt jieba.txt llama.cpp.txt mecab.txt \
openjtalk_dic.txt openjtalk.txt pypinyin_dict.txt pypinyin.txt sentencepiece.txt"
for entry in "$NEUTTS_SRC/runtime/licenses"/* "$NEUTTS_SRC/runtime/licenses"/.[!.]* "$NEUTTS_SRC/runtime/licenses"/..?*; do
    [ -e "$entry" ] || [ -L "$entry" ] || continue
    [ ! -L "$entry" ] || { echo "$entry is a symlink" >&2; exit 1; }
    [ -f "$entry" ] || { echo "unexpected entry $entry" >&2; exit 1; }
    case " $license_names " in
        *" ${entry##*/} "*) ;;
        *) echo "unexpected licence file $entry" >&2; exit 1 ;;
    esac
done
for name in $license_names; do
    [ -s "$NEUTTS_SRC/runtime/licenses/$name" ] || { echo "$NEUTTS_SRC/runtime/licenses/$name is missing" >&2; exit 1; }
done

mkdir -p "$PARTS_DIR"
tmp=$(mktemp -d "$PARTS_DIR/.stage-tts.XXXXXX")
cleanup() {
    # only the scratch tree this script created in this run is removed; pre-existing data is never deleted
    [ -n "${tmp:-}" ] && [ -d "$tmp" ] && case $tmp in "$PARTS_DIR"/.stage-tts.*) rm -rf "$tmp" ;; esac
}
trap cleanup EXIT
mkdir -p "$tmp/tts/assets/data/base" "$tmp/tts/assets/data/english" "$tmp/tts/assets/licenses"

install -m 0755 "$TTS_BIN/thinksmart-ttsd" "$tmp/tts/thinksmart-ttsd"
install -m 0755 "$TTS_BIN/thinksmart-ttsctl" "$tmp/tts/thinksmart-ttsctl"
install -m 0755 "$TTS_BIN/libneutts.so" "$tmp/tts/libneutts.so"

# the fixed asset set: backbone and decoder from the pinned model distribution revision, the two product
# voices from the runtime source checkout, and only the Chinese/English share of neutts-data
install -m 0644 "$NEUTTS_MODELS/neutts-backbone-q8_0.gguf" "$tmp/tts/assets/neutts-backbone-q8_0.gguf"
install -m 0644 "$NEUTTS_MODELS/neutts-decoder-q8_0.gguf" "$tmp/tts/assets/neutts-decoder-q8_0.gguf"
install -m 0644 "$NEUTTS_SRC/neutts/voices/mei.mtv" "$tmp/tts/assets/mei.mtv"
install -m 0644 "$NEUTTS_SRC/neutts/voices/amelia.mtv" "$tmp/tts/assets/amelia.mtv"
install -m 0644 "$NEUTTS_DATA/zh_g2p.bin" "$tmp/tts/assets/data/zh_g2p.bin"
install -m 0644 "$NEUTTS_DATA/base/acronyms.txt" "$tmp/tts/assets/data/base/acronyms.txt"
install -m 0644 "$NEUTTS_DATA/english/acronyms.txt" "$tmp/tts/assets/data/english/acronyms.txt"

# licence and attribution texts: the NeuTTS Open License, the package and runtime notices, the per-voice
# attribution and exactly the eleven validated licence texts of the runtime components
install -m 0644 "$NEUTTS_SRC/LICENSE" "$tmp/tts/assets/.LICENSE"
install -m 0644 "$NEUTTS_SRC/THIRD_PARTY_NOTICES.md" "$tmp/tts/assets/THIRD_PARTY_NOTICES.md"
install -m 0644 "$NEUTTS_SRC/runtime/THIRD_PARTY_NOTICES.md" "$tmp/tts/assets/runtime.THIRD_PARTY_NOTICES.md"
install -m 0644 "$NEUTTS_SRC/neutts/voices/VOICES.md" "$tmp/tts/assets/VOICES.md"
for name in $license_names; do
    install -m 0644 "$NEUTTS_SRC/runtime/licenses/$name" "$tmp/tts/assets/licenses/$name"
done

# deterministic manifest: fixed key order, measured digests of the staged files
sha() { sha256sum "$tmp/tts/assets/$1" | cut -d' ' -f1; }
entry() { printf '    {"path": "%s", "sha256": "%s", "purpose": "%s", "license": "%s"}' "$1" "$(sha "$1")" "$2" "$3"; }
{
    printf '{\n'
    printf '  "format": 1,\n'
    printf '  "package": "thinksmart-tts",\n'
    printf '  "upstream": {\n'
    printf '    "neutts_revision": "%s",\n' "$neutts_rev"
    printf '    "ggml_revision": "%s",\n' "$ggml_rev"
    printf '    "model_revision": "0d00c58515ae2063ef41a9781a64005a0bab6ed0",\n'
    printf '    "license": "NeuTTS Open License v1.1"\n'
    printf '  },\n'
    printf '  "languages": ["zh", "en"],\n'
    printf '  "files": [\n'
    entry neutts-backbone-q8_0.gguf "NeuTTS Mini 1 backbone, q8_0 GGUF" "NeuTTS Open License v1.1; holds Qwen3-TTS text tokenizer parts under Apache 2.0"
    printf ',\n'
    entry neutts-decoder-q8_0.gguf "NeuTTS Mini 1 12 Hz speech decoder, q8_0 GGUF" "NeuTTS Open License v1.1; holds Qwen3-TTS tokenizer parts under Apache 2.0"
    printf ',\n'
    entry mei.mtv "Chinese voice mei (FLEURS excerpt, encoded)" "CC BY 4.0 recording, see VOICES.md"
    printf ',\n'
    entry amelia.mtv "English voice amelia (Common Voice excerpt, encoded)" "CC0 1.0 recording, see VOICES.md"
    printf ',\n'
    entry data/zh_g2p.bin "Chinese grapheme-to-phoneme data (jieba/pypinyin derived)" "see runtime.THIRD_PARTY_NOTICES.md"
    printf ',\n'
    entry data/base/acronyms.txt "shared acronym expansion table" "NeuTTS Open License v1.1"
    printf ',\n'
    entry data/english/acronyms.txt "English acronym expansion table" "NeuTTS Open License v1.1"
    printf '\n  ]\n'
    printf '}\n'
} > "$tmp/tts/assets/manifest.json"

version=v1-$(sha256sum "$tmp/tts/assets/manifest.json" | cut -d' ' -f1)
mv "$tmp/tts/assets/.LICENSE" "$tmp/tts/assets/$version.LICENSE"
mkdir "$tmp/tts/assets/$version" "$tmp/tts/assets/$version/data" \
    "$tmp/tts/assets/$version/data/base" "$tmp/tts/assets/$version/data/english"
for name in manifest.json neutts-backbone-q8_0.gguf neutts-decoder-q8_0.gguf mei.mtv amelia.mtv; do
    mv "$tmp/tts/assets/$name" "$tmp/tts/assets/$version/$name"
done
mv "$tmp/tts/assets/data/zh_g2p.bin" "$tmp/tts/assets/$version/data/zh_g2p.bin"
mv "$tmp/tts/assets/data/base/acronyms.txt" "$tmp/tts/assets/$version/data/base/acronyms.txt"
mv "$tmp/tts/assets/data/english/acronyms.txt" "$tmp/tts/assets/$version/data/english/acronyms.txt"
rmdir "$tmp/tts/assets/data/base" "$tmp/tts/assets/data/english" "$tmp/tts/assets/data"

# validate the finished temporary tree before anything is published
bash "$REPO/image/tts-image.sh" preflight "$tmp" "$version"

target=$PARTS_DIR/tts
if [ -e "$target" ] || [ -L "$target" ]; then
    if [ -d "$target" ] && [ ! -L "$target" ] && diff -r "$tmp/tts" "$target" >/dev/null 2>&1; then
        echo "$target is already identical to $version; kept as-is"
        exit 0
    fi
    backup=$PARTS_DIR/tts.backup.$(date +%Y%m%d-%H%M%S).$$
    while [ -e "$backup" ] || [ -L "$backup" ]; do backup=$backup.x; done
    mv "$target" "$backup"
    if mv "$tmp/tts" "$target"; then
        echo "staged $version in $target"
        echo "previous staging kept at $backup (delete it yourself when no longer needed)"
    else
        mv "$backup" "$target"
        echo "publish failed; the previous staging was restored" >&2
        exit 1
    fi
else
    mv "$tmp/tts" "$target"
    echo "staged $version in $target"
fi
echo "set in image/config.env: VOICE_TTS=1 TTS_MODEL_VERSION=$version"

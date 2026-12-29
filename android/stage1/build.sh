#!/usr/bin/env bash
# Android port, stage 1: builds the phone test APK on the phone itself, in Termux.
# Run it again after an error: it goes on from where it stopped.
# The game's code and ROM are not used. Do not share the APK (LICENSE).
#
# The tools can be named by environment variables, to try the script on a PC:
# CC CXX GLSLANG LIBCXX SR2_WORK
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
WORK=${SR2_WORK:-$HOME/sr2-build}
STEP="start"
IN_TERMUX=0
case "${PREFIX:-}" in *com.termux*) IN_TERMUX=1 ;; esac

say() { STEP=$1; printf '\n\033[1;32m== %s\033[0m\n' "$1"; }
trap 'printf "\n\033[1;31mSTOPPED at: %s\033[0m\nCopy the last 40 lines above and paste them to Claude.\n" "$STEP"' ERR

mkdir -p "$WORK/shaders" "$WORK/obj"

if [ "$IN_TERMUX" = 1 ]; then
    [ "$(uname -m)" = aarch64 ] || { echo "This needs a 64-bit ARM phone (found $(uname -m))"; exit 1; }
    say "1/5 Tools (the first time: some hundred MB to download)"
    # Only what is missing, so running this again is quick
    missing=()
    for t in clang:clang cmake:cmake ninja:ninja curl:curl unzip:unzip python3:python openssl:openssl-tool; do
        command -v "${t%%:*}" >/dev/null || missing+=("${t##*:}")
    done
    if [ ${#missing[@]} -gt 0 ]; then
        pkg install -y "${missing[@]}"
    fi
fi

. "$HERE/tools.sh"

say "2/5 The game's shaders, ray tracing off"
for f in r3d.vert r3d.frag ao.frag ao_apply.frag car_probe.frag alpha_taa.frag bloom.frag compose.frag compose.vert; do
    "$GLSLANG" -V --target-env vulkan1.2 --vn "spv_${f//./_}" -o "$WORK/shaders/$f.h" "$ROOT/src/video/shaders/$f"
done
for f in shadow.vert shadow.frag; do   # the port's own
    "$GLSLANG" -V --target-env vulkan1.2 --vn "spv_${f//./_}" -o "$WORK/shaders/$f.h" "$HERE/$f"
done

say "3/5 The test program"
FLAGS=(-O2 -fPIC -DVK_NO_PROTOTYPES -I"$ROOT/third_party/vulkan-headers/include" -I"$ROOT/third_party/volk")
$CC "${FLAGS[@]}" -c "$ROOT/third_party/volk/volk.c" -o "$WORK/obj/volk.o"
$CXX "${FLAGS[@]}" -std=c++20 -I"$WORK/shaders" -I"$SDL_INC" -c "$HERE/main.cpp" -o "$WORK/obj/main.o"
APK=$WORK/apk
rm -rf "$APK"
mkdir -p "$APK/lib/arm64-v8a"
cp "$SDL_LIB" "$LIBCXX" "$APK/lib/arm64-v8a/"
$CXX -shared -Wl,-soname,libmain.so -Wl,-z,max-page-size=16384 -Wl,--no-undefined "$WORK/obj/main.o" "$WORK/obj/volk.o" \
    "$SDL_LIB" -ldl -lm -o "$APK/lib/arm64-v8a/libmain.so"

say "4/5 The app's manifest"
python3 "$HERE/manifest.py" "$HERE/AndroidManifest.xml" "$APK/AndroidManifest.xml"

say "5/5 Packing and signing the APK"
OUT=$WORK/sr2-stage1.apk
LIBS=()
for f in "$APK"/lib/arm64-v8a/*.so; do LIBS+=("lib/arm64-v8a/${f##*/}=$f"); done
python3 "$HERE/package.py" "$WORK" "$OUT" "AndroidManifest.xml=$APK/AndroidManifest.xml" \
    "classes.dex=$HERE/sdl3-java.dex" "${LIBS[@]}"

printf '\n\033[1;32mBUILT: %s\033[0m\n' "$OUT"
if [ "$IN_TERMUX" = 1 ]; then
    if [ -d "$HOME/storage/downloads" ] && cp "$OUT" "$HOME/storage/downloads/sr2-stage1.apk"; then
        echo "Now open the Files app, then Downloads, and tap sr2-stage1.apk to install it."
    else
        echo "It could not be copied to Downloads. Run: termux-setup-storage   then this script again."
    fi
fi

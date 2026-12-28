#!/usr/bin/env bash
# Android port, stage 1: builds the phone test APK on the phone itself, in Termux.
# Run it again after an error: it goes on from where it stopped.
# The game's code and ROM are not used. Do not share the APK (LICENSE).
#
# The tools can be named by environment variables, to try the script on a PC:
# CC CXX GLSLANG D8 APKSIGNER KEYTOOL LIBCXX SR2_WORK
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
    say "1/7 Tools (the first time: about 250 MB to download, 1 GB on the phone)"
    # Only what is missing, so running this again is quick
    missing=()
    for t in clang:clang cmake:cmake ninja:ninja curl:curl unzip:unzip zip:zip python3:python; do
        command -v "${t%%:*}" >/dev/null || missing+=("${t##*:}")
    done
    # The Java tools by file, not by name: a phone can have other programs called java, d8 or apksigner,
    # which run on Android's own Java and crash
    JDK=$PREFIX/lib/jvm/java-21-openjdk/bin
    [ -x "$JDK/java" ] && [ -x "$JDK/keytool" ] || missing+=(openjdk-21)
    if [ ${#missing[@]} -gt 0 ]; then
        pkg install -y "${missing[@]}"
    fi
    # Copies of our own, so nothing already in Termux is replaced
    JARS=$WORK/tools$PREFIX/share/java
    if [ ! -f "$JARS/d8.jar" ] || [ ! -f "$JARS/apksigner.jar" ]; then
        mkdir -p "$WORK/tools"
        (cd "$WORK/tools" && apt-get download d8 apksigner)
        for deb in "$WORK"/tools/*.deb; do dpkg -x "$deb" "$WORK/tools"; done
        ls "$JARS/d8.jar" "$JARS/apksigner.jar"
    fi
    D8="$JDK/java -cp $JARS/d8.jar com.android.tools.r8.D8"
    APKSIGNER="$JDK/java -jar $JARS/apksigner.jar"
    KEYTOOL=$JDK/keytool
    "$JDK/java" -version 2>&1 | sed -n 1p
fi

CC=${CC:-clang}
CXX=${CXX:-clang++}
D8=${D8:-d8}
APKSIGNER=${APKSIGNER:-apksigner}
KEYTOOL=${KEYTOOL:-keytool}
LIBCXX=${LIBCXX:-${PREFIX:-/usr}/lib/libc++_shared.so}
# Four at a time: Android closes programs that take too much of the phone
JOBS=${JOBS:-4}

# fetch URL FILE SHA256
fetch() {
    if [ ! -f "$2" ] || ! echo "$3  $2" | sha256sum -c --status; then
        curl -fL --retry 5 --retry-delay 3 -o "$2.part" "$1"
        echo "$3  $2.part" | sha256sum -c --status || { echo "Damaged download: $1"; rm -f "$2.part"; return 1; }
        mv "$2.part" "$2"
    fi
}

say "2/7 SDL3 for Android (the official release, 17 MB)"
SDL=$WORK/sdl
fetch https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-devel-3.4.18-android.zip \
    "$WORK/sdl.zip" e09e4d6593335d089ba124375e8b8abd0fd75173dffcd2c17012b45af121d4e9
if [ ! -f "$SDL/ok" ]; then
    mkdir -p "$SDL"
    unzip -qo "$WORK/sdl.zip" -d "$SDL"
    unzip -qo "$SDL/SDL3-3.4.18.aar" -d "$SDL/aar"
    touch "$SDL/ok"
fi
SDL_INC=$SDL/aar/prefab/modules/SDL3-Headers/include
SDL_LIB=$SDL/aar/prefab/modules/SDL3-shared/libs/android.arm64-v8a/libSDL3.so

say "3/7 The game's shader compiler (glslang, some minutes the first time)"
if [ -z "${GLSLANG:-}" ]; then
    GLSLANG=$WORK/glslang/StandAlone/glslang
    if [ ! -x "$GLSLANG" ]; then
        # The options of the game's own CMakeLists.txt. glslang leaves out its program on Android
        # (CMake knows Termux as Android), so the system is given as Linux.
        cmake --fresh -DCMAKE_SYSTEM_NAME=Linux -G Ninja -S "$ROOT/third_party/glslang" -B "$WORK/glslang" -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DENABLE_OPT=OFF -DENABLE_HLSL=OFF \
            -DENABLE_GLSLANG_BINARIES=ON -DGLSLANG_TESTS=OFF -DBUILD_TESTING=OFF -DENABLE_SPVREMAPPER=OFF
        cmake --build "$WORK/glslang" --target glslang-standalone -j "$JOBS"
    fi
fi

say "4/7 The game's shaders, ray tracing off"
for f in r3d.vert r3d.frag ao.frag ao_apply.frag car_probe.frag alpha_taa.frag bloom.frag compose.frag compose.vert; do
    "$GLSLANG" -V --target-env vulkan1.2 --vn "spv_${f//./_}" -o "$WORK/shaders/$f.h" "$ROOT/src/video/shaders/$f"
done

say "5/7 The test program"
FLAGS=(-O2 -fPIC -DVK_NO_PROTOTYPES -I"$ROOT/third_party/vulkan-headers/include" -I"$ROOT/third_party/volk")
$CC "${FLAGS[@]}" -c "$ROOT/third_party/volk/volk.c" -o "$WORK/obj/volk.o"
$CXX "${FLAGS[@]}" -std=c++20 -I"$WORK/shaders" -I"$SDL_INC" -c "$HERE/main.cpp" -o "$WORK/obj/main.o"
APK=$WORK/apk
rm -rf "$APK"
mkdir -p "$APK/lib/arm64-v8a"
cp "$SDL_LIB" "$LIBCXX" "$APK/lib/arm64-v8a/"
$CXX -shared -Wl,-soname,libmain.so -Wl,-z,max-page-size=16384 -Wl,--no-undefined "$WORK/obj/main.o" "$WORK/obj/volk.o" \
    "$SDL_LIB" -ldl -lm -o "$APK/lib/arm64-v8a/libmain.so"

say "6/7 The APK"
python3 "$HERE/manifest.py" "$HERE/AndroidManifest.xml" "$APK/AndroidManifest.xml"
$D8 --release --min-api 29 --output "$APK" "$SDL/aar/classes.jar"
(cd "$APK" && zip -q base.apk AndroidManifest.xml classes.dex lib/arm64-v8a/*.so)

say "7/7 Signing"
KEY=$WORK/debug.keystore   # made here, kept, so that a newer APK installs over the older one
if [ ! -f "$KEY" ]; then
    "$KEYTOOL" -genkeypair -keystore "$KEY" -storepass android -keypass android -alias sr2 -keyalg RSA -keysize 2048 \
        -validity 10000 -dname "CN=SR2 phone test"
fi
OUT=$WORK/sr2-stage1.apk
$APKSIGNER sign --ks "$KEY" --ks-pass pass:android --key-pass pass:android --out "$OUT" "$APK/base.apk"
$APKSIGNER verify "$OUT"

printf '\n\033[1;32mBUILT: %s\033[0m\n' "$OUT"
if [ "$IN_TERMUX" = 1 ]; then
    if [ -d "$HOME/storage/downloads" ] && cp "$OUT" "$HOME/storage/downloads/sr2-stage1.apk"; then
        echo "Now open the Files app, then Downloads, and tap sr2-stage1.apk to install it."
    else
        echo "It could not be copied to Downloads. Run: termux-setup-storage   then this script again."
    fi
fi

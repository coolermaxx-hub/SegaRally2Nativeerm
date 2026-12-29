# Android port: SDL and the shader compiler, fetched and built once in $WORK.
# Read by stage1/build.sh and stage2/app.sh, which set ROOT, WORK and say().
CC=${CC:-clang}
CXX=${CXX:-clang++}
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

say "SDL3 for Android (the official release, 17 MB)"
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

say "The game's shader compiler (glslang, some minutes the first time)"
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

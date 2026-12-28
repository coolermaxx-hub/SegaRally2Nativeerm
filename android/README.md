# Android port (unofficial, modified version)

These files were added to [snicolast/SegaRally2Native](https://github.com/snicolast/SegaRally2Native).
The game's PC port is by snicolast; the [LICENSE](../LICENSE) of the project applies here too.
**Do not share the APKs**, and never put the ROM, or anything generated from it, in a repository.

## Stage 1: the phone test

`stage1/` is a small test app with no game code and no ROM. It asks the phone for the Vulkan device,
features and descriptor arrays of `src/video/vk_presenter.cpp` and `src/video/r3d_renderer.cpp`, compiles the
game's own shaders (ray tracing off), draws a made-up scene with them and shows the FPS and any error.

It is built on the phone, in Termux: `bash android/stage1/build.sh`

No file of the Windows game is changed by it.

`stage1/sdl3-java.dex` is the Java part of SDL 3.4.18 (`classes.jar` in the official `SDL3-devel-3.4.18-android.zip`;
zlib license, see https://github.com/libsdl-org/SDL/blob/release-3.4.18/LICENSE.txt), converted with
`d8 --release --min-api 29`. It has nothing of the game. It is here because Termux's Java does not run on some phones.

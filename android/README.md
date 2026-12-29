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

### Quick shadows

The game draws its sun shadow map with `r3d.frag`, all of its lighting included, and keeps only the depth. On a phone's
GPU that was most of the frame. The test sorts the triangles instead (`Renderer::sort_shadows` in `stage1/main.cpp`):
solid ones need no fragment shader, cut-out ones only `stage1/shadow.frag`, and the rare rest are drawn as the game does.
The picture is the same. The app compares both, then runs a demo at the sharpest size that reached 60 FPS.

`stage1/sdl3-java.dex` is the Java part of SDL 3.4.18 (`classes.jar` in the official `SDL3-devel-3.4.18-android.zip`;
zlib license, see https://github.com/libsdl-org/SDL/blob/release-3.4.18/LICENSE.txt), converted with
`d8 --release --min-api 29`. It has nothing of the game. It is here because Termux's Java does not run on some phones.

## Stage 2: the game itself (started)

First step, `bash android/stage2/check.sh`: it turns your own `srally2.zip` (in the phone's Downloads) into C++ and
compiles it, to see whether the phone can. It does not start the game. Everything it makes is in `data/`, `build/`
and `out/`, which git ignores: **never commit or send them**.

Second step, `bash android/stage2/run.sh`: builds the emulation with no picture and no sound output (`headless.cpp`,
with `stubs.cpp` and `android/compat/windows.h` standing in for what is Windows-only), runs about a minute of the game
at full speed and reports how fast the phone does it.

Third step, `bash android/stage2/app.sh`: the game as an app, `sr2-forest.apk`, put in Downloads to install. It
starts straight in a practice race on FOREST (the start and the selects run unseen) and again there when a race is
over. The APK holds code and data made from your ROM: **it is for your own phone only, never share it**.

- Left side of the screen: put a finger down and slide it to steer. Right side: the lower part is the accelerator, the
  upper part the brake. Top middle: the view. A gamepad works too (left stick, triggers).
- Back closes it and copies a short report (speeds, errors; the game's addresses hidden) to the clipboard. After a
  crash the next start copies one.
- `android/app/` is what replaces Windows' part: `main.cpp` (for `app.cpp`), `vk_presenter_android.cpp`,
  `audio_android.cpp`. The renderer, the runtime and the sound are the project's own files, unchanged. Ray tracing,
  sun shadows, reflections, bloom and frame interpolation are off for now, and the picture is 67% of the screen's size.

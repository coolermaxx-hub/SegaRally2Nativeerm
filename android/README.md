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

Third step, `bash android/stage2/app.sh`: the game as an app, `sr2.apk`, put in Downloads to install. The APK holds
code and data made from your ROM: **it is for your own phone only, never share it**.

- It is the project's own menu (`src/ui/frontend.cpp`), with what a phone has no use for left out: PLAY (the arcade game),
  QUICK RACE (any course, FOREST too, and any car), OPTIONS, RECORDS, and the pause. The menu's pictures come from the
  project's HD pack, fetched once by the script as the Windows build does.
- Touch: the left thumb slides to steer, the right one has GAS, BRAKE and HAND BRAKE, + and - with manual gears, VIEW
  at the top right and the pause at the top left. In the menus, tap; slide to move a long list.
- A gamepad (a Backbone, for one) works the menus and the race as on Windows, with its buttons in OPTIONS > CONTROLS.
  The touch controls go away when it is used and come back with a touch. One without motors: the phone vibrates.
- Back pauses the race; in the main menu, twice, it closes the game and copies a short report (speeds, errors; the
  game's addresses hidden) to the clipboard. After a crash the next start copies one.
- The foot of the pause menu tells how fast the last ten seconds were drawn: images a second, the game's own speed, the
  graphics chip's and the processor's time for an image (the longest), and the size the 3D was drawn at.
- `android/app/` is what replaces Windows' part: `main.cpp` (for `app.cpp`), `scenes.h`, `touch_controls.cpp`,
  `ui_android.cpp` (letters by stb_truetype for GDI's, pictures by SDL), `vk_presenter_android.cpp`,
  `audio_android.cpp`, `report.cpp`. The renderer, the runtime and the sound are the project's own files, unchanged;
  the menu has small additions behind `phone` and `_WIN32`, the renderer has `set_light` (below). Ray tracing, DLSS,
  wheels and telemetry are off. The picture starts at 67% of the screen's size with the heavier effects off:
  OPTIONS > DISPLAY and GRAPHICS change that.
- `pacing.h` and `vsync.cpp` time the images: with MOTION SMOOTH (from the start) the 3D is drawn between the game's 57.5
  frames too, evenly on the screen's own refreshes: each of them where the phone can (120 a second), else every second one.
  When images still come late, the 3D alone is drawn smaller for a while, down to 60%, and grows back.
  An image is prepared while the one before is still drawn, and each is meant for one refresh of the screen where the phone
  can do that (`VK_GOOGLE_display_timing`): as soon as nearly all of them can make it.
- HD HUD and HD LIVERIES are on: the project's HD pack is inside the APK, its largest pictures at half their size.

### What the renderer does differently on a phone

`R3DRenderer::set_light` (`src/video/r3d_renderer.cpp`), which nothing on Windows calls:

- The sun's shadows as in stage 1: solid triangles with no fragment shader, cut-out ones with `android/app/shadow.frag`,
  which reads the texture's alpha alone, and a map of 2048x2048.
- Surfaces without holes are drawn first, with a version of `r3d.frag` that never discards a pixel (`SOLID`), so that
  the graphics chip leaves out what is hidden behind them before shading it. The picture is the same.
- The game's textures are read four texels at a time, with no whole-number divisions and no tables
  (`android/app/light_texture.glsl`): the same picture in about half the work for each pixel. Two samples at most along a
  slanting surface, and the light of the effects that are off is left out of the shaders (`set_light_more`).
- The drifting banks in the fog, which are noise worked out for every pixel, come from a small picture of random numbers
  (`light_noise`), as the dust's billows do.
- The last pass (`android/app/compose_light.frag`) looks for the HUD's letters and pictures only where there are some
  (`mark_cells` in `scenes.h`), and for the 2D layers behind the 3D only where they show. With BLOOM, HDR, SHARPEN, FXAA or
  SPEED BLUR on it is the project's own pass again, without its smoothing of 2D art.
- DUST ENHANCED (on from the start) is drawn by shaders of its own, `android/app/dust.vert` and `dust.frag`: the light, fog
  and haze once for each puff, the billows from a small picture of noise, and fewer puffs, each thicker.
- Nothing is written to memory that is not used afterwards (the bloom's source, with BLOOM off).
- What the processor writes for each image has two copies (`begin_image`), for the image being drawn and the next one.

`third_party/stb/stb_truetype.h` is by Sean Barrett (public domain or MIT, see its end).

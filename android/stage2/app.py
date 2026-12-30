#!/usr/bin/env python3
"""Android port, stage 2, third step: the game as an app (called by app.sh).

usage: app.py PROJECT_FOLDER WORK_FOLDER ART_FOLDER SDL_INCLUDE SDL_LIB LIBCXX GLSLANG OUT.apk

The APK holds the game's code and data made from your ROM: it is for this phone only.
"""
import glob
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
from check import JOBS, stop  # noqa: E402
from run import OUT, SOURCES, build, link  # noqa: E402

DRAWING = [f"src/video/{n}.cpp" for n in ("r3d_renderer r3d_raytrace r3d_scene r3d_world r3d_screen texture_pack "
                                          "pack2d dlss_stub").split()]
MENUS = ([f"src/ui/{n}.cpp" for n in "frontend frontend_settings menu_music achievement_toast".split()]
         + [f"src/video/{n}.cpp" for n in "ui_overlay picture_reader".split()]
         + [f"src/runtime/{n}.cpp" for n in "gamepad bindings app_input pad_rumble settings_bridge".split()])
APP = [f"android/app/{n}.cpp" for n in "main report touch_controls ui_android vk_presenter_android audio_android".split()]
DATA = "crom banked_crom vrom sound_program sound_samples drive_program".split()
MORE_DATA = "dsb_program dsb_mpeg".split()   # (the music board's, when the ROM has them)


def shaders(glslang):
    """The renderer's shaders as headers; the ray tracing ones too, which it names but never uses here"""
    folder, src = OUT + "/shaders", "src/video/shaders/"
    os.makedirs(folder, exist_ok=True)
    own = ["android/app/touch.vert", "android/app/touch.frag"]
    jobs = [(os.path.basename(f), f, []) for f in glob.glob(src + "*.vert") + glob.glob(src + "*.frag") + own]
    jobs += [(n.replace(".", "_rt."), src + n, ["-DRAY_TRACING"]) for n in "r3d.vert r3d.frag ao.frag car_probe.frag".split()]
    newest = max(os.path.getmtime(f) for f in glob.glob(src + "*") + own)

    def one(job):
        name, source, flags = job
        header = f"{folder}/{name}.h"
        if os.path.exists(header) and os.path.getmtime(header) > newest:
            return None
        done = subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", *flags, "--vn", "spv_" + name.replace(".", "_"),
                               "-o", header + ".part", source], capture_output=True, text=True)
        if done.returncode != 0:
            return f"{name}: {done.stdout[-600:]}{done.stderr[-300:]}"
        os.replace(header + ".part", header)
        return None

    with ThreadPoolExecutor(JOBS) as pool:
        for error in pool.map(one, jobs):
            if error:
                stop("a shader did not compile. Paste this:\n  " + error)
    return folder


def main():
    root, work, art, sdl_include, sdl_lib, libcxx, glslang, apk = (os.path.abspath(a) for a in sys.argv[1:9])
    os.chdir(root)
    for name in DATA:
        if not os.path.exists(f"data/{name}.bin"):
            stop(f"data/{name}.bin is missing")

    print("\n== The shaders", flush=True)
    folder = shaders(glslang)
    print("\n== The app (some minutes the first time)", flush=True)
    more = ["-DVK_NO_PROTOTYPES", "-DSR2_APP", "-D__popcnt=__builtin_popcount", "-Ithird_party/stb", "-I" + folder,
            "-I" + sdl_include]
    own = DRAWING + MENUS + APP + ["android/stage2/stubs.cpp", "third_party/volk/volk.c"]
    objects = build(SOURCES + own, {s: more for s in own}, sorted(glob.glob(folder + "/*.h")) + sorted(glob.glob("android/app/*.h")))

    print("\n== Packing and signing (it stays on this phone)", flush=True)
    files = work + "/apk-game"
    os.makedirs(files, exist_ok=True)
    library = files + "/libmain.so"
    link(["-shared", "-Wl,-soname,libmain.so", "-Wl,-z,max-page-size=16384", "-Wl,--no-undefined", *objects, sdl_lib,
          "-ldl", "-lm", "-o", library])
    stage1 = "android/stage1/"
    subprocess.run([sys.executable, stage1 + "manifest.py", "android/app/AndroidManifest.xml", files + "/AndroidManifest.xml"],
                   check=True)
    items = [f"AndroidManifest.xml={files}/AndroidManifest.xml", f"classes.dex={stage1}sdl3-java.dex",
             f"lib/arm64-v8a/libmain.so={library}", f"lib/arm64-v8a/libSDL3.so={sdl_lib}",
             f"lib/arm64-v8a/libc++_shared.so={libcxx}"]
    items += [f"assets/data/{n}.bin=data/{n}.bin" for n in DATA + MORE_DATA if os.path.exists(f"data/{n}.bin")]
    items += [f"assets/{f}={f}" for f in sorted(glob.glob("third_party/fonts/*.ttf") + glob.glob("third_party/fonts/OFL-*.txt"))]
    # The menus' pictures (the project's HD pack): the pictures it cannot find it does without
    for f in sorted(glob.glob(art + "/res/**/*.png", recursive=True)):
        items.append(f"assets/{os.path.relpath(f, art)}={f}")
    items.append("assets/LICENSE=LICENSE")
    subprocess.run([sys.executable, stage1 + "package.py", work, apk, *items], check=True)
    if shutil.disk_usage(work).free < 1 << 30:
        print("(less than 1 GB is free on the phone)")


if __name__ == "__main__":
    main()

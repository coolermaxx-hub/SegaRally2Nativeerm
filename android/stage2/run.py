#!/usr/bin/env python3
"""Android port, stage 2, second step: link the game without picture and sound, and run it.

usage: run.py PROJECT_FOLDER   (after check.py, which compiled the game's code)

The summary at the end is safe to paste: speeds and messages with the game's
addresses hidden. The full log (out/headless.log) stays on the phone.
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
from check import compile_one, safe, stop  # noqa: E402

RUNTIME = ("runtime game_hooks eeprom inputs jtag link_board scsi53c810 drive_board ffb_model stats options "
           "disk_writer scene_record").split()
SOURCES = ([f"src/runtime/{n}.cpp" for n in RUNTIME]
           + [f"src/audio/{n}.cpp" for n in "audio_stream dsb2 scsp sound_board".split()]
           + [f"src/video/{n}.cpp" for n in "tilegen r3d_state r3d_dust text_hd sky_pack".split()]
           + ["android/stage2/headless.cpp", "android/stage2/stubs.cpp"])
FRAMES = 3600   # about a minute of the game


def main():
    os.chdir(os.path.abspath(sys.argv[1]))
    gen = os.environ.get("SR2_GEN", "build/gen")
    out = "build/stage2"
    os.makedirs(out + "/musashi", exist_ok=True)
    os.makedirs("out", exist_ok=True)
    cc = os.environ.get("CC", "clang")
    cxx = os.environ.get("CXX", "clang++")
    host = os.environ.get("HOSTCC", cc)   # (another one to try the build away from the phone)

    print("\n== Building the game's surroundings (a few minutes the first time)", flush=True)
    m68kmake = out + "/m68kmake"
    if not os.path.exists(out + "/musashi/m68kops.c"):
        subprocess.run([host, "-O1", "-w", "third_party/musashi/m68kmake.c", "-o", m68kmake], check=True)
        subprocess.run([os.path.abspath(m68kmake), out + "/musashi/", "third_party/musashi/m68k_in.c"],
                       check=True, stdout=subprocess.DEVNULL)

    includes = ["-Iandroid/compat", "-Isrc/runtime", "-I" + gen, "-Ithird_party/vulkan-headers/include",
                "-Ithird_party/volk", "-Ithird_party/minimp3", "-Ithird_party/musashi", "-Ithird_party/z80",
                f"-I{out}/musashi"]
    common = ["-O2", "-w", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv", "-fno-caret-diagnostics"]
    c_sources = ["third_party/musashi/m68kcpu.c", "third_party/musashi/m68kdasm.c",
                 "third_party/musashi/softfloat/softfloat.c", f"{out}/musashi/m68kops.c", "third_party/z80/z80.c"]
    objects = []
    for n, source in enumerate(SOURCES + c_sources, 1):
        obj = f"{out}/{os.path.basename(source)}.o"
        compiler = ["-std=c++20"] if source.endswith(".cpp") else []
        flags = compiler + common + includes
        os.environ["CXX"] = cxx if source.endswith(".cpp") else cc   # (compile_one takes its compiler there)
        _, _, code, errors = compile_one(source, obj, flags)
        print(f"  {n}/{len(SOURCES) + len(c_sources)}  {os.path.basename(source)}  {'ok' if code == 0 else 'FAILED'}",
              flush=True)
        if code != 0:
            stop(f"{source} did not compile:\n  " + "\n  ".join(errors[:5]))
        objects.append(obj)
    os.environ["CXX"] = cxx

    # The game's code, as check.py left it: the newest object of each file
    game = []
    for name in sorted(n[:-4] for n in os.listdir(gen) if n.endswith(".cpp")):
        found = [f"build/stage2-obj/{f}" for f in os.listdir("build/stage2-obj")
                 if re.fullmatch(re.escape(name) + r"-[0-9a-f]{12}\.o", f)]
        if not found:
            stop(f"{name} is not compiled")
        game.append(max(found, key=os.path.getmtime))

    program = out + "/headless"
    link = [cxx, *objects, *game, "-o", program, "-pthread", *os.environ.get("LDFLAGS", "").split()]
    result = subprocess.run(link, capture_output=True, text=True)
    if result.returncode != 0:
        stop("linking failed:\n  " + "\n  ".join(safe(line) for line in result.stderr.splitlines()[:15]))
    if os.environ.get("SR2_BUILD_ONLY"):
        return

    print(f"\n== Running {FRAMES} frames of the game, no picture, no sound (keep Termux open)", flush=True)
    lines, speeds = [], []
    limit = int(os.environ.get("SR2_TIMEOUT", "600"))
    p = subprocess.Popen(["timeout", str(limit), os.path.abspath(program), str(FRAMES)], stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, errors="replace")
    with open("out/headless.log", "w") as log:
        for line in p.stdout:
            log.write(line)
            line = line.rstrip()
            lines.append(line)
            speed = re.match(r"\s*frame (\d+) .* (\d+) fps$", line)
            if speed:
                speeds.append(int(speed[2]))
                print(f"  frame {speed[1]}: {speed[2]} a second", flush=True)
    code = p.wait()

    ended = {0: "finished normally", 124: f"stopped after {limit} s"}.get(code, f"ended with code {code}")
    print("\n======== COPY FROM HERE ========")
    print("SR2 stage 2, no-picture run")
    print(f"{ended}; {len(speeds) * 60} frames counted (the game needs 58 a second)")
    if speeds[1:]:
        rest = sorted(speeds[1:])   # the first count includes the start
        print(f"frames a second: lowest {rest[0]}, middle {rest[len(rest) // 2]}, highest {rest[-1]}")
    notable = [x for x in lines if re.search(r"(?i)boot|restart|unexpected|cannot|missing|not found|error|unknown", x)]
    for x in notable[:10]:
        print("  " + safe(x))
    if code != 0:
        print("  last lines:")
        for x in lines[-6:]:
            print("    " + safe(x))
    print("======== TO HERE ========")
    sys.exit(0 if code == 0 else 1)


main()

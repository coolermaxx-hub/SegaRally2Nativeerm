#!/usr/bin/env python3
"""Android port, stage 2, second step: link the game without picture and sound, and run it.

usage: run.py PROJECT_FOLDER   (after check.py, which compiled the game's code)

The summary at the end is safe to paste: speeds and messages with the game's
addresses hidden. The full log (out/headless.log) stays on the phone.
"""
import glob
import hashlib
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.dont_write_bytecode = True
from check import JOBS, compile_one, safe, stop  # noqa: E402

RUNTIME = ("runtime game_hooks eeprom inputs jtag link_board scsi53c810 drive_board ffb_model stats options "
           "disk_writer scene_record").split()
SOURCES = ([f"src/runtime/{n}.cpp" for n in RUNTIME]
           + [f"src/audio/{n}.cpp" for n in "audio_stream dsb2 scsp sound_board".split()]
           + [f"src/video/{n}.cpp" for n in "tilegen r3d_state r3d_dust text_hd sky_pack".split()])
FRAMES = 3600   # about a minute of the game


OUT = "build/stage2"


def tools():
    cc = os.environ.get("CC", "clang")
    return cc, os.environ.get("CXX", "clang++"), os.environ.get("HOSTCC", cc)   # (the last to try this on a PC)


def build(sources, more_flags={}, more_headers=()):
    """The objects of these sources and of the sound board's two processors, compiled where needed"""
    gen = os.environ.get("SR2_GEN", "build/gen")
    cc, cxx, host = tools()
    os.makedirs(OUT + "/musashi", exist_ok=True)
    os.makedirs("out", exist_ok=True)
    m68kmake = OUT + "/m68kmake"
    if not os.path.exists(OUT + "/musashi/m68kops.c"):
        subprocess.run([host, "-O1", "-w", "third_party/musashi/m68kmake.c", "-o", m68kmake], check=True)
        subprocess.run([os.path.abspath(m68kmake), OUT + "/musashi/", "third_party/musashi/m68k_in.c"],
                       check=True, stdout=subprocess.DEVNULL)

    includes = ["-Iandroid/compat", "-Isrc/runtime", "-Isrc/video", "-I" + gen, "-Ithird_party/vulkan-headers/include",
                "-Ithird_party/volk", "-Ithird_party/minimp3", "-Ithird_party/musashi", "-Ithird_party/z80",
                f"-I{OUT}/musashi"]
    # -fsigned-char: char is signed on PCs, not on phones
    common = ["-O2", "-w", "-fPIC", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv", "-fsigned-char",
              "-fno-caret-diagnostics"]
    c_sources = ["third_party/musashi/m68kcpu.c", "third_party/musashi/m68kdasm.c",
                 "third_party/musashi/softfloat/softfloat.c", f"{OUT}/musashi/m68kops.c", "third_party/z80/z80.c"]
    # Compiled again only when something it is made from changed
    base = hashlib.sha256()
    for header in sorted(glob.glob("src/**/*.h", recursive=True) + glob.glob("android/compat/*.h")
                         + glob.glob("third_party/musashi/*.[ch]") + [gen + "/fns.h"]):
        with open(header, "rb") as f:
            base.update(f.read())
    objects, todo = [], []
    for source in [*sources, *c_sources]:
        cpp = source.endswith(".cpp")
        flags = (["-std=c++20"] if cpp else []) + common + includes
        key = base.copy()
        if source in more_flags:   # (the app's own files: what they need besides)
            flags = flags + more_flags[source]
            for header in more_headers:
                with open(header, "rb") as f:
                    key.update(f.read())
        key.update(" ".join(flags).encode())
        with open(source, "rb") as f:
            key.update(f.read())
        obj = f"{OUT}/{os.path.basename(source)}-{key.hexdigest()[:12]}.o"
        objects.append(obj)
        if not os.path.exists(obj):
            todo.append((source, obj, flags, cxx if cpp else cc))
    with ThreadPoolExecutor(JOBS) as pool:
        futures = {pool.submit(compile_one, *job): job[0] for job in todo}
        for n, done in enumerate(as_completed(futures), 1):
            _, _, code, errors = done.result()
            name = os.path.basename(futures[done])
            print(f"  {n}/{len(todo)}  {name}  {'ok' if code == 0 else 'FAILED'}", flush=True)
            if code != 0:
                pool.shutdown(cancel_futures=True)
                stop(f"{name} did not compile. Paste this:\n  " + "\n  ".join(errors[:8] or [f"code {code}"]))
    return objects + game_objects(gen)


def game_objects(gen):
    """The game's code, as check.py left it: the newest object of each file"""
    game = []
    for name in sorted(n[:-4] for n in os.listdir(gen) if n.endswith(".cpp")):
        found = [f"build/stage2-obj/{f}" for f in os.listdir("build/stage2-obj")
                 if re.fullmatch(re.escape(name) + r"-[0-9a-f]{12}\.o", f)]
        if not found:
            stop(f"{name} is not compiled")
        game.append(max(found, key=os.path.getmtime))
    return game


def link(arguments):
    result = subprocess.run([tools()[1], *arguments, *os.environ.get("LDFLAGS", "").split()], capture_output=True, text=True)
    if result.returncode != 0:
        stop("linking failed:\n  " + "\n  ".join(safe(line) for line in result.stderr.splitlines()[:15]))


def main():
    os.chdir(os.path.abspath(sys.argv[1]))
    print("\n== Building the game's surroundings (a few minutes the first time)", flush=True)
    objects = build(SOURCES + ["android/stage2/headless.cpp", "android/stage2/stubs.cpp"])
    program = OUT + "/headless"
    link([*objects, "-o", program, "-pthread"])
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


if __name__ == "__main__":
    main()

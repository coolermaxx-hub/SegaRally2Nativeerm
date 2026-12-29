#!/usr/bin/env python3
"""Android port, stage 2, first step: extract, recompile and compile the game's code.

usage: check.py PROJECT_FOLDER [srally2.zip]

What it prints at the end is safe to paste: counts, times and sizes, and error
messages without any line of the code made from the ROM. The full logs stay on
the phone. Run it again after a stop: files already compiled are kept.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

JOBS = int(os.environ.get("JOBS", "3"))   # Android closes programs that take too much memory


def stop(message):
    print("\nSTOPPED: " + message)
    sys.exit(1)


def run(step, *cmd):
    print(f"\n== {step}", flush=True)
    start = time.time()
    if subprocess.run(cmd).returncode != 0:
        stop(f"{step} failed. Paste the last 30 lines.")
    return time.time() - start


def safe(text):
    """An error message without the game's addresses"""
    return re.sub(r"(fn_|L_|0x)[0-9A-Fa-f]{4,}|\b[0-9A-F]{8}\b", lambda m: (m[1] or "") + "X", text)[:200]


def compile_one(source, obj, flags, compiler=None):
    """(seconds, peak MB, return code, error lines)"""
    log = obj + ".log"
    start = time.time()
    with open(log, "wb") as out:
        p = subprocess.Popen([compiler or os.environ.get("CXX", "clang++"), *flags, "-c", source, "-o", obj + ".part"],
                             stdout=out, stderr=out)
        _, status, used = os.wait4(p.pid, 0)
        p.returncode = os.waitstatus_to_exitcode(status)
    errors = []
    if p.returncode != 0:
        with open(log, errors="replace") as f:
            errors = [safe(line[line.index("error:"):].strip()) for line in f if "error:" in line]
    else:
        os.replace(obj + ".part", obj)
    return time.time() - start, used.ru_maxrss // 1024, p.returncode, errors


def main():
    root = os.path.abspath(sys.argv[1])
    zip_path = sys.argv[2] if len(sys.argv) > 2 else ""
    os.chdir(root)
    gen = os.environ.get("SR2_GEN", "build/gen")
    times = {}
    if "SR2_GEN" not in os.environ:   # (SR2_GEN: to try this without a ROM)
        if not (os.path.exists("data/crom.bin") and os.path.exists("data/drive_program.bin")):
            times["extract"] = run("1/3 Reading your ROM", sys.executable, "tools/romtool.py", zip_path, "data")
        times["recompile"] = run("2/3 Turning the game's program into C++", sys.executable, "tools/recomp.py",
                                 "data/crom.bin", gen)

    print(f"\n== 3/3 Compiling, {JOBS} files at a time (this is the long part)", flush=True)
    sources = sorted(os.path.join(gen, n) for n in os.listdir(gen) if n.endswith(".cpp"))
    if not sources:
        stop("no code was made")
    obj_dir = "build/stage2-obj"
    os.makedirs(obj_dir, exist_ok=True)
    # As CMakeLists.txt builds it with clang for Windows
    flags = ["-std=c++20", "-O2", "-fPIC", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv", "-w",
             "-fno-caret-diagnostics", "-Isrc/runtime", "-I" + gen]
    common = hashlib.sha256(" ".join(flags).encode())
    for header in (os.path.join(gen, "fns.h"), "src/runtime/ppc_rt.h", "src/runtime/game_hooks.h"):
        with open(header, "rb") as f:
            common.update(f.read())
    jobs = []
    for source in sources:
        key = common.copy()
        with open(source, "rb") as f:
            key.update(f.read())
        name = os.path.basename(source)[:-4]
        jobs.append((source, os.path.join(obj_dir, f"{name}-{key.hexdigest()[:12]}.o")))
    todo = [j for j in jobs if not os.path.exists(j[1])]
    print(f"{len(jobs)} files, {len(jobs) - len(todo)} already compiled", flush=True)

    start, peak, slowest, failed = time.time(), 0, 0.0, []
    with ThreadPoolExecutor(JOBS) as pool:
        futures = {pool.submit(compile_one, s, o, flags): (s, o) for s, o in todo}
        for n, done in enumerate(as_completed(futures), 1):
            seconds, mb, code, errors = done.result()
            peak, slowest = max(peak, mb), max(slowest, seconds)
            if code != 0:
                failed.append(futures[done])
            left = (time.time() - start) / n * (len(todo) - n)
            print(f"  {n}/{len(todo)}  {seconds:5.0f} s  {mb:5d} MB  {'ok' if code == 0 else 'FAILED'}"
                  f"   about {left / 60:.0f} min left", flush=True)
    errors, still = [], 0
    for source, obj in failed:   # again, one at a time: several at once may have run out of memory
        print("  trying a failed file again, alone", flush=True)
        seconds, mb, code, lines = compile_one(source, obj, flags)
        peak, slowest = max(peak, mb), max(slowest, seconds)
        if code != 0:
            still += 1
            errors += lines or [f"the compiler stopped with code {code} and no message (-9: out of memory)"]
    times["compile"] = time.time() - start

    memory = 0
    with open("/proc/meminfo") as f:
        for line in f:
            if line.startswith("MemTotal:"):
                memory = int(line.split()[1]) / 1048576
    size = sum(os.path.getsize(s) for s in sources) / 1e6
    objects = sum(os.path.getsize(o) for _, o in jobs if os.path.exists(o)) / 1e6
    print("\n======== COPY FROM HERE ========")
    print("SR2 stage 2, build check")
    print(f"files {len(jobs)} ({size:.0f} MB of C++), compiled now {len(todo)}, FAILED {still}")
    print("times: " + ", ".join(f"{k} {v / 60:.1f} min" for k, v in times.items()))
    print(f"slowest file {slowest:.0f} s, most memory for one file {peak} MB, phone has {memory:.1f} GB")
    print(f"objects {objects:.0f} MB, free space {shutil.disk_usage('.').free / 1e9:.0f} GB")
    for line in sorted(set(errors))[:12]:
        print("  " + line)
    print("======== TO HERE ========")
    sys.exit(1 if still else 0)


if __name__ == "__main__":
    main()

#!/usr/bin/env bash
# Android port, stage 2, first step: can this phone build the game's code?
# Turns your own srally2.zip into C++ and compiles it. Nothing is started yet.
# The ROM and all that comes from it stay on the phone (never commit or send them).
#
#   bash android/stage2/check.sh [path to srally2.zip]
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
ZIP=${1:-}

need=()
command -v clang++ >/dev/null || need+=(clang)
command -v python3 >/dev/null || need+=(python)
if [ ${#need[@]} -gt 0 ]; then pkg install -y "${need[@]}"; fi

if [ ! -f "$ROOT/data/crom.bin" ] || [ ! -f "$ROOT/data/drive_program.bin" ]; then
    if [ -z "$ZIP" ]; then
        for f in "$HOME"/storage/downloads/[Ss][Rr]ally2*.zip "$HOME"/srally2*.zip; do
            [ -f "$f" ] && ZIP=$f && break
        done
    fi
    if [ -z "$ZIP" ] || [ ! -f "$ZIP" ]; then
        echo "srally2.zip not found. Put your own copy in the phone's Downloads folder, then run this again."
        exit 1
    fi
fi

# Keep the phone awake while it compiles
command -v termux-wake-lock >/dev/null && { termux-wake-lock || true; }
rc=0
python3 "$HERE/check.py" "$ROOT" "$ZIP" || rc=$?
if [ "$rc" = 0 ] && [ "${SR2_RUN:-}" = 1 ]; then python3 "$HERE/run.py" "$ROOT" || rc=$?; fi
command -v termux-wake-unlock >/dev/null && { termux-wake-unlock || true; }
exit $rc

#!/usr/bin/env bash
# Android port, stage 2, third step: builds the game as an app on the phone,
# from your own srally2.zip. It starts straight in a practice race on FOREST.
#   bash android/stage2/app.sh [path to srally2.zip]
# The APK holds code and data made from the ROM: never share it (LICENSE).
set -euo pipefail

S2=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$S2/../.." && pwd)
HERE=$ROOT/android/stage1
WORK=${SR2_WORK:-$HOME/sr2-build}
STEP="start"
say() { STEP=$1; printf '\n\033[1;32m== %s\033[0m\n' "$1"; }
trap 'printf "\n\033[1;31mSTOPPED at: %s\033[0m\nCopy the last 40 lines above and paste them to Claude.\n" "$STEP"' ERR

mkdir -p "$WORK"
say "The game's code"
bash "$S2/check.sh" "$@"
if ! command -v openssl >/dev/null; then pkg install -y openssl-tool; fi
. "$HERE/tools.sh"

STEP="the app"
command -v termux-wake-lock >/dev/null && { termux-wake-lock || true; }
OUT=$WORK/sr2-forest.apk
rc=0
python3 "$S2/app.py" "$ROOT" "$WORK" "$SDL_INC" "$SDL_LIB" "$LIBCXX" "$GLSLANG" "$OUT" || rc=$?
command -v termux-wake-unlock >/dev/null && { termux-wake-unlock || true; }
[ "$rc" = 0 ] || exit "$rc"

printf '\n\033[1;32mBUILT: %s\033[0m\n' "$OUT"
if [ -d "$HOME/storage/downloads" ]; then
    cp "$OUT" "$HOME/storage/downloads/sr2-forest.apk"
    echo "Now open the Files app, then Downloads, and tap sr2-forest.apk to install it."
    echo "It is made from your ROM: keep it on this phone, never share it."
else
    echo "It could not be copied to Downloads. Run: termux-setup-storage   then this script again."
fi

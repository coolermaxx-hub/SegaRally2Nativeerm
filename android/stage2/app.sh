#!/usr/bin/env bash
# Android port, stage 2, third step: builds the game as an app on the phone,
# from your own srally2.zip: the whole of it, with its menus.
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
# The project's own HD pack, by snicolast (as cmake/hd_pack.cmake): the menus' pictures, the cars' paint, the dashboard
ART=$WORK/art
if [ ! -f "$ART/ok-3419062-3" ]; then
    say "The HD pictures (98 MB, only this once)"
    fetch https://github.com/snicolast/nicohdpacks/releases/download/nicosr2-3419062/nicosr2.zip \
        "$WORK/nicosr2.zip" 4b5860034082b6046df51e84b7ed32c346e0ff07176d50acf70de76a609b8da1
    mkdir -p "$ART"
    unzip -qo "$WORK/nicosr2.zip" 'nicosr2/res/menu/*.png' 'nicosr2/res/pad/*.png' 'nicosr2/res/wheel/*.png' \
        'nicosr2/res/forest/*.png' 'nicosr2/textures/*.png' 'nicosr2/textures/*.txt' -x 'nicosr2/textures/art/*' -d "$ART"
    touch "$ART/ok-3419062-3"
    rm -f "$WORK/nicosr2.zip"
    STEP="the app"
fi

OUT=$WORK/sr2.apk
rc=0
python3 "$S2/app.py" "$ROOT" "$WORK" "$ART/nicosr2" "$SDL_INC" "$SDL_LIB" "$LIBCXX" "$GLSLANG" "$OUT" || rc=$?
command -v termux-wake-unlock >/dev/null && { termux-wake-unlock || true; }
[ "$rc" = 0 ] || exit "$rc"

printf '\n\033[1;32mBUILT: %s\033[0m\n' "$OUT"
if [ -d "$HOME/storage/downloads" ]; then
    cp "$OUT" "$HOME/storage/downloads/sr2.apk"
    # (the Files app's search only knows files that Android has listed)
    am broadcast --user 0 -a android.intent.action.MEDIA_SCANNER_SCAN_FILE \
        -d "file://$(realpath "$HOME/storage/downloads")/sr2.apk" >/dev/null 2>&1 || true
    echo "Now open the Files app, then Internal storage, then Download, and tap sr2.apk. Its search may not find it yet."
    echo "It takes the place of SR2 Forest, or of the version before."
    echo "It is made from your ROM: keep it on this phone, never share it."
else
    echo "It could not be copied to Downloads. Run: termux-setup-storage   then this script again."
fi

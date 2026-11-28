#!/usr/bin/env bash
# Makes the standalone game folder dist/Legaia2-<os>/ from the build that build.sh made:
#   Legaia2              the game program (ps2run with standalone.ini beside it: starts the game directly)
#   standalone.ini       which game it is (serial, widescreen flag)
#   libSDL2-2.0.so.0     (Linux) window, sound and controllers
#   disc/                the player puts their own disc image here (none is shipped)
#   LICENSES/            the licence notices of PS2-Native-Recomp, SDL2 and wgpu-native
#   README.txt
# The folder holds no part of the game: the code translated from the game's program is in the executable, so the folder is for the
# owner of the disc only and must not be shared (see README.txt).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
R="$ROOT/ps2-native-recomp"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) os=windows; exe=Legaia2.exe ;; *) os=linux; exe=Legaia2 ;; esac
out="$ROOT/dist/Legaia2-$os"
src="$R/build/native-legaia2/ps2run"
[ "$os" = windows ] && src="$src.exe"
[ -f "$src" ] || { echo "no build: run ./build.sh first" >&2; exit 1; }

# the player's own files stay: userdata/ (settings, keys, memory card, logs) and disc/ (their image); the program files are replaced
if pgrep -f "$out/$exe" > /dev/null 2>&1; then echo "$out/$exe is running: close the game first" >&2; exit 1; fi
rm -rf "$out/LICENSES" "$out/$exe" "$out"/*.so* "$out"/*.dll "$out/README.txt" "$out/standalone.ini"
mkdir -p "$out/disc" "$out/LICENSES"
cp "$src" "$out/$exe"
if [ "$os" = linux ]; then
  cp -L "$ROOT/deps/sdl2/lib/libSDL2-2.0.so.0" "$out/"
  strip "$out/$exe" 2> /dev/null || true
else
  cp "$R/build/native-legaia2/SDL2.dll" "$out/" 2> /dev/null || true
fi
cp "$ROOT/port/standalone.ini" "$out/"
cp "$R/LICENSE" "$out/LICENSES/ps2-native-recomp-MIT.txt"
cp "$R/runtime/src/ipu/NOTICE" "$out/LICENSES/mpeg-vlc-tables-NOTICE.txt" 2> /dev/null || true
cp "$ROOT/deps/src/SDL2-2.32.10/LICENSE.txt" "$out/LICENSES/SDL2-zlib.txt" 2> /dev/null || true
# wgpu-native's release archive carries no license file: its texts (and those of the webgpu.h headers compiled into the
# program) are kept in port/licenses/, taken from the wgpu-native v29.0.1.1 and webgpu-headers repositories
cp "$ROOT"/port/licenses/*.txt "$out/LICENSES/"
cp "$ROOT/port/README-player.txt" "$out/README.txt"
[ -f "$out/disc/PUT_YOUR_ISO_HERE.txt" ] || printf 'Put the disc image (.iso) of your own Legaia 2: Duel Saga (USA, SLUS-20414) here.\n' > "$out/disc/PUT_YOUR_ISO_HERE.txt"
echo "standalone game folder: $out"
ls -la "$out"

#!/usr/bin/env bash
# One-step build of the Legaia 2: Duel Saga (USA, SLUS-20414) native port.
#
#   ./build.sh [path/to/Legaia 2 - Duel Saga (USA).iso] [extra port.sh options]
#
# Uses the user's own disc image; nothing from the game is shipped. Steps:
#   1. builds SDL2 into deps/ if missing (no root needed)
#   2. builds the PS2-Native-Recomp translator tools
#   3. runs ps2-native-recomp/scripts/port.sh: extract SLUS_204.14, translate the
#      EE code to C++, explore headless to find code the static pass missed,
#      compile recorded VU programs, build the native runner
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
ISO="${1:-$ROOT/Legaia 2 - Duel Saga (USA).iso}"
[ $# -gt 0 ] && shift
[ -f "$ISO" ] || { echo "disc image not found: $ISO" >&2; exit 1; }

. "$ROOT/env.sh"

[ -f "$ROOT/ps2-native-recomp/scripts/port.sh" ] || {
  echo "ps2-native-recomp/ is missing or incomplete: did the clone/checkout come through fully?" >&2
  exit 1
}

if [ ! -f "$ROOT/deps/sdl2/lib/cmake/SDL2/SDL2Config.cmake" ]; then
  ver=2.32.10
  mkdir -p "$ROOT/deps/src"
  ( cd "$ROOT/deps/src"
    [ -f "SDL2-$ver.tar.gz" ] || curl -fsSL -o "SDL2-$ver.tar.gz" "https://github.com/libsdl-org/SDL/releases/download/release-$ver/SDL2-$ver.tar.gz"
    rm -rf "SDL2-$ver" sdl-build && tar xzf "SDL2-$ver.tar.gz"
    CC=gcc CXX=g++ cmake -S "SDL2-$ver" -B sdl-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$ROOT/deps/sdl2" -DSDL_STATIC=OFF -DSDL_TEST=OFF > sdl-cfg.log
    ninja -C sdl-build install > sdl-build.log )
fi

cd "$ROOT/ps2-native-recomp"
mkdir -p "$ROOT/analysis"
PS2_JOBS="${PS2_JOBS:-6}" bash scripts/port.sh legaia2 "$ISO" --native-only --toggles "$ROOT/port/widescreen.toggles" "$@" 2>&1 | tee "$ROOT/analysis/port-latest.log"

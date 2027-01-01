#!/usr/bin/env bash
# make-profile.sh [save state]...: makes port/legaia2.profdata.xz anew, the counts build.sh lays the program out by (tuned_flags there).
# Needed after bigger changes to the runtime or the translator; an old profile still works, its changed functions are just not tuned.
#
# Run build.sh first (it translates the game). This compiles a counting version of the game in ps2-native-recomp/build/pgo-gen (about ten
# minutes, Linux, Clang 19), plays the title and the start of a new game with it, then each save state given (made with
# "ps2run --save-state <frame>:<file>"; a battle and the world map are the ones that matter), up to frame 9000 (PS2_PROFILE_FRAMES) with both renderers,
# without a window or sound. The player's userdata/ is not touched. The counts name functions of the program and hold no game data.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
R="$ROOT/ps2-native-recomp"
states=()
for s in "$@"; do states+=("$(realpath "$s")"); done
[ -f "$R/generated/legaia2/table.cpp" ] || { echo "run ./build.sh first" >&2; exit 1; }
. "$ROOT/env.sh"
version=$("${CXX:-clang++}" -dumpversion); version=${version%%.*}
merge=$(command -v "llvm-profdata-$version" || command -v llvm-profdata) || { echo "llvm-profdata is missing (package llvm-$version)" >&2; exit 1; }

out="$R/build/pgo-gen"
mkdir -p "$out"
cmake -S "$R" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER="$(command -v "${CXX:-clang++}")" \
  "-DCMAKE_CXX_FLAGS=-mavx2 -ffp-contract=off -fprofile-generate" -DPS2_GENERATED="$R/generated/legaia2" \
  -DPS2_RUNTIME_LIB= -DPS2_GS_LIB= -DPS2_GS_PCSX2=ON -DPS2_REQUIRE_SDL2=ON > "$out/cmake.log" 2>&1 || { tail -20 "$out/cmake.log"; exit 1; }
nice ninja -C "$out" -j"${PS2_JOBS:-6}" ps2run

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/disc" "$work/userdata" "$work/counts"
cp "$out/ps2run" "$ROOT/standalone.ini" "$work/"
for f in "$ROOT"/disc/*; do ln -s "$f" "$work/disc/"; done
printf 'vsync = off\nresolution = 1920x1080\n' > "$work/settings.ini"
play() {  # $1 = renderer (PS2_GS; empty: Mystics' own), the rest: ps2run's arguments
  local gs=$1; shift
  cp "$work/settings.ini" "$work/userdata/settings.ini"
  (cd "$work" && LLVM_PROFILE_FILE="$work/counts/%p.profraw" PS2_NO_LIMIT=1 PS2_NO_BEEP=1 PS2_WINDOW_HIDDEN=1 LD_LIBRARY_PATH="$ROOT${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    timeout 300 env ${gs:+PS2_GS=$gs} ./ps2run "$@" > "$work/run.log" 2>&1) || { tail -20 "$work/run.log"; exit 1; }
}
for gs in pcsx2 ""; do
  play "$gs" --frames 4500 --press 800:start --press 950:cross --press 2250:cross --press 2550:cross --press 3450:up --press 3520:cross
  for s in ${states[@]+"${states[@]}"}; do
    play "$gs" --load-state "$s" --frames "${PS2_PROFILE_FRAMES:-9000}"
  done
done
"$merge" merge --sparse -o "$work/legaia2.profdata" "$work"/counts/*.profraw
xz -9e -c "$work/legaia2.profdata" > "$ROOT/port/legaia2.profdata.xz"
python3 "$ROOT/port/make-cold.py" "$work/legaia2.profdata" "$R/generated/legaia2" "$merge" > "$work/legaia2.cold"  # the files that hardly run
mv "$work/legaia2.cold" "$ROOT/port/legaia2.cold"
ls -l "$ROOT/port/legaia2.profdata.xz"

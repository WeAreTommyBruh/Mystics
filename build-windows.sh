#!/usr/bin/env bash
# Cross-builds the Windows x86_64 Legaia2.exe on Linux, from the same translation build.sh made.
#
#   ./build.sh <your .iso>      # first: extracts, translates the game's code, builds Linux
#   ./build-windows.sh          # then: compiles that translation for Windows
#   ./package.sh --windows      # -> dist/Legaia2-windows/
#
# The toolchain (llvm-mingw UCRT) and the Windows builds of SDL2 and wgpu-native are fetched by
# ps2-native-recomp/scripts/fetch_win_cross.sh, each checked against a pinned SHA-256.
# No AVX2: the program is meant to run on other PCs than the one that built it (PS2_AVX2=1 adds it).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
R="$ROOT/ps2-native-recomp"
[ -d "$R/generated/legaia2" ] || { echo "no translation in ps2-native-recomp/generated/legaia2: run ./build.sh <your .iso> first" >&2; exit 1; }

sh "$R/scripts/fetch_win_cross.sh" > /dev/null

# the Linux build's settings (env.sh) must not leak into a Windows build: no Linux SDL2, no host compiler
unset CC CXX CFLAGS CXXFLAGS LDFLAGS CPPFLAGS CMAKE_PREFIX_PATH
flags="-ffp-contract=off"
[ "${PS2_AVX2:-0}" = 1 ] && flags="-mavx2 $flags"
out="$R/build/win-legaia2"
if [ ! -f "$out/build.ninja" ] || [ "$(cat "$out/.flags" 2> /dev/null)" != "$flags" ]; then
  cmake -S "$R" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$R/cmake/mingw-cross.cmake" -DPS2_MINGW_ROOT="$R/third_party/llvm-mingw" \
    -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_FLAGS=$flags" -DPS2_GENERATED="$R/generated/legaia2" \
    -DPS2_WGPU_DIR="$R/third_party/wgpu-native-win" -DCMAKE_PREFIX_PATH="$R/third_party/sdl2" > "$out.cmake.log" 2>&1 \
    || { tail -20 "$out.cmake.log"; echo "cmake failed (log: $out.cmake.log)" >&2; exit 1; }
  echo "$flags" > "$out/.flags"
fi
ninja -C "$out" -j"${PS2_JOBS:-6}" ps2run > "$out.ninja.log" 2>&1 \
  || { tail -30 "$out.ninja.log"; echo "the Windows build failed (log: $out.ninja.log)" >&2; exit 1; }
ls -la "$out/ps2run.exe"

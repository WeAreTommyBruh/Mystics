#!/usr/bin/env bash
# One-step build of the Legaia 2: Duel Saga native port: USA (SLUS-20414, the program Legaia2) or PAL (SLES-50891, Legaia2-PAL).
#
#   ./build.sh                 # uses the disc image you put in disc/ (the USA one when both are there)
#   ./build.sh --pal           # the PAL one in disc/
#   ./build.sh path/to.iso     # or names one; the disc says which version it is
#   ./build.sh --windows       # (Linux) also cross-builds Legaia2.exe from the same translation
#   ./build.sh --prepare path/to.iso   # RecompLauncher's setup step (recomplauncher.json): prints progress lines, and does
#                                      # nothing when this source is already built
#
# Uses the user's own disc image; nothing from the game is shipped. Steps:
#   1. builds SDL2 into deps/ if missing (Linux, no root needed)
#   2. runs ps2-native-recomp/scripts/port.sh: builds the translator tools, extracts SLUS_204.14 or SLES_508.91,
#      translates the EE code to C++, explores headless to find code the static pass missed,
#      compiles recorded VU programs, builds the native runner
#   3. puts the game in this folder: Legaia2 or Legaia2-PAL (.exe on Windows) next to disc/, ready to start
# On Windows this runs in Git Bash; build-windows.bat downloads what it needs and starts it.
set -euo pipefail
trap 'code=$?; [ $code = 0 ] || echo "The build did not finish (exit code $code)." >&2' EXIT
ROOT="$(cd "$(dirname "$0")" && pwd)"
R="$ROOT/ps2-native-recomp"
windows_host=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) windows_host=1 ;; esac

ISO="" cross=0 prepare=0 pal=0 opts=()
while [ $# -gt 0 ]; do
  case "$1" in
    --windows) cross=1 ;;
    --prepare) prepare=1 ;;
    --pal) pal=1 ;;
    -*) opts+=("$1") ;;
    *) [ $windows_host = 0 ] || set -- "${1//\\//}" "${@:2}"  # D:\disc.iso -> D:/disc.iso
       if [ -z "$ISO" ] && [ -f "$1" ]; then ISO="$1"; else opts+=("$1"); fi ;;
  esac
  shift
done
# the disc's version, from the name of its program in the disc's directory (in the image's first megabytes)
is_disc() { [ "$(head -c 4194304 "$2" 2> /dev/null | LC_ALL=C grep -acF "$1")" != 0 ]; }  # $1 = SLES_508.91, $2 = image (no -q: it would end the pipe early)
if [ -z "$ISO" ]; then
  for f in "$ROOT"/disc/*.iso "$ROOT"/disc/*.ISO; do
    [ -f "$f" ] || continue
    if is_disc SLES_508.91 "$f"; then other=1; else other=0; fi
    if [ $other = $pal ]; then ISO="$f"; break; fi
    # no USA disc: the PAL one is built
    [ $pal = 1 ] || [ -n "${pal_iso:-}" ] || pal_iso="$f"
  done
  [ -n "$ISO" ] || ISO="${pal_iso:-}"
fi
[ -n "$ISO" ] || { echo "No disc image found: put the .iso of your own Legaia 2: Duel Saga disc ($([ $pal = 1 ] && echo PAL || echo "USA or PAL")) in $ROOT/disc/" >&2; exit 1; }
# what differs between the two versions: the build's name, the program, its launch settings, its line in settings.ini
if is_disc SLES_508.91 "$ISO"; then
  game=legaia2-pal program=Legaia2-PAL launch=standalone-pal.ini disc_key=disc_pal log=port-pal-latest.log version="PAL, SLES-50891"
else
  [ $pal = 0 ] || { echo "$ISO is not the PAL disc (SLES-50891)" >&2; exit 1; }
  game=legaia2 program=Legaia2 launch=standalone.ini disc_key=disc log=port-latest.log version="USA, SLUS-20414"
fi
echo "== Legaia 2: Duel Saga ($version)"
[ $cross = 0 ] || [ $windows_host = 0 ] || { echo "--windows is for Linux; on Windows, build-windows.bat builds Legaia2.exe" >&2; exit 2; }
# --prepare: the launcher shows "progress <0 to 1> <text>" lines under its setup step
progress() { [ $prepare = 0 ] || echo "progress $1 $2"; }

# Git checkouts and git archive source packages both carry their source identity.
source_commit=
source_tag=
if [ "$(git -C "$ROOT" rev-parse --show-toplevel 2>/dev/null || true)" = "$ROOT" ]; then
  source_commit=$(git -C "$ROOT" rev-parse HEAD)
  source_tag=$(git -C "$ROOT" describe --tags --exact-match --match 'v[0-9]*' HEAD 2>/dev/null || true)
else
  source_commit=$(sed -n '1p' "$ROOT/port/source-version.txt")
  source_tag=$(sed -nE '2s/.*tag: (v[0-9]+([.][0-9]+){1,2})(,.*)?$/\1/p' "$ROOT/port/source-version.txt")
fi

# --prepare keeps the source it built in build-version.txt (in RecompLauncher's data folder), written only once the game is in
# place: the same source already built is not built again, and a build that was cut short never looks finished
built_marker="${RECOMPLAUNCHER_DATA:-$ROOT/analysis}/build-version.txt"
[ $game = legaia2 ] || built_marker="${built_marker%.txt}-pal.txt"
# --prepare also writes the disc it was given into userdata/settings.ini (disc = ...), where the game looks before disc/: then
# the game finds it even when a launcher starts it without the path (Quiver did, and the game stopped with "needs a disc image")
remember_disc() {
  [ $prepare = 1 ] && [ -n "$ISO" ] || return 0
  local disc ini="$ROOT/userdata/settings.ini"
  disc="$(cd "$(dirname "$ISO")" && pwd)/$(basename "$ISO")"
  # D:\folder\disc.iso; pwd -W because the portable Git (MinGit) has no cygpath
  if [ $windows_host = 1 ]; then disc="$(cd "$(dirname "$ISO")" && pwd -W)/$(basename "$ISO")"; disc="${disc//\//\\}"; fi
  mkdir -p "$ROOT/userdata"
  if [ -f "$ini" ] && grep -q "^$disc_key *=" "$ini"; then
    # through the environment: awk -v would read the \n in D:\new as a line break
    disc="$disc" key="$disc_key" awk '$0 ~ "^" ENVIRON["key"] " *=" { print ENVIRON["key"] " = " ENVIRON["disc"]; next } { print }' "$ini" > "$ini.tmp" && mv "$ini.tmp" "$ini"
  else
    printf '%s = %s\n' "$disc_key" "$disc" >> "$ini"
  fi
}
if [ $prepare = 1 ]; then
  game_exe="$ROOT/$program"
  [ $windows_host = 0 ] || game_exe="$ROOT/$program.exe"
  if [[ "$source_commit" =~ ^[0-9a-f]{40}$ ]] && [ -f "$game_exe" ] && [ "$(cat "$built_marker" 2> /dev/null)" = "$source_commit" ]; then
    remember_disc
    progress 1 "Already built"
    exit 0
  fi
  rm -f "$built_marker"
fi
if [ $windows_host = 0 ]; then
  missing=()
  # any clang++ will do, also a versioned one (clang++-19): env.sh picks it
  [ -n "$(compgen -c clang++ || true)" ] || missing+=(clang)
  for tool in git gcc g++ cmake ninja python3 curl 7z; do command -v "$tool" > /dev/null 2>&1 || missing+=("$tool"); done
  if [ ${#missing[@]} -gt 0 ]; then
    echo "Missing: ${missing[*]} (the build needs them)."
    echo "Install them as the README says, then start the build again: https://github.com/WeAreTommyBruh/Mystics#how-to-install"
    exit 1
  fi
fi

[ -f "$R/scripts/port.sh" ] || {
  echo "ps2-native-recomp/ is missing or incomplete: did the clone/checkout come through fully?" >&2
  exit 1
}

progress 0.02 "Getting SDL2 ready"
if [ $windows_host = 0 ]; then
  . "$ROOT/env.sh"
  if [ ! -f "$ROOT/deps/sdl2/lib/cmake/SDL2/SDL2Config.cmake" ]; then
    ver=2.32.10
    echo "== building SDL2 $ver (first time only, a few minutes; logs in deps/src/)"
    mkdir -p "$ROOT/deps/src"
    ( cd "$ROOT/deps/src"
      [ -f "SDL2-$ver.tar.gz" ] || curl -fsSL -o "SDL2-$ver.tar.gz" "https://github.com/libsdl-org/SDL/releases/download/release-$ver/SDL2-$ver.tar.gz"
      rm -rf "SDL2-$ver" sdl-build && tar xzf "SDL2-$ver.tar.gz"
      CC=gcc CXX=g++ cmake -S "SDL2-$ver" -B sdl-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$ROOT/deps/sdl2" -DSDL_STATIC=OFF -DSDL_TEST=OFF > sdl-cfg.log 2>&1 \
        || { tail -20 sdl-cfg.log; echo "SDL2 could not be set up (log: deps/src/sdl-cfg.log): are all the README's packages installed?" >&2; exit 1; }
      ninja -C sdl-build install > sdl-build.log 2>&1 \
        || { tail -30 sdl-build.log; echo "SDL2 did not build (log: deps/src/sdl-build.log)" >&2; exit 1; } )
  fi
fi

mkdir -p "$ROOT/analysis"
# port/legaia2.profdata.xz: which parts of the program run most, counted in real play (port/make-profile.sh). The compiler lays the
# program out by it, which makes the game's processor side faster. It holds function names and counts, nothing from the disc. Clang 19 or
# newer reads it; with another compiler, or PS2_TUNED=0, the build is the plain one and only slower. Prints the flags, or nothing.
tuned_flags() {  # $1 = compiler
  local packed="$ROOT/port/legaia2.profdata.xz" sum profile
  [ "${PS2_TUNED:-1}" != 0 ] && [ -f "$packed" ] || return 0
  case "$ROOT" in *[[:space:]]*) return 0 ;; esac  # the flags are split at spaces
  sum=$(cksum < "$packed" | cut -d' ' -f1)
  profile="$ROOT/analysis/legaia2-$sum.profdata"  # another profile has another name, so the build folders see the change
  if [ ! -s "$profile" ]; then
    "$(command -v python3 || echo python)" -c 'import lzma, sys; open(sys.argv[2], "wb").write(lzma.open(sys.argv[1]).read())' "$packed" "$profile.tmp" 2> /dev/null \
      && mv -f "$profile.tmp" "$profile" || { rm -f "$profile.tmp"; return 0; }
  fi
  local flags="-fprofile-use=$profile -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin"
  echo 'int main() { return 0; }' | "$1" $flags -x c++ -c - -o /dev/null > /dev/null 2>&1 && echo "$flags" || true
}
tuned=$(tuned_flags "${CXX:-clang++}")
[ -n "$tuned" ] && echo "== tuned build (port/legaia2.profdata.xz; PS2_TUNED=0 builds without it)" || echo "== plain build (this compiler does not take port/legaia2.profdata.xz)"
# port/legaia2.cold: the translated files that hardly run, compiled quickly (cmake/cold.cmake). Made with the counts above, for the USA version.
case "$ROOT" in *[[:space:]]*) ;; *) [ ! -f "$ROOT/port/$game.cold" ] || export PS2_COLD_UNITS="$ROOT/port/$game.cold" ;; esac
# As many files at a time as the processor has threads, at most one for each GB of memory. PS2_JOBS=<number> sets it.
if [ -z "${PS2_JOBS:-}" ]; then
  PS2_JOBS=$(nproc 2> /dev/null || echo "${NUMBER_OF_PROCESSORS:-6}")
  memory_gb=$(awk '/^MemTotal:/ { print int($2 / 1048576) }' /proc/meminfo 2> /dev/null || true)
  case "$PS2_JOBS" in ''|*[!0-9]*|0) PS2_JOBS=6 ;; esac
  [ -z "$memory_gb" ] || [ "$memory_gb" -lt 1 ] || [ "$PS2_JOBS" -le "$memory_gb" ] || PS2_JOBS=$memory_gb
fi
export PS2_JOBS
echo "== translating and compiling the game from your disc (10 to 30 minutes; log: analysis/$log)"
progress 0.05 "Translating and compiling the game from your disc (10 to 30 minutes)"
# --prepare: the port step's own stage lines become progress lines, so the launcher's bar moves during its 10 to 30 minutes
# (it sat at 5 % until the end before). Rough shares of the time: compiling and the exploring runs are most of it.
port_progress() {
  local line k n
  while IFS= read -r line || [ -n "$line" ]; do
    printf '%s\n' "$line"
    [ $prepare = 1 ] || continue
    case "$line" in
      "== [1/6]"*) progress 0.06 "Reading the disc" ;;
      "== [2/6]"*) progress 0.08 "Finding the game's program on the disc" ;;
      "== [3/6]"*) progress 0.10 "Translating the game's machine code to C++" ;;
      "== [4/6]"*) progress 0.14 "Compiling the game (the longest step)" ;;
      "runtime: built"*) progress 0.30 "Compiling the game (the longest step)" ;;
      "[port] testing round "*)
        k=${line#"[port] testing round "}; k=${k%% *}; n=${line##* }
        case "$k$n" in *[!0-9]*|"") ;; *) progress "$(awk -v k="$k" -v n="$n" 'BEGIN { printf "%.2f", 0.35 + 0.35 * (k - 1) / n }')" "Test-running the game to find all of its code (round $k)" ;; esac ;;
      "[port] idle run"*) progress 0.72 "Test-running the title screen's demo" ;;
      "== [5/6]"*) progress 0.76 "Translating the vector unit programs" ;;
      "== [6/6]"*) progress 0.80 "Compiling the final game" ;;
    esac
  done
}
( cd "$R" && CXXFLAGS="${CXXFLAGS:-}${tuned:+ $tuned}" bash scripts/port.sh $game "$ISO" --native-only --toggles "$ROOT/port/$game.toggles" "${opts[@]}" ) 2>&1 \
  | port_progress | tee "$ROOT/analysis/$log"
[ "${PIPESTATUS[0]}" = 0 ] || exit 1

# Linux only: the same translation compiled for Windows with llvm-mingw. The toolchain and the Windows builds of SDL2 and
# wgpu-native are fetched by fetch_win_cross.sh, each checked against a pinned SHA-256. No AVX2: the program is meant to run
# on other PCs than the one that built it (PS2_AVX2=1 adds it).
if [ $cross = 1 ]; then
  progress 0.9 "Building $program.exe"
  sh "$R/scripts/fetch_win_cross.sh" > /dev/null
  flags="-ffp-contract=off"
  [ "${PS2_AVX2:-0}" = 1 ] && flags="-mavx2 $flags"
  out="$R/build/win-$game"
  if [ ! -f "$out/build.ninja" ] || [ "$(cat "$out/.flags" 2> /dev/null)" != "$flags" ]; then
    # the Linux build's settings (env.sh) must not leak into a Windows build: no Linux SDL2, no host compiler
    env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u LDFLAGS -u CPPFLAGS -u CMAKE_PREFIX_PATH \
      cmake -S "$R" -B "$out" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$R/cmake/mingw-cross.cmake" -DPS2_MINGW_ROOT="$R/third_party/llvm-mingw" \
      -DCMAKE_BUILD_TYPE=Release "-DCMAKE_CXX_FLAGS=$flags" -DPS2_GENERATED="$R/generated/$game" -DPS2_COLD_UNITS="${PS2_COLD_UNITS:-}" \
      -DPS2_WGPU_DIR="$R/third_party/wgpu-native-win" -DCMAKE_PREFIX_PATH="$R/third_party/sdl2" > "$out.cmake.log" 2>&1 \
      || { tail -20 "$out.cmake.log"; echo "cmake failed (log: $out.cmake.log)" >&2; exit 1; }
    echo "$flags" > "$out/.flags"
  fi
  env -u CC -u CXX ninja -C "$out" -j"$PS2_JOBS" ps2run > "$out.ninja.log" 2>&1 \
    || { tail -30 "$out.ninja.log"; echo "the Windows build failed (log: $out.ninja.log)" >&2; exit 1; }
fi

# Put the game in this folder: the program (ps2run with standalone.ini beside it starts the game directly and finds the disc
# image in disc/), SDL2 beside it, and the licence notices. The player's userdata/ (settings, keys, memory card, logs) stays.
# The program holds code translated from the game's own program: it is for the owner of the disc only (README.md).
install_game() {  # $1 = linux|windows, $2 = build folder
  local exe=$program src="$2/ps2run"
  [ "$1" = windows ] && { exe=$program.exe; src="$src.exe"; }
  [ -f "$src" ] || { echo "no game program in $2" >&2; exit 1; }
  if pgrep -f "$ROOT/$exe( |\$)" > /dev/null 2>&1; then echo "$ROOT/$exe is running: close the game first" >&2; exit 1; fi
  cp "$src" "$ROOT/$exe"
  if [ "$1" = linux ]; then
    cp -L "$ROOT/deps/sdl2/lib/libSDL2-2.0.so.0" "$ROOT/"
    strip "$ROOT/$exe" 2> /dev/null || true
  else
    cp "$2/SDL2.dll" "$ROOT/"
    # Microsoft's DXC, when a native Windows build fetched it (setup.sh), lets the Renderer setting use Direct3D 12
    [ $windows_host = 0 ] || cp "$R"/third_party/dxc/{dxcompiler,dxil}.dll "$ROOT/" 2> /dev/null || true
  fi
  echo "game program: $ROOT/$exe"
}
progress 0.97 "Putting the game in place"
cp "$ROOT/port/$launch" "$ROOT/$launch"
if [[ "$source_commit" =~ ^[0-9a-f]{40}$ ]]; then
  printf '\nsource_commit = %s\n' "$source_commit" >> "$ROOT/$launch"
fi
if [[ "$source_tag" =~ ^v[0-9]+(\.[0-9]+){1,2}$ ]]; then
  printf 'source_tag = %s\n' "$source_tag" >> "$ROOT/$launch"
fi
mkdir -p "$ROOT/disc" "$ROOT/LICENSES"
cp "$R/LICENSE" "$ROOT/LICENSES/ps2-native-recomp-GPL-3.0.txt"
cp "$R/LICENSE-MIT.txt" "$ROOT/LICENSES/ps2-native-recomp-older-parts-MIT.txt"
cp "$R/NOTICE.txt" "$ROOT/LICENSES/ps2-native-recomp-NOTICE.txt"
rm -f "$ROOT/LICENSES/ps2-native-recomp-MIT.txt"  # earlier builds' name for the GPL text
cp "$R/runtime/src/ipu/NOTICE" "$ROOT/LICENSES/mpeg-vlc-tables-NOTICE.txt" 2> /dev/null || true
cp "$ROOT/deps/src/SDL2-2.32.10/LICENSE.txt" "$ROOT/LICENSES/SDL2-zlib.txt" 2> /dev/null || \
  cp "$R/third_party/sdl2/share/licenses/SDL2/LICENSE.txt" "$ROOT/LICENSES/SDL2-zlib.txt" 2> /dev/null || true
# wgpu-native's release archive carries no license file: its texts (and those of the webgpu.h headers compiled into the
# program) are kept in port/licenses/, taken from the wgpu-native v29.0.1.1 and webgpu-headers repositories
cp "$ROOT"/port/licenses/*.txt "$ROOT/LICENSES/"
if [ $windows_host = 1 ]; then install_game windows "$R/build/native-$game"; else install_game linux "$R/build/native-$game"; fi
[ $cross = 0 ] || install_game windows "$R/build/win-$game"
if [ $prepare = 1 ]; then
  mkdir -p "$(dirname "$built_marker")"
  echo "$source_commit" > "$built_marker"
  remember_disc
  progress 1 "Built"
fi
echo "Done. Start the game with $([ $windows_host = 1 ] && echo $program.exe || echo ./$program) in $ROOT (your disc image stays in disc/)."

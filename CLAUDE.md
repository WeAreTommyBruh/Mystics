# Mystics: handoff for a new session

Mystics is a native PC port of **Legaia 2: Duel Saga (USA, SLUS-20414)**. The game's PS2 code is translated to C++ from the player's own
disc image and built with the vendored `ps2-native-recomp/`. GitHub: `WeAreTommyBruh/Mystics`, default branch `dev-build`.

This file has the rules, the commands and where the work stands. Details are in the documents listed at the end.

## Rules

- **No game content leaves this PC.** The built game (`Legaia2`, `Legaia2.exe`, the APK), the disc image, translated code
  (`ps2-native-recomp/generated/`), saves, save states and dumped textures are never committed, uploaded or put in a release.
- **Every test run is silent.** Set `SDL_AUDIODRIVER=dummy` whenever the game or a test program starts. `PS2_NO_BEEP=1` alone is not enough.
- **`userdata/` belongs to the player.** It holds their settings, memory cards and mods. Test in a copy (see "Test"). Their renderer
  setting (`renderer = vulkan`) stays as it is.
- **Commit and push only when asked.** Work goes to `dev-build`. A release is always a separate request, and the owner reads its
  description and tests it before it goes public.
- **Commits** use the author shown by `git log -1`. This checkout has no git identity, so pass it with `git -c user.name=... -c user.email=...`.
- **Ask before** downloading files or installing packages. There is no root access on this PC.
- The `fxaa.fx` in `pcsx2-gs/` is our own replacement. Do not bring PCSX2's original back: its licence terms are unclear.
- A change players can see also needs `CHANGELOG.md` (under Unreleased), and `README.md` or `KNOWN_ISSUES.md` where they mention it. Say
  what was tested and what was not.

## Build

```bash
SDL_AUDIODRIVER=dummy PS2_JOBS=7 ./build.sh
```

This builds everything and installs `./Legaia2` in this folder. The disc image is found in `disc/`. The first build takes 10 to 30 minutes.
Close the game first (`pgrep -af '(^|/)Legaia2( |$)'` finds it; `pgrep -x` and the script's own check miss it). The log is `analysis/port-latest.log`. `--windows` also cross-builds `Legaia2.exe`.

For a quick build while working, without installing (`ps2-native-recomp/build/native-legaia2/ps2run`):

```bash
. ./env.sh; cd ps2-native-recomp; N=build/native-legaia2
R=$(dirname "$(sed -n 's/^PS2_RUNTIME_LIB:FILEPATH=//p' $N/CMakeCache.txt)"); G=$(dirname "$(sed -n 's/^PS2_GS_LIB:FILEPATH=//p' $N/CMakeCache.txt)")
ninja -j7 -C "$G" ps2pcsx2gs && ninja -j7 -C "$R" ps2runtime && ninja -j6 -C $N ps2run ps2pcsx2menutest ps2pcsx2wiretest
```

Keep the order. The game links the two libraries, but its own ninja does not rebuild them when their sources change.
Always source `env.sh` first: the compiler that is set by default on this PC does not work.

## Test

**Automatic tests of the Fast renderer.** Run them in an empty folder, because they write a cache there:

```bash
B=/mnt/games/Mystics/ps2-native-recomp/build/native-legaia2; export SDL_AUDIODRIVER=dummy LD_LIBRARY_PATH=/mnt/games/Mystics
for t in "wiretest" "wiretest threads" "wiretest wide" "wiretest shapes" menutest "menutest wide" "menutest smooth" "menutest effects" "menutest fsr" "menutest motion" "menutest textures"; do
  set -- $t; ($B/ps2pcsx2$1 vulkan $2 > "$1$2.log" 2> "$1$2.err"; echo "$t: exit $?, $(grep -c '^ok' "$1$2.log") ok, $(grep -c '^BAD' "$1$2.log") bad") & sleep 2
done; wait
```

- Expected `ok` counts, in that order: 158, 156, 21, 1, 37, 5, 26, 38, 17, 42, 31. That is 532 in all, and none bad.
- Keep the `sleep 2`: two programs that start at the same instant clash over PCSX2's shared memory name (`/GS.mem`).
- They do not cover the usual renderer. Check that one by comparing pictures, and with its own tests in `ps2-native-recomp/tests/`
  (`self_read_tri.py`, `zmerge_alias.py`, `depth_trip.py`, `scale_*.py`, `gs_zero_line.py`, `ps2mipmaptest`, `ps2drawstriptest`). Never run
  the same `.py` test twice at once: the copies overwrite each other's program.
- Runs from the start of the game or into a battle differ by chance, old against old too. Two runs from the same save state do not
  (`--rtc 1000000000`, `native_loading = off`).
- `ps2padtest` (controller input) has one known failure, noted in `KNOWN_ISSUES.md`.

**Pictures and speed.** Make a folder with copies of `Legaia2`, `standalone.ini`, `libSDL2-2.0.so.0`, `libshaderc_shared.so.1` and
`userdata/settings.ini`, and a link to the `.iso` in its `disc/`. Set `SDL_AUDIODRIVER=dummy PS2_NO_BEEP=1 PS2_NO_LIMIT=1 PS2_WINDOW_HIDDEN=1`. Then:

```bash
./Legaia2 --press 640:start --press 700:cross --press 760:cross --press 900:cross --save-state 3000:game.state --frames 3005
./Legaia2 --load-state game.state --frames-dir pics --frame-at 3100 --frames 3105
PS2_SPEED_LOG=1 timeout 12 ./Legaia2 --load-state game.state --frames 999999 2>&1 | grep '\[speed\]'
```

- The first line starts a new game and saves a state in the opening. The second writes pictures (`.ppm`). The third prints the speed.
- For a change that should not alter the picture, compare the old and new program byte for byte from the same state, in several scenes.
- For speed, set `vsync = off` in the copy's settings (with it on, the game stays near 60 fps). Use the same settings and scene, and run old and new in turn several times. Effects, the scene and other programs change
  the result a lot, and single runs can be far off.
- Set `native_loading = off` when two runs must be exactly alike.
- No save states are kept. The battle, world map, field and village states used until 2026-12-30 were in `/tmp` and are gone. A state may
  only load in builds close to the one that made it, so make new ones when needed, and keep them out of git.

**After installing,** check that the player's settings and saves are unchanged (`sha256sum` of the `.ini` files and `userdata/saves/`, before and after).

## Where things are

| Path | What |
|---|---|
| `build.sh`, `env.sh`, `port/` | Build and install; the game's launch settings (`standalone.ini`), its code patches (`legaia2.toggles`), the build profile |
| `ps2-native-recomp/host/` | Window, settings menu, input, mods, updates, achievements |
| `ps2-native-recomp/runtime/src/gs/gpu/` | The **usual renderer** (`gpu.cpp`, `gs.wgsl`), called "the painter" in comments. It is the default |
| `ps2-native-recomp/pcsx2-gs/` | PCSX2 2.8.2's renderer, the base of **Fast**. Each change of ours is listed in its `CHANGES.txt` |
| `ps2-native-recomp/runtime/src/gs/pcsx2/` | Our side of Fast: `wire.cpp` (link to the game), `taa.cpp`, `textures.cpp`, `panel.cpp` |
| `ps2-native-recomp/runtime/src/gs/tex_pack.*`, `tex_key.hpp` | HD texture index, PNG reading and texture keys, shared by both renderers |
| `ps2-native-recomp/tests/` | Tests. `pcsx2_menu.cpp` and `pcsx2_wire.cpp` are the two above |

Fast is chosen with `renderer = fast` in the settings or `PS2_GS=pcsx2`. It uses Vulkan on Linux and Direct3D 11 on Windows.

HD texture packs go in `userdata/textures/`, texture mods in `userdata/mods/<id>/`. For tests, `PS2_TEX_DUMP=<folder>` writes the game's
textures (usual renderer only) and `PS2_TEX_OVERRIDES=<folder>` loads a pack.

## Where the work stands (2026-12-31)

- The newest release is v0.2.0 (2026-12-29). `git log` shows the last code change on `dev-build`. The build installed on
  this PC also has the fixes of 2026-12-31: reserves with Party size 1 or 2, Hyper Arts slowing down in the usual renderer (two rounds), and
  the game staying as a process after its window was closed (`LogTee::stop` in `host/main.cpp` waited until every program started by the game
  had closed the log pipe; tested on Linux with a stand-in `curl` that leaves a program behind).
- Measure speed with the player's current settings (`userdata/settings.ini`): the first Hyper Art fix was timed with older ones and fell short.
- Since 0.2.0: the Fast renderer with FXAA, TAA, FSR, Smooth motion, ambient occlusion, depth of field, real-time lighting, HD textures and
  widescreen menus; big HD packs and FSR's streaks fixed in the usual renderer; the slot machine shown in 4:3; a faster build.
- No requested work is unfinished.

**Not tested**
- Everything since 0.2.0 on Windows, the shutdown fix included (its Windows part has not been compiled). Fast's TAA, FSR, Smooth motion and three lighting effects do not work with Direct3D there.
- A real downloaded HD texture pack, and a graphics card that really runs out of memory.
- Smooth motion on a real 120 Hz screen.
- Story battles with Party size 1 or 2 and Party switching on.
- The glow draw programs (`GLOW` in `gs.wgsl`) on other graphics cards. They are used with Vulkan only.

**Known leftovers, none of them asked for yet**
- `KNOWN_ISSUES.md` still says "dev build only" for TAA and Native loading, but both are in 0.2.0.
- Battle Speed does nothing in some fights.
- Two games started at the same instant can clash over `/GS.mem`.

Update this section when the state changes, or it will mislead the next session.

## Read next

| File | For |
|---|---|
| `KNOWN_ISSUES.md` | Limits, untested parts, measurements |
| `GAME_PATCHES.md` | How each feature works, with the game's memory addresses |
| `CHANGELOG.md` | What changed; "Unreleased" is what the next release will have |
| `PROGRESS.md` | Milestones and the test log |
| `docs/MODDING.md`, `docs/SAVE_FORMAT.md` | Mods and texture packs; the save file's layout |
| `docs/party-switch-re.md` | Notes on switching party members in battle |
| `ps2-native-recomp/README.md` | The framework, with its options and `PS2_...` variables |

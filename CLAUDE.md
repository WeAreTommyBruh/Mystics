# Mystics: handoff for a new session

Mystics is a native PC port of **Legaia 2: Duel Saga (USA, SLUS-20414, and since 2027-01-01 PAL, SLES-50891)**. The game's PS2 code is translated to C++ from the player's own
disc image and built with the vendored `ps2-native-recomp/`. GitHub: `WeAreTommyBruh/Mystics`, default branch `dev-build`.

This file has the rules, the commands and where the work stands. Details are in the documents listed at the end.

## Rules

- **No game content leaves this PC.** The built game (`Legaia2`, `Legaia2-PAL`, their `.exe`, the APK), the disc image, translated code
  (`ps2-native-recomp/generated/`), saves, save states and dumped textures are never committed, uploaded or put in a release.
- **Every test run is silent.** Set `SDL_AUDIODRIVER=dummy` whenever the game or a test program starts. `PS2_NO_BEEP=1` alone is not enough.
- **`userdata/` belongs to the player.** It holds their settings, memory cards and mods. Test in a copy (see "Test"). Their renderer
  setting (`renderer = vulkan`) stays as it is. Never start `./Legaia2` in this folder: it uses `userdata/`, with sound.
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
Close the game first (`pgrep -af '(^|/)Legaia2( |$)'` finds it; `pgrep -x` and the script's own check miss it). The log is
`analysis/port-latest.log`. `--windows` also cross-builds `Legaia2.exe`.

`./build.sh --pal` builds the PAL version and installs `./Legaia2-PAL` (log: `analysis/port-pal-latest.log`). It is a program of its own, with the same
source but `port/legaia2-pal.toggles` and `port/standalone-pal.ini`. So after a change to the source build both, and a change to one `.toggles` or
`standalone` file usually belongs in the other too. A game address in the C++ code must be a `legaia::Address` (`ps2/legaia.hpp`, by its USA
value) with its block in that table; GAME_PATCHES.md, "The PAL version", explains it.

What keeps the build short:
- `port/legaia2.cold` names the translated files that hardly run; they are compiled with `-O1` and without the counts from play
  (`cmake/cold.cmake`; `-DPS2_COLD_CODE=OFF` turns it off). `port/make-profile.sh` makes the list anew together with the counts.
- The test runs that look for unknown game code (step 4, "exploring", about 70 s) are skipped when the translation is the one they last
  found nothing new in. `PS2_EXPLORE=1` runs them all the same.
- The Fast renderer uses precompiled headers on Linux (`-DPS2_PCH=OFF` turns them off).
- `PS2_JOBS` is the number of files compiled at a time. Without it: one per processor thread, at most one per GB of memory.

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
mkdir -p pics; ./Legaia2 --load-state game.state --frames-dir pics --frame-at 3100 --frames 3105
PS2_SPEED_LOG=1 timeout 12 ./Legaia2 --load-state game.state --frames 999999 2>&1 | grep '\[speed\]'
```

- The first line starts a new game and saves a state in the opening. The second writes pictures (`.ppm`, 14 MB each at 4x; also one every
  60 frames). If the folder does not exist it writes none, without an error. The third prints the speed.
- For a change that should not alter the picture, compare the old and new program byte for byte from the same state, in several scenes.
- For speed, copy the player's settings as they are now (they change them, and effects cost a lot) and set only `vsync = off` (with it on, the
  game stays near 60 fps). Run old and new in turn several times from one save state: single runs can be far off. Also time the cheap
  settings (`texture_filter = 0`, effects off): a change that helps at high settings can cost there.
- Do not measure, or start many test runs, while the player is playing anything: it spoils both.
- Set `native_loading = off` when two runs must be exactly alike.
- No save states are kept: `/tmp` is emptied at every restart. A state may only load in builds close to the one that made it, so make new
  ones when needed, and keep them out of git.

**A fight with any character against any boss** (tried on 2027-01-01). Also copy `userdata/saves/` (without the `.lock` files) into the test
folder, point `disc` in its settings to its own `.iso` link, and set `party_size = 1`, `display = windowed` and `native_loading = off`. The
first run loads the player's save and walks about; the second starts the fight by writing to the game's memory (addresses from
`host/cheats.cpp`):

```bash
P=(); for p in 400:start 640:start 700:down 760:cross 900:cross 1020:cross 1140:cross 1260:cross 1500:up 1560:cross 2790:cross 2970:cross; do P+=(--press $p); done
./Legaia2 "${P[@]}" --save-state 4900:field.state --frames 4905
PS2_POKE="$(python3 fight.py 171 0,-1,-1,-1)" ./Legaia2 --rtc 1000000000 --load-state field.state --press 5400:cross --press 5430:cross --save-state 5500:lang.state --frames 5503
```

with this `fight.py` in the test folder:

```python
import struct, sys
boss, party = int(sys.argv[1]), [int(x) for x in sys.argv[2].split(',')]
ram = open('field.state', 'rb').read()[0x5C4:]
word = lambda a: struct.unpack_from('<I', ram, a)[0]
assert word(0x49E8A4) == 0xF, 'not walking about'
poke = lambda a, *v: f'4950:{a:x}:' + struct.pack(f'<{len(v)}i', *v).hex()
print(';'.join([poke(0x3147C8, boss, -1, -1, -1), poke(0x314808, *party), poke(0x422D24, word(0x422D24) | 0x200),
                poke(0x4A4120, word(0x4A4120) | 0x404), poke(0x49E8A4, 0xA)]))
```

- 171 is Avalon. The party is 0 Lang, 1 Maya, 2 Kazan, 3 Sharon, 4 Ayne. `lang.state` is at the screen where the commands of an Art are entered.
- PAL: the same with `Legaia2-PAL`, `standalone-pal.ini`, `disc_pal` in the settings and the card `legaia2-pal.ps2` (the game sees only saves in the folder
  `BESLES-50891`, and only when every page's ECC is right). In `fight.py` the addresses are 0x314CC8, 0x314D08, 0x425514, 0x4A6B40 and 0x4A12A4. The title menu comes
  later: `400:start 640:start 930:cross 1060:cross 1180:cross 1300:cross 1420:cross 1600:up 1640:cross 2870:cross 3050:cross`, walking from 3300 on.
- Write only the pictures you need (`--frame-every 100000` with `--frame-at`): `/tmp` holds 11 GB and fills up quickly.
- An Art is its directions from frame 5510 on, one every 12 frames, then Cross three times, 25 frames apart. Lang's Roaring Fang (the
  heaviest Art found, at frames 5835 to 5895) is `5510:up 5522:right 5534:left 5546:up 5568:cross 5593:cross 5618:cross`. Avalon may answer
  with Nothingness, as heavy. Whether he does can change between builds, so save a state just before a scene that is to be compared.

**Finding what is slow in the usual renderer** (60 fps is 16.7 ms a frame)

- `PS2_FRAME_LOG=FILE` writes the time of every frame. Take the mean over a stretch: single times come in bunches.
- `PS2_GPU_PROFILE=FROM,TO,FILE` times each piece of graphics work in those frames, and `python3 ps2-native-recomp/scripts/gpu_profile.py FILE`
  sums it up. On the RX 5600 XT the milliseconds it prints must be multiplied by 10.
- `PS2_GS_SHADER=FILE` with `PS2_GS_SHADER_TRUSTED=1` runs another `gs.wgsl`, and `PS2_BLIT_SHADER=FILE` another `blit.wgsl`, without a build.
  Compare such a run only with another that loads a `gs.wgsl` file: with one, batches are split up differently.
- `PS2_PRESENT_DUMP=FOLDER` with `PS2_GPU_PROFILE` writes the pictures as the window gets them, effects included; `--frames-dir` has only the
  game's own picture. Compare both when `blit.wgsl` or an effect changes.
- Tried without gain: 4 x 4 squares for decoded textures, a trimmed program for plain 3D batches, `RADV_PERFTEST=cswave32`,
  the card's own triangle hardware (`PS2_GPU_HW=1`, much slower), skipping layers that a later one hides. Code added to the
  general draw program slows down all it draws, even where that code never runs.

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

## Where the work stands (2027-01-02)

- The newest release is v0.2.0 (2026-12-29). Everything after it is on `dev-build`, pushed, and installed on this PC.
- The PAL version works since 2027-01-01 and runs at 60 pictures a second with the USA version's timing since 2027-01-02 (GAME_PATCHES.md, "Speed"; PROGRESS.md has what
  was tested). `keep_words` and the last block of `legaia2-pal.toggles` belong to it, and `host/palvoice.cpp` for the voices. Both versions are installed on this PC from the same source.
- Done on 2027-01-01: ambient occlusion and SSAA in the usual renderer at about half the cost (`blit.wgsl`, `small_depth`), and a faster build
  (see "Build"). `ae1b6b3` is the last code before it.
- Fixed on 2026-12-31: reserves with Party size 1 or 2; Hyper Arts slowing down in the usual renderer, in two rounds; and the game staying as a
  process after its window was closed (`LogTee::stop` in `host/main.cpp` waited until every program started by the game had closed the log
  pipe; tested on Linux with a stand-in `curl` that leaves a program behind).
- With the player's settings (1080p, SSAA, 8x texture filter, Smooth motion, ambient occlusion, real-time lighting) the heaviest scenes now take
  13 to 15 ms a frame on the RX 5600 XT, so there is little to spare. The numbers are in `KNOWN_ISSUES.md`.
- Since 0.2.0: the Fast renderer with FXAA, TAA, FSR, Smooth motion, ambient occlusion, depth of field, real-time lighting, HD textures and
  widescreen menus; big HD packs and FSR's streaks fixed in the usual renderer; the slot machine shown in 4:3; a faster build.
- No requested work is unfinished.

**Not tested**
- The PAL version: a playthrough, Windows, the slot machine, the race's clock at 60, its voices by ear, Japanese voices, freecam, achievements, and a real PAL save.
- Everything since 0.2.0 on Windows. The code of 2026-12-31 to 2027-01-02 (build changes too) has not even been compiled for it: do that (`./build.sh --windows`) before the next
  release. Fast's TAA, FSR, Smooth motion and three lighting effects do not work with Direct3D there.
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

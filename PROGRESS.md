# Legaia 2: Duel Saga (USA, SLUS-20414) — Native PC Recompilation: Progress Tracker

Status legend: **DONE** = implemented and tested (test named) · **PARTIAL** · **TODO** · **BLOCKED**

Nothing is marked DONE without a test run that showed it. Headless runs mean `ps2run` with no window,
scripted pad input and a saved frame every N frames; the frames were inspected by eye.

## Environment

| Item | Value |
|---|---|
| Host | Debian 13, Linux 6.12, 8 cores, 21 GB RAM, AMD RX 5600/5700 (Navi 10) + Vega iGPU, Vulkan |
| Framework | exoteric33/ps2-native-recomp, cloned 2026-11-28 (HEAD `5ebcc59`), updated to v0.1.0 on 2026-12-21 (`bc8859d`) |
| Compiler | clang 22.1.8 via `deps/bin/clang++` (`--no-default-config`, system libstdc++ 14 for `<format>`) |
| SDL2 | 2.32.10 built from source into `deps/sdl2` (X11, Wayland, PulseAudio, PipeWire, ALSA, HIDAPI) |
| Disc | `Legaia 2 - Duel Saga (USA).iso`, BOOT2 `cdrom0:\SLUS_204.14;1`, PCSX2 CRC `F2EEC598` |

## Executable analysis (SLUS_204.14)

- ELF32 MIPS (R5900), entry `0x00100008`, one LOAD segment `0x100000`–`0x63489C`.
- `.text` 0x1F02F4 bytes at `0x100000`; `.vutext` 0x6800 at `0x2F0300`; `.data`, `.rodata`, `.sdata`, `.bss`
  (0x18FE1C); 11 `.DVP.overlay` sections (VU microcode overlays, linked at 0).
- Disc layout: `FS.BIN`/`FS1.BIN`/`FS2.BIN` (+`FS.DIR`) game archives, `MOVIE.PSS` (FMV, IPU),
  `IOPRP250.IMG` (IOP reboot image, 15 modules), `IRX.PAC` (packed IRX drivers, loaded from EE buffers),
  `SYSTEM.PAC`, `NOWLOAD.DAT`.
- IOP modules seen at runtime: sio2man, padman, Sound_Device_Library (libsd), mcman, mcserv, `sndn2_driver`
  (game sound driver, RPC server `0x736E646E` "sndn").
- Uses VU1 heavily (3M microprogram starts in 3,600 frames), GIF PATH1/2/3, IPU for FMV.
- No self-modifying EE code windows were detected by `windows.py`.

## Workflow milestones

| # | Milestone | Status | Evidence |
|---|---|---|---|
| 1 | Set up PS2-Native-Recomp | DONE | translator tools built; `build.sh` automates setup |
| 2 | Analyse USA executable | DONE | see above |
| 3 | Generate recompiled code | DONE | 125 units, `generated/legaia2`; exploring round 1 found 0 missing entry points |
| 4 | Build native runtime | DONE | `ps2-native-recomp/build/native-legaia2/ps2run` |
| 5 | Reach boot sequence | DONE | headless run 1: SCEI "Presents" at frame 300 |
| 6 | Render title screen | DONE | headless run 1: title with NEW GAME/CONTINUE at frame 600 |
| 7 | Reach main menu / New Game | DONE | headless run 1: New Game starts the in-engine opening (frames 1200–3600) |
| 8 | Load a playable area | DONE | headless runs 2–3: Lang in his room at frame 9600, stick input moves him (camera follows through the house); save state `states/lang_room.state` |
| 9 | Missing runtime functionality | TODO | none found yet |
| 10 | Stable exploration and combat | PARTIAL | random battles, the Avalon boss and Debug boss fights won headless and in a window (2026-11-29 to 2026-12-10); no crash or untranslated code found |
| 11 | Remove PS2-Native-Recomp frontend/menu | DONE | standalone mode: no arguments, disc auto-found, game boots directly; dev menu/keys/title stats only with `--dev`. Run in Linux windows since 2026-12-04 |
| 12 | Native PC settings | PARTIAL | settings menu (SETTINGS on the title screen, Settings in the game's CONFIG page, or the Settings row of Debug & cheats, which F1 / Select+Start opens on the field) with Display, Graphics, Gameplay, Debug and Updates pages, persisted in `userdata/settings.ini`; navigation, mouse and live changes tested in a Linux window; Windows untested |
| 13 | 16:9 + resolution scaling | PARTIAL | Hor+ 16:9, 21:9 and Fill window in field and battle (GAME_PATCHES.md W1, W4, W5); internal scale 1x-4x and Borderless resolution tested in a window (2026-12-10); see KNOWN_ISSUES B1 for 4K |
| 14 | Full playthrough | TODO | |
| 15 | Optimisation | PARTIAL | Reused GS drawing setup, specialised the common packed vertex stream, reduced depth-effects work and split dense raster batches on Navi 10; upscaled bilinear triangle strips take a fast path (2026-12-22). |
| 16 | Standalone build | PARTIAL | `build.sh` puts the game in the repo root (Legaia2, libSDL2 via $ORIGIN, standalone.ini, LICENSES) next to `disc/`; Windows: `build.sh --windows` (cross-compiled, tested under Wine) or `build-windows.bat` (native, not yet tested) |

## Feature verification (Step 8)

| Feature | Status | Notes |
|---|---|---|
| Boot/logos | DONE | headless |
| Title screen | DONE | headless |
| FMV (MOVIE.PSS) | PARTIAL | intro/attract movie plays when idling at the title (headless, ~frame 3000–5400, IPU decoded 142M qwords, CG frames correct); story FMVs and audio sync not checked |
| Audio | PARTIAL | sound driver loaded and served 3,586 RPC calls; not listened to yet |
| Exploration | PARTIAL | house → map transition → village; cutscenes, dialogue portraits, name entry, free control in the village square (headless, scripted) |
| Battle | PARTIAL | Hunter's Wood random battles, Avalon, Debug boss fights and a Lang-benched party won (headless and in a window); widescreen Command, Arts and Select Enemy checked |
| Save/Load (memory card) | DONE | loading: a PCSX2 card imported, "Load Successful" → world map (Demiurge Tower). Saving: "Save Successful" in Hunter's Wood (save anywhere, G1) and that save loads back (2026-11-29) |
| Widescreen | PARTIAL | field, dialogue, menus, save list and battle screens at 4:3, 16:9, 1.91:1 and 21:9; world map top strip and other screens not fully checked |
| Controllers | PARTIAL | the owner's pad is used in play; virtual pad scripts (`PS2_PAD_SCRIPT`) drive the menus; Xbox icons (G8); buttons cannot be remapped in the menu |
| Full story | NOT TESTED | |

## Test log

- 2026-12-22 third person camera, temporal AA, native loading, faster strips (`6e14246`), Linux Vulkan, RX 5600 XT, Ryzen 5 3400G:
  - Avalon battle at 4x, no frame limit, average of 4 runs: 146 to 155 fps, processor time per frame 20.2 to 17.6 ms. With 4x or 2x plus
    anisotropic filtering the frame rate did not change.
  - New features off: 41 pictures (battle and camp, 4x, anisotropic) byte-identical to `f5c96e6`. Native loading off: save state and sound
    identical at frame 4690, checked before the strip change went in.
  - Black frames with native loading off and on (headless, no read-ahead): loading a save 78 / 32, title menu 64 / 34, area change 86 / 24.
  - Temporal AA: picture change between frames standing still in the camp 0.98 to 0.24; graphics card load 72 % to 79 % at 60 fps.
  - Third person in a hidden window: F7, L1 + R3, right stick, mouse, walls, and back to the game's camera in battle.
  - `ps2drawstriptest`: 100,000 cases, 0 different (the old code failed 804 of 16,000 with filtering and effects). `ps2discstreamtest` and the
    cdvd, spu2, adma, program units and draw setup tests pass. `ps2padtest`: 1 of 88 checks fails.
  - Not run on this commit: the full `build.sh`, the Windows cross-build and Android.

- 2026-12-12 Linux Vulkan performance, RX 5600 XT: at 4× internal resolution with the owner's 1080p settings, Avalon rose from
  77.5–78.6 to 102.2–103.4 uncapped emulated frames/s. The benchmark covered frames 12450–13489 from the same save state.
  The village at 4× with default filtering and effects ran at 150.7 frames/s before and 151.2 after. The GPU now splits only dense
  batches covering up to 1024 tiles on this adapter at 4×. 27 frame captures across Avalon, the village and the attract demo matched
  pixel for pixel, as did 40 Avalon window frames with all three depth effects active. PCSX2 2.8.2 averaged 114.2 frames/s at 4×
  in an isolated Avalon run with a separate save state and its own graphics settings.

- 2026-11-28 run 1 (`port.sh` exploring round, 3,600 frames, Start@300 then Cross every 300):
  no crash, no untranslated code, 3,492 pictures in 3,600 refreshes, 30.5M GS primitives.
- 2026-11-28 run 2 (14,400 frames, Cross every 90): through the opening, dialogue choices render; player control
  in Lang's room by frame 9,600. No crash, no misses.
- 2026-11-28 run 3: same input to 9,600, state saved; stick down/left/right moves Lang, camera follows.
- 2026-11-28 widescreen A/B from the saved state with the toggle build: Hor+ 16:9 correct in the field.

- 2026-11-28 standalone tests (SDL_VIDEODRIVER=dummy, real GPU): no disc → message naming `disc/`; ISO in `disc/` found and
  verified by SYSTEM.CNF; boots with generated arguments; `userdata/` gets settings.ini, keys.ini, saves/legaia2.ps2, logs/.
  Edited settings.ini (4:3, 1920x1080, VSync off, Sharp) read back correctly (no --widescreen, PS2_SCALE=3, PS2_LOOK=sharp).
  `--dev` keeps the developer menu. Settings menu drawn offline over a game frame (`menu_render` harness) and inspected.

- 2026-11-28 renderer test (scratch copy of the standalone program, SDL dummy video, 700 frames each): Vulkan on RX 5600 XT
  12 s, OpenGL (wgpu GL backend, Mesa GL 4.6) 14 s, Software (C++ GS) 20 s; identical primitive counts and pacing. Headless
  captures of the title (frame 650) and 3D opening (frame 1300): OpenGL and Software pictures match Vulkan's.

- 2026-11-28 story runs from saved states: house → village (map transition), village raid cutscene, dialogue with portraits,
  name entry screen (renders correctly; Start = OK), free control in the village square at ~frame 17,700. No crash, no misses.
  States: `states/lang_room.state` (9,600), `states/village.state` (14,100).
- 2026-11-28 FMV: idle at the title → MOVIE.PSS intro plays (IPU 142M qwords decoded, CG frames correct). An earlier run that
  looked frozen at the movie's start was only very slow while three test runs shared the CPU (backtrace: EE→DMA→VIF→VU
  interpreter, not a loop; the clean rerun ran through).

- 2026-11-28 anti-blur: draw trace of frame 9620 found the game's last draw is a full-screen frame blend (previous display
  buffer at FIX 0x32 ≈ 39 %, bilinear, UV 640.6×224.6). With PS2_ANTI_BLUR=1 it is skipped: village frame 14130 visibly
  sharper (62 % of pixels differ), UI/text/fades intact; boot, memory-card message, title fade-in, opening checked.

- 2026-11-28 memory card import: the user's PCSX2 card (`~/.config/PCSX2/memcards/card_export.ps2`, BASLUS-20414 +
  BESLES-50891) installed as `dist/Legaia2-linux/userdata/saves/legaia2.ps2`. It had one page (page 1, outside the 340-byte
  superblock mcman reads) whose ECC was for a blank page while 8 bytes were written there, which the runtime's card check rejects;
  the installed copy has that page's ECC recomputed (2 bytes differ, `mcformat.py check`: fine). The original was not changed.
  Tested on a copy: Continue → slot 1 → 3 saves listed → Yes → "Load Successful" → world map. State `states/worldmap_lv99.state`.

## Standalone game and PC settings

Start: `./Legaia2` in the repo root (or `--dev` for the framework's quick menu, F2/F5/F8/F9 and speed in the title).

| Setting | Values | Applied | Persisted |
|---|---|---|---|
| Resolution | 640×480, 1280×720, 1920×1080, 2560×1440, 3840×2160 (only those ≤ desktop) | live: internal scale 2/3/4/4/4× (from render_lines = 224, GAME_PATCHES W3) + window size or fullscreen mode | settings.ini |
| Aspect ratio | Fill window (default) / 4:3 / 16:9 / 21:9 | live: display shape + game's widescreen values (GAME_PATCHES.md W5) | settings.ini |
| Display | Windowed / Borderless / Full screen (F11: windowed↔borderless) | live | settings.ini |
| VSync | On / Off | live (`set_vsync`: Fifo vs Mailbox/Immediate) | settings.ini |
| Anti-blur | On (default) / Off | live (`ps2::set_anti_blur`; GAME_PATCHES.md W2) | settings.ini |
| Widescreen UI | on with 16:9 / Fill window (standalone.ini `wide_ui = 1`), element by element | live (GAME_PATCHES.md W4) | standalone.ini |
| Speed-up | 4x target, toggled with F3 or R3 (2x / 3x removed 2026-12-09) | live | |
| Renderer | Auto / Vulkan / OpenGL / Software (+ Direct3D 12 on Windows) | next start (`PS2_GPU_BACKEND` vulkan/gl/dx12; Software = `PS2_GS=cpu` + SDL renderer) | settings.ini |
| Filtering | Crisp, Soft, Sharp — the output filter | live | settings.ini |
| FSR upscaling | On / Off: FSR 1 (EASU + RCAS in blit.wgsl; for the Fast renderer in taa_glsl.hpp) in place of Filtering | live | settings.ini (`fsr`) |
| Anti-aliasing | Off, or any of FXAA (the look's smooth edges), TAA (GPU renderer only, GAME_PATCHES.md W10) and SSAA (raises the internal scale one step, up to 4x) | live | settings.ini (`filter`, `taa`, `ssaa`) |
| Text and menus | Soft / Sharp / Sharpest / Bilinear (2D upscale filter; Bilinear needs the GPU renderer) | next start | settings.ini (`text`) |
| Volume | 0–100 % (master; the SPU2 mixes music and effects together) | live | settings.ini |
| 3D texture filtering | Game default / Bilinear / Anisotropic 2x, 4x, 8x (GPU renderer) | next start | settings.ini |
| Smooth motion | Off / On: in-between frames on 120 Hz+ screens (GAME_PATCHES.md W6) | live | settings.ini |
| Camera | Game (default) / Third person; F7 or L1 + R3 (GAME_PATCHES.md G14) | live | settings.ini (`camera`) |
| Native loading | On (default) / Off (GAME_PATCHES.md R1) | live | settings.ini (`native_loading`) |
| Battle Speed, Skip Arts, Party switching | 1x (default) to 3x; Off (default) / On; Off (default) / On ([party switch notes](docs/party-switch-re.md)) | live (Party switching: next battle) | settings.ini (`battle_speed`, `skip_arts`, `party_switch`) |
| Mods | on / off for each mod, in order (docs/MODDING.md) | next start | userdata/mods/enabled.txt |
| Ambient occlusion, Depth of field | Off / On each (GAME_PATCHES.md W7) | live | settings.ini |
| Real-time lighting | Off (default) / On (GAME_PATCHES.md W8) | live | settings.ini |
| HD textures | Off (default) / On, pack in `userdata/textures/` | next start | settings.ini |
| Gameplay | Random encounters, Always escape, EXP multiplier, Party size, Rename characters, Lang, Rainbow Lang, Voices (GAME_PATCHES.md G3–G10, G12, G13) | live (Voices: next start) | settings.ini |
| Keyboard and mouse controls | rebinding page | live | keys.ini |
| FPS | not offered: the game's own frame pacing is kept (see KNOWN_ISSUES) | | |

## Framework changes

`ps2-native-recomp/` is vendored in this repo (not a submodule/fork); see
[docs/ps2-native-recomp-changes/](docs/ps2-native-recomp-changes/) for exactly what was changed,
with portable `git am`-able patches against the upstream commit it was vendored from.

- `2471b20` `--aspect-flag ADDR` (runner) and `port.sh --toggles FILE`: run-time switchable code patches.
- `dfc8fb3` standalone game mode (`host/settings.*`), player layout of the quick menu, live VSync, `$ORIGIN` run path.

- 2026-11-29 FSR / FXAA / SSAA: blit.wgsl compiled and run in a window (village, 1x inner resolution, 960x720): with Sharp the new shader
  gives the same pixels as before (PS2_BLIT_CHECK: 0 of 691,200 differ); FSR draws slanted edges as smooth lines where Sharp shows
  steps. SSAA: standalone start at 1280x720 uses inner scale 3 without it and 4 with it. Not yet tried by a player in a window.
- 2027-01-01 PAL version (SLES-50891), `./build.sh --pal` on Linux, pictures looked at with both renderers: boot logos, movie (played in part,
  skipped with Start), title, new game up to Nohl, load, world map and a field with the third person camera, field menu with CONFIG's Settings row,
  saving over a slot (slot files follow), a fight against Avalon from the field and from Debug & cheats, Roaring Fang with its effects, Party
  size 1, Party switching, Always escape, EXP 1x and 3x (2,185 and 6,555), results screen. 50 fps at normal speed; without a limit as fast
  as USA (187 and 128 fps in two scenes). USA afterwards: 532 renderer tests good, 39 pictures byte-identical to the build before.
  Not tested: a real playthrough, sound by ear, the slot machine (its code was compared), Japanese voices, freecam, achievements, Windows, a player's own PAL save
  (the test card was a USA card with the PAL folder name).
- 2027-01-02 PAL version at 60 pictures a second, on Linux. Speed: the same as the USA version's in the title, the field and the demo
  scenes (both read 60.4 in the speed log), 50 in the film, and 60 again after it was
  skipped. New game to the first room, compared with the USA version (one picture in 100, 38 in all): every one from the opening on came at the same distance of
  72 pictures (the start menus differ), apart from a dark one where the scene changes, and the sound kept its distance too, with the USA disc's voices and with the
  ones made from the PAL disc. Avalon battle with Roaring Fang: picture for picture as the USA version in one run; in the other he answered with another move.
  A USA card with the PAL folder name shows the same play times in both. The USA version is unchanged: a field scene and one of two battle runs were the same as
  the old program's, byte for byte, pictures and sound (the other battle differs by chance, old against old too). The Fast renderer's 532 tests pass. Not tested: the race's clock, the slot
  machine, later story scenes, Japanese voices with PAL, Windows, and the voices by ear.
- 2027-01-02 The field's ghost in the movie (GAME_PATCHES.md W7), on Linux, usual renderer with ambient occlusion and real-time lighting. Movie started from Hunter's Wood
  with the debug page's memory writes: before, every other picture differed from the one without effects, in the USA and the PAL version; now all 20
  compared are the same, from four start frames (USA). Field, field menu, the start of an Avalon fight (with depth of field too) and the title's demo after the movie: the same
  pictures as before the change. The Fast renderer leaves the movie alone already; its 532 tests pass. Not tested: Windows.

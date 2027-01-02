# Changelog

What changed in Mystics, newest first. Downloads and full notes for each release are on the
[releases page](https://github.com/WeAreTommyBruh/Mystics/releases).

## Unreleased (Devbuild)

In the `dev-build` branch, not in a release yet. See [Devbuild](README.md#devbuild) for how to get it.

### New
- **Third person camera.** An over-the-shoulder view while you walk around. Settings → System → Camera, F7, or L1 + R3. Look with the right
  stick, the mouse or I J K L. It stops at walls, and battles keep the game's own camera. Off by default.
- **Skip Arts.** Press L3 (X on the keyboard) once to skip the Art being played or a story scene. Hold it to keep skipping, press again to
  stop. Off by default.

- **Fast renderer.** Settings → Graphics → Renderer → Fast (from the next start). It needs far less of the graphics card. FXAA, SSAA, TAA,
  FSR, ambient occlusion, depth of field, real-time lighting, Smooth motion, HD textures, texture mods, widescreen menus, the title's
  SETTINGS row and the Switch Party button work with it. TAA, FSR, Smooth motion and the three effects need Vulkan there, so on Windows,
  where it uses Direct3D 11, only the others work. On Linux it needs the package `libshaderc1`. Tested on Linux only.
- **The PAL version of the game.** Put your PAL disc (SLES-50891) in `disc` and build: you get `Legaia2-PAL`, next to the USA game if you
  have both (`./build.sh --pal`). Settings, both renderers, widescreen, the third person camera, Party switching, the gameplay options and Debug & cheats work
  in it. It runs at 60 pictures a second with the USA version's speed (the PS2 game ran at 50; only the film still does). It has its own memory card. The PAL disc's blurry, slightly shrunk picture with a thin black frame is
  gone: it is as sharp as the USA one. The title screen now shows USA or PAL under the version. Tested on Linux only, in short scenes, not in a whole playthrough. Android is still USA only.

### Faster
- The game now needs about 11 % less processor time with the usual renderers. The build lays the program out by counts taken from real play
  (`PS2_TUNED=0 ./build.sh` builds without them).
- With the Fast renderer at 4x and no speed limit, on a Ryzen 5 3400G with an RX 5600 XT: about 350 fps in a boss battle (PCSX2 2.8.2: 320),
  325 in 16:9, and 257 on the world map (PCSX2: 253).
- Hyper Arts with big light effects slow down much less with the usual renderer. On an RX 5600 XT at 4x with SSAA, the 8x texture filter,
  Smooth motion, ambient occlusion and real-time lighting, the light pillars of Lang's Roaring Fang now take about 15 ms a frame and Avalon's
  Nothingness 13.5. They took 20 and 22, too long for 60 fps. Fights and walking around are faster too. The picture is the same.
- Ambient occlusion and SSAA cost about half as much with the usual renderer. With the settings above, walking around went from 154 to 187 fps
  without a speed limit, and the light pillars from 15.3 to 13.9 ms a frame. The soft shadows differ by amounts too small to see.
- Building takes about a third less time: 340 s in place of 531 for a full compile on a Ryzen 5 3400G. Code that hardly runs is compiled quickly,
  `PS2_JOBS` now follows the processor and the memory, and a build whose translated game code did not change skips the test runs that
  look for unknown code (about 70 s). The game's speed changes by 1.5 % at most.

### Fixed
- With Party switching on and Party size 1 or 2, the reserve members joined the fight as extra fighters. The results screen then showed blank
  members with LV 0, the EXP was split with them, and the Switch Party button was missing. They now wait as reserves, as with a party of
  three. A member you switch in stays in the party after the battle.
- The game could stay in memory after you closed it, with the memory cards locked, so the next start had no saves. It happened when a program
  the game had started was still running. It no longer waits for that program.
- With ambient occlusion, depth of field or real-time lighting on and the usual renderer, the opening movie could show a faint ghost of the place you
  played it from (trees, people) when started from Debug & cheats. The effects now leave the movie alone.
- The Phorchoon slot machine was out of shape in widescreen, with the coin count outside its box. It is now shown in 4:3, and widescreen
  comes back when you leave it.
- With Anti-blur on (the default), FSR left fine horizontal streaks and small steps on slanted edges and soft ground. It now enlarges the
  lines the game drew, not the picture that shows each of them twice.
- With the usual renderer, an HD texture pack with more than 112 MB in one scene nearly stopped the game (1 to 2 fps) and drew wrong textures.
  Such a scene now runs about as fast as without a pack, and any pack costs less speed than before. The files are read in the background, so
  the game's own texture shows for a moment.

### Not tested yet
- The third person camera indoors, while talking and in menus.
- These features on Windows and Android.

## v0.2.0 (2026-12-29)

### New
- **TAA.** Settings → Graphics → Anti-aliasing now also has TAA, alone or with FXAA and SSAA. It steadies edges and thin lines that
  shimmer. Menus and text stay sharp. Needs a GPU renderer. Off by default.
- **Native loading.** The game loads at your PC's speed instead of the PS2 disc drive's. Settings → System → Native loading. On by default.
- **Mods page.** Settings → Mods turns mods on and off and shows what each one changes. Mods can now replace game files, say which other mods
  they need or clash with, and set gameplay options. See the [modding guide](docs/MODDING.md).
- **Party switching.** Settings → System → Party switching adds a Switch Party button (L2) to the battle menu with TACTICS, BATTLE, RUN and
  AUTO. Pick which of your two reserve members comes in, then who goes out. It uses no turn. Off by default.
- **Party size.** Fight with 3, 2 or 1 member. The others sit out but stay in your party.
- **Battle Speed.** Battles at 1x, 2x or 3x. Choosing commands stays at 1x.
- **Update button.** The title screen's update button now uses the game's own letters and Triangle icon.

### Faster
- 3D drawing takes less processor time when the picture is upscaled. In one test battle at 4x the average went from 146 to 155 fps, with about
  13% less processor time per frame. With anisotropic filtering on there was no gain, as the graphics card is the limit there.
- Black screens while loading are shorter, counted in frames at 60 a second:

  | | Native loading off | On |
  |---|---|---|
  | Loading a save | 78 | 32 |
  | Title menu | 64 | 34 |
  | Changing area | 86 | 24 |

### Fixed
- 4x speed-up falling to 1x and back in busy battles. The graphics card was drawing frames the screen never shows.
- The settings menu's sounds are now the game's own for moving, choosing and going back. Moving the mouse quickly over the rows no longer
  makes them glitch.
- Renderer = OpenGL crashed at the start on Linux desktops with Wayland, and used the slower graphics chip on PCs with two.
- Windows setup stopping with "Missing: Kitware.CMake". It no longer uses winget: the build tools are downloaded into the Mystics folder.
- Setting up a second time in RecompLauncher could spoil the saved path of the disc image on Windows.
- The first Linux build ending without a message.
- With texture filtering or the depth effects on, some triangles were drawn without their filter or were not marked as 2D.

### Under the hood
- ps2-native-recomp updated to v0.1.0. Its license changed from MIT to GPL-3.0-or-later.

### Not tested yet
- These features on Windows.

## v0.1.9 (2026-12-16)

### New
- Each of the 12 save slots is also kept as its own file, and `port/legaia2_save.py` imports and exports saves.
- Memory card slot 2 has its own card. New cards start formatted.
- A note shows which card file is being written while the game saves.
- The title screen shows the version, and an Update button when a newer one is out.
- Debug & cheats can play the opening movie.
- Gentler ambient occlusion and real-time lighting, and less processor use while waiting for the next frame.

### Fixed
- The game freezing when you quit from Settings opened on the field.
- Sound stopping after opening Settings or Debug & cheats on the field.
- A see-through disc around glowing things with real-time lighting on.
- A console window opening beside the game on Windows.
- The title's SETTINGS row and version disappearing while a note was shown.

## v0.1.8 (2026-12-15)

### New
- Settings and Debug & cheats drawn in the game's own look, opened from the title screen, the CONFIG page or F1 on the field.
- Esc quits the game. Start moved to Enter on the keyboard.
- Ambient occlusion and Rainbow Lang.
- Boot logos keep their 4:3 shape in widescreen.
- Return to title screen, and the enemy's HP bar while picking commands.
- If the game crashes on start with the chosen renderer, the next start uses Vulkan.
- Faster texture uploads and drawing, mostly on AMD RX 5000 cards.

### Fixed
- The Windows setup looking stuck at "Extracting archive...", and unpacking without `unzip`.
- Maxed stats going back to normal after a battle.
- HP and MP numbers drawn over labels in the item target list.
- SETTINGS on the title screen not selectable without a save.
- Grey patches in the battle sky with real-time lighting on.

## v0.1.7 (2026-12-12)

### New
- Japanese voices from your own Japanese disc.
- Depth of field and real-time lighting.
- Resizable settings menu, and typed values in Debug and cheats.
- EXP multiplier below 1x.
- Smoother 4x speed-up and a faster title screen demo.

### Fixed
- RecompLauncher setup sitting at 5%, and the game not finding the disc right after setup.
- Real-time lighting smearing, and VSync turning off, during speed-up.
- The settings menu being too small at high resolutions.

## v0.1.6 (2026-12-10)

### New
- A settings menu you can drag around while the game keeps running.
- Smooth motion for 120 Hz and faster screens.
- Debug and cheats: teleport, boss fights, stats, money and items.
- Speed-up is always 4x.

### Fixed
- Speed-up dropping back to 1x after a few seconds.
- Resolution doing nothing in Borderless, and a blocky picture behind the menu after changing it.
- Walking instead of running when two direction keys were pressed.

## v0.1.5 (2026-12-08)

### New
- 21:9 widescreen.
- Smoother 4x speed-up with sound at the same pitch.
- RecompLauncher support.
- Lang can go to the reserve (experimental).

### Fixed
- Speed jumping, choppy pictures and cut-off sound during speed-up.
- The title logo stretched in widescreen, and menu letters losing strokes at 21:9.

## v0.1.4 (2026-12-07)
- New: update check at start and from the menu, with a Stable and a Preview channel.
- Fixed: Bilinear UI filtering skipping the party's face icons.

## v0.1.3 (2026-12-02)
- New: Bilinear and Anisotropic texture filtering, EXP multiplier, character renaming, settings in groups.
- Fixed: SSAA giving every resolution the same internal scale, and the results banner showing the wrong EXP.

## v0.1.2 (2026-11-30)
- New: the menu shows when FSR pauses SSAA.
- Fixed: FSR and FXAA being skipped at common sizes.

## v0.1 and v0.1.1 (2026-11-29)
- First community playtests.

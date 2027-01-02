# Known issues, limitations and technical blockers

## Blockers

### B1. True 3840×2160 internal rendering is not possible with the current GS renderer
`PS2_SCALE` (runtime/src/gs/gpu/gpu.cpp) is an integer 1–4 multiple of the PS2 framebuffer. Legaia 2 renders
640×448, so the highest real internal resolution is 2560×1792 (4×). Enough internal resolution for 720p
(2× = 1280×896), 1080p (3× = 1920×1344) and 1440p (4× = 2560×1792) exists today; 2160p needs 5× (3200×2240),
which needs the renderer's per-pixel sample layout extended past 4× (16 samples per PS2 pixel today, 25 at 5×).
Until then a 4K output is the 4× image scaled to the window. Legaia 2 draws 224-line fields, so 4× gives 896 real lines
(GAME_PATCHES W3). 4× measured at ~80 fps unpaced on the RX 5600 XT (village scene, headless).

### B2. No root on the development machine
SDL2 development files are not installed system-wide; `build.sh` builds SDL2 2.32.10 into `deps/sdl2`.
The inherited toolchain (`CC`/`CXX`/`LDFLAGS` from retcomm cmake-clang) points at a sysroot with GCC 12's
libstdc++, which lacks `<format>`; `env.sh` overrides it.

## The PAL version (Devbuild)
- Tested on Linux only, in short scenes (PROGRESS.md, 2027-01-01). Nobody has played it through. Not tested: the slot machine, Japanese voices,
  freecam, achievements, and a save made by a real PAL game.
- It runs at 60 pictures a second with the USA version's speed, except the film, which has 25 pictures a second and stays at 50 fields. Not tested at 60: the
  race's clock, and most story scenes.
- Its voices are timed for 50. With the USA disc's `.iso` also in `disc`, the right ones come from there. Without it they are fitted while playing: most lines
  come within a third of a second of the USA version, a few up to about a second off, and some are spoken a little faster. Nobody has listened to them yet.
- Saves, save states, and mods with patches or game files work only in the version they were made for.
- The Android version is made from the USA disc only.

## Limitations inherited from PS2-Native-Recomp
- Since v0.1.0 the framework also has a faster renderer made from PCSX2's (Renderer = Fast in the settings, or `PS2_GS=pcsx2`; without the
  shaderc library, Debian's `libshaderc1`, it does not start and the usual one draws). In the Avalon battle at 4x it ran at about 189 to 208
  fps against 148 to 159. The older one is still the usual one in Mystics; the fast one is untested on Windows. HD textures,
  FXAA, TAA, FSR, Smooth motion, ambient occlusion, depth of field and lighting are in both (all but HD textures and FXAA in the fast one only with
  Vulkan, not with Windows' Direct3D). The widescreen UI, the title's SETTINGS row and the Switch Party box are in both (gs.cpp, `feed`).
- The usual renderer has at most 976 MB for the HD textures of one scene (less when the graphics card allows less in one piece). It starts with 128 MB
  and takes more when a scene needs it; a test pack of 4x textures needed 120 to 244 MB. What does not fit is drawn smaller or as the game's own
  texture. `PS2_TEX_OVERRIDE_MB=<n>` sets a lower limit, for a card with little memory.
- Slower than PCSX2 on the same PC in the framework author's measurements (GS done in compute shaders).
  Measured 2026-12-13 in the Avalon battle (RX 5600 XT, Ryzen 5 3400G, Linux Vulkan, unpaced, the window's thread layout). Before
  these changes the graphics chip was the limit (99 % busy even at 1x), not the processor. Each frame the game sends about 85 textures (8-bit, 13 of them
  256x256) and 93 palettes again, mostly to swap textures through the same memory. Two changes on 2026-12-13 took the battle at 4x from
  about 132 to 175 fps (chip time 7.1 -> 5.2 ms a frame; 1x 160 -> 162 fps), with every 4x and 1x frame byte-identical over 144 battle
  and 172 field captures: 8-bit uploads are written a whole GS column (16 words) at a time instead of texel by texel in every sample
  (PS2_GPU_UPLOAD_COLUMNS=0 turns it off), and an upload that would put back the bytes already there (by the decode cache's block
  identities) is left out (PS2_UPLOAD_SKIP=0; about a sixth of them, +3 %). Drawing (4.1 ms) is now most of the chip time.
  Later the same day, steady frames per second in that battle: splitting dense draw batches over more workgroups, until then done at 4x
  only, now runs at every scale on Navi 10 (1x 168 -> about 190, 2x 123 -> 190, 3x 117 -> 177, 4x unchanged at about 175; every frame
  byte-identical over 151 battle captures at 1x and 2x and 133 field captures at 1x; PS2_GPU_STRIPS=0 turns it off), and VIF1 data that
  completes a command waiting from an earlier transfer is no longer copied whole behind it (PS2_VIF_COPY_ALL=1 copies it). At 1x and 2x
  the chip is no longer the limit: the emulation thread's own time (about 4.5 ms a frame at 1x) and the VU1 thread (fully busy) are.
  2026-12-31, at 4x with SSAA and the 8x texture filter: the light pillars of Lang's Roaring Fang (about 23 layers of glow over the whole
  picture) took 17.5 ms a frame, now 14.4. A batch whose textures read nothing it draws keeps each pixel in registers until its last layer
  (PS2_GPU_KEEP=0 turns it off), a few big shapes get their texture decoded beforehand, and mipmap words that cannot change a pixel are
  left out. Pictures byte-identical in ten runs from eight save states (fights, a menu, the field, and the Hyper Art with three filter
  settings).
  Later that day, with Smooth motion, ambient occlusion and real-time lighting on as well, that was not enough: the pillars took 19.9 ms and
  Avalon's Nothingness 22. Now 15.2 and 13.5, and the field 6.9 instead of 7.9 (means over 60 to 100 frames from one save state, no speed
  limit). Batches of glow have draw programs of their own (`GLOW` in gs.wgsl, Vulkan only; PS2_GPU_GLOW=0 turns them off), more mipmap words that change
  nothing are left out, and the depth that the effects read is kept as log2 in squares of 4 x 4. Game and window pictures byte-identical in
  12 comparisons (three Hyper Art scenes, the command screen of a fight and the field, with several filter and effect settings). All 31 Hyper Arts, Variable and Mystic Arts were
  timed before the change and the 13 slowest again after it: at most 17 ms over half a second, but for one hiccup of 18.4 in Detonating Rose that
  did not come back from a save state. Held at 60 fps, both scenes average 57 to 60. They leave little to spare on an RX 5600 XT, so a slower card
  will drop below 60 fps in them; ambient occlusion and the texture filter are the settings that cost most there.
  2027-01-01, same settings, window of 1691 x 951: the present (effects and SSAA's reduction) took 2.3 to 2.9 ms a frame, now 1.3 to 1.4; the field
  6.48 -> 5.35 ms, the pillars 15.3 -> 13.9 (three runs each, in turn). Ambient occlusion's two wide rings read a small copy of the depth, one
  value per 4 x 4 (at 3x and 4x; `small_depth` in blit.wgsl), and the reduction reads each source pixel once. The game's own picture is
  byte-identical. In the window the shading differs by 0.006 to 0.11 of 255 levels on average, 28 at most in a few pixels; with ambient occlusion off by
  1 at most, in 0.03 % of the pixels. With TAA the small differences add up (0.25 on average, 53 at most); side by side they look the same.
  Tried without gain: the card's own triangle hardware (PS2_GPU_HW=1: field 10.0 ms, pillars 21.6), and skipping layers that a later solid
  one hides (5 % at the very best; the game draws everything with alpha test and blending, so what is solid is not known).
  The quick compile of code that hardly runs (`port/legaia2.cold`), with the processor as the limit (no scaling, effects off), ten runs each:
  the field 2.65 -> 2.69 ms a frame, the command screen of a fight 2.57 -> 2.58. None of this was tried on Windows yet.
- One cycle per instruction timing; DMA/VU/GS take no game time.
- Integer upscaling only (see B1).

## Standalone / settings limitations
- FSR lowers the internal scale to leave room for upscaling and pauses SSAA while enabled. If the window is resized below the source dimensions, the renderer can fall back to downsampling. FXAA can run in either case.
- Resolution in Borderless (or Fullscreen on a bigger screen) draws the picture at that size and stretches it to the window, so 720p
  on a 1080p screen looks softer, as a game's render resolution does. The game itself is still rendered at the scale shown in the
  menu (with SSAA, 720p and 1080p are both 4x, the most there is), so a lower resolution saves only the last steps of the picture.
- After a resolution change the menu keeps showing the last picture at the old resolution until the game draws again (2026-12-10:
  before, it was rebuilt from a 1x copy and looked blocky while the menu held the game).
- FXAA is subtle in Legaia 2: the textures are soft and few edges are hard, so at 2x to 4x it changes most pixels by only a level or
  two (measured 2026-12-10). It does run in every mode.
- Controller buttons cannot be remapped in the menu (the framework maps SDL's standard layout to the PS2 pad); keyboard and mouse can.
- Volume is one master level: music and sound effects are mixed together by the emulated SPU2.
- "Text and menus" sharpness applies from the next start (the GPU reads it when it starts).
- Untranslated game code found while playing is compiled on the spot by PS2-Native-Recomp's live translation, which needs a C++
  compiler on the player's PC. The exploring runs found none so far; if a player's PC has no compiler and the game reaches such code,
  it cannot continue there. Mitigation: more exploring runs (battles, world map, later chapters) before a build is handed out.
- Logs are still named `ps2run_<date>.log` (in userdata/logs/).
- The settings menu's navigation and mouse selection were tested in a Linux window. Some live changes (resolution in Borderless, the
  update checker) have not been checked in game on Windows yet.
- Ambient occlusion, depth of field and real-time lighting (GAME_PATCHES.md W7–W9) need the GPU renderer and were tested on Linux
  Vulkan only. They have not been checked together with Smooth motion, on native Windows, or on waters and transparent surfaces other
  than the Yuno river.
- Third person camera (dev build only, GAME_PATCHES.md G14): checked on the field in a hidden Linux window, with F7, L1 + R3, the right
  stick and the mouse. Not checked indoors, while talking, in menus, or in a visible window. Black areas show where a map ends, as the game
  has nothing there.
- TAA (dev build only, GAME_PATCHES.md W10): the picture gets slightly softer, and it cost about 7 points of graphics card load on
  the RX 5600 XT (72 % to 79 % at 60 fps). It needs the GPU renderer. With Smooth motion it ran without errors at a simulated 120 Hz, but
  those pictures were not looked at. Changing the resolution while it is on was not checked.
- Native loading (dev build only, GAME_PATCHES.md R1): two runs with the same input are no longer exactly alike, because the game waits for
  this computer's disc. Turn it off for repeatable tests. A slow or sleeping drive, and Japanese voices or mods together with it, were not checked.
- `ps2padtest` (tests/): 1 of 88 checks fails, "quick menu open: the game gets no button". Not looked into yet.
- Android (dev build only): tested on one phone (Snapdragon 888), it reaches the intro but is far below 60 fps (about 7 fps in the
  title's attract demo, with the CPU near 100%). VU1 programs run compiled on ARM as on PC; an earlier report that they did not was
  the attract demo's programs missing from every build (recorded since 2026-12-12).
- The Windows build is tested under Wine only (cross-compiled on Linux with `build.sh --windows`), not on a real Windows PC yet.
  Players have run `build-windows.bat` on Windows, but its new tool download (no winget) has not been run there yet.
- Renderer = OpenGL (wgpu's GL backend) always waits for the screen's refresh. It was tested on Linux with AMD cards in a hidden window only,
  not on Windows. With two graphics chips it takes the AMD card with the most memory; DRI_PRIME set by the player wins. Vulkan is the better
  choice where both work.
- Debug and cheats (GAME_PATCHES.md G11) was tested headless only (2026-12-09).
  - A teleport keeps the story's flags, so an area can show people and events of the chapter you are in, and a key event of another
    chapter can be missing or play out of turn. A save made after a teleport keeps that. Save to another slot first.
  - Some of the 45 areas (lake, hundred, barrack, dome, takara, qkyoku) show their file's name: the game names them nowhere, and not
    all were visited.
  - Stats written by the page can be recounted by the game when equipment changes.
- Rainbow Lang (GAME_PATCHES.md G12) knows Lang by his palettes, taken from Hunter's Wood and the Avalon battle. A scene that gives him
  other colours (another outfit, a cutscene model) shows him in his normal colours.
- Renderer = Software draws at 1x only: the C++ GS has no upscaling, so Resolution then only sets the window size.

## Frame rate and speed-up
- Legaia 2 runs at a true 60 fps in the field and in battle (measured 2026-12-09: every frame is a new picture). Its logic steps once
  per frame, so it cannot run above 60 itself. Settings > Graphics > Smooth motion (since 2026-12-09) shows in-between frames on a
  120 Hz or faster screen, made from the motion between two of the game's frames (GAME_PATCHES.md W6). Like a TV's motion smoothing it
  can smear fast effects (sparks, flashes) and cuts, and it shows each real frame about 8 ms later. It needs a GPU renderer and VSync,
  and is off while the speed-up runs. A 144 or 165 Hz screen gets one in-between frame per game frame, so the frames are not all on
  screen equally long (a variable-refresh screen avoids that). Its shaders were tested on saved frames, and in the Fast renderer the
  pictures it hands to the window too; neither renderer has been seen on a fast screen yet. In quick camera moves (20 pixels a frame) the
  in-between frames have ragged edges around things in front of others.
- Speed-up (F3 / R3) is 4x, and a PC that cannot keep 4x runs as fast as it can, so the speed can change from scene to scene. Since
  2026-12-09 it no longer holds a lower speed after a slow spell: that held speed rose a quarter step at a time, no more than every 8
  to 24 s, so a load at the title or in a menu left the speed-up near 1.5x there (measured headless at 4x resolution, where the load
  menu itself runs at 4.2x and the field at 3.4x without a window). The 2x and 3x choices are gone. What the PC can do: in a window at 4x, the Avalon battle ran
  at about 1.8x (4x resolution) and 2.8x (1x resolution) on the RX 5600 XT, where the window thread is the limit. Since 2026-12-07 a
  picture is shown about once per screen refresh (35 to 50 a second at 4x resolution, about 52 at 1x, before: 27 and 41), and the sound
  plays sped up at the same pitch instead of being cut short (6 short gaps in 21 s at 4x resolution, none at 1x). Speed-up now uses
  a steady presentation schedule and prefers Immediate where available to reduce waits for a display buffer. Immediate can tear.
  At normal speed the game restores the player's VSync setting. With VSync on during speed-up, the window thread waited for the screen
  at every picture, and after a few seconds the speed-up fell to 1x on a
  60 Hz screen (measured 2026-12-09: title and menus 60 -> 240 frames a second, the Avalon battle 60 -> about 80, the Hunter's Wood
  field about 135 either way, which is this PC's limit there). R3 is held back from
  the game in the standalone game (Legaia 2 does not appear to use it). Since 2026-12-29 a graphics chip that falls behind draws only the
  last two frames before each picture shown (window.cpp Thinner; `PS2_SPEEDUP_THIN=0` turns it off): a Gather Crab battle at 1080p with
  TAA on the RX 5600 XT went from 51 frames a second at worst (95 typical in an attack) to 173 (185 to 235). Then 30 to 60 pictures a second are shown.
- Widescreen UI (GAME_PATCHES W4) is a rule about how the game draws 2D, checked on the dialogue, menus, field HUD and save list.
  The battle's command, Arts list and Select Enemy screens were checked headless (2026-11-29); a screen that draws its 2D another way
  could still look off.
- Fill window: the shape follows the window's pixel size. Very wide windows (over 32:9) are shown at 32:9.

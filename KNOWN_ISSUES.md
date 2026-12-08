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

## Limitations inherited from PS2-Native-Recomp
- Slower than PCSX2 on the same PC in the framework author's measurements (GS done in compute shaders).
- One cycle per instruction timing; DMA/VU/GS take no game time.
- Integer upscaling only (see B1).

## Standalone / settings limitations
- FSR lowers the internal scale to leave room for upscaling and pauses SSAA while enabled. If the window is resized below the source dimensions, the renderer can fall back to downsampling. FXAA can run in either case.
- Controller buttons cannot be remapped in the menu (the framework maps SDL's standard layout to the PS2 pad); keyboard and mouse can.
- Volume is one master level: music and sound effects are mixed together by the emulated SPU2.
- "Text and menus" sharpness applies from the next start (the GPU reads it when it starts).
- No FPS option: Legaia 2 paces itself; a 60 FPS mode would need game patches that keep battle and animation timing (not investigated).
- Untranslated game code found while playing is compiled on the spot by PS2-Native-Recomp's live translation, which needs a C++
  compiler on the player's PC. The exploring runs found none so far; if a player's PC has no compiler and the game reaches such code,
  it cannot continue there. Mitigation: more exploring runs (battles, world map, later chapters) before a build is handed out.
- Logs are still named `ps2run_<date>.log` (in userdata/logs/).
- The settings menu and live changes have been verified offline and headless only, not yet in a real window (2026-11-28).
- The Windows build is tested under Wine only (cross-compiled on Linux with `build.sh --windows`), not on a real Windows PC yet.
  `build-windows.bat` (native build on Windows) has not been run on Windows yet.
- Renderer = OpenGL uses wgpu's GL backend, which takes the system's default GL device: on this PC the Vega iGPU, not the
  RX 5600 XT that Vulkan picks (DRI_PRIME=1 did not change it). Vulkan is the better choice where both work.
- Renderer = Software draws at 1x only: the C++ GS has no upscaling, so Resolution then only sets the window size.

## Frame rate and speed-up
- Legaia 2 already runs at a true 60 fps in the field (measured: every frame is a new animation step while walking; the frames
  also alternate by half a line, which is the game's interlaced field output, not motion). Above 60 (120/144 Hz) is not offered:
  the game advances its logic once per screen refresh, so a faster refresh would speed the whole game up, and drawing in-between
  frames would need the runtime to interpolate every object and the camera, which needs knowledge of the game's own update code.
  Battles were not measured (no save state in a battle yet).
- Speed-up (F3 / R3, 2x to 4x) is not always the chosen speed. Since 2026-12-08 a PC that cannot keep it gets a lower speed it can hold
  (in quarter steps, `host/steady.hpp`) instead of one that changes with every scene; it is raised again, slowly, when there is time to
  spare. Checked with simulated loads (`tests/steady_test.cpp`), not yet watched on an idle PC. What the PC can do: in a window at 4x, the Avalon battle ran
  at about 1.8x (4x resolution) and 2.8x (1x resolution) on the RX 5600 XT, where the window thread is the limit. Since 2026-12-07 a
  picture is shown about once per screen refresh (35 to 50 a second at 4x resolution, about 52 at 1x, before: 27 and 41), and the sound
  plays sped up at the same pitch instead of being cut short (6 short gaps in 21 s at 4x resolution, none at 1x). R3 is held back from
  the game in the standalone game (Legaia 2 does not appear to use it).
- Widescreen UI (GAME_PATCHES W4) is a rule about how the game draws 2D, checked on the dialogue, menus, field HUD and save list.
  The battle's command, Arts list and Select Enemy screens were checked headless (2026-11-29); a screen that draws its 2D another way
  could still look off.
- Fill window: the shape follows the window's pixel size. Very wide windows (over 32:9) are shown at 32:9.

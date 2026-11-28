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
- Controller buttons cannot be remapped in the menu (the framework maps SDL's standard layout to the PS2 pad); keyboard and mouse can.
- Volume is one master level: music and sound effects are mixed together by the emulated SPU2.
- "Text and menus" sharpness applies from the next start (the GPU reads it when it starts).
- No FPS option: Legaia 2 paces itself; a 60 FPS mode would need game patches that keep battle and animation timing (not investigated).
- Untranslated game code found while playing is compiled on the spot by PS2-Native-Recomp's live translation, which needs a C++
  compiler on the player's PC. The exploring runs found none so far; if a player's PC has no compiler and the game reaches such code,
  it cannot continue there. Mitigation: more exploring runs (battles, world map, later chapters) before a build is handed out.
- Logs are still named `ps2run_<date>.log` (in userdata/logs/).
- The settings menu and live changes have been verified offline and headless only, not yet in a real window (2026-11-28).
- Windows build not made yet (the framework supports it with llvm-mingw; package.sh handles Legaia2.exe + SDL2.dll).
- Renderer = OpenGL uses wgpu's GL backend, which takes the system's default GL device: on this PC the Vega iGPU, not the
  RX 5600 XT that Vulkan picks (DRI_PRIME=1 did not change it). Vulkan is the better choice where both work.
- Renderer = Software draws at 1x only: the C++ GS has no upscaling, so Resolution then only sets the window size.

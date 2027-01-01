Legaia 2: Duel Saga - native PC version (USA, SLUS-20414, and PAL, SLES-50891)
==============================================================================

A native PC program made from your own copy of the PlayStation 2 game by static
recompilation (PS2-Native-Recomp). It contains no game data: you need your own disc.

Starting
--------
1. Make a disc image (.iso) of your own Legaia 2: Duel Saga disc (USA, or PAL for Legaia2-PAL).
2. Put it in the disc/ folder next to this program (or drop it onto the program once).
3. Start Legaia2 (Legaia2-PAL for the PAL version). The game starts directly at its own boot screens.

Settings (SETTINGS on the title screen, or Settings at the bottom of the game's CONFIG page)
------------------------------------------------------------------
  On the field, F1 (or hold Select and press Start on a controller) opens Debug & cheats,
  which has a Settings row too. Esc closes the game.

  Resolution      640x480, 1280x720, 1920x1080, 2560x1440, 3840x2160 (those your screen
                  can show). The game is drawn at up to 4x its own resolution (896 real
                  lines, as the game draws half-height frames); higher settings show that
                  picture scaled to the screen.
  Aspect ratio    Fill window (default: the picture takes your window's or screen's own
                  shape, no black sides), 16:9, or 4:3. In the first two the 3D view widens
                  (more of the scene, nothing stretched) and text, windows, menus and the HUD
                  keep their own shape; bars across the top or bottom of the screen and
                  bars that run out at its edge still reach it.
  Display         Windowed, Borderless or Full screen (F11 switches windowed/borderless).
                  Borderless uses the desktop size. Resolution still sets the render scale.
  VSync           On or Off
  Renderer        Auto, Vulkan, OpenGL or Software (Direct3D 12 too on Windows); used from
                  the next start. Software draws on the CPU at the original resolution
                  only (no upscaling) and is slower; OpenGL is for PCs without good Vulkan drivers.
                  On Windows, Auto uses Vulkan; Direct3D 12 also needs Microsoft's DXC
                  (dxcompiler.dll and dxil.dll from github.com/microsoft/DirectXShaderCompiler
                  releases, x64) placed beside Legaia2.exe.
  Anti-blur       On: removes the blur the game adds for TVs (it blends the previous frame
                  over each new one), for a sharper picture without ghosting. Off: as on PS2.
  Screen filtering  how the picture is enlarged onto your screen: Crisp, Soft or Sharp
  3D texture filtering  Game default, Bilinear, or Anisotropic 2x, 4x or 8x. Applies at
                  the next start with the GPU compute renderer. Bilinear smooths 3D
                  textures. Anisotropic filtering adds samples along angled surfaces.
  FSR upscaling   On: AMD FidelityFX Super Resolution 1 (edge-aware upscaling plus
                  sharpening) in place of Filtering
  Anti-aliasing   Off, FXAA (smooths jagged edges), SSAA (raises the internal render scale by
                  one step, up to 4x, then scales the image to the window), TAA (steadier edges, less
                  shimmer, needs a GPU renderer), or any of them together
  UI filtering    Soft, Sharp, Sharpest or Bilinear. Bilinear smooths eligible 2D art
                  on the GPU compute renderer. Applies at the next start.
  Volume
  Camera          Game, or Third person: an over-the-shoulder view on the field. F7, or L1 + R3
                  on a controller, switches it too. Look with the right stick, the mouse or
                  I J K L.
  Native loading  On (default): loads at your PC's speed instead of the PS2 disc drive's
  Battle Speed    1x, 2x or 3x. Choosing commands stays at 1x.
  Skip Arts       On: press L3 (X on the keyboard) to skip an Art or a story scene, hold it
                  to keep skipping
  Party switching On: a Switch Party button (L2) in battle
  Mods            turn mods in userdata/mods/ on or off, from the next start

Speed-up: F3 (or clicking the right stick, R3, on a controller) runs the game at up to 4x;
press it again for normal speed. A PC that cannot keep 4x runs as fast as it can.
  Keyboard and mouse controls   change any key
Changes are saved in userdata/settings.ini. Options marked for the next start apply after restarting.

Controls
--------
A game controller works as it is (Xbox, PlayStation and any controller SDL knows), and can
be plugged in while the game runs. Keyboard: see "Keyboard and mouse controls" in the
settings menu (also kept in userdata/keys.ini).

Saving
------
The game saves to its own memory card file, userdata/saves/legaia2.ps2. Unlike the console,
SAVE in the field menu (Circle) works anywhere, not only at save points.

Bosses show their HP bar under their name, like other enemies.

Files
-----
  userdata/        settings, keys, the memory card, logs (made on the first start; if this
                   folder cannot be written, the system's folder for program data is used)

Not for sharing
---------------
This program contains code translated from the game's own program. Keep it for yourself,
with your own disc; do not share it or upload it.

Licences: see LICENSES/. Built with PS2-Native-Recomp (GPL-3.0-or-later), SDL2 (zlib), wgpu-native.
PlayStation and PS2 are trademarks of Sony Interactive Entertainment. Legaia 2: Duel Saga
is a trademark of Sony Interactive Entertainment Inc. This program is not affiliated with
or endorsed by Sony or any game publisher.

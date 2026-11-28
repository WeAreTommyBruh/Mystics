# Game-specific patches (SLUS-20414, CRC F2EEC598)

Every change to the game's own code or data is listed here with its address, original and new value, and why.
Patches to EE code are applied to the ELF *before* translation (`port.sh --pnach`), because translated code
cannot be changed by writing to memory at run time.

## W1. 16:9 widescreen (Hor+)

Source: PCSX2 community patch `SLUS-20414_F2EEC598.pnach`, section `[Widescreen 16:9]` (stored in `patches/`).
Analysed against the original executable with `scratchpad` MIPS decoding:

| Address | Original | Patched | Meaning |
|---|---|---|---|
| `0x0010FEF0` | `3C013F80` `lui at,0x3F80` (1.0f) | `3C013F40` (0.75f) | X scale of projection setup routine #1, moved to `$f13` |
| `0x0010FF7C` | `3C013F80` (1.0f) | `3C013F40` (0.75f) | X scale of projection setup routine #2 (same pattern, different caller) |
| `0x00156E14` | `3C01C3A0` (-320.0f) | `3C01C3D5` (-426.0f) | left screen bound used by a view/cull test |
| `0x00156E2C` | `3C0143A0` (+320.0f) | `3C0143D5` (+426.0f) | right screen bound |

Scaling X by 0.75 and showing the 640-wide picture at 16:9 gives the original vertical FOV with a wider
horizontal FOV (Hor+). The bound change widens culling so objects at the new screen edges are not dropped.
2D (menus, dialogue, HUD) is expected not to go through these routines and so to be stretched by the 16:9
display; to be confirmed by test, and fixing it needs separate patches (TODO, see PROGRESS.md).

Implementation: not baked into the ELF. `port/widescreen.toggles` makes eerecomp translate both words at each
address, chosen by the halfword at EE `0x00010000`; the runner (`--aspect-flag 10000`) writes 1 there when
16:9 is on and 0 otherwise, at every vertical blank. EE `0x00010000` lies in the kernel area the game never
uses (low RAM pages other than 0x0, 0x1000 and the kernel stack 0x75000–0x7FFFF were all zero after 3,600 frames).

Status: 3D field view TESTED headless 2026-11-28 (save state in Lang's room, same frame 9900 in both modes):
Hor+ confirmed — identical character proportions, more of the room visible at both sides, no culled objects
at the new edges. Not yet tested: battles, world map, cutscenes, 2D menus/dialogue in 16:9.

## W2. Anti-blur (runtime display option, no change to the game's code)

Found with `PS2_TRACE_DRAWS` (frame 9620, Lang's room): Legaia 2 renders 640×224 fields (SMODE2 0x3, field mode; two 640×224
32-bit display buffers at FBP 0x00 and 0x46) and ends every frame with one full-screen SPRITE that draws the *other* display buffer
(the frame shown before) over the new frame:

    TEX0 tbp 0 tbw 10 psm 00, TEX1 mmag/mmin bilinear, UV 0,0 → 640.6,224.6
    FRAME fbp 8C0 (= page 0x46) fbw 10 psm 00
    ALPHA A=Cs B=Cd C=FIX D=Cd, FIX 0x32  →  Cv = Cd + (Cs − Cd) × 50/128

i.e. 39 % of the previous frame, slightly enlarged and bilinear-filtered: a TV anti-flicker filter that makes the picture soft and
leaves ghosts behind moving things. With Anti-blur on, the runtime leaves that draw out (`frame_blend()` in
runtime/src/gs/gs.cpp): a textured, blended SPRITE with ALPHA 0x64 (A=0 B=1 C=2 D=1), a texture that is another buffer of the
frame's own width and format, covering ≥ 90 % of the scissor. Nothing in the game's memory or save states changes; it switches live.

## W3. Full vertical detail for the 224-line fields (inner resolution, no change to the game's code)

The fields themselves stay 224 lines: a game patch to draw 448-line frames would need twice the display-buffer memory in the
GS's 4 MB (2×1120 KB instead of 2×560 KB, plus Z) and new Y coordinates in all 3D and 2D drawing. Instead the standalone program
chooses the inner resolution from the lines the game really draws (`render_lines = 224` in standalone.ini, `scale_for()` in
host/settings.cpp): the renderer draws each PS2 pixel as scale×scale samples, so at scale N a 224-line field has 224·N real lines.

| Resolution | Scale before | real lines | Scale now | real lines |
|---|---|---|---|---|
| 640×480 | 1 | 224 | 2 | 448 |
| 1280×720 | 2 | 448 | 3 | 672 |
| 1920×1080 | 3 | 672 | 4 | 896 |
| 2560×1440, 3840×2160 | 4 | 896 | 4 | 896 (the cap, KNOWN_ISSUES B1) |

The extra horizontal samples are averaged down when the picture is shown (supersampling). Cost on the RX 5600 XT, village scene,
600 frames unpaced from a save state: 95 fps at 1×, 80 fps at 2×, 3× and 4× alike. A renderer with a non-square sample grid
(scale × 2·scale) would give the same lines for half the samples; not done (SCALE is one constant in gs.wgsl, gpu.cpp, tiles).

Status: TESTED headless 2026-11-28: mapping checked through the standalone program for all five resolutions; 1× vs 2× frames of
the village scene compared (2×: 448 distinct rows, smooth edges where 1× stair-steps).

Status: TESTED headless 2026-11-28 (title, opening, village scenes).

## W4. 16:9 without a stretched UI (runtime display option, no change to the game's code)

W1 widens the 3D view, but the game's 2D (dialogue windows, text, menus, the world map's bars) is still laid out for a 4:3
picture, so a 16:9 screen stretches it by 4/3. With `wide_ui = 1` in standalone.ini (`PS2_WIDE_UI=1`) and 16:9 on, the runtime
(`wide_ui_squeeze()` in runtime/src/gs/gs.cpp) draws each 2D primitive 3/4 as wide about the middle of the frame buffer, so the
UI keeps its shape in the middle 4:3 of the screen while the 3D fills the width.

How 2D is told apart, from draw traces of the village dialogue, the world-map menu and the logo screens: Legaia 2 draws all its 3D
with fog (FGE) or, without fog, with a different depth at each vertex (in the thousands); its 2D has no fog and one depth for the
whole primitive, either small (0 for windows, 1 for the world map's bars, 2 for menu panels) or 0xFFFFFF (text). Only primitives
drawn into a display buffer count (a texture the game draws for later is left alone). One primitive over the whole width stays
(a full-screen fade); a textured one over the whole screen (a logo screen) is drawn 4:3 between black sides. The middle is the
frame buffer's, not the scissor's: the menus set the scissor to their own window while they draw it.

Status: TESTED headless 2026-11-28 in 16:9: village dialogue (window, name, text, button icon), world-map menu (panel, text and
cursor aligned; bars 4:3 in the middle), Fresh Games logo screen (pillarboxed). Not tested yet: battle HUD, main menu, shops.

# Game-specific patches (SLUS-20414, CRC F2EEC598)

Every change to the game's own code or data is listed here with its address, original and new value, and why.
Patches to EE code are applied to the ELF *before* translation (`port.sh --pnach`), because translated code
cannot be changed by writing to memory at run time.

The addresses below are those of the USA program. The next section says how the PAL one differs.

## The PAL version (SLES-50891)

The PAL program is the USA one built again: the same code and data, moved a little, with other numbers for 50 pictures a second (set back to 60, see "Speed") and a last
drawing step for European TVs. It is translated on its own, because translated code has fixed addresses: one program per version,
`Legaia2` and `Legaia2-PAL`.

- **Code patches:** `port/legaia2-pal.toggles` has the same lines as `port/legaia2.toggles`, moved. Each was placed by lining up the two programs
  instruction by instruction, and the code around every line is the same in both.
- **Memory:** `ps2/legaia.hpp` (`legaia::Address`) holds USA addresses and gives the right one for the program that runs. Data moved in blocks, by
  0x500 to 0x2A20 bytes; an address outside the listed blocks gives 0, so nothing is read or written by guess. gp is `0x4A7C70` (USA
  `0x4A5270`). A new feature that uses an address needs its block in that table.
- **Launch settings:** `port/standalone-pal.ini`, as `port/standalone.ini` with the PAL addresses.
- **The full picture (code toggles, always on):** the PAL game draws the same 640 x 224 picture as the USA one. Then a draw list at `0x314C48` shrinks it
  to 512 x 256 with a black frame of one pixel, which drops columns and shows lines twice unevenly. 39 lines in the toggles undo that: the list ends
  where it starts, the screen is set to 640 x 224 again, and the effects that read the previous picture read it 640 wide. So every screen
  position in this file (W3, W4, T1, the CONFIG row) is the same for both versions. The switch halfword `0x10010` is never written. The
  movie has its own display setup and is left as it is: 640 x 512, with the disc's own narrow black edges.
- **Speed:** 60 pictures a second (59.94), as the USA version. In both programs every movement and every step of a scene is counted in pictures, with
  the same numbers, so at 50 the PAL game simply runs at 5/6 of the speed. Only these things had been changed for 50, and they are set back:
  - `pal_fields = 60` in `standalone-pal.ini` makes the console send 59.94 fields a second with the USA version's number of lines (`ps2::fields_50()`).
    The program's video mode stays PAL.
  - The block "60 pictures a second" at the end of `port/legaia2-pal.toggles`: 36 code words with the USA version's numbers, among them the change
    from pictures to hours, minutes and seconds (play time) and the race clock's hundredths.
  - `keep_words`: 26 words of data (turning speeds, and how long notices and menu parts move, fade and stay), and a table of 60 bytes at `0x7F00` (unused
    low memory) for the race clock. The host writes them at every vertical blank.
  - **The film** has 25 pictures a second and its own sound, so it keeps 50 fields. The rule: more than 480 lines on the screen (`DISPLAY2`) means the film.
  - **The voices:** 455 files on the PAL disc (`evena`, `sesp01` and some of `voicar01`) have the same lines as on the USA disc at the same pitch, but each
    starts 1.2 times as late, to fit 50. With the USA disc's `.iso` also in `disc/`, those files are read from it. Without it, `host/palvoice.cpp` makes them
    over while the game reads them: quiet spots get shorter, and long loud stretches play up to about 25 % faster at the same pitch. Against the real USA
    files (90 tried) half of the scenes are within 0.1 s and 90 % within 0.32 s, the worst 1.2 s off. `PS2_USA_VOICES` chooses: an `.iso`, `own` (from the PAL disc) or
    `off` (as they are). A few recordings that differ in the PAL version stay as they are.
  - `--pal` still forces 50.

TESTED on 2027-01-01 (Linux): see PROGRESS.md.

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

Implementation: not baked into the ELF. `port/legaia2.toggles` makes eerecomp translate both words at each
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

The display also averaged each 224-line field with the one before it (the runtime's own deinterlacing, `blit.wgsl` scene() and
`copy_frame` in gs.cpp), which softened the picture and left ghosts in the same way, so anti-blur seemed to work only with the
speed-up on (which shows every Nth picture). With Anti-blur on, that averaging is left out as well and each field is shown as it is.
Tested headless 2026-11-29: village frames with anti-blur off are the average of two anti-blur-on fields (95 % of values within 2).

Without that averaging the picture shook: the game draws every other field half a line lower (XYOFFSET y 1936.0 / 1936.5, traced in
the village), to sit on a TV's interlaced lines, and its 2D read textures half a texel off, which looked soft. With Anti-blur on and the
display in field mode (SMODE2 INT and FFMD), the runtime leaves that half line out of XYOFFSET (gs.cpp), so every field is drawn in the
same place. Tested headless 2026-11-29, Lang's room standing still: consecutive frames differed by 1.12 on average (and frames two
apart by 0) with anti-blur off; with it on, consecutive frames are identical.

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

## W4. Widescreen without a stretched UI, at any picture shape (runtime display option, no change to the game's code)

W1 widens the 3D view, but the game's 2D (dialogue windows, text, menus, HUD, the save list) is laid out for a 4:3 picture, so a wide
screen stretches it. With `wide_ui = 1` in standalone.ini (`PS2_WIDE_UI=1`) and widescreen on, the runtime (`wide_ui_squeeze()` in
runtime/src/gs/gs.cpp) draws the 2D (4/3) / shape as wide, so it keeps its shape.

What is 2D, from draw traces (village dialogue, world-map menu, field HUD, save list): no fog, one depth for the whole primitive
(any value: windows 0, bars 1, menu panels 2, HUD digits 0xFFFFFE, text 0xFFFFFF), and a flat texture (Q = 1 within 1/1024, or FST) or none,
drawn into a display buffer. The 3D has fog, or a depth per vertex and Q far below 1. (A first version that also required depth 0..0xFF
or 0xFFFFFF missed the HUD digits at 0xFFFFFE and pulled panels and their numbers apart.)

Where it goes, element by element: a run is 2D drawn with one set of registers in a row; at the end of each picture the runs that
overlap (in x and y) join into elements, and the next picture places each run by its element: a run over the whole width as it is;
an element no wider than half the picture that touches one side keeps that side (Skill GET at the right edge); everything else moves
toward the middle as one piece (the save list, whose cursor hand pokes out past the left edge, is wider than half). A thin element across the whole width at the very
top or bottom of the picture is a bar (the world map's): its tiles (runs stacked in columns with the same left and right ends) keep
the full width, its text moves with the rest. Runs are known again by registers, start position in 16-pixel steps (Skill GET bobs a
pixel) and the size of their first primitive (a bar's border strip and body tile start at the same place); a run not known that way
(the battle Arts list draws its words from a text texture that moves) takes the place of the last picture's element it starts in. The scissor moves with the 2D, rounded outward
(the menus and HUD panels set it to themselves); sprites cut from a font texture are read half a texel inside each side (a bilinear
read at the narrower width picked up the next glyph), but only when the game reads them bilinearly (TEX1 MMAG): the menu font is read
nearest, and the pull-in cut half of the stroke at each side of the cell away (the left of an L or M, the right of a D at 21:9; checked
in a game window, and the battle HUD digits show no stray dots). A textured, unblended primitive over the whole picture is drawn 4:3 between
black sides (logo screens). A textured, blended run across the width that is neither thin nor nearly the full height is art laid out for 4:3
(the title's logo, y 8-128, and copyright lines, y 160-216) and moves into the middle; the title's red background stays full width.

Status: TESTED headless 2026-11-28 at 16:9 and 1.91:1: village dialogue, world-map menu, field HUD with Skill GET, save list.
Battle tested headless 2026-11-29 (a battle in Hunter's Wood reached from the player's memory card save): two fixes. The Select
Enemy hand cursor pokes out past the left edge (x -12..40), which pinned the leftmost name box to the edge while the others moved in:
a piece under 64 pixels that pokes out past an edge no longer decides the side. The Arts list is exactly half the width at the right
edge and was pinned there, away from the command buttons: only an element up to 40 % of the width (Skill GET is 35 %) keeps its side.
The battle's title banner ("SELECT CHARACTER ACTION", y 13-29) spans the whole width and was left as it is, stretched across a wide
window: a thin full-width strip away from the top and bottom edges is now a banner and moves into the 4:3 middle with the rest; full-
width runs that are tall (fades) or along the very top or bottom (the world map's bars) still stay as they are.

2026-12-13: the item target list ("Use on whom?") draws its HP/MP labels, slashes and portraits with Q 1.00001431; an exact Q = 1 test left
them out, so only the digits moved and landed on the labels. Q within 1/1024 of 1 now counts as flat. Field HUD and battle frames were
identical before and after.

## W5. Any picture shape (Fill window)

W1's four instructions are `lui at, <upper half of a float>`. Their toggles (port/legaia2.toggles) now name an IMM_ADDRESS: the
translation loads the LUI's immediate from EE RAM (eerecomp toggles with a fifth field), and the runner writes those halfwords at
every vertical blank for the shape the picture is shown at (ps2::display_aspect): 0x10002 = (4/3) / shape (the X scale, 0x3F40 =
0.75 at 16:9), 0x10004 / 0x10006 = -/+ 320 * shape * 3/4 (the view's edges, 0xC3D5 / 0x43D5 at 16:9). "Fill window" sets the shape to
the window's (a 1868x978 window: 1.91), so a window wider than 16:9 has no black sides and nothing is stretched.

Status: TESTED headless 2026-11-28 at 1.91:1 (PS2_DISPLAY_ASPECT): the 3D widens (characters keep their size), UI as W4.

## W6. Smooth motion (runtime display option, no change to the game's code)

Legaia 2 draws a new picture every frame (60 a second) in the field and in battle, and its logic steps once per frame, so it cannot run
faster. Settings > Graphics > Smooth motion makes in-between pictures for a screen of 2, 3 or 4 times that rate
(`runtime/src/gs/gpu/frame_interp.inc`, shaders in `frame_interp_wgsl.hpp`). The game's picture goes into one of two textures of the
window's size. Its brightness is kept at 1/4 and 1/8 size. A search at 1/8 size (+-6 places, +-48 window pixels) and a symmetric
refinement at 1/4 size find the motion from the last picture, and a pass takes each place's best of its neighbours' motions. Then each
in-between picture blends the two pictures moved along that motion, or shows the nearer picture where they do not agree. Each one and
then the real picture are presented with VSync (Fifo), so the screen paces them and the game keeps its own speed. The quick menu's panel
is drawn over each, never interpolated. The host asks for round(refresh / 59.94) - 1 pictures (0 to 3), none with the speed-up on or
VSync off.

Status: TESTED 2026-12-09 with `tests/interp_test.cpp` on frames saved from a Hunter's Wood battle, on an RX 5600 XT. Against the real
middle frame of three, the made frame scored 24.3 and 25.4 dB where a plain blend scored 23.7 and 24.8 and repeating 22.0 and 22.9. In
the field, with little motion, all three scored about the same (37.6 dB). It costs 2.2 ms of GPU time per game frame at 2560x1440 and
0.3 ms at 640x448. The presenting in a window on a 120 Hz screen has not been seen yet.

Fast renderer (2026-12-30): the same shaders in GLSL (`PASS_between` and the search in `runtime/src/gs/pcsx2/taa_glsl.hpp`), with Vulkan.
The search runs on the pictures as shown, after TAA and the effects. `GSRenderer.cpp` presents the in-between pictures before the game's
own. Its pictures were compared with the ones `interp_test` makes of the same two frames: 57 dB in a moving battle (rounding), 48 dB with
TAA. It cost about 1.3 ms of an RX 5600 XT per game picture at 1691x951. Test: `ps2pcsx2menutest vulkan motion`. `PS2_SMOOTH_STEPS=<1 to
3>` asks for that many pictures whatever the screen's rate, for tests. Not seen on a 120 Hz screen either.

## W7. Ambient occlusion and depth of field (runtime display options, no change to the game's code)

Settings > Graphics > Ambient occlusion and Depth of field (settings.ini `ambient_occlusion`, `depth_of_field`; `ps2::set_video_effects`
bit 0 and bit 1). GPU renderer only. Both are done in the blit (`runtime/src/gs/gpu/blit.wgsl`: `ambient`, `focus`, `blur_radius`) from a
copy of the 3D depth. Some scenes render into `0x3140` before copying colour to the shown frames `0x0` / `0x8C0`, so the effects use the
Z buffer tracked by `make_setup`, commonly `0x1180` (PSMZ24), not the shown frame's. A marks buffer (binding 8 of `gs.wgsl`, one bit per
sample) flags overlays and layers whose depth cannot be trusted; the display kernel treats marked pixels as nearest depth, so menus, text
and battle panels stay sharp and unshaded. Depth is used as log2 (field about -11.4..-10.95, battle -11.2..-9.6).

Fixes found in testing: stripes on the far battle sky came from depth stairs (`depth_unit` now scales the comparison to the stored
precision); a dark offset ring around characters came from treating any nearer neighbour as a crease (a pair nearer than 0.05 is an object
in front and no longer darkens). Doubled shading in battles (2026-12-12): battles draw 3D straight into the two shown frames, which
share one Z buffer, so at a present the depth was the next frame's, one frame ahead of the picture. Each present now keeps the depth in one
of two slots under the frame it was drawn with, and a picture is shaded with its own frame's depth (`g_depth_slots` in `gpu.cpp`); scenes
drawn into `0x3140` and copied keep the depth taken at the present. Effects gone for seconds at a time (2026-12-12; the owner saw them "appear 5 s late"
and flicker): Legaia 2's glow pass copies the picture at half size to `0x3140` and blends it back over the whole screen as a sprite,
which marked every pixel as an overlay. A blended 2D piece whose texture the GS drew (`kRenderedSource`) now leaves the marks alone, and
the depth tracking skips drawings whose alpha test (ATST NEVER, AFAIL not ZB_ONLY) drops every depth write. Lighting on hair under the
translucent arts list: that panel is untextured triangles in screen coordinates whose alpha test drops the depth write, so it kept the
hair's depth; an upright, level-depth FST triangle now counts as 2D for the marks. Boxes around world-map pointers and arrows: those
sprites blend with alpha and never write depth, so their see-through texels (alpha 0, the scene unchanged) were marked too and the
effects skipped the whole rectangle; a blended pixel that comes out unchanged now leaves the marks alone. A second, offset copy of
characters in the shading (2026-12-13; Lang walking in Hunter's Wood had a pair of shaded legs on the floor beside his own): the depth
matched the picture, but `ambient` compared each pixel with pairs of points in the same 4 directions everywhere, at 3 distances, so a
figure standing a little in front of the floor darkened the floor at those exact offsets, a sharp copy of its outline per direction. The
pairs now turn by a per-pixel angle (interleaved gradient noise), 6 directions per ring, with their distance varied by up to a quarter:
the same pixels now get a soft contact shadow. `PS2_PRESENT_DUMP=<folder>` with `PS2_GPU_PROFILE` in a window saves each profiled
picture as the window gets it (`present_<frame>.ppm`), which is how the copy was found.

Speed (2027-01-01): at 3x and 4x the two wide rings read a small copy of the depth, the first pixel of every 4 x 4, which the display step
writes behind the full one (`small_depth_fits` in `gpu.cpp`, `small_depth` in `blit.wgsl`). Read from the full depth, their points lay so far
apart that nearly every read missed the chip's first cache. The Fast renderer still reads the full depth.

Status: TESTED 2026-12-10 in a Linux window (commits f1ed86d, 61bb968, 7f793c8). Cost at 1080p unlimited: about 118 -> 89 frames/s with
both on. Not yet checked together with Smooth motion, and the owner's report of something appearing 2-5 s after entering an area was not
reproduced.

Fast renderer (2026-12-30): ambient occlusion, depth of field and W8's lighting are there too, with Vulkan. The same functions in GLSL run
in the first pass of `runtime/src/gs/pcsx2/taa.cpp` (`PASS_take` in `taa_glsl.hpp`), at the size of the window. The shared Z buffer is
copied before the other frame's first shape with depth draws over it, and at the present. There is no mark per pixel: 2D shapes set a bit
for each GS pixel they cover, and such a pixel is left alone when its colour is not the one of a copy made before the first of them.
Compared with the painter by dividing pictures with and without each effect: the shading differed by 0.0002 to 0.005 on average on the
world map, in a snow field and at the Yuno river (W9); in battle (0.016) the see-through command panels are left alone whole, where the
painter shades the scene behind them. The distance depth of field looks at is found once for a picture (`PASS_focus`), not by every pixel,
and what is seen through a command panel is not blurred. Test: `ps2pcsx2menutest vulkan effects`.

Ghost of the field in the movie (2027-01-02): the movie draws no 3D, but uses frame buffer `0x0` as the field does (its other one is `0xA00` in the PAL
version). Started from the field (G11), the depth slot still kept for `0x0` could stay, and every other movie picture was shaded with the field's depth. It
depended on which of the field's buffers was drawn last and which slot it had, so about one start in four showed it. `make_setup` now counts the 3D
drawings; after two changes of the buffer shown without one, `capture_depth` drops both slots and the effects rest until 3D is drawn again. The Fast
renderer starts every picture afresh and never had this.

## W8. Real-time lighting (runtime display option, no change to the game's code)

Settings > Graphics > Real-time lighting (settings.ini `real_time_lighting`, off by default, applies live; `ps2::set_video_effects` bit 2).
GPU renderer only. `directional_lighting` in `blit.wgsl` estimates camera-relative normals from the depth gradients of the same depth copy
W7 uses and shades visible 3D surfaces with a light that follows the camera. Marked pixels (W7) are left alone. `gpu.cpp` includes the
active effects in the picture reuse key and gives the depth marks two presents to refresh when an effect is turned on.

Status: TESTED 2026-12-11 in a Linux Vulkan window, village and Avalon. With lighting off the picture matched the previous shader in 40
profiled frames; the live toggle persisted; marked HUD pixels matched the reference across 11 battle frames. Native Windows not tested.
2026-12-13: grey patches in the battle sky were the backdrop's clouds (log depth about -15, a stored step of 0.0028) being shaded. The
fade for coarse distant depth now ends at a step of 0.002 (was 0.008): in a Hunter's Wood battle the 7,859 backdrop samples are no longer
lit, the 74,282 lit scene samples are unchanged, and the camp field picture is identical.

## W9. Layered water and depth effects (renderer marks, no change to the game's code)

The Yuno river draws two repeating source-over water layers with alpha test failure set to RGB_ONLY (colour written, depth not). Their
blended pixels sit over different stored depths, so W8's normals flickered in jagged patches there. In `gs.wgsl`, repeating
perspective-textured layers drawn that way are marked across the draw; colour-only draws keep the mark and a regular depth write clears
it. The blit skips marked pixels for depth effects through `depth_masked`.

Status: TESTED 2026-12-11 on Linux Vulkan at 4x internal resolution (1280x720, SSAA, anisotropic 4x) with lighting and AO on: a
2,000-pixel river crop matched effects off across 20 consecutive frames (9996-10015), and the nearby snow was still shaded. Repro: from
`lang_room.state` at frame 9602 use `PS2_POKE` to set the area path to `data/field/aa_pam/yuno.pam`, map 0, field state `0xE`; save at
9750; reload and hold `--press 9760:ldown:200`; save at 9980. Other waters and transparent surfaces not yet checked.

## W10. Temporal AA (runtime display option, no change to the game's code)

Settings > Graphics > Anti-aliasing: TAA (settings.ini `taa`, off by default; `runtime/src/gs/gpu/taa.inc`, shaders in `taa_wgsl.hpp`). Each picture's 3D
is drawn a different part of a pixel off (8 Halton steps, one offset per display buffer), and the pictures are blended over time.

- The game gives no motion vectors, so motion is measured from the pictures, with Smooth motion's block search (W6) and a finer search after it.
- Only triangles with perspective and a real depth test are moved. Triangles with Q = 1 at every corner have none and stay put (the AP gauges in
  battle shook with it on until 2026-12-29). 2D is marked by an alpha of 0 and is neither moved nor blended.
- The old picture is limited to the colours around each pixel in the new one, and dropped where the match is poor. That also covers cuts, so there
  is no separate cut detection.
- It runs when a picture is shown in a window. Headless frame captures never show it.

Status: TESTED 2026-12-22 in a hidden Linux window (RX 5600 XT): standing still in the camp the change from picture to picture fell from 0.98 to 0.24,
2D stayed sharp, and a cut to battle left no ghost. The picture gets slightly softer.

## R1. Native loading (runtime option, no change to the game's code)

Settings > System > Native loading (settings.ini `native_loading`, on by default in the standalone game; `runtime/src/disc.cpp`, `disc_stream.hpp`).
Disc reads normally take as long on the game's clock as the PS2's drive did. With this on, a read takes 100 us plus 2 us per sector, and a second
thread reads ahead (256 KB pieces, 2 MB ahead, 64 MB kept). The game's own fades and loading code run as before.

Headless runs leave it off, so they stay repeatable. `PS2_NATIVE_LOADING=0/1` and `PS2_DISC_STREAM=0/1` win over the setting; `PS2_LOAD_LOG=1` logs.

Status: TESTED headless 2026-12-22: black frames when loading a save 78 to 32, title menu 64 to 34, area change 86 to 24. `ps2discstreamtest`
checks the reading thread.

## G12. Rainbow Lang (Settings > Gameplay, display only, no change to the game's code)

Settings > Gameplay > Rainbow Lang (settings.ini `rainbow_lang`, off by default, live) tints Lang's model through the colours: bands that
run across him and move round the rainbow every 2 seconds. Lang is known by his palettes. The game sends every palette to graphics memory
again each frame (16 x 16 colours, 32-bit, CT32 uploads to 0x3E00 and up), so the GS (`rainbow` in `runtime/src/gs/gs.cpp`) hashes each
palette-sized upload (FNV-1a 64 of its bytes) and marks its block when the hash is in `rainbow_palettes` (port/standalone.ini). A textured
triangle read through a marked block (8- or 4-bit texture) is drawn with its vertex colours times a saturated hue; the game's own colours
stay in the vertex queue. Both renderers get the tinted triangle.

The hashes came from `PS2_CLUT_LOG=1` (one line per palette upload) and `PS2_TRACE_DRAWS`, matching each draw to the last palette sent to its
block. Field: 0x3A00 atlas, blocks 0x3E08-0x3E24 (eight palettes; 0x3E00 / 0x3E04, his face, are left out because the battle uploads the same
colours there). Battle (Avalon, the party's own models on the 0x3140 atlas): nine palettes in 0x3E08-0x3E24 and 0x3E80 (his sword). In battle
the same blocks hold each character's palettes in turn, which works because the marks follow the uploads in drawing order.

Status: TESTED 2026-12-13 in a Linux Vulkan window (profiled pictures saved with `PS2_PRESENT_DUMP`): Lang walking in Hunter's Wood and the
Avalon battle are tinted, Sharon, Kazan and Avalon are not. Scenes not looked at (other areas, cutscenes, Lang's other battle gear) may use
palettes not on the list; those stay in the game's colours.


## G13. Party size (Settings > Gameplay, code toggles)

**Every battle (2026-12-13):** the toggles below cover only the touch of a roaming enemy; story, boss and arena battles fill the party
list with their own code, so with Random encounters off the setting seemed to do nothing. The runtime now also empties the list's places
past the Party size at every vertical blank (`system.cpp write_party_limit`, `party_limit = 314808,3FDC9C,49E8A4,F` in
`port/standalone.ini`: the list, the party order, the field's state word and its walking value). Battle setup (`0x117CE8` on) reads the
list member by member with loading waits between them, so a list filled in the frame the battle starts is cut before the second member
is read. Going back to 3 fills the list from the party order once, while walking about. The Gameplay page also has **Solo battles** and **Duo battles**
rows: switches for Party size 1 and 2 (the same setting; off goes back to 3).

**With Party switching on (2026-12-31):** the two reserves, the fourth and fifth of the party order, are loaded for any Party size and wait
in units 3 and 9 (`docs/party-switch-re.md`, step 7). Lang cannot be switched out, so with Party size 1 and Lang first nobody can be switched.

**Four members (tried 2026-12-13, not kept):** toggles that made battle setup's loops take four places (`0x117DC0 slti 3` -> 4,
`0x117DD4 addiu s1,2` -> 3) did load a fourth member, but the battle has only three places on screen and in its status boxes: the
fourth was drawn over the first (two names and HP numbers in one box). The battle code is built for three throughout, so there is no
Party size 4. TESTED with the program and the owner's
settings (Party size 1): a battle started the way a script does it (enemy list, full party list 0, 1, 2, and the field state in one
frame) had Lang alone against Gather Crab.

The menu row steps 3, 2, 1 and round again with Enter, a click or Right (Left goes the other way). Until 2026-12-13 it only counted up from the default of 3, so it could not be changed.

When a roaming enemy is touched, the field builds the battle's party list at `0x314808` (four words; `-1` an empty place) from the
order bytes at `0x3FDC9C` (`0x2A4D18`: `lb a0/a1/a2/a3, 0x18E4..0x18E7(v0)` with v0 = `0x3FC3B8`, called from `0x2BC87C`). The game's own
scripted battles already fill it with one or two members (`0x117A1C`, `0x117A88`). Two toggles load `-1` instead
(`addiu a2,zero,-1` at `0x2A4D44` while the halfword `0x10022` is 1 (`0x1001C` until 2026-12-13, which is the freecam's G7 switch and blacked the field); `addiu a1,zero,-1` at `0x2A4D40` while `0x10020` is 1). The host
writes both at every vertical blank with the other gameplay halfwords (`gameplay_flags` + 8 and + 12; `+10` stays the ORDER help switch),
from `party_size` in settings.ini (`ps2::set_party_size`). The order bytes are not touched, so saves keep the whole party. The debug
page's boss fight (`host/cheats.cpp fight`) cuts its list the same way. Scripted battles that write the list themselves keep their party.

Status: TESTED headless 2026-12-13 from the owner's card, after teleporting to Hunter's Wood and clearing Lang's Item Grabber flag
(`0x3FB7CC`) so that the touch starts a battle. With size 1, `PS2_WATCH` showed the touch writing Lang, -1, -1, and Lang fought three
Corrosive Tusks alone over several rounds (attacks, an art); the order bytes were still 00 01 02 03 04 afterwards. With size 2 it wrote Lang, Maya, -1 and both stood in the battle. Not tested: a whole battle
to the results with a smaller party, boss battles started by the story, the menu row in a window.
## G1. Save anywhere (code toggle, always on)

The field menu (Circle) greys out SAVE away from save points: 0x1AB3EC reads the area flags word at 0x422D28 and, when bit 0 is clear,
colours the SAVE row 0x404040; pressing Cross on a row of that colour only plays the "not allowed" sound (0x1B933C). In
`port/legaia2.toggles` the test `andi v0,v0,1` at 0x001AB3F0 is translated as `addiu v0,zero,1` (0x24020001), so SAVE is offered
everywhere. The second check the game makes there (0x2167C0) is kept. Condition halfword 0x10010, never written, so the word always runs.

Status: TESTED headless 2026-11-29: field menu in Hunter's Wood offers SAVE, the save screen opens, "Save Successful" wrote a new
Hunter's Wood save to a copy of the player's card, and loading it from the title returns to the forest with control.

## G2. Boss HP bars (code toggle, always on)

The battle HUD draws an enemy's HP bar under its name only when its unit's byte +0x14BB is set (0x234878 `lb v1,0x14bb(v0)`, then
`beqz`); battle setup sets it to 1 (0x125E4C) and clears it for bosses (0x125E9C). Found by comparing the enemy records of a normal
battle and the Avalon fight. The load is translated as `addiu v1,zero,1` (0x24030001), so every enemy gets its bar.

Status: TESTED headless 2026-11-29: Avalon's name box shows its HP bar; a normal battle's Select Enemy screen is unchanged.

Command input (2026-12-13): beside the command input (ENTER COMMAND, the arts buttons) the game shows the target's box with the hand
cursor at alpha 0x23 (about 27 %), and the bar sprite took the box's alpha (0x2348A0, the delay slot of the bar's `jal 0x235E80`:
`move a4,s6`), so the bar was a faint brown-grey line there. It is translated as `addiu a4,zero,0x80`, so the bar sprite is drawn at full
strength; the box, name and HP label keep the game's alpha. The function is only called while the box is shown, so nothing appears
when it is hidden; while the box slides in, the bar is already at full strength for a few frames.
Status: TESTED headless 2026-12-13 (Avalon quick state, Cross every 30 frames): on the command screen the bar's pixels now match the
free view's bar exactly (grey track, yellow-orange line); before, they were dim (93,64,55 instead of 199,148,60). The free view and the
arts sequence are unchanged (they already used 0x80).

## T1. SETTINGS on the title screen (runtime display and input, no change to the game's code)

**On** (it was off for a short time from 2026-12-13, and came back in v0.1.8): `title_extra` and `title_extra_text` in `port/standalone.ini` switch it on. Put a `#` before both lines to get the game's own two rows (NEW GAME, CONTINUE).

The title menu (NEW GAME / CONTINUE) is two rows and a red cursor, drawn as textured triangles from one 1024-wide texture that also holds
PRESS START BUTTON: rows of 32 texels (V 32 PRESS START BUTTON, 96 NEW GAME, 160 CONTINUE, 224 the cursor), drawn 16 lines high in
the 224-line fields. The title's state word 0x422F7C is 100 while it fades in, 101 at "press start", 102 while the menu is up and 0 once
an entry is chosen. With `title_extra` and `title_extra_text` in standalone.ini the GS (gs.cpp `titlemenu`) notes where the rows and
cursor are drawn, moves them up half a row (the copyright text starts right below CONTINUE) and draws a third row, SETTINGS, from the
same texture's letters (S E T from PRESS START, I N from CONTINUE, G from GAME), with the game's vertex colours. Down on CONTINUE selects
it: the game does not get that press (each held button is kept from it until let go), its cursor is drawn on SETTINGS instead (in the
game cursor's own blinking colour); Up or Circle goes back, Cross or Start opens the settings menu (system.cpp `title`). The game's own
cursor index is not in main memory, so the row follows where the game draws its cursor.

Status: TESTED headless 2026-11-29, anti-blur off and on, 4:3 and 16:9 with the wide UI: SETTINGS in the game's letters and size,
evenly spaced under CONTINUE and above the copyright; Down from CONTINUE puts the cursor on it, Up returns to CONTINUE and a second Up to
NEW GAME; Cross and Start on SETTINGS leave the menu up (state stays 102). Opening the settings menu needs the window (host side).

## G3. Random encounters (live setting, on by default)

The field update checks for a roaming encounter at `0x002BC7FC` and enters battle setup only when the result is 1. With Random encounters off, the toggle at `0x002BC804` sets the copied result to 0 so the field update takes its ordinary movement path. Scripted battle entry points are separate.

Linux comparison from the Hunter’s Wood camp state entered battle with encounters enabled and stayed in the field with encounters disabled using the same inputs.

## G4. Always escape (live setting, off by default)

The battle command handler copies the escape roll at `0x0011E6B4`. With Always escape on, the toggle sets that result to 0, the game's success value. The handler still applies its battle-specific escape rules.

Verified on Linux. With the underlying roll forced to fail in a test run, the battle handler recorded a failed roll with the setting off and a successful roll with it on. A normal Run attempt with the setting on displayed “Successful Escape!”

## G5. EXP multiplier (live setting, 1x by default)

Party records start at `0x3FDCA8`, `0x1D8` bytes each (Lang, Maya, Kazan, Sharon, Ayne). +0x94 is the total EXP, +0x98 the Ra-Seru's EXP, +0x1AA / +0x1AB the levels and +0x1AC the name. After a won battle the results code at `0x26650C` divides the battle's EXP pool by the party's size (rounded up) into the battle unit's +0xB04, and each member's share goes to the member's result slot +0x14 (s5). `0x266C80`–`0x266C94` caps that share at 9,999,999, then `0x266CA4` adds it to the record's +0x94. `0x266D08` caps the record's total EXP again.

At rates other than 1x, the reward routine multiplies the battle EXP pool at `gp - 0x1718` by the rate in tenths and divides it by 10, rounding down to a whole point. It then uses the game's original split among the party, rounded up. The results screen reads the scaled pool. The runtime writes the enable flag at `0x10018` and the rate in tenths at `0x1001A` at vertical blank. The original character EXP cap and separate Ra-Seru EXP pool still apply.

Verified on Linux with the same Avalon boss save state. Lang gained 0, 1,000, 9,000, 10,000 and 30,000 EXP at 0x, 0.1x, 0.9x, 1x and 3x. Ra-Seru EXP and the money reward matched across all five runs. A test pool of 31 at 0.3x rounded down to 9 before the party split, and the money cap still applied.

## G6. Rename characters (Settings page)

The name entry the game shows when a character joins allows 6 letters and writes the name into the character's record at +0x1AC (Lang's at `0x3FDE54`). Settings > Gameplay > Rename characters reads each name from there (`party_names` in `port/standalone.ini`) and writes the new one with zeros after it at the next vertical blank. The name is then part of the record and is saved with the game. Typed names use the ASCII letters, digits and symbols that the game's own name grid also has.

## G7. Freecam (host feature with one code toggle)

The camera struct is at EE `0x41C7C0` (eye position, orientation matrix at `+0x40`). `0x154398` builds the view matrix at `+0x80` (`0x41C840`: three
rotation rows, position row at `0x41C870`) and the scene function copies it to the scratchpad at `0x2B0588` (`addiu a1,s0,0x80` then `jal 0x18EAD8`).
Writing the main-RAM matrix does nothing, because the game rebuilds it every frame, and the scratchpad matrices at `0x70003D80` are temporaries.
`port/legaia2.toggles` replaces `0x2B0588` by `ori a1,zero,0x8000` while the halfword at `0x1001C` is 1. The host (`freecam_update`, window.cpp)
then writes the game's view moved by a position offset and turned by yaw and pitch (row-vector convention, p' = (p - d) Q) into `0x8000` each frame.
F6, or L1 + R1 + L3, turns the look-around camera on and off: the right stick or I J K L swing the view around the player (pivot: the camera struct's distance at `0x41C890`) and keep it there; the game keeps its pad otherwise.

Status: the toggle was TESTED headless 2026-12-04 in the Hunter's Wood field state (a yawed matrix at `0x8000` turned the picture, pitch 0.3 looked down,
a -15000 position change moved the camera forward). Look directions were set from those captures. Field scenes only; the host input code is untested in a window.

## G14. Third person camera (host feature, uses G7's code toggle)

Settings > System > Camera (settings.ini `camera = game/third_person`), F7, or L1 + R3 (`host/third_person.cpp`). It writes its own view matrix to
`0x8000` and sets the halfword at `0x1001C`, as the free camera does; while the free camera (F6) is on, it has priority. The work is done once a
frame at the vertical blank, on the game's thread.

- The view sits behind and to the right of the player. It is active only while the player can walk around (`cheats::on_field`).
- Look with the right stick, the mouse or I J K L. After a second of walking without looking, the view eases round behind the player.
- The game turns the left stick by its own camera, so the stick and d-pad are turned by the difference first: up is always where the view looks.
- Walls come from the area's collision mesh (`*(0x41C790)`). The camera moves in when one is behind it. Small things such as posts are looked past.

`PS2_THIRD_PERSON=1` turns it on for a test, or `distance,height,side,pitch,yaw` tries another place. `PS2_THIRD_PERSON_LOG=1` logs.

Status: TESTED 2026-12-22 on the field in a hidden window, with keyboard, a virtual controller and the mouse. Not checked indoors, while talking or
in menus.

## G8. Xbox button icons and button names (runtime option, no change to the game's code)

Settings > Display > Button icons = Xbox (`PS2_PAD_ICONS=xbox`, next start). Read at the first upload, not when the program loads (a
standalone game sets it from its settings after that).

Icons. Legaia 2 writes the face buttons into its text as Shift-JIS symbols (`81 9B`, `81 A2`, ...) and draws them, like its other button
badges, from 8-bit atlases (TBW 8, uploaded from their left edge). The runtime (`padicons` in runtime/src/gs/gs.cpp) holds each upload of
at least 150 texels' width to TBP `0x3340` or `0x3940` until it is whole, recognises what it holds by a few texels, and repaints it with
the atlas's own palette before either renderer sees it:
- `0x3340`, the battle and world-map icons (CLUT `0x3F28`). Face buttons on dark discs at x 2-93, y 194-213 (disc edges: index `0xC8` at
  x 2, 21, 26, 45, 51, 70, 74, 93 of row 203): each symbol (indices `0xCF`-`0xE0`) is painted out in the disc's grey `0xCE` and gets a
  letter, X blue (195) on the square, Y yellow (25) on the triangle, B red (`0xD9`) on the circle, A green (237) on the cross. The L1 and R1
  badges (white `0xA9` on blue `0x9F`, rows 110-119): the 1 at x 32-37 and 69-74 becomes a B (LB, RB). Both are drawn half as high as
  they are, so the letters are made of rows two texels high.
- `0x3940`, the camp's atlas (CLUT `0x3F48`): the grey SELECT badge (x 98-145, y 160-170, letters `0x1A` on `0x1C`) reads VIEW.

Names. The game names buttons in words in its executable and in story and minigame text it loads (some compressed on the disc: event
skipping "press the SELECT and START buttons", the planting minigame's "(R1 button)" and "(X button)", "the L2 and R2 buttons", the slot
machine). So the runtime (`rename_buttons` in runtime/src/system.cpp) changes the text where it is read: at each vertical blank four
megabytes of main memory are searched (all of it every 8 frames) for zero-terminated strings with a lowercase "button" (the battle's
capital "BUTTON TO SELECT" banners are left alone), and in them the whole words SELECT, START, L1, R1, L2, R2 and "X button" become VIEW,
MENU, LB, RB, LT, RT and "A button"; the guild board's plain multiplication sign before ":CONFIRM" (`81 7E`) becomes the Cross icon code
(`81 9B`, drawn as A). A string keeps its length; what a shorter word leaves becomes spaces before its end.

`PS2_GSTEX_DUMP=frame,tbp,tbw,psm,cbp,w,h,file` (with `PS2_GS=cpu`) writes such a texture and its indices for this kind of work.

Status: TESTED 2026-12-05/06. In a game window with the setting on: battle Arts banner (B), world map (A ENTER, B MENU), field menu INFO
("Press VIEW button for help"). Headless: Arts list (RB badge), camp (VIEW HELP), field menu INFO through the memory search; a state taken
in Hunter's Wood holds the slot machine's RB / RT / VIEW lines, "MENU button OK", both "LT//RT buttons" lines and a loaded story line
("pressing VIEW and MENU buttons simultaneously"). The planting minigame and the guild board were not reached in play; their lines, written into the field menu's INFO line, came out as
"(RB)(LB button)(A button)" and an A icon before ":OK", and the guild board's other symbols as Y and A / B icons. The LB badge (same patch
as RB) was not seen.

## G9. Lang in the reserve (host setting and ORDER menu toggles)

Since 2026-12-08 the game's own ORDER menu swaps Lang with the reserve too. It refused when the party's or the reserve's character was 0
(Lang): branches at `0x1C27FC` and `0x1C2B48`, and the id range at `0x1C27DC`. The translator silently ignores a toggle on a branch, which
is why the first try below did nothing. Nine toggles on the plain instructions around the branches get past them while the halfword at
`0x1001E` is 1 (`port/legaia2.toggles`). TESTED headless: Lang with Maya and with Ayne, either one picked first, back again both ways,
and Sharon with Maya and Lang with Sharon as before. The order bytes were right after leaving the menu; with the switch 0 it refuses.
The text below describes the original menu and the Settings row, which still works.

The party's order is five character bytes at EE `0x3FDC9C` (standalone.ini `party_order`): the three in the party, then the two in the
reserve (0 Lang, 1 Maya, 2 Kazan, 3 Sharon, 4 Ayne, `FF` none). The ORDER menu copies them into a working list at `0x3A5438` (one word
each) and back (`0x1C2560`), and will not take Lang out of the party (it shows him greyed in the reserve while choosing, then refuses).
Two code toggles tried in that menu (`0x1C27DC`, the first choice's range; `0x1C27FC`, the "slot's character is not 0" branch) did not
change that, so Settings > Gameplay > Lang swaps the order bytes from the host instead: Lang goes to the first reserve place and the
reserve member into his slot, or back into the first slot. The game's own ORDER menu then arranges the other members as usual.

Status: TESTED headless 2026-12-06 by writing the order bytes (Maya, Sharon, Kazan | Lang, Ayne): the field menu lists Maya, Sharon and
Kazan with their own stats; the field still walks Lang's model (the original game only ever walks Lang).
The settings row reads "Lang (experimental)", and while it is chosen the line under the menu warns that Lang out of the party can
break the game. The game's own ORDER screen says it too: its help line, "Change party order", is loaded from `0x4467D8` by
`lui a1,0x44` / `addiu a1,a1,0x67D8` at `0x1BA828` with no room to grow, so a code toggle loads `0x8100` instead (`ori a1,zero,0x8100`)
while the halfword at `0x1001E` is 1. The host keeps "Change party order (Lang: experimental)" at `0x8100` and the 1 at `0x1001E` with
`ps2::keep_ee`, written at every vertical blank (standalone.ini `order_help = 8100,1001E`). TESTED headless 2026-12-07 with both
written into a Hunter's Wood state: the field menu's help with ORDER chosen and the ORDER screen's HELP box show the longer line; with
the flag 0 the original line is back.

Battle TESTED headless 2026-12-07 (Hunter's Wood state from the 4th save, order Maya, Kazan, Ayne | Lang, Sharon): a random battle
started with those three, each took turns, and after the win the party went back to the field with the order bytes unchanged. EXP went
only to the member still standing (Kazan +53,664; Maya and Ayne were knocked out), which is the game's own rule. The roaming encounter's
party check (`0x24F190`) loops over the three party bytes and ORs each member's accessory flags at `0x3FB7B0 + id*0x48 + 0x1C`: Sharon's
`0x2` there is why the level-90 save met no battles before, not Lang. Not tested: story scenes and scripted battles that may expect Lang.
Experimental.

**Battle scenes without Lang (2026-12-08).** Three commands of the battle's scene scripts look for character 0 in the battle party list at
`0x314808` (three words). `0x14B468` and `0x14B5FC` stand Lang in the middle, the first other member at one side and every further one at the
other, so a party without Lang had two members in one spot and nobody in the middle (the scene before Infinite One). `0x1506D8` makes Lang the
acting unit. The host keeps a copy of the list at `0x8140` (`scene_party` in `port/standalone.ini`, `ps2::keep_scene_party`) in which the first
member counts as 0 while Lang is absent, and toggles at `0x14B488`, `0x14B61C` and `0x1506E0` read it. Checked headless with Kazan, Maya and
Sharon through the whole Infinite One scene into the next fight. The scene that uses `0x14B468` was not reached.

## G10. Japanese voices (host setting, no change to the game's code)

Settings > Gameplay > Voices plays the voice files of the player's own Japanese disc (Legaia Duel Saga, `SCPS_150.20`, standalone.ini
`undub`) in place of the English ones. Nothing of the Japanese disc is copied or shipped: the image is read while the game runs. The
program finds it in `disc/` (or the program's folder) by its SYSTEM.CNF, or at the path in settings.ini `japanese_disc`.

The game finds every file through `FS.DIR`, an index of `FS.BIN`, `FS1.BIN` and `FS2.BIN`, which lie one after the other on the disc. It
is scrambled after its 16-byte header (`0x18986C`): word ^= key, key = key * 5 + 1, from `0x6E6B7270` (`0x4A0C30`) times halfword 4 XOR
halfword 6. The Japanese program uses the same key. Then a table of 4-byte file types, then 16-byte rows: 4 letters of the name, the type,
0, the size in sectors (16 bits), the first sector counted from the start of `FS.BIN` (32 bits), 4 more letters. A folder's row (type 0)
is followed by its rows, and its size field counts them. The voices are in four folders, which the host swaps file by file (same folder,
name and type):

| folder | what | files | Japanese file of the same name | differ |
| --- | --- | --- | --- | --- |
| `voicar01` | voice clips (`lng_`, `ron_`, `kzn_`, `mya_`, `ain_` and others) | 1,534 `.int` | 1,532 | 869 |
| `se_sp01` | battle shouts (`ain_at02`, `3ky_sp02`) | 464 `.int` | 463 | 323 |
| `snd_at` | each character's battle sound bank (`ain_at`, `3ky_jo`): the battle-start cry and attack shouts | 298 `.snd` | 298 | 131 |
| `evena` | the story scenes' voices (`s05_a`, `s09_b`) | 108 `.int` | 108 | 105 |

Only `voicar01` was swapped at first, so a battle mixed Japanese clips with English shouts from the other folders (2026-12-10). Files
of another size are fine (the largest `voicar01` file, 576 sectors, is the same on both). `3ky_aa01` and `eri_sp01` exist only in
English and stay English. The movies (`MOVIE.PSS`) are the same on both discs. Other folders differ too (field maps, battle data), but
those are not sound.

`host/undub.cpp` gives the game a changed `FS.DIR` when it reads that file: each English row of those folders gets its Japanese file's size and a
sector past the end of the US disc, and `ps2::disc::set_patch` serves those sectors from the Japanese image. So a Japanese file of
another size needs no room on the US disc. The game keeps the unscrambled index at `0x588880` from the start on, so a loaded state would
keep the voice rows of the run that saved it (pointing past the end of the disc, if Japanese voices were on then and are off now). After
every state load (`ps2::on_state_loaded`) the host puts this run's rows back (the whole row table), English or Japanese. The setting
takes effect at the next start.

Status: TESTED headless 2026-12-09. A fresh boot with Japanese voices leaves the changed index in RAM (the first voice row at sector
`0x104ADE` instead of `0x0EFA3A`). From a Hunter's Wood camp state saved without Japanese voices (Sharon put in the reserve so
battles happen), a random battle read its voices from the Japanese image. The sound of the two runs is identical except for the voice
lines (the battle-start cry and the attack shouts). A state saved with Japanese voices and loaded without them gets an index equal to an
English boot's. 2026-12-10, all four folders: a Debug and cheats boss fight (Gather Crab, from the Hunter's Wood state) reads its battle banks from
the Japanese image; the sound chip's output (`PS2_DUMP_AUDIO`, one thread) of that fight is the same as the English run's except for
the battle-start cry and an attack shout.

## G11. Debug and cheats (Settings page, no change to the game's code)

**Stats that last (2026-12-13):** the stats at `0x3FB7B0 + n*0x48` are worked out again by `0x252748` (the store at `0x252A64`) on
loading a save, on changing equipment and at the end of every battle. It takes floats from the party record (`0x3FDCA8 + n*0x1D8`:
+0xA4 max HP, +0xA8 HP, +0xAC max MP, +0xB0 MP, +0xB4 STR, +0xB8 DEF high, +0xBC DEF low, +0xC0 INT, +0xC4 MEN, +0xC8 AGL, +0xCC CHA;
saved with the game), adds battle-only bonuses (+0xF8.., halfwords that a battle's end clears) and the equipment. The page used to
change only the worked-out value, so it was lost; it now moves the record's float by as much (`host/cheats.cpp set_stat_value`).
A first fix moved the +0xF8 bonuses instead, which survived a change of equipment but not a battle. TESTED headless: Lang's STR set to
999 survived taking off a helmet; in the Avalon boss battle max HP 9999 and a raised STR survived the battle's end (STR 961 rather than
999, as it was set while a battle-only +60 was active, and Lang gained a level).

Settings > Debug and cheats (`host/cheats.cpp`) works the game's RAM from the settings menu (the game runs under the menu and stops for one frame while a line does its work). Its writes
go through `ps2::write_ee_later` (the next vertical blank). The page lays them over what it reads, so it shows a change at once.

- **Teleport** uses the area loader of the game's leftover debug menu. That menu still exists: word `0x49EA48` = 1 draws DEBUG MODE /
  LOAD DATA with MAP CHANGE and AREA CHANGE, but they do not take the first pad's input. The handler at `0x297518` does the following,
  and the page does the same:
  - Writes the area file's path, `data/field/aa_pam/<area>.pam`, at `0x4222A8`. The game builds it with strcpy/strcat and lower-cases it.
  - Sets bit `0x40` of `0x4A3FDC` (gp-0x1294).
  - Writes the map index at `0x5F6E9C`.
  - Sets the three floats at `0x41ECA4` to (0, -2000, 0).
  - Sets the field state `0x49E8A4` (gp-0x69CC) to `0xE`.

  On its next pass the field calls `0x2AFBB0`, which loads the area and map and sets the state back to `0xF`. The page only teleports
  in state `0xF` (walking about). The 45 area files are listed in `host/cheats.cpp`. The maps of the loaded area come from the `ARF`
  chunk of the area file in RAM (pointer at `0x41C750`, an "EV" archive): count, then offsets to `data/field/<area>/<map>.pac` paths.
  The story flags stay as they are, so an area can show the state the story is in now, not the one of its own chapter.
- **Boss fight** starts a battle against one boss where the party stands, the way a roaming enemy's touch does:
  - The enemy list at `0x3147C8`: four words of monster ids, -1 for none. The battle's setup reads it (loop at `0x117BC8`, which
    adds each enemy with `0x125440`, a0 = 1).
  - The party list at `0x314808`: four words, the party order bytes at `0x3FDC9C` as words (what `0x2A4D18` writes at a touch).
  - Bit `0x200` of `0x422D24` and bits `0x404` of `0x4A4120` (gp-0x1150), which the touch sets at `0x2A4FC0`. Without `0x200` the
    game ends the battle in field state `0x12`, its leftover debug program, instead of going back to walking (`0x2AED50`).
  - Field state `0x49E8A4` = `0xA` (battle start). Only from `0xF`, walking about.

  A monster id is an index into the monster table at `0x401FB0` (`0x70` bytes each: name pointer, then the `.tms`, `.tmd`, `.mov` and
  `.mad` paths at `+0x50` to `+0x5C`). The game's boss check (`0x255CF8`) reads byte `+0x9E` of the battle's enemy record (`0x417528`
  + slot × `0xB0`) and counts above 8 as a boss; that byte comes from byte `0x13C` of the monster's `.mad` file. The page's 119
  bosses were found by starting a fight with every id from 0 to 315 and reading that byte and the HP. Ids with HP 1 or 9999999
  (scripted fights) are left out. Names repeat, since several bosses are fought more than once, so the page shows the HP too.
- **Play cutscene** plays the disc's one movie, `MOVIE.PSS` (the opening), with the game's own sequence player.
  - The main loop runs "sequences" (boot logos, movie, title). It builds their list at boot (`0x216820`): seven words at
    `0x5E5E10`, each a sequence's first step. Index 1 is `0x3C05B0`, the movie step, whose handler `0x2162F8` calls the movie
    player `0x113BB0` with `\MOVIE.PSS;1`.
  - The page writes 2 to `0x49EB10` (gp-`0x6760`, the sequence to start next) and 0 to `0x49E8A4` (gp-`0x69CC`, the field's
    state). This is what the boot logos' last step (`0x215FC8`) does. The main loop then leaves the field and starts sequence 1
    (`0x216620`, jump table `0x452FC0`).
  - Start skips the movie, as at boot. Afterwards the game goes to its title screen, so unsaved progress is lost; the help line
    says to save first.
  - The page plays it only while walking about, and only when `0x5E5E14` holds `0x3C05B0`.
  - Moving the title's own sequence to the movie step does not work: the movie player's allocation fails with the title's data
    loaded and the game exits. The mode switch above frees that data first.
  - The story's other scenes are field scripts, tied to their place in the story, and are not listed.
- **Characters**: the stats are at `0x3FB7B0` + n × `0x48`, with n = 0 Lang, 1 Maya, 2 Kazan, 3 Sharon and 4 Ayne.
  - `+0x20` max HP, `+0x22` HP, `+0x24` max MP, `+0x26` MP.
  - `+0x28` STR, `+0x2A` DEF high, `+0x2C` DEF low, `+0x2E` INT, `+0x30` MEN, `+0x32` AGL, `+0x34` CHA.

  These were checked by writing 101 to 108 and reading the Status screen. `+0x36` is not shown there. Level is `+0x3E`; the page
  leaves it alone, since EXP would not match.
- **Money** is the word at `0x3FC3B8` (the game's main struct). Items are 1,200 slots there: ids at `+0x174` (halfwords), counts at
  `+0xAD4` (bytes).
- **Items** are given with the game's own AddItem (`0x254D00`, a0 = id). It fills a slot, stops at 99, marks the item as seen in the
  bitset at `+0x94` and rebuilds the item menu's order. The host calls it through the runtime's `ps2::call_ee_later` (new): the routine
  runs on the game's thread at the next point that could take an interrupt, nested like an interrupt handler, with the game's gp
  `0x4A5270`.

  Item names come from the game's table at `0x3E13D0`: 29 rows of {records, extra, first id, last id}. A record starts with its name
  pointer. Records are `0x20` bytes for weapons and armor (kinds 0 to 3, the kind is byte `+0xA` & 0x1F), `0x14` for accessories and
  `0x18` for everything else. Ids whose name is Japanese (unused placeholders) or "None" are left out.

  The id ranges:

  | Ids | Items |
  |---|---|
  | 1-100 | Accessories |
  | 301-440 | Lang |
  | 441-502 | Maya |
  | 503-564 | Kazan |
  | 565-654 | Sharon |
  | 655-695 | Ayne |
  | 700-949 | Items |
  | 950-1049 | Special |
  | 1050-1249 | Materials |
  | 1250-1349 | Origin stones |
  | 1400-1599 | Food |
  | 1600-1659 | Seeds |
  | 1660-1729 | Key items |

Status: TESTED headless 2026-12-09, from the Demiurge Tower save, in the standalone program with a virtual controller script
(`PS2_PAD_SCRIPT`), and with the page's drawings saved by the new `PS2_MENU_PPM` switch.
- Max out Lang and Money max: the game's menu showed HP 9999/9999, MP 999/999 and 9999999 G.
- Giving Broad Sword 1 and then 10 times left a slot with count 11 and its seen bit set.
- Teleport to Nohl, then "Map in this area" to map 3, loaded the town and then a house inside it.
- Boss fight (TESTED 2026-12-09, from a Hunter's Wood state): picking Gather Crab on the page started the fight; after winning, the
  field went back to state `0xF` with Lang walking where he stood. Writing the same values by hand for Avalon (id 291) and for
  every other id also started their fights.

Also tested: the Volcanic Isle through `PS2_POKE` (new: `frame:address:bytes`, written once at that frame's vertical blank).

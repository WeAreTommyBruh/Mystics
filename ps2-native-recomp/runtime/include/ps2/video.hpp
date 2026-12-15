#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ps2 {
// Display-only options, independent of emulated GS state and save states.
// bit 0: edge antialiasing.
// bit 2: sharp enlargement (cubic plus light contrast-adaptive sharpening); bit 1 is not used with it, except as FSR below.
// bit 1: soft enlargement (a smooth blend everywhere) instead of the sharp one (hard pixels, only their borders blend).
// bits 1 and 2 together: FSR 1 (AMD FidelityFX Super Resolution 1: EASU edge-adaptive enlargement, then RCAS sharpening).
void set_video_options(std::uint32_t options);
std::uint32_t video_options();
// Display-only effects that read the game's depth buffer (the present copies it out only while one is on).
// bit 0: ambient occlusion (darkens creases and corners where 3D surfaces meet).
// bit 1: depth of field (blurs what is far in front of or behind the point the camera looks at).
// bit 2: real-time lighting (directional shading from screen-space depth).
void set_video_effects(std::uint32_t effects);
std::uint32_t video_effects();
void set_video_scale(std::uint32_t scale);
std::uint32_t video_scale();
// Anti-blur: the GS leaves out the draws games make to soften their picture for a TV (gs.cpp, frame_blend): a full-screen sprite that
// blends another whole frame (usually the one shown before) over the new one with a fixed alpha; and the display leaves out its own
// averaging of a field-mode game's two fields (gpu.cpp present, gs.cpp for the software renderer). Display-only, like the options above:
// the game's state and save states are the same either way; changes at once. PS2_ANTI_BLUR=1 turns it on at the start.
void set_anti_blur(bool on);
bool anti_blur();
// The shape (width / height) the picture is shown at in 16:9 mode (--widescreen): 16/9 unless a window of another shape asks for its own
// (a standalone game fills its window). The game's own widescreen patches and the 16:9 UI (PS2_WIDE_UI) follow it. Changes at once.
void set_display_aspect(float aspect);
float display_aspect();
// An extra row under a game's own title menu, for the program's settings (a standalone game's standalone.ini `title_extra`, PS2_TITLE_EXTRA
// = state address, value, cursor U, V, row U, all but the address decimal; `title_extra_text`, PS2_TITLE_EXTRA_TEXT = its letters as U:V:width
// boxes of the menu's texture): while the game's state word holds that value its menu is up; the GS finds the menu's rows and cursor by
// their texture coordinates, moves them up half a row and draws the extra row below them in the game's own letters. Down on the last row
// selects it (the game does not see it, and its cursor is drawn there), Up or Circle goes back, Cross or Start asks the host to open its
// settings menu.
struct TitleExtra {
    bool shown = false, selected = false;
};
TitleExtra title_extra();
// where the extra row's word is drawn (the game's frame: 640 pixels, its lines) and how bright, following the game's own rows; the host
// draws the word over the picture when PS2_TITLE_EXTRA_TEXT gives no letters from the game's texture
struct TitleExtraPlace {
    bool shown = false;
    int x = 0, y = 0, height = 0;
    int word_x = 0, texels = 0;  // title_extra_word: where its first column goes (texels are pixels across), its height in lines: `height`
    double alpha = 1.0, grey = 1.0;
};
TitleExtraPlace title_extra_place();
// the word in the game's own letters (title_extra_text): RGBA, `texels` rows for the row's height; false when there is none (the host
// writes it in the game's menu font then)
bool title_extra_word(std::vector<std::uint32_t> &rgba, int &width, int &height);
// Rainbow palettes (a standalone game's `rainbow_palettes` and Settings): the GS knows a palette uploaded to graphics memory by a hash of
// its colours (FNV-1a 64 of the bytes sent). Textured triangles read through a known palette get their vertex colours tinted by a hue that
// moves over time and along the picture, so that model shimmers through the rainbow (Legaia 2: Lang's palettes). Display-only; changes at
// once, but a palette is known only from its next upload. PS2_CLUT_LOG=1 prints the hash, destination and frame of every palette upload.
void set_rainbow_palettes(const std::uint64_t *hashes, std::size_t count);
void set_rainbow(bool on);
bool rainbow();
bool take_title_extra_open();  // true once after Cross / Start on the extra line
// After Cross / Start the game's other rows fade out and the game gets no buttons (CONTINUE's way) until this: the host's settings closed.
void title_extra_back();
// An extra row in a game's own options page, for the program's settings (a standalone game's standalone.ini `config_row`, PS2_CONFIG_ROW =
// the page's window pointer, the window's handler offset, the handler, its open-word offset, its cursor-word offset, the row the extra
// one follows, all hex; `config_row_look`, PS2_CONFIG_ROW_LOOK = how the page is drawn, gs.cpp configrow; `config_row_text`,
// PS2_CONFIG_ROW_TEXT = the row's word and its help line, split by '|'). While the window is open the GS draws the page's rows closer
// together and the extra row under the given one, in the game's own letters; Down on the given row selects it (the game does not see it),
// Up goes back, Down goes on to the game's next row, Cross or Start asks the host to open its settings menu.
struct ConfigRow {
    bool shown = false, selected = false;
};
ConfigRow config_row();
bool take_config_row_open();  // true once after Cross / Start on the extra row
// One of a game's own sound effects, played by its own routine (a standalone game's `menu_sound`, PS2_MENU_SOUND = routine, gp, then
// its eight argument registers with N where the effect's number goes, all hex). False when the game has none.
bool play_menu_sound(int effect);
}

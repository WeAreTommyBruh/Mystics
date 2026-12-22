#pragma once

// The quick menu (F1, or Select then Start / Guide on a controller): a panel drawn over the game picture in the window, while the game
// waits. This file only knows the entries, the highlight and how the panel looks; host/window.cpp opens it, holds the game, feeds it the
// keys and does what an entry asks for. The panel is a picture made here on the CPU (a built-in 5 x 8 pixel font, our own), which the
// window lays over the game's picture: the WebGPU present pass (runtime/src/gs/gpu/overlay.hpp) or the SDL renderer. The game itself,
// its saved pictures and its save states never see it.

#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace quickmenu {

enum class Command {
    none, resume, save, load, look, scale, sharp_2d, overscan, widescreen, fullscreen, keys, quit,
    to_title,      // the player's main page: the game starts again at its title screen (asked once, like Quit; window.cpp restart)
    change_keys,   // the main menu's entry that opens the keys page (the menu switches page by itself)
    key_edit,      // keys page: the highlighted line waits for a key (capturing() is true from now on)
    key_defaults,  // keys page: put back the default keys (asked once, like Quit)
    // the player's settings menu of a standalone game (host/settings.hpp), left and right go through the values
    resolution, aspect, display_mode, vsync, button_hints, button_icons, volume, renderer, anti_blur, antialias, fsr, texture_filter, hd_textures, random_encounters, always_escape, skip_arts, battle_speed, party_switch, party_swap_0, party_swap_1, party_swap_2, mod_toggle, mods_refresh, mods_folder, none_mod_info,
    exp_multiplier,
    party_size,    // how many members a battle takes (ps2::set_party_size, GAME_PATCHES G13)
    solo_battles,  // Party size 1 as a switch of its own (off: 3)
    duo_battles,   // Party size 2 as a switch of its own (off: 3)
    rainbow_lang,  // Lang's palettes tinted through the rainbow (ps2::set_rainbow)
    lang_party, // Lang in the party or in the reserve (the game's ORDER menu moves Lang too, GAME_PATCHES G9)
    smooth_motion,  // in-between pictures on a 120 Hz+ screen (frame_interp.inc)
    ambient_occlusion, depth_of_field, real_time_lighting,  // effects from the game's depth buffer (ps2::video_effects)
    taa,             // temporal anti-aliasing over the 3D picture (runtime/src/gs/gpu/taa.inc)
    camera_mode,     // the game's own camera, or the third person one (window.cpp third_person)
    native_loading,  // files read at this computer's speed instead of the console's (ps2/disc.hpp)
    voices,     // English or the Japanese disc's voices (host/undub.cpp, GAME_PATCHES G10)
    rename,     // the settings menu's entry that opens the names page (the menu switches page by itself)
    display_settings, graphics_settings, gameplay_settings, update_settings, update_channel, check_update, open_update_source, back,
    name_edit,  // names page: the highlighted character's name is being typed (editing() is true from now on)
    debug_settings,  // the settings menu's entry that opens the debug and cheats page (host/cheats.hpp; the menu switches page by itself)
    debug_row,       // debug page: Enter on the highlighted line (debug_row() says which)
    debug_side,      // debug page: left or right on the highlighted line
    menu_size        // Display > Menu size: Auto, or one font pixel as 1 to 8 window pixels in steps of 0.25 (set_menu_size)
};

// What the entries show; the window fills it in before each drawing.
struct Values {
    std::string look;       // "Sharp + smooth edges"
    std::string renderer;   // "classic", "new (PCSX2)": who draws
    int scale_now = 1;      // the inner resolution the game runs at
    int scale_next = 1;     // the one written in keys.ini for the next start
    bool scale_locked = false;  // PS2_SCALE is set: keys.ini does not count
    int sharp_now = 1, sharp_next = 1;  // the 2D art filter (0 soft, 1 sharp, 2 sharpest): this run's, and keys.ini's for the next start
    bool sharp_locked = false;  // PS2_SHARP_2D is set
    int overscan = 0;           // overscan crop preset (0 off, 1 3%, 2 5%, 3 7%, 4 10%)
    bool widescreen = false;    // 16:9 picture (and the game's widescreen patch words, when the run has them)
    bool widescreen_built = false;  // the 16:9 picture is built into the game (its patch): the row cannot switch it
    bool fullscreen = false;
    // the keys page: one row per button (label and its keys, in the order of keys.ini) and a message line (what the last change did)
    struct KeyRow {
        std::string label, keys;
    };
    std::vector<KeyRow> key_rows;
    std::string key_note;
    // the settings menu (player layout)
    bool random_encounters = true, always_escape = false, skip_arts = false, party_switch = false, rainbow_lang = false;
    std::string battle_speed = "1x";
    std::string exp_multiplier, party_size, solo_battles, duo_battles;
    // the names page: each character's name as the game has it, and the name being typed on the highlighted line
    std::vector<std::string> names;
    std::string lang_party;  // "In the party", "In the reserve", or empty when the game has no party yet
    std::string smooth_motion;  // "Off", or "On" with the screen's rate or what it needs
    std::string taa, camera_mode;  // "Off", "On", or what it needs; "Game", "Third person"
    bool native_loading = true;
    std::string ambient_occlusion, depth_of_field, real_time_lighting;  // "Off", "On", or "On (GPU required)"
    std::string voices;       // "English" or "Japanese", with a note for the next start or a missing disc
    bool voices_need_disc = false;  // Japanese chosen, and no Japanese disc image found
    std::string name_edit;
    // the debug and cheats page: its lines (a name and its value), what the last line chosen did, and the help of the highlighted one
    struct DebugRow {
        std::string name, value;
        std::string section;  // a heading over the line, or empty
    };
    std::vector<DebugRow> debug_rows;
    std::string debug_note, debug_help, debug_number;
    std::string texture_filter, hd_textures, button_icons;
    std::string update_channel, update_status;
    std::string resolution, display_mode, controller, antialias;  // antialias: "Off", "FXAA", "SSAA", "SSAA + FXAA"  // renderer: the setting, with a note when it waits for the next start
    bool fill = false, ultrawide = false, vsync = false, hints = false, anti_blur = false, fsr = false;
    int pad_style = 0;  // the connected pad's button icons: 0 PlayStation, 1 Xbox, 2 Nintendo
    int volume = 10;
    std::string menu_size;  // "Auto (2.6x)" or "3.25x"
};

// The panel: straight (not premultiplied) RGBA, one std::uint32_t per pixel with red in the low byte, placed at x, y in window pixels.
struct Picture {
    std::vector<std::uint32_t> rgba;
    int width = 0, height = 0, x = 0, y = 0;
};

class Menu {
public:
    bool is_open() const { return open_; }
    void open();
    void close() { open_ = false; }
    void move(int delta);                      // up (-1) and down (+1), round at the ends
    Command choose();                          // Enter, Cross, a click: what the highlighted entry does (Quit asks once: the first time it only arms itself)
    Command side() const;                      // left and right: the entries that go through values (look, resolution), else none
    bool quit_armed() const { return quit_armed_; }
    bool select_at(int x, int y);
    // the menu is a small window over the running game: the pointer on its title drags it (positions in window pixels)
    bool on_title(int x, int y) const {
        unscale(x, y);
        return x >= title_x_ && x < title_x_ + title_w_ && y >= title_y_ && y < title_y_ + title_h_;
    }
    // the grip in the bottom right corner: dragged, it resizes the menu (positions in window pixels)
    bool on_grip(int x, int y) const { return x >= grip_x_ && x < grip_x_ + grip_size_ && y >= grip_y_ && y < grip_y_ + grip_size_; }
    int left() const { return pos_x_; }
    int top() const { return pos_y_; }
    void drag_by(int dx, int dy) { pos_x_ += dx; pos_y_ += dy; }
    // --- the keys page (Change keys): the same panel, one line per button ---
    bool on_keys_page() const { return page_ == Page::keys; }
    // the renderer that draws does not know the picture look, the 2D filter and the overscan crop (PCSX2's): they are dim and passed over
    void set_picture_entries(bool usable) { picture_entries_ = usable; }
    void set_renderer_entry(bool usable) { renderer_entry_ = usable; }  // the program has two renderers; else the entry is dim
    void set_key_rows(int count) { key_rows_ = count; }  // how many lines the page has (the window knows)
    bool capturing() const { return capturing_; }        // a line waits for the next key or mouse button
    int key_row() const { return selected_; }            // the highlighted line (a button of the controller, in the order of keys.ini)
    void stop_capture() { capturing_ = false; }
    // --- the names page (Rename characters): one line per character ---
    bool on_names_page() const { return page_ == Page::names; }
    bool editing() const { return editing_; }            // the highlighted line's name is being typed
    int name_row() const { return selected_; }           // the highlighted character
    void stop_edit() { editing_ = false; }
    // --- the debug and cheats page: one line per thing it changes, scrolled ---
    bool on_debug_page() const { return page_ == Page::debug; }
    int debug_row() const { return selected_; }          // the highlighted line (Back after the last)
    bool back();                                         // return to the parent page; false on the main page
    void draw(int window_width, int window_height, const Values &values, Picture &out);
    // The player layout: the settings menu of a standalone game, drawn in the look of the game's own windows (a dark see-through box,
    // white text with a shadow, a pointer before the chosen line) instead of the developer's quick menu
    void set_player(bool on) { player_ = on; }
    bool player() const { return player_; }
    // A small panel with one line of text at the top of the window (for a few seconds after the menu is closed: "Saved", "Loaded")
    static void draw_note(int window_width, int window_height, const std::string &text, Picture &out, bool player = false);

private:
    bool open_ = false;
    bool player_ = false;
    std::span<const Command> commands() const;
    Command command(int index) const;
    int selected_ = 0;
    bool picture_entries_ = true, renderer_entry_ = false;
    bool usable(int entry) const;
    bool quit_armed_ = false;  // Quit was chosen once; the next Enter ends the game, anything else takes it back
    enum class Page { main, display, graphics, gameplay, updates, keys, names, debug } page_ = Page::main;
    int main_selected_ = 0;
    int gameplay_selected_ = 0;
    int key_rows_ = 0, top_ = 0;  // keys page: number of lines, first line shown
    int keys_shown_ = 0;       // lines the last drawing showed
    bool capturing_ = false;
    bool editing_ = false;
    int name_rows_ = 0;
    int debug_rows_ = 0;       // debug page: number of lines before Back
    void fit_debug();          // scrolls the debug page so that the highlighted line is shown
    bool defaults_armed_ = false;  // "Put back the default keys" was chosen once
    void fit();                // scrolls the keys page so that the highlighted line is shown
    int count() const;         // lines that can be highlighted on the current page
    void draw_keys(int window_width, int window_height, const Values &values, Picture &out);
    void draw_player(int window_width, int window_height, const Values &values, Picture &out);
    void draw_names(int window_width, int window_height, const Values &values, Picture &out);
    void draw_debug(int window_width, int window_height, const Values &values, Picture &out);
    void draw_page(int window_width, int window_height, const Values &values, Picture &out);
    // A size between two whole ones: the page is drawn at the next whole size and scaled down by `shrink_` (1: not scaled). Pointer
    // positions are taken back to the unscaled page's (unscale) for the hit tests, which know the page as it was drawn.
    double shrink_ = 1.0;
    int grip_x_ = 0, grip_y_ = 0, grip_size_ = 0;
    void unscale(int &x, int &y) const {
        if (shrink_ >= 0.999) return;
        x = pos_x_ + static_cast<int>(std::floor((x - pos_x_) / shrink_));
        y = pos_y_ + static_cast<int>(std::floor((y - pos_y_) / shrink_));
    }
    int rows_y_ = 0, footer_y_ = 0;
    // where the last drawing put the entries, for the mouse
    int entry_x_ = 0, entry_y_ = 0, entry_w_ = 0, entry_h_ = 0;
    // where the menu stands (its top left corner, kept from page to page and from one opening to the next; centred the first time)
    bool placed_ = false;
    int pos_x_ = 0, pos_y_ = 0;
    int title_x_ = 0, title_y_ = 0, title_w_ = 0, title_h_ = 0;
    void place(Picture &out, int window_width, int window_height, int title_height);
    std::vector<int> row_tops_;  // the player pages: each entry's top in window pixels (section headings make the rows uneven); empty elsewhere
};

// The menu's size: 0 picks one from the window's height (auto_menu_scale), 1 to 8 one font pixel as that many window pixels. A page
// that would not fit in the window is drawn smaller whatever is asked.
constexpr int kMaxMenuSize = 8;
void set_menu_size(double size);
double menu_size();
double auto_menu_scale(int window_height);
// the size a font pixel has now in a window this high (the setting, else the automatic one)
double wanted_menu_scale(int window_height);
// the size the last drawing of the menu had (after it was made to fit the window), and the largest that fits there
double shown_menu_scale();
double largest_menu_scale();

// One line of the menu's own 5 x 8 font into a picture, each font pixel `scale` x `scale` window pixels (the touch controls' labels)
void draw_text(Picture &picture, int x, int y, int scale, const std::string &line, std::uint32_t rgba);
// how wide draw_text's line is, in window pixels
inline int text_width(const std::string &line, int scale) { return static_cast<int>(line.size()) * 6 * scale - scale; }

// The button hint bar over the game: the confirm and cancel buttons of the pad in use (style 0 PlayStation, 1 Xbox, 2 Nintendo) and, while the
// freecam is on (mode 1 look around), its controls. The whole window, transparent but for the bar. True when it changed.
bool draw_hint_bar(int window_width, int window_height, int style, int freecam_mode, Picture &out);

}  // namespace quickmenu

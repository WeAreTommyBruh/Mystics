#pragma once
// The settings menu drawn in the game's own look (a standalone game's Settings row in its options page, and its title screen's SETTINGS):
// the game's window panels, header words, menu font, hand cursor, highlight bar and button icons, read from the player's own disc while
// the game runs (standalone.ini `menu_assets`) and drawn on the CPU into a picture the window lays over the game, like the quick menu's.
// Nothing of the game is in the program: when the files cannot be read the window falls back to the quick menu's player pages.
//
// This file knows the pages' rows, the cursor, the drawing and the mouse's places; host/window.cpp fills the rows with the settings'
// values, feeds the inputs and does what a row asks for (quickmenu::Command, the same commands as the quick menu's).
#include "quickmenu.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gamemenu {

// the pages: the list of categories, then one page each
enum class Page { categories, display, graphics, performance, audio, controls, keys, system, debug, party, mods, mod_info };  // party: the battle's Switch Party menu; mods, mod_info: host/mods.hpp

struct Row {
    enum Kind {
        header,   // a section heading: not chosen
        line,     // a line of text (a mod's description): not chosen
        toggle,   // On / Off, shown as the game shows its own (both words, the chosen one light)
        choice,   // a value with arrows; Left and Right go through the values (also Enter, forward)
        slider,   // a gauge from 0 to `most`
        action,   // Enter does it (asked once when `confirm` is set)
        page,     // Enter opens a page
        key,      // Buttons and keys: a keyboard line (Enter waits for a key or mouse button)
        button,   // Buttons and keys: a controller line (Enter waits for a controller button)
        cheat,    // Debug & cheats: a line of host/cheats.hpp (`index`); Left / Right go through its values, Enter does it
    } kind = action;
    std::string label, value, help;
    quickmenu::Command command = quickmenu::Command::none;
    Page target = Page::categories;   // page
    int index = 0;                    // key, button: which one; slider: its value; toggle: passed on in the request (the Mods page's mod)
    int most = 0;                     // slider
    std::vector<std::string> options; // toggle and short choices: every value, drawn side by side
    int chosen = -1;                  // the chosen one of `options`
    bool enabled = true;              // greyed out: shown, chosen for its help, but Enter and Left / Right only buzz
    bool confirm = false;             // action: the first Enter asks, the second does it
    std::string note;                 // a note after the value in the game's grey ("next start")
    bool opens = false;               // toggle: Enter opens `target` (Left / Right still change it); the request carries `index`
};

// What the menu wants done after an input
struct Request {
    enum Kind {
        none,
        run,           // command, step: window.cpp's menu_command
        reset_page,    // page: its settings back to their defaults
        capture_key,   // index: the next key or mouse button is this keyboard line's
        capture_button,// index: the next controller button is this button's
        close,         // the menu is left (Back on the categories)
        redraw,        // the cursor or the page changed
    } kind = none;
    quickmenu::Command command = quickmenu::Command::none;
    int step = 1;
    Page page = Page::categories;
    int index = 0;
    // the game's sound for it, as its own menus use them: 0 the cursor moved or a value changed, 1 decided, 2 back, 3 not allowed
    // (a greyed-out row); -1 none
    int sound = -1;
};

enum class Device { pad, keyboard, mouse };
// the button icons of the pad in use: 0 PlayStation (the game's own), 1 Xbox letters, 2 Nintendo letters
struct Prompts {
    Device device = Device::pad;
    int pad_style = 0;
    int filter = 1;
    int picture_height = 0;  // the game's picture's height in the window (shorter than the window in 21:9): the page is laid out in it as the
                             // game's own pages are; 0 the whole window  // how the game's art is enlarged, as Text and menus does it in the game (PS2_SHARP_2D): 0 soft, 1 sharp, 2 sharpest, 3 bilinear
};

// the game's art, from the player's disc: false (and why) when it cannot be read
bool load_assets(const std::vector<std::string> &names, std::string &why);
bool assets_ready();
// A word in the game's menu font, for the title screen's SETTINGS row: its letters `height` lines tall and `advance` pixels apart (the
// game's frame: 640 pixels, 224 lines), drawn into a picture of its own at `px` picture pixels a pixel and `py` a line, with the vertex
// colour grey (1 the font's own) and alpha. The picture's x, y are left at 0. False when the game's art is not read yet.
bool title_word(const std::string &text, double height, double advance, double px, double py, double grey, double alpha, int filter,
                quickmenu::Picture &out);
// one of the game's face-button icons (0 Square, 1 Triangle, 2 Circle, 3 Cross; pad_style as Prompts), `height` lines tall, as the
// game draws them in its own text ("<circle> BUTTON DISPLAYS ARTS LIST")
// text in lines of at most `width` letters, broken between words (a word longer than a line is cut)
std::vector<std::string> wrap(const std::string &text, std::size_t width);
bool button_icon(int icon, int pad_style, double height, double px, double py, double alpha, int filter, quickmenu::Picture &out);
// every character of the text has a letter in the game's font (keys' names are written out: font_safe)
bool font_has(const std::string &text, std::string *missing = nullptr);
// the text with what the font lacks written another way ("Left Bracket" for '[', accents left off, '?' for the rest)
std::string font_safe(const std::string &text);

class Menu {
public:
    using Rows = std::function<std::vector<Row>(Page)>;
    void set_rows(Rows rows) { rows_ = std::move(rows); }
    bool is_open() const { return open_; }
    int detail() const { return detail_; }  // the `index` of the toggle whose Enter opened this page (the Mods page's mod)
    void open(Page first = Page::categories);  // (Back on the first page closes the menu)
    void close() { open_ = false, capture_ = -1; }
    Page page() const { return stack_.empty() ? Page::categories : stack_.back().page; }

    Request up() { return move(-1); }
    Request down() { return move(1); }
    Request side(int step);  // Left (-1), Right (1)
    Request confirm();
    Request back();
    Request wheel(int step);  // the mouse wheel: the cursor moves (and the page scrolls with it)
    // the pointer (window pixels): over a row it is chosen; a left click on it does what Enter does (on a value's arrows: Left / Right)
    Request pointer(int x, int y);
    Request click(int x, int y);

    // Buttons and keys: a line waits for an input (the window gives it, or cancels); nothing moves the menu meanwhile
    bool capturing() const { return capture_ >= 0; }
    void stop_capture() { capture_ = -1; }
    void set_key_note(std::string note) { key_note_ = std::move(note); }  // the help line says it (Buttons and keys, Debug & cheats)
    const Row *chosen() const;  // the highlighted row, if one is

    // The picture for a window this big (the game's 4:3 area, the whole height, in the middle); `frame` drives the cursor's animation
    // (the game's pictures, 60 a second). With `content` false only the hand and the bar are drawn again, on the page drawn last.
    void draw(int window_width, int window_height, const Prompts &prompts, std::uint64_t frame, quickmenu::Picture &out, bool content = true);

private:
    struct Place {
        Page page;
        int selected = 0, top = 0;
    };
    Rows rows_;
    bool open_ = false;
    int detail_ = -1;
    std::vector<Place> stack_;
    std::vector<Row> shown_;  // the current page's rows as last asked for
    int capture_ = -1;
    int armed_ = -1;          // a row whose confirm was asked once
    std::string key_note_;
    // where the last drawing put things, for the mouse
    double sx_ = 1, sy_ = 1;       // picture pixels per game pixel and per game line (224 to the picture)
    int pic_x_ = 0, pic_y_ = 0;
    struct Hit {
        int x0, x1, y0, y1;  // game pixels and lines
        int row, step;       // step 0: the row, -1 / 1: its arrows
    };
    std::vector<Hit> hits_;
    int chrome_filter_ = -1;  // the filter chrome_ was drawn with
    quickmenu::Picture chrome_, base_;  // the windows alone (redrawn for a new size), and the page without the hand and the bar
    double bar_y_ = -1;                 // the chosen row's place on base_ (-1: none shown)
    void refresh();
    Request move(int delta);
    void fit();
    bool selectable(int i) const;
    Place &place() { return stack_.back(); }
    Request act(const Row &row, int step, bool by_enter);
    void draw_content(const Prompts &prompts);
};

}  // namespace gamemenu

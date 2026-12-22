#include "quickmenu.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace quickmenu {
namespace {

// The font: 5 x 8 pixels per letter, printable ASCII (32 to 126), drawn for this project (no font file, no licence to carry). One letter a
// line, its 8 rows from the top separated by spaces, '#' a lit pixel. Capitals and digits use rows 0 to 6; row 7 is for the tails of
// g, j, p, q, y and the comma.
constexpr const char *kFont[95] = {
    "..... ..... ..... ..... ..... ..... ..... .....",  // space
    "..#.. ..#.. ..#.. ..#.. ..#.. ..... ..#.. .....",  // !
    ".#.#. .#.#. ..... ..... ..... ..... ..... .....",  // "
    ".#.#. .#.#. ##### .#.#. ##### .#.#. .#.#. .....",  // #
    "..#.. .#### #.#.. .###. ..#.# ####. ..#.. .....",  // $
    "##... ##..# ...#. ..#.. .#... #..## ...## .....",  // %
    ".##.. #..#. #.#.. .#... #.#.# #..#. .##.# .....",  // &
    "..#.. ..#.. ..... ..... ..... ..... ..... .....",  // '
    "...#. ..#.. .#... .#... .#... ..#.. ...#. .....",  // (
    ".#... ..#.. ...#. ...#. ...#. ..#.. .#... .....",  // )
    "..... ..#.. #.#.# .###. #.#.# ..#.. ..... .....",  // *
    "..... ..#.. ..#.. ##### ..#.. ..#.. ..... .....",  // +
    "..... ..... ..... ..... ..... .##.. ..#.. .#...",  // ,
    "..... ..... ..... ##### ..... ..... ..... .....",  // -
    "..... ..... ..... ..... ..... .##.. .##.. .....",  // .
    "..... ....# ...#. ..#.. .#... #.... ..... .....",  // /
    ".###. #...# #..## #.#.# ##..# #...# .###. .....",  // 0
    "..#.. .##.. ..#.. ..#.. ..#.. ..#.. .###. .....",  // 1
    ".###. #...# ....# ...#. ..#.. .#... ##### .....",  // 2
    "##### ...#. ..#.. ...#. ....# #...# .###. .....",  // 3
    "...#. ..##. .#.#. #..#. ##### ...#. ...#. .....",  // 4
    "##### #.... ####. ....# ....# #...# .###. .....",  // 5
    "..##. .#... #.... ####. #...# #...# .###. .....",  // 6
    "##### ....# ...#. ..#.. .#... .#... .#... .....",  // 7
    ".###. #...# #...# .###. #...# #...# .###. .....",  // 8
    ".###. #...# #...# .#### ....# ...#. .##.. .....",  // 9
    "..... .##.. .##.. ..... .##.. .##.. ..... .....",  // :
    "..... .##.. .##.. ..... .##.. ..#.. .#... .....",  // ;
    "...#. ..#.. .#... #.... .#... ..#.. ...#. .....",  // <
    "..... ..... ##### ..... ##### ..... ..... .....",  // =
    ".#... ..#.. ...#. ....# ...#. ..#.. .#... .....",  // >
    ".###. #...# ....# ...#. ..#.. ..... ..#.. .....",  // ?
    ".###. #...# ....# .##.# #.#.# #.#.# .###. .....",  // @
    ".###. #...# #...# ##### #...# #...# #...# .....",  // A
    "####. #...# #...# ####. #...# #...# ####. .....",  // B
    ".###. #...# #.... #.... #.... #...# .###. .....",  // C
    "####. #...# #...# #...# #...# #...# ####. .....",  // D
    "##### #.... #.... ####. #.... #.... ##### .....",  // E
    "##### #.... #.... ####. #.... #.... #.... .....",  // F
    ".###. #...# #.... #.### #...# #...# .#### .....",  // G
    "#...# #...# #...# ##### #...# #...# #...# .....",  // H
    ".###. ..#.. ..#.. ..#.. ..#.. ..#.. .###. .....",  // I
    "..### ...#. ...#. ...#. ...#. #..#. .##.. .....",  // J
    "#...# #..#. #.#.. ##... #.#.. #..#. #...# .....",  // K
    "#.... #.... #.... #.... #.... #.... ##### .....",  // L
    "#...# ##.## #.#.# #.#.# #...# #...# #...# .....",  // M
    "#...# #...# ##..# #.#.# #..## #...# #...# .....",  // N
    ".###. #...# #...# #...# #...# #...# .###. .....",  // O
    "####. #...# #...# ####. #.... #.... #.... .....",  // P
    ".###. #...# #...# #...# #.#.# #..#. .##.# .....",  // Q
    "####. #...# #...# ####. #.#.. #..#. #...# .....",  // R
    ".#### #.... #.... .###. ....# ....# ####. .....",  // S
    "##### ..#.. ..#.. ..#.. ..#.. ..#.. ..#.. .....",  // T
    "#...# #...# #...# #...# #...# #...# .###. .....",  // U
    "#...# #...# #...# #...# #...# .#.#. ..#.. .....",  // V
    "#...# #...# #...# #.#.# #.#.# #.#.# .#.#. .....",  // W
    "#...# #...# .#.#. ..#.. .#.#. #...# #...# .....",  // X
    "#...# #...# .#.#. ..#.. ..#.. ..#.. ..#.. .....",  // Y
    "##### ....# ...#. ..#.. .#... #.... ##### .....",  // Z
    ".###. .#... .#... .#... .#... .#... .###. .....",  // [
    "..... #.... .#... ..#.. ...#. ....# ..... .....",  // backslash
    ".###. ...#. ...#. ...#. ...#. ...#. .###. .....",  // ]
    "..#.. .#.#. #...# ..... ..... ..... ..... .....",  // ^
    "..... ..... ..... ..... ..... ..... ##### .....",  // _
    ".#... ..#.. ..... ..... ..... ..... ..... .....",  // `
    "..... ..... .###. ....# .#### #...# .#### .....",  // a
    "#.... #.... #.##. ##..# #...# #...# ####. .....",  // b
    "..... ..... .###. #.... #.... #...# .###. .....",  // c
    "....# ....# .##.# #..## #...# #...# .#### .....",  // d
    "..... ..... .###. #...# ##### #.... .###. .....",  // e
    "..##. .#..# .#... ###.. .#... .#... .#... .....",  // f
    "..... ..... .#### #...# #...# .#### ....# .###.",  // g
    "#.... #.... #.##. ##..# #...# #...# #...# .....",  // h
    "..#.. ..... .##.. ..#.. ..#.. ..#.. .###. .....",  // i
    "...#. ..... ..##. ...#. ...#. ...#. #..#. .##..",  // j
    "#.... #.... #..#. #.#.. ##... #.#.. #..#. .....",  // k
    ".##.. ..#.. ..#.. ..#.. ..#.. ..#.. .###. .....",  // l
    "..... ..... ##.#. #.#.# #.#.# #.#.# #.#.# .....",  // m
    "..... ..... #.##. ##..# #...# #...# #...# .....",  // n
    "..... ..... .###. #...# #...# #...# .###. .....",  // o
    "..... ..... ####. #...# #...# ####. #.... #....",  // p
    "..... ..... .#### #...# #...# .#### ....# ....#",  // q
    "..... ..... #.##. ##..# #.... #.... #.... .....",  // r
    "..... ..... .###. #.... .###. ....# ####. .....",  // s
    ".#... .#... ###.. .#... .#... .#..# ..##. .....",  // t
    "..... ..... #...# #...# #...# #..## .##.# .....",  // u
    "..... ..... #...# #...# #...# .#.#. ..#.. .....",  // v
    "..... ..... #...# #...# #.#.# #.#.# .#.#. .....",  // w
    "..... ..... #...# .#.#. ..#.. .#.#. #...# .....",  // x
    "..... ..... #...# #...# #...# .#### ....# .###.",  // y
    "..... ..... ##### ...#. ..#.. .#... ##### .....",  // z
    "...#. ..#.. ..#.. .#... ..#.. ..#.. ...#. .....",  // {
    "..#.. ..#.. ..#.. ..#.. ..#.. ..#.. ..#.. .....",  // |
    ".#... ..#.. ..#.. ...#. ..#.. ..#.. .#... .....",  // }
    "..... ..... .#... #.#.# ...#. ..... ..... .....",  // ~
};

constexpr int kEntries = 13;
constexpr Command kCommands[kEntries] = {Command::resume,   Command::save,     Command::load,       Command::look,       Command::renderer, Command::scale,
                                         Command::sharp_2d, Command::overscan, Command::widescreen, Command::fullscreen, Command::keys,
                                         Command::change_keys, Command::quit};
// the program's key for the same thing, shown dim at the right end of the entry
constexpr const char *kKeys[kEntries] = {"F1", "F5", "F8", "F2", "", "", "", "", "", "F11", "", "", ""};
// the player layout (Menu::set_player): the settings of a standalone game
constexpr Command kPlayerCommands[] = {Command::resume, Command::display_settings, Command::graphics_settings,
                                       Command::gameplay_settings, Command::volume, Command::change_keys,
#ifndef __ANDROID__
                                       Command::update_settings,
#endif
                                       Command::debug_settings,
#ifndef __ANDROID__
                                       Command::to_title,  // starts the program again: not on a phone (an app is not started that way)
#endif
                                       Command::quit};
constexpr Command kDisplayCommands[] = {Command::resolution, Command::aspect, Command::display_mode, Command::vsync, Command::button_hints, Command::button_icons, Command::menu_size, Command::back};
constexpr Command kGraphicsCommands[] = {Command::renderer, Command::anti_blur, Command::look, Command::fsr,
                                         Command::antialias, Command::taa, Command::smooth_motion, Command::real_time_lighting, Command::ambient_occlusion,
                                         Command::depth_of_field, Command::texture_filter, Command::sharp_2d, Command::hd_textures, Command::back};
constexpr Command kGameplayCommands[] = {Command::camera_mode, Command::native_loading, Command::random_encounters, Command::always_escape, Command::skip_arts, Command::battle_speed, Command::party_switch,
                                         Command::exp_multiplier, Command::party_size, Command::solo_battles, Command::duo_battles, Command::lang_party, Command::rainbow_lang, Command::voices, Command::rename, Command::back};
constexpr Command kUpdateCommands[] = {Command::update_channel, Command::check_update, Command::open_update_source, Command::back};
constexpr int kVisibleRows = 11;  // lines of the keys page shown at once; the page scrolls
constexpr int kKeysPageChars = 58;
constexpr int kDebugVisible = 24;  // lines of the debug page shown at once; the page scrolls past that

constexpr std::uint32_t rgba(int r, int g, int b, int a) {
    return static_cast<std::uint32_t>(r) | static_cast<std::uint32_t>(g) << 8 | static_cast<std::uint32_t>(b) << 16 | static_cast<std::uint32_t>(a) << 24;
}
constexpr std::uint32_t kPanel = rgba(12, 14, 20, 215), kFrame = rgba(96, 104, 124, 255), kTitle = rgba(240, 200, 110, 255),
                        kText = rgba(226, 229, 236, 255), kBar = rgba(236, 190, 88, 248), kBarText = rgba(16, 16, 20, 255),
                        kDim = rgba(140, 146, 162, 255), kBarDim = rgba(84, 62, 24, 255);

// the colours of a layout: the developer's quick menu, and the player's settings in the look of the game's own windows (a dark brown
// see-through box with a light edge, white text with a shadow)
struct Theme {
    std::uint32_t panel, frame, title, text, bar, bar_text, dim, bar_dim, tab;  // tab: the title's tab above the panel (0: none)
};
constexpr Theme kDevTheme{kPanel, kFrame, kTitle, kText, kBar, kBarText, kDim, kBarDim, 0};
// the player's settings: a dark tool menu, the title on a blue tab, yellow section headings between thin dividers, white entries
constexpr Theme kPlayerTheme{rgba(26, 26, 28, 242), rgba(70, 70, 74, 255),  rgba(232, 184, 44, 255), rgba(238, 238, 238, 255),
                             rgba(58, 64, 78, 255), rgba(255, 255, 255, 255), rgba(150, 150, 154, 255), rgba(205, 205, 210, 255),
                             rgba(40, 112, 212, 255)};
constexpr std::uint32_t kShadow = rgba(0, 0, 0, 200);

int g_pad_style = 0;  // 0 PlayStation (the game's own pad), 1 Xbox, 2 Nintendo: set from Values::pad_style before each drawing

struct Canvas {
    Picture &p;
    void fill(int x, int y, int w, int h, std::uint32_t color) {
        const int x0 = std::max(0, x), y0 = std::max(0, y), x1 = std::min(p.width, x + w), y1 = std::min(p.height, y + h);
        for (int j = y0; j < y1; ++j) std::fill(p.rgba.begin() + j * p.width + x0, p.rgba.begin() + j * p.width + x1, color);
    }
    // one letter is 5 x 8 pixels of the font, each `s` x `s` screen pixels; a letter is 6 font pixels wide with its gap.
    // "{ok}" and "{back}" draw the controller's confirm and cancel buttons (the style of the pad in use) instead of letters.
    void text(int x, int y, int s, const std::string &line, std::uint32_t color) {
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line.compare(i, 4, "{ok}") == 0 || line.compare(i, 6, "{back}") == 0) {
                const bool ok = line[i + 1] == 'o';
                if (color != kShadow) button_icon(x, y, s, ok);
                x += 12 * s;
                i += ok ? 3 : 5;
                continue;
            }
            const unsigned char c = static_cast<unsigned char>(line[i]);
            const char *glyph = kFont[(c >= 32 && c <= 126 ? c : '?') - 32];
            for (int row = 0; row < 8; ++row)
                for (int col = 0; col < 5; ++col)
                    if (glyph[row * 6 + col] == '#') fill(x + col * s, y + row * s, s, s, color);
            x += 6 * s;
        }
    }
    // a round button 10 font pixels across: PlayStation shapes (cross, circle), Xbox letters (A, B) or Switch letters (B, A)
    void button_icon(int x, int y, int s, bool ok) {
        static const char *const kCross[10] = {"..######..", ".########.", "##.####.##", "###.##.###", "####..####", "####..####", "###.##.###", "##.####.##", ".########.", "..######.."};
        static const char *const kCircle[10] = {"..######..", ".########.", "####..####", "###.##.###", "###.##.###", "###.##.###", "###.##.###", "####..####", ".########.", "..######.."};
        static const char *const kLetterA[10] = {"..######..", ".########.", "####..####", "###.##.###", "###.##.###", "###....###", "###.##.###", "###.##.###", ".########.", "..######.."};
        static const char *const kLetterB[10] = {"..######..", ".########.", "###...####", "###.##.###", "###...####", "###.##.###", "###.##.###", "###...####", ".########.", "..######.."};
        const char *const *shape;
        std::uint32_t body;
        if (g_pad_style == 1) {  // Xbox: A confirms (green), B cancels (red)
            shape = ok ? kLetterA : kLetterB;
            body = ok ? rgba(104, 190, 70, 255) : rgba(220, 72, 60, 255);
        } else if (g_pad_style == 2) {  // Switch: the right button (A) confirms in most games, but this port keeps the console's layout, so B confirms
            shape = ok ? kLetterB : kLetterA;
            body = rgba(190, 190, 196, 255);
        } else {  // PlayStation: Cross confirms (blue), Circle cancels (red)
            shape = ok ? kCross : kCircle;
            body = ok ? rgba(96, 140, 232, 255) : rgba(228, 84, 96, 255);
        }
        const std::uint32_t mark = rgba(250, 250, 250, 255);
        for (int row = 0; row < 10; ++row)
            for (int col = 0; col < 10; ++col) {
                const char cell = shape[row][col];
                if (cell == '#') fill(x + col * s, y + (row - 1) * s, s, s, body);
                else if (cell == '.' && col > 0 && col < 9 && row > 0 && row < 9 && (std::abs(col - 4.5) + std::abs(row - 4.5)) < 8.0)
                    fill(x + col * s, y + (row - 1) * s, s, s, mark);
            }
    }
    // text with a shadow below and to the right, as the game's own letters have
    void shaded(int x, int y, int s, const std::string &line, std::uint32_t color) {
        const int o = std::max(1, s / 2);
        text(x + o, y + o, s, line, kShadow);
        text(x, y, s, line, color);
    }
    // the pointer before the chosen line: a small solid triangle, 7 font pixels high
    void pointer(int x, int y, int s, std::uint32_t color) {
        for (int r = 0; r < 7; ++r) fill(x + std::max(1, s / 2), y + r * s + std::max(1, s / 2), (r <= 3 ? r + 1 : 7 - r) * s, s, kShadow);
        for (int r = 0; r < 7; ++r) fill(x, y + r * s, (r <= 3 ? r + 1 : 7 - r) * s, s, color);
    }
    // a right-pointing arrow (a submenu), 7 font pixels high
    void arrow(int x, int y, int s, std::uint32_t color) {
        for (int r = 0; r < 7; ++r) fill(x, y + r * s, (r <= 3 ? r + 1 : 7 - r) * s, s, color);
    }
    // the page's title on a tab of colour `tab` along the panel's top edge, or plain when the theme has none
    void title(int x, int y, int s, int pad, const std::string &line, const Theme &t) {
        if (!t.tab) {
            shaded(x, y, s, line, t.title);
            return;
        }
        (void)pad;
        fill(x - 6 * s, y - 4 * s, (static_cast<int>(line.size()) * 6 + 11) * s, 15 * s, t.tab);
        shaded(x, y, s, line, rgba(255, 255, 255, 255));
    }
    void frame(int width, int s, std::uint32_t color) {
        const int f = std::max(1, s / 2);
        fill(0, 0, width, f, color);
        fill(0, p.height - f, width, f, color);
        fill(0, 0, f, p.height, color);
        fill(width - f, 0, f, p.height, color);
    }
};

// the player layout: an entry's name and its value (empty for the entries that only do something)
std::pair<std::string, std::string> player_entry(Command c, const Values &v, bool quit_armed) {
    static const char *const kSharp[] = {"Soft", "Sharp", "Sharpest", "Bilinear"};
    switch (c) {
    case Command::display_settings: return {"Display settings >", ""};
    case Command::graphics_settings: return {"Graphics >", ""};
    case Command::gameplay_settings: return {"Gameplay >", ""};
    case Command::update_settings: return {"Updates >", ""};
    case Command::debug_settings: return {"Debug and cheats >", ""};
    case Command::update_channel: return {"Update channel", v.update_channel};
    case Command::check_update: return {"Check for updates", v.update_status};
    case Command::open_update_source: return {"Open source page >", ""};
    case Command::back: return {"Back", ""};
    case Command::resume: return {"Return to game", ""};
    case Command::resolution: return {"Resolution", v.resolution};
    case Command::aspect: return {"Aspect ratio", !v.widescreen ? "4:3" : v.fill ? "Fill window" : v.ultrawide ? "21:9" : "16:9"};
    case Command::display_mode: return {"Display", v.display_mode};
    case Command::vsync: return {"VSync", v.vsync ? "On" : "Off"};
    case Command::button_hints: return {"Button hints", v.hints ? "On" : "Off"};
    case Command::button_icons: return {"Button icons", v.button_icons};
    case Command::menu_size: return {"Menu size", v.menu_size};
    case Command::renderer: return {"Renderer", v.renderer};
    case Command::anti_blur: return {"Anti-blur", v.anti_blur ? "On" : "Off"};
    case Command::look: return {"Screen filtering", v.look};
    case Command::random_encounters: return {"Random encounters", v.random_encounters ? "On" : "Off"};
    case Command::always_escape: return {"Always escape", v.always_escape ? "On" : "Off"};
    case Command::skip_arts: return {"Skip Arts", v.skip_arts ? "On" : "Off"};
    case Command::battle_speed: return {"Battle Speed", v.battle_speed};
    case Command::party_switch: return {"Party switching", v.party_switch ? "On" : "Off"};
    case Command::exp_multiplier: return {"EXP multiplier", v.exp_multiplier};
    case Command::party_size: return {"Party size", v.party_size};
    case Command::solo_battles: return {"Solo battles (1 member)", v.solo_battles};
    case Command::duo_battles: return {"Duo battles (2 members)", v.duo_battles};
    case Command::rainbow_lang: return {"Rainbow Lang", v.rainbow_lang ? "On" : "Off"};
    case Command::lang_party: return {"Lang (experimental)", v.lang_party.empty() ? "(no party yet)" : v.lang_party};
    case Command::smooth_motion: return {"Smooth motion (120 Hz+)", v.smooth_motion};
    case Command::taa: return {"Temporal AA (TAA)", v.taa};
    case Command::camera_mode: return {"Camera", v.camera_mode};
    case Command::native_loading: return {"Native loading", v.native_loading ? "On" : "Off"};
    case Command::ambient_occlusion: return {"Ambient occlusion", v.ambient_occlusion};
    case Command::depth_of_field: return {"Depth of field", v.depth_of_field};
    case Command::real_time_lighting: return {"Real-time lighting", v.real_time_lighting};
    case Command::voices: return {"Voices", v.voices};
    case Command::rename: return {"Rename characters >", ""};
    case Command::texture_filter: return {"3D texture filtering", v.texture_filter};
    case Command::hd_textures: return {"HD textures", v.hd_textures};
    case Command::antialias: return {"Anti-aliasing", v.antialias};
    case Command::fsr: return {"FSR upscaling", v.fsr ? "On" : "Off"};
    case Command::sharp_2d: return {"UI filtering", std::string(kSharp[v.sharp_next >= 0 && v.sharp_next <= 3 ? v.sharp_next : 1]) +
                                    (v.sharp_next != v.sharp_now ? " (next start)" : "")};
    case Command::volume: return {"Volume", std::to_string(v.volume * 10) + "%"};
    case Command::change_keys: return {"Keyboard and mouse controls >", ""};
    case Command::to_title: return {quit_armed ? "Back to the title?  Press again" : "Return to title screen", ""};
    case Command::quit: return {quit_armed ? "Quit the game?  Press again to quit" : "Quit game", ""};
    default: return {"", ""};
    }
}

bool of_the_picture(Command c) { return c == Command::look || c == Command::sharp_2d || c == Command::overscan; }

std::string entry_text(int i, const Values &v, bool quit_armed, bool usable) {
    if (kCommands[i] == Command::renderer) return usable ? "Renderer:  < " + v.renderer + " >" : "Renderer: only one in this program";
    if (!usable) {
        const char *name = kCommands[i] == Command::look ? "Picture look" : kCommands[i] == Command::sharp_2d ? "Text and menus" : "Overscan crop";
        return std::string(name) + ": not with this renderer";
    }
    switch (kCommands[i]) {
    case Command::resume: return "Resume";
    case Command::save: return "Quick save";
    case Command::load: return "Quick load";
    case Command::look: return "Picture look:  < " + v.look + " >";
    case Command::scale: {
        static const char *const kSize[] = {" (480p)", " (720p)", " (1080p)", " (4K)"};
        const int n = std::max(v.scale_next, 1);
        return "Resolution:  < " + std::to_string(n) + "x" + (n <= 4 ? kSize[n - 1] : "") + " >";
    }
    case Command::sharp_2d: {
        static const char *const kNames[] = {"soft", "sharp", "sharpest"};
        const auto name = [](int n) { return kNames[n >= 0 && n <= 2 ? n : 1]; };
        if (v.sharp_locked) return std::string("Text and menus: ") + name(v.sharp_now) + " (set by PS2_SHARP_2D)";
        return std::string("Text and menus:  < ") + name(v.sharp_next) + " >" + (v.sharp_next != v.sharp_now ? "  at the next start" : "");
    }
    case Command::overscan: {
        static const char *const kCrop[] = {"off", "3%", "5%", "7%", "10%"};
        return std::string("Overscan crop:  < ") + kCrop[v.overscan >= 0 && v.overscan <= 4 ? v.overscan : 0] + " >";
    }
    case Command::widescreen:
        if (v.widescreen_built) return "Widescreen: 16:9 (built into this game)";
        return std::string("Widescreen:  < ") + (v.widescreen ? "16:9" : "4:3") + " >";
    case Command::fullscreen: return std::string("Full screen: ") + (v.fullscreen ? "on" : "off");
    case Command::keys: return "Show keys";
    case Command::change_keys: return "Change keys";
    case Command::quit: return quit_armed ? "Really quit?  Enter / Cross again" : "Quit the game";
    default: return "";
    }
}

}  // namespace

std::span<const Command> Menu::commands() const {
    if (!player_) return kCommands;
    switch (page_) {
    case Page::display: return kDisplayCommands;
    case Page::graphics: return kGraphicsCommands;
    case Page::gameplay: return kGameplayCommands;
    case Page::updates: return kUpdateCommands;
    default: return kPlayerCommands;
    }
}

bool Menu::usable(int entry) const {
    if (player_) return true;
    return kCommands[entry] == Command::renderer ? renderer_entry_ : picture_entries_ || !of_the_picture(kCommands[entry]);
}

Command Menu::command(int index) const { return commands()[index]; }

int Menu::count() const {
    if (page_ == Page::keys) return key_rows_ + 2;
    if (page_ == Page::names) return name_rows_ + 1;
    if (page_ == Page::debug) return debug_rows_ + 1;
    return static_cast<int>(commands().size());
}

void Menu::fit() {
    const int shown = std::min(key_rows_, kVisibleRows);
    if (selected_ < key_rows_) {
        if (selected_ < top_) top_ = selected_;
        if (selected_ >= top_ + shown) top_ = selected_ - shown + 1;
    }
    top_ = std::clamp(top_, 0, std::max(0, key_rows_ - shown));
}

void Menu::fit_debug() {
    const int n = debug_rows_ + 1, shown = std::min(n, kDebugVisible);
    if (selected_ < top_) top_ = selected_;
    if (selected_ >= top_ + shown) top_ = selected_ - shown + 1;
    top_ = std::clamp(top_, 0, std::max(0, n - shown));
}

bool Menu::back() {
    if (page_ == Page::main) return false;
    selected_ = page_ == Page::names ? gameplay_selected_ : main_selected_;
    page_ = page_ == Page::names ? Page::gameplay : Page::main;
    capturing_ = false;
    editing_ = false;
    defaults_armed_ = false;
    return true;
}

namespace {
double g_menu_size = 0.0;  // set_menu_size
// the last menu_scale: the size drawn (whole), the size shown (it times g_shrink), and the largest size that fitted
int g_drawn_scale = 1;
double g_shrink = 1.0, g_shown_scale = 1.0, g_largest_scale = kMaxMenuSize;
}

void set_menu_size(double size) { g_menu_size = size <= 0.0 ? 0.0 : std::clamp(size, 1.0, static_cast<double>(kMaxMenuSize)); }
double menu_size() { return g_menu_size; }
// One font pixel as 1/360 of the window's height: 2 at 720 lines, 3 at 1080, 4 at 1440, 6 at 2160 (the old height / 540 in whole steps
// fell to 1 below 1080 lines, a windowed 1080p game's case, and the menu was tiny)
double auto_menu_scale(int window_height) { return std::clamp(window_height / 360.0, 1.0, static_cast<double>(kMaxMenuSize)); }
double wanted_menu_scale(int window_height) { return g_menu_size > 0.0 ? g_menu_size : auto_menu_scale(window_height); }
double shown_menu_scale() { return g_shown_scale; }
double largest_menu_scale() { return g_largest_scale; }

// One font pixel in window pixels, whole: the size asked (Menu size, or the automatic one), smaller only where the page would not fit.
// A size between two whole ones is drawn at the next whole size and scaled down afterwards (Menu::draw, by g_shrink).
int menu_scale(int window_width, int window_height, int units_w, int units_h) {
    const double fit = std::min(window_height * 0.95 / std::max(units_h, 1), window_width * 0.95 / std::max(units_w, 1));
    g_largest_scale = std::clamp(fit, 1.0, static_cast<double>(kMaxMenuSize));
    const double shown = std::clamp(std::min(wanted_menu_scale(window_height), fit), 1.0, static_cast<double>(kMaxMenuSize));
    g_drawn_scale = static_cast<int>(std::ceil(shown - 0.001));
    g_shrink = shown / g_drawn_scale;
    g_shown_scale = shown;
    return g_drawn_scale;
}

namespace {
// The picture made smaller by `k` (0.5 < k < 1): each new pixel the mean of the old ones it covers, weighed by how much of each
// (straight alpha: the colours weighed by their alpha too, so the see-through edge does not darken)
void shrink_picture(Picture &p, double k) {
    const int w = std::max(1, static_cast<int>(std::lround(p.width * k))), h = std::max(1, static_cast<int>(std::lround(p.height * k)));
    const double sx = static_cast<double>(p.width) / w, sy = static_cast<double>(p.height) / h;
    std::vector<std::uint32_t> out(static_cast<std::size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        const double y0 = y * sy, y1 = y0 + sy;
        for (int x = 0; x < w; ++x) {
            const double x0 = x * sx, x1 = x0 + sx;
            double r = 0, g = 0, b = 0, a = 0, area = 0;
            for (int j = static_cast<int>(y0); j < std::min(p.height, static_cast<int>(std::ceil(y1))); ++j) {
                const double wy = std::min(y1, j + 1.0) - std::max(y0, static_cast<double>(j));
                for (int i = static_cast<int>(x0); i < std::min(p.width, static_cast<int>(std::ceil(x1))); ++i) {
                    const double wgt = wy * (std::min(x1, i + 1.0) - std::max(x0, static_cast<double>(i)));
                    const std::uint32_t c = p.rgba[static_cast<std::size_t>(j) * p.width + i];
                    const double ca = (c >> 24) * wgt;
                    r += (c & 0xFFu) * ca;
                    g += ((c >> 8) & 0xFFu) * ca;
                    b += ((c >> 16) & 0xFFu) * ca;
                    a += ca;
                    area += wgt;
                }
            }
            std::uint32_t px = 0;
            if (a > 0) {
                const auto ch = [&](double v) { return static_cast<std::uint32_t>(std::clamp(std::lround(v / a), 0L, 255L)); };
                const auto al = static_cast<std::uint32_t>(std::clamp(std::lround(a / std::max(area, 1e-9)), 0L, 255L));
                px = ch(r) | ch(g) << 8 | ch(b) << 16 | al << 24;
            }
            out[static_cast<std::size_t>(y) * w + x] = px;
        }
    }
    p.rgba.swap(out);
    p.width = w;
    p.height = h;
}
}  // namespace

void Menu::place(Picture &out, int window_width, int window_height, int title_height) {
    // the size the page will have on the screen (Menu::draw scales it down by g_shrink after this)
    const int shown_w = static_cast<int>(std::lround(out.width * g_shrink)), shown_h = static_cast<int>(std::lround(out.height * g_shrink));
    if (!placed_) {
        pos_x_ = (window_width - shown_w) / 2;
        pos_y_ = (window_height - shown_h) / 2;
        placed_ = true;
    }
    pos_x_ = std::clamp(pos_x_, 0, std::max(0, window_width - shown_w));
    pos_y_ = std::clamp(pos_y_, 0, std::max(0, window_height - shown_h));
    out.x = pos_x_;
    out.y = pos_y_;
    title_x_ = out.x;
    title_y_ = out.y;
    title_w_ = out.width;
    title_h_ = title_height;
}

void Menu::open() {
    open_ = true;
    quit_armed_ = false;
    page_ = Page::main;
    capturing_ = false;
    editing_ = false;
    defaults_armed_ = false;
    top_ = 0;
    selected_ = 0;  // always starts on Resume, so a second press of the key that opened it gives the game back
}

void Menu::move(int delta) {
    quit_armed_ = false;
    defaults_armed_ = false;
    const int n = count();
    selected_ = (selected_ + delta % n + n) % n;
    while (page_ == Page::main && !usable(selected_)) selected_ = (selected_ + (delta < 0 ? n - 1 : 1)) % n;
    if (page_ == Page::keys) fit();
    if (page_ == Page::debug) fit_debug();
}

Command Menu::choose() {
    if (page_ == Page::keys) {
        if (selected_ < key_rows_) {
            capturing_ = true;
            return Command::key_edit;
        }
        if (selected_ == key_rows_) {
            if (!defaults_armed_) {
                defaults_armed_ = true;  // asks once
                return Command::none;
            }
            defaults_armed_ = false;
            return Command::key_defaults;
        }
        back();
        return Command::none;
    }
    if (page_ == Page::names) {
        if (selected_ < name_rows_) {
            editing_ = true;
            return Command::name_edit;
        }
        back();
        return Command::none;
    }
    if (page_ == Page::debug) {
        if (selected_ < debug_rows_) return Command::debug_row;
        back();
        return Command::none;
    }
    const Command c = command(selected_);
    if (c == Command::back) {
        back();
        return Command::none;
    }
    if (c == Command::display_settings || c == Command::graphics_settings || c == Command::gameplay_settings ||
        c == Command::update_settings) {
        main_selected_ = selected_;
        selected_ = 0;
        switch (c) {
        case Command::display_settings: page_ = Page::display; break;
        case Command::graphics_settings: page_ = Page::graphics; break;
        case Command::update_settings: page_ = Page::updates; break;
        default: page_ = Page::gameplay; break;
        }
        return Command::none;
    }
    if (c == Command::debug_settings) {
        main_selected_ = selected_;
        page_ = Page::debug;
        selected_ = 0;
        top_ = 0;
        return c;
    }
    if (c == Command::rename) {
        gameplay_selected_ = selected_;
        page_ = Page::names;
        selected_ = 0;
        editing_ = false;
        return c;
    }
    if (c == Command::change_keys) {
        main_selected_ = selected_;
        page_ = Page::keys;
        selected_ = 0;
        top_ = 0;
        capturing_ = false;
        defaults_armed_ = false;
        return c;
    }
    if (c != Command::quit && c != Command::to_title) return c;
    if (quit_armed_) return c;
    quit_armed_ = true;  // asks once
    return Command::none;
}

Command Menu::side() const {
    if (page_ == Page::keys || page_ == Page::names) return Command::none;
    if (page_ == Page::debug) return selected_ < debug_rows_ ? Command::debug_side : Command::none;
    const Command c = command(selected_);
    switch (c) {
    case Command::look: case Command::scale: case Command::overscan: case Command::widescreen: case Command::sharp_2d: case Command::fullscreen: case Command::resolution: case Command::aspect:
    case Command::display_mode: case Command::vsync: case Command::button_hints: case Command::button_icons: case Command::volume: case Command::renderer:
    case Command::menu_size: case Command::anti_blur: case Command::antialias: case Command::fsr: case Command::texture_filter: case Command::hd_textures: case Command::smooth_motion:
    case Command::ambient_occlusion: case Command::depth_of_field: case Command::real_time_lighting: case Command::taa: case Command::camera_mode: case Command::native_loading:
    case Command::update_channel: case Command::random_encounters: case Command::always_escape: case Command::skip_arts: case Command::battle_speed: case Command::party_switch: case Command::exp_multiplier: case Command::party_size: case Command::solo_battles: case Command::duo_battles: case Command::lang_party: case Command::rainbow_lang: case Command::voices: return c;
    default: return Command::none;
    }
}

bool Menu::select_at(int x, int y) {
    unscale(x, y);
    if (page_ == Page::keys) {
        if (capturing_ || entry_h_ <= 0 || x < entry_x_ || x >= entry_x_ + entry_w_) return false;
        int now = -1;
        if (y >= rows_y_ && y < rows_y_ + keys_shown_ * entry_h_) now = top_ + (y - rows_y_) / entry_h_;
        else if (y >= footer_y_ && y < footer_y_ + 2 * entry_h_) now = key_rows_ + (y - footer_y_) / entry_h_;
        if (now < 0) return false;
        if (now != selected_) defaults_armed_ = false;
        selected_ = now;
        return true;
    }
    if (page_ == Page::debug) {
        if (entry_h_ <= 0 || x < entry_x_ || x >= entry_x_ + entry_w_) return false;
        for (std::size_t r = 0; r < row_tops_.size(); ++r)  // the lines as the last drawing put them (headings make them uneven)
            if (y >= row_tops_[r] && y < row_tops_[r] + entry_h_) {
                selected_ = top_ + static_cast<int>(r);
                return true;
            }
        return false;
    }
    if (editing_ || entry_h_ <= 0 || x < entry_x_ || x >= entry_x_ + entry_w_) return false;
    int now = -1;
    if (player_ && static_cast<int>(row_tops_.size()) == count()) {
        for (int i = 0; i < count(); ++i)
            if (y >= row_tops_[static_cast<std::size_t>(i)] && y < row_tops_[static_cast<std::size_t>(i)] + entry_h_) now = i;
    } else if (y >= entry_y_ && y < entry_y_ + count() * entry_h_) now = (y - entry_y_) / entry_h_;
    if (now < 0) return false;
    if (!usable(now)) return false;
    if (now != selected_) quit_armed_ = false;
    selected_ = now;
    return true;
}

void Menu::draw_keys(int window_width, int window_height, const Values &values, Picture &out) {
    row_tops_.clear();
    const Theme &t = player_ ? kPlayerTheme : kDevTheme;
    const std::string kTitleText = player_ ? "Keyboard and mouse controls" : "Change keys - the game waits",
                      kHint = "Enter / click: change a key     Esc / {back}: back",
                      kFixed = player_ ? "Reserved keys: F1 F2 F5 F8 F9 F11" : "Not usable: F1 F2 F5 F8 F9 F11 (the program's)",
                      kCapture = "Press a key or mouse button... (Esc: cancel)";
    key_rows_ = static_cast<int>(values.key_rows.size());
    fit();
    const int n = key_rows_, shown = std::min(n, kVisibleRows);
    keys_shown_ = shown;
    const int pad = 8, bar_h = 12, bar_pad = 5, label_chars = 18, keys_chars = 30;
    const int units_w = 2 * pad + 2 * bar_pad + kKeysPageChars * 6;
    const int units_h = pad + 8 + 12 + shown * bar_h + 3 + 2 * bar_h + 11 + 12 + 12 + 8 + pad;
    const int s = menu_scale(window_width, window_height, units_w, units_h);
    out.width = units_w * s;
    out.height = units_h * s;
    place(out, window_width, window_height, (pad + 14) * s);
    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height, t.panel);
    g_pad_style = values.pad_style;
    Canvas c{out};
    const int frame = std::max(1, s / 2);
    c.fill(0, 0, out.width, frame, t.frame);
    c.fill(0, out.height - frame, out.width, frame, t.frame);
    c.fill(0, 0, frame, out.height, t.frame);
    c.fill(out.width - frame, 0, frame, out.height, t.frame);
    const auto fit_text = [](const std::string &line, std::size_t max) { return line.size() <= max ? line : line.substr(0, max - 3) + "..."; };
    const int text_x = (pad + bar_pad) * s, inner_w = out.width - 2 * pad * s;
    int y = pad * s;
    c.text(text_x, y, s, kTitleText, t.title);
    if (n > shown) {
        const std::string where = std::to_string(top_ + 1) + "-" + std::to_string(top_ + shown) + " of " + std::to_string(n);
        c.text(out.width - text_x - static_cast<int>(where.size()) * 6 * s + s, y, s, where, t.dim);
    }
    y += 8 * s + 6 * s;
    c.fill(pad * s, y, inner_w, std::max(1, s / 2), t.frame);
    y += 6 * s;
    entry_x_ = out.x + pad * s;
    entry_w_ = inner_w;
    entry_h_ = bar_h * s;
    rows_y_ = out.y + y;
    const auto line = [&](int index, const std::string &left, const std::string &right) {
        const bool lit = index == selected_;
        if (lit) c.fill(pad * s, y, inner_w, bar_h * s, t.bar);
        const std::uint32_t color = lit ? t.bar_text : t.text;
        c.text(text_x, y + 2 * s, s, left, color);
        if (!right.empty()) c.text(text_x + (label_chars + 1) * 6 * s, y + 2 * s, s, fit_text(right, keys_chars), color);
        y += bar_h * s;
    };
    for (int r = 0; r < shown; ++r) {
        const int index = top_ + r;
        const Values::KeyRow &row = values.key_rows[index];
        if (index == selected_ && capturing_) line(index, kCapture, "");
        else line(index, row.label, row.keys);
    }
    y += 3 * s;
    footer_y_ = out.y + y;
    line(n, defaults_armed_ ? "Really put back the default keys?  Enter / Cross again" : "Put back the default keys", "");
    line(n + 1, "Back", "");
    y += 5 * s;
    c.fill(pad * s, y, inner_w, std::max(1, s / 2), t.frame);
    y += 6 * s;
    c.text(text_x, y, s, fit_text(values.key_note, kKeysPageChars), t.title);
    y += 12 * s;
    c.text(text_x, y, s, kHint, t.dim);
    y += 12 * s;
    c.text(text_x, y, s, kFixed, t.dim);
}

void Menu::draw(int window_width, int window_height, const Values &values, Picture &out) {
    g_shrink = 1.0;
    draw_page(window_width, window_height, values, out);
    const double shrink = g_shrink;
    // the resize grip: three short diagonal lines in the bottom right corner, in the drawn size
    {
        const Theme &t = player_ ? kPlayerTheme : kDevTheme;
        Canvas c{out};
        const int s = g_drawn_scale, edge = 2 * s;
        // squares along three diagonals: the n-th holds 2n of them, from the right edge up to the bottom edge
        for (int line = 1; line <= 3; ++line)
            for (int i = 0; i < 2 * line; ++i)
                c.fill(out.width - edge - s - i * s, out.height - edge - s - (2 * line - 1 - i) * s, s, s, t.dim);
    }
    if (shrink < 0.999) {
        shrink_picture(out, shrink);
        out.x = pos_x_;
        out.y = pos_y_;
    }
    shrink_ = shrink;
    // the grip's square on the screen: the corner, about 8 font pixels across (at least 16 window pixels)
    grip_size_ = std::max(16, static_cast<int>(std::lround(8 * g_drawn_scale * shrink)));
    grip_x_ = out.x + out.width - grip_size_;
    grip_y_ = out.y + out.height - grip_size_;
}

void Menu::draw_page(int window_width, int window_height, const Values &values, Picture &out) {
    if (page_ == Page::keys) {
        draw_keys(window_width, window_height, values, out);
        return;
    }
    if (page_ == Page::names) {
        draw_names(window_width, window_height, values, out);
        return;
    }
    if (page_ == Page::debug) {
        draw_debug(window_width, window_height, values, out);
        return;
    }
    if (player_) {
        draw_player(window_width, window_height, values, out);
        return;
    }
    static const std::string kTitleText = "Quick menu - the game waits", kHint = "Enter / {ok}: OK     F1 / Esc / {back}: back",
                             kLicense[] = {"Free software, GPL-3.0-or-later, no warranty", "Source: github.com/exoteric33/ps2-native-recomp"};
    std::string lines[kEntries];
    std::size_t chars = std::max({kTitleText.size(), kHint.size(), kLicense[0].size(), kLicense[1].size()});
    for (int i = 0; i < kEntries; ++i) {
        lines[i] = entry_text(i, values, quit_armed_, usable(i));
        chars = std::max(chars, lines[i].size() + 5);  // room for the dim key at the right end
    }
    // everything in font pixels first; one font pixel is `s` window pixels, as big as fits in about 80 % of the window
    const int pad = 8, bar_h = 14, bar_pad = 5;
    const int units_w = 2 * pad + 2 * bar_pad + static_cast<int>(chars) * 6;
    const int units_h = pad + 8 + 12 + kEntries * bar_h + 11 + 8 + 2 * 11 + pad;
    const int s = menu_scale(window_width, window_height, units_w, units_h);
    out.width = units_w * s;
    out.height = units_h * s;
    place(out, window_width, window_height, (pad + 14) * s);
    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height, kPanel);
    g_pad_style = values.pad_style;
    Canvas c{out};
    const int frame = std::max(1, s / 2);
    c.fill(0, 0, out.width, frame, kFrame);
    c.fill(0, out.height - frame, out.width, frame, kFrame);
    c.fill(0, 0, frame, out.height, kFrame);
    c.fill(out.width - frame, 0, frame, out.height, kFrame);
    int y = pad * s;
    c.text((pad + bar_pad) * s, y, s, kTitleText, kTitle);
    y += 8 * s + 6 * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), kFrame);
    y += 6 * s;
    entry_x_ = out.x + pad * s;
    entry_y_ = out.y + y;
    entry_w_ = out.width - 2 * pad * s;
    entry_h_ = bar_h * s;
    for (int i = 0; i < kEntries; ++i) {
        const bool lit = i == selected_;
        if (lit) c.fill(pad * s, y, out.width - 2 * pad * s, bar_h * s, kBar);
        c.text((pad + bar_pad) * s, y + 3 * s, s, lines[i], lit ? kBarText : usable(i) ? kText : kDim);
        const std::string key = kKeys[i];
        c.text(out.width - (pad + bar_pad) * s - static_cast<int>(key.size()) * 6 * s + s, y + 3 * s, s, key, lit ? kBarDim : kDim);
        y += bar_h * s;
    }
    y += 5 * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), kFrame);
    y += 6 * s;
    c.text((pad + bar_pad) * s, y, s, kHint, kDim);
    for (const std::string &line : kLicense) c.text((pad + bar_pad) * s, y += 11 * s, s, line, kDim);
}

// The player pages' sections: the heading shown above an entry (nullptr: none; "" a divider without a heading)
const char *section_before(bool main_page, Command c) {
    switch (c) {
    case Command::resume: return "Game";
    case Command::display_settings: return "Settings";
    case Command::debug_settings: return "Debug";
#ifdef __ANDROID__
    case Command::quit: return "";
#else
    case Command::to_title: return "";
#endif
    case Command::resolution: return "Screen";
    case Command::button_hints: return "Controls";
    case Command::renderer: return "Rendering";
    case Command::look: return "Picture";
    case Command::texture_filter: return "Textures";
    case Command::camera_mode: return "Camera and loading";
    case Command::random_encounters: return "Battles";
    case Command::lang_party: return "Party and voices";
    case Command::update_channel: return "Updates";
    case Command::back: return main_page ? nullptr : "";
    default: return nullptr;
    }
}
constexpr int kSectionUnits = 17, kDividerUnits = 7;  // the space a heading (divider and its name) or a lone divider takes

void Menu::draw_player(int window_width, int window_height, const Values &values, Picture &out) {
    const Theme &t = kPlayerTheme;
    const char *title = "Settings - Dev build";
    switch (page_) {
    case Page::display: title = "Display settings"; break;
    case Page::graphics: title = "Graphics"; break;
    case Page::gameplay: title = "Gameplay"; break;
    case Page::updates: title = "Updates"; break;
    default: break;
    }
    static const std::string kHint = "{ok}: OK   {back}: back   < >: change";
    const std::string controller = values.controller.empty() ? "No controller connected" : "Controller: " + values.controller;
    // the line under the entries: the controller, or what the highlighted entry needs said
    std::string note = controller;
    bool note_warns = true;
    if (page_ == Page::main && command(selected_) == Command::to_title) note = "Saves the memory card and starts the game again (unsaved progress is lost)";
    if (page_ == Page::gameplay && command(selected_) == Command::party_size) note = "Battles with fewer members; the others sit out (from the next battle)";
    if (page_ == Page::gameplay && command(selected_) == Command::solo_battles) note = "Only the first member of the party fights (Party size 1)";
    if (page_ == Page::gameplay && command(selected_) == Command::duo_battles) note = "Only the first two members of the party fight (Party size 2)";
    if (page_ == Page::gameplay && command(selected_) == Command::rainbow_lang) note = "Lang shimmers through the colours (field and battle)";
    if (page_ == Page::gameplay && command(selected_) == Command::lang_party) note = "Experimental: Lang out of the party can break the game";  // GAME_PATCHES G9
    else if (page_ == Page::graphics && command(selected_) == Command::smooth_motion) note = "In-between frames for 120 Hz+ screens; fast motion can smear";
    else if (page_ == Page::graphics && command(selected_) == Command::taa) note = "Steadier edges from the last pictures; needs the GPU renderer";
    else if (page_ == Page::gameplay && command(selected_) == Command::camera_mode) note = "Third person: behind the player, right stick, mouse or I J K L turn it (F7)";
    else if (page_ == Page::gameplay && command(selected_) == Command::native_loading) note = "Files load at this computer's speed, not the console's";
    else if (page_ == Page::graphics && command(selected_) == Command::ambient_occlusion) note = "Soft shadows where 3D surfaces meet";
    else if (page_ == Page::graphics && command(selected_) == Command::depth_of_field) note = "Blurs what is far from the middle of the view";
    else if (page_ == Page::graphics && command(selected_) == Command::real_time_lighting) note = "Adds directional light to 3D surfaces";
    else if (page_ == Page::gameplay && command(selected_) == Command::voices && values.voices_need_disc) note = "Put your Japanese disc (.iso) in the disc folder";
    else note_warns = false;
    // as wide as this page's own entries need (a small tool window), the highlighted value with its "< >" and a submenu's arrow included
    int chars = std::max(static_cast<int>(kHint.size()), static_cast<int>(std::min<std::size_t>(note.size(), 62)));
    for (int i = 0; i < count(); ++i) {
        const auto [name, value] = player_entry(command(i), values, quit_armed_ && i == selected_);
        chars = std::max(chars, 3 + static_cast<int>(name.size()) + (value.empty() ? 1 : 3 + static_cast<int>(value.size()) + 4));
    }
    // in font pixels first, then as big as fits in about 3/4 of the window: the game's own windows are large and few
    const int pad = 10, bar_h = 12, bar_pad = 6, gap = 4;
    const int units_w = 2 * pad + 2 * bar_pad + chars * 6;
    int sections_h = 0;
    for (int i = 0; i < count(); ++i)
        if (const char *h = section_before(page_ == Page::main, command(i))) sections_h += i == 0 ? (*h ? kSectionUnits - kDividerUnits : 0) : (*h ? kSectionUnits : kDividerUnits);
    const int units_h = pad + 8 + 12 + count() * bar_h + sections_h + gap + 11 + 12 + 8 + pad;
    const int s = menu_scale(window_width, window_height, units_w, units_h);
    out.width = units_w * s;
    out.height = units_h * s;
    place(out, window_width, window_height, (pad + 14) * s);
    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height, t.panel);
    g_pad_style = values.pad_style;
    Canvas c{out};
    c.frame(out.width, s, t.frame);
    int y = pad * s;
    c.title((pad + bar_pad) * s, y, s, pad, title, t);
    y += 8 * s + 6 * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
    y += 6 * s;
    entry_x_ = out.x + pad * s;
    entry_y_ = out.y + y;
    entry_w_ = out.width - 2 * pad * s;
    entry_h_ = bar_h * s;
    row_tops_.assign(static_cast<std::size_t>(count()), 0);
    const int name_x = (pad + bar_pad + 3 * 6) * s, value_right = out.width - (pad + bar_pad) * s;
    for (int i = 0; i < count(); ++i) {
        const Command cmd = command(i);
        if (const char *heading = section_before(page_ == Page::main, cmd)) {
            if (i > 0) {  // a thin divider between sections (the title's line already stands above the first)
                y += 3 * s;
                c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
                y += 4 * s;
            }
            if (*heading) {
                c.shaded((pad + bar_pad) * s, y + s, s, heading, t.title);
                y += 10 * s;
            }
        }
        row_tops_[static_cast<std::size_t>(i)] = out.y + y;
        const bool lit = i == selected_;
        if (lit) {
            c.fill(pad * s, y, out.width - 2 * pad * s, bar_h * s, t.bar);
            c.pointer((pad + bar_pad) * s, y + 2 * s, s, t.bar_text);
        }
        auto [name, value] = player_entry(cmd, values, quit_armed_ && lit);
        if (name.size() > 2 && name.compare(name.size() - 2, 2, " >") == 0) {  // a submenu: its arrow at the right end, as a tool menu has
            name.resize(name.size() - 2);
            c.arrow(value_right - 4 * s, y + 2 * s, s, lit ? t.bar_text : t.text);
        }
        c.shaded(name_x, y + 2 * s, s, name, lit ? t.bar_text : t.text);
        if (!value.empty()) {
            const std::string shown = lit ? "< " + value + " >" : value;
            c.shaded(value_right - static_cast<int>(shown.size()) * 6 * s + s, y + 2 * s, s, shown, lit ? t.bar_text : t.bar_dim);
        }
        y += bar_h * s;
    }
    y += gap * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
    y += 6 * s;
    c.shaded((pad + bar_pad) * s, y, s, note.substr(0, static_cast<std::size_t>(chars)), note_warns ? t.title : t.dim);
    y += 12 * s;
    c.shaded((pad + bar_pad) * s, y, s, kHint, t.dim);
}

void Menu::draw_names(int window_width, int window_height, const Values &values, Picture &out) {
    row_tops_.clear();
    const Theme &t = player_ ? kPlayerTheme : kDevTheme;
    static const std::string kTitleText = "Rename characters";
    const std::string hint = editing_ ? "Type a name   Enter / {ok}: OK   Esc / {back}: cancel" : "Enter / {ok}: rename   Esc / {back}: back",
                      pad_hint = "Controller: Up / Down change a letter, Right adds one, Left removes one";
    name_rows_ = static_cast<int>(values.names.size());
    selected_ = std::clamp(selected_, 0, name_rows_);
    const int chars = std::max({static_cast<int>(hint.size()), static_cast<int>(pad_hint.size()), 40});
    const int pad = 10, bar_h = 12, bar_pad = 6, gap = 4;
    const int units_w = 2 * pad + 2 * bar_pad + chars * 6;
    const int units_h = pad + 8 + 12 + (name_rows_ + 1) * bar_h + gap + 11 + 12 + 8 + pad;
    const int s = menu_scale(window_width, window_height, units_w, units_h);
    out.width = units_w * s;
    out.height = units_h * s;
    place(out, window_width, window_height, (pad + 14) * s);
    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height, t.panel);
    g_pad_style = values.pad_style;
    Canvas c{out};
    c.frame(out.width, s, t.frame);
    int y = pad * s;
    c.title((pad + bar_pad) * s, y, s, pad, kTitleText, t);
    y += 8 * s + 6 * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
    y += 6 * s;
    entry_x_ = out.x + pad * s;
    entry_y_ = out.y + y;
    entry_w_ = out.width - 2 * pad * s;
    entry_h_ = bar_h * s;
    const int name_x = (pad + bar_pad + 3 * 6) * s, value_right = out.width - (pad + bar_pad) * s;
    for (int i = 0; i <= name_rows_; ++i) {
        const bool lit = i == selected_;
        if (lit) {
            c.fill(pad * s, y, out.width - 2 * pad * s, bar_h * s, t.bar);
            c.pointer((pad + bar_pad) * s, y + 2 * s, s, t.bar_text);
        }
        const std::uint32_t color = lit ? t.bar_text : t.text;
        if (i == name_rows_) {
            c.shaded(name_x, y + 2 * s, s, "Back", color);
        } else {
            c.shaded(name_x, y + 2 * s, s, "Character " + std::to_string(i + 1), color);
            const std::string shown = lit && editing_ ? values.name_edit + "_" : values.names[static_cast<std::size_t>(i)];
            c.shaded(value_right - static_cast<int>(shown.size()) * 6 * s + s, y + 2 * s, s, shown, lit ? t.bar_text : t.bar_dim);
        }
        y += bar_h * s;
    }
    y += gap * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
    y += 6 * s;
    c.shaded((pad + bar_pad) * s, y, s, hint, t.dim);
    y += 12 * s;
    c.shaded((pad + bar_pad) * s, y, s, pad_hint, t.dim);
}

void Menu::draw_debug(int window_width, int window_height, const Values &values, Picture &out) {
    row_tops_.clear();
    const Theme &t = player_ ? kPlayerTheme : kDevTheme;
    static const std::string kHint = "Enter / {ok}: do   < >: change   Esc / {back}: back";
    debug_rows_ = static_cast<int>(values.debug_rows.size());
    selected_ = std::clamp(selected_, 0, debug_rows_);
    fit_debug();
    const int n = debug_rows_ + 1, shown = std::min(n, kDebugVisible);
    constexpr int kNameChars = 30, kValueChars = 28;
    const int chars = std::max(static_cast<int>(kHint.size()), 3 + kNameChars + kValueChars);
    const int pad = 10, bar_h = 12, bar_pad = 6, gap = 4;
    const int units_w = 2 * pad + 2 * bar_pad + chars * 6;
    // the heading over a shown line: its group's name (the cheats' own), a lone divider over Back, none inside a group
    const auto heading = [&](int i) -> const char * {
        if (i == debug_rows_) return "";
        const std::string &h = values.debug_rows[static_cast<std::size_t>(i)].section;
        return h.empty() ? nullptr : h.c_str();
    };
    int sections_h = 0;
    for (int r = 0; r < shown; ++r)
        if (const char *h = heading(top_ + r)) sections_h += r == 0 ? (*h ? kSectionUnits - kDividerUnits : 0) : (*h ? kSectionUnits : kDividerUnits);
    const int units_h = pad + 8 + 12 + shown * bar_h + sections_h + gap + 11 + 12 + 12 + 8 + pad;
    const int s = menu_scale(window_width, window_height, units_w, units_h);
    out.width = units_w * s;
    out.height = units_h * s;
    place(out, window_width, window_height, (pad + 14) * s);
    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height, t.panel);
    g_pad_style = values.pad_style;
    Canvas c{out};
    c.frame(out.width, s, t.frame);
    const auto fit_text = [](const std::string &line, std::size_t max) { return line.size() <= max ? line : line.substr(0, max - 3) + "..."; };
    int y = pad * s;
    c.title((pad + bar_pad) * s, y, s, pad, "Debug and cheats", t);
    if (n > shown) {
        const std::string where = std::to_string(top_ + 1) + "-" + std::to_string(top_ + shown) + " of " + std::to_string(n);
        c.shaded(out.width - (pad + bar_pad) * s - static_cast<int>(where.size()) * 6 * s + s, y, s, where, t.dim);
    }
    y += 8 * s + 6 * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
    y += 6 * s;
    entry_x_ = out.x + pad * s;
    entry_y_ = out.y + y;
    entry_w_ = out.width - 2 * pad * s;
    entry_h_ = bar_h * s;
    const int name_x = (pad + bar_pad + 3 * 6) * s, value_right = out.width - (pad + bar_pad) * s;
    row_tops_.assign(static_cast<std::size_t>(shown), 0);
    for (int r = 0; r < shown; ++r) {
        const int i = top_ + r;
        if (const char *h = heading(i)) {
            if (r > 0) {
                y += 3 * s;
                c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
                y += 4 * s;
            }
            if (*h) {
                c.shaded((pad + bar_pad) * s, y + s, s, h, t.title);
                y += 10 * s;
            }
        }
        row_tops_[static_cast<std::size_t>(r)] = out.y + y;
        const bool lit = i == selected_;
        if (lit) {
            c.fill(pad * s, y, out.width - 2 * pad * s, bar_h * s, t.bar);
            c.pointer((pad + bar_pad) * s, y + 2 * s, s, t.bar_text);
        }
        const std::uint32_t color = lit ? t.bar_text : t.text;
        if (i == debug_rows_) {
            c.shaded(name_x, y + 2 * s, s, "Back", color);
        } else {
            const Values::DebugRow &row = values.debug_rows[static_cast<std::size_t>(i)];
            c.shaded(name_x, y + 2 * s, s, fit_text(row.name, kNameChars), color);
            if (!row.value.empty()) {
                std::string text = fit_text(row.value, kValueChars - 4);
                if (lit) text = values.debug_number.empty() ? "< " + text + " >" : values.debug_number + "_";
                c.shaded(value_right - static_cast<int>(text.size()) * 6 * s + s, y + 2 * s, s, text, lit ? t.bar_text : t.bar_dim);
            }
        }
        y += bar_h * s;
    }
    y += gap * s;
    c.fill(pad * s, y, out.width - 2 * pad * s, std::max(1, s / 2), t.frame);
    y += 6 * s;
    c.shaded((pad + bar_pad) * s, y, s, fit_text(values.debug_note, static_cast<std::size_t>(chars)), t.title);
    y += 12 * s;
    const std::string help = values.debug_number.empty() ? values.debug_help : "Enter: apply   Backspace: delete   Esc: cancel";
    c.shaded((pad + bar_pad) * s, y, s, fit_text(help, static_cast<std::size_t>(chars)), t.dim);
    y += 12 * s;
    if (values.debug_number.empty()) c.shaded((pad + bar_pad) * s, y, s, kHint, t.dim);
}

void Menu::draw_note(int window_width, int window_height, const std::string &text, Picture &out, bool player) {
    const Theme &t = player ? kPlayerTheme : kDevTheme;
    const int pad = 5;
    const int units_w = 2 * pad + static_cast<int>(text.size()) * 6, units_h = 2 * pad + 8;
    const int s = std::clamp(std::min(window_height / 240, window_width * 9 / 10 / units_w), 1, 6);
    out.width = units_w * s;
    out.height = units_h * s;
    out.x = std::max(0, (window_width - out.width) / 2);
    out.y = std::max(0, window_height / 20);
    out.rgba.assign(static_cast<std::size_t>(out.width) * out.height, t.panel);
    Canvas c{out};
    c.frame(out.width, s, t.frame);
    if (player) c.shaded(pad * s, pad * s, s, text, t.text);
    else c.text(pad * s, pad * s, s, text, t.title);
}

void draw_text(Picture &picture, int x, int y, int scale, const std::string &line, std::uint32_t rgba) {
    Canvas{picture}.text(x, y, scale, line, rgba);
}

}  // namespace quickmenu

namespace quickmenu {

bool draw_hint_bar(int window_width, int window_height, int style, int freecam_mode, Picture &out) {
    static int last_w = 0, last_h = 0, last_style = -1, last_mode = -1;
    if (out.width == window_width && out.height == window_height && last_style == style && last_mode == freecam_mode && last_w == window_width && last_h == window_height)
        return false;
    last_w = window_width;
    last_h = window_height;
    last_style = style;
    last_mode = freecam_mode;
    g_pad_style = style;
    const int s = std::max(1, window_height / 300);
    std::string line = "{ok} Confirm   {back} Cancel / Menu";
    if (freecam_mode == 1) line += "   Freecam: look around";
    int chars = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line.compare(i, 4, "{ok}") == 0) { chars += 2; i += 3; }
        else if (line.compare(i, 6, "{back}") == 0) { chars += 2; i += 5; }
        else ++chars;
    }
    out.width = window_width;
    out.height = window_height;
    out.x = out.y = 0;
    out.rgba.assign(static_cast<std::size_t>(window_width) * window_height, 0);
    Canvas c{out};
    const int bw = (chars * 6 + 8) * s, bh = 14 * s, bx = std::max(0, (window_width - bw) / 2), by = std::max(0, window_height - bh - 4 * s);
    c.fill(bx, by, bw, bh, rgba(0, 0, 0, 150));
    c.text(bx + 4 * s, by + 3 * s, s, line, rgba(244, 242, 236, 255));
    return true;
}

}  // namespace quickmenu

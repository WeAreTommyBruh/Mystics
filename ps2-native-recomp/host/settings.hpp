#pragma once

// A game of its own: a standalone.ini next to the program turns ps2run into one game's program. It starts with no arguments, finds the
// player's disc image by itself, keeps the player's files in a folder of its own and shows the player a settings menu in place of the
// quick menu (host/quickmenu.cpp draws both). Without the file nothing here changes how ps2run starts.
//
// standalone.ini (all lines optional but serial):
//     title = Legaia 2: Duel Saga          the window's title
//     serial = SLUS_204.14                 the BOOT2 program a disc image must name to be taken
//     aspect_flag = 10000                  --aspect-flag (hex): the game's widescreen patches switch on it
//     disc_key = disc_pal                  the settings.ini line with the disc image, when two versions of a game share the folder (disc)
//     memcard = legaia2.ps2                the memory card's file name in saves/
//     render_lines = 224                   the lines the game draws a frame (448 by default); a game that draws 224-line fields
//                                          (shown line-doubled) gets twice the inner resolution for the same screen
//     wide_ui = 1                          in 16:9, draw the game's 2D 3/4 as wide in the middle (PS2_WIDE_UI, runtime/src/gs/gs.cpp)
//     title_extra = ADDR,VALUE,CU,CV,RU    a SETTINGS line under the game's title menu (PS2_TITLE_EXTRA, ps2/video.hpp title_extra)
//     title_extra_text = U:V:W ...         its letters, cut from the menu's texture (PS2_TITLE_EXTRA_TEXT)
//
// The player's settings are in settings.ini in the user folder (userdata/ next to the program when that can be written, else the
// system's folder for program data). --dev on the command line keeps the developer's quick menu, keys and title instead.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace pcsettings {

struct Resolution {
    int width, height;
};
inline constexpr Resolution kResolutions[] = {{640, 480}, {1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
inline constexpr int kResolutionCount = static_cast<int>(sizeof kResolutions / sizeof kResolutions[0]);

enum DisplayMode { kWindowed = 0, kBorderless = 1, kFullscreen = 2, kDisplayModeCount = 3 };

// How the pictures are drawn, chosen when the game starts (the menu's choice is used from the next start). Auto lets the runtime pick
// (Direct3D 12 then Vulkan on Windows, the best API elsewhere); Software draws with the runtime's C++ GS on the CPU, shown through SDL.
enum Renderer { kRendererAuto = 0, kRendererVulkan, kRendererOpenGL, kRendererSoftware, kRendererD3D12, kRendererFast, kRendererCount };  // Fast: PCSX2's renderer (ps2::gs::offered_backend)

struct TextureFilter {
    const char *label;
    int taps;
};
inline constexpr TextureFilter kTextureFilters[] = {
    {"Game default", 0}, {"Bilinear", 1}, {"Anisotropic 2x", 2}, {"Anisotropic 4x", 4}, {"Anisotropic 8x", 8},
};
inline constexpr int kTextureFilterCount = static_cast<int>(sizeof kTextureFilters / sizeof kTextureFilters[0]);

std::string menu_size_text(double size);  // "2.5": a menu size as settings.ini and the menu write it

constexpr int kPadButtons = 8;
constexpr int kLeftTrigger = 100, kRightTrigger = 101;
constexpr std::array<int, 8> default_pad_map() { return {0, 1, 2, 3, 9, 10, kLeftTrigger, kRightTrigger}; }  // A B X Y, the shoulders, the triggers
const char *pad_button_name(int slot);  // "Cross", "L1"

struct Settings {
    bool dev_updates = false;
    std::string disc;        // the disc image last used
    std::string other_disc;  // the other version's (USA and PAL share settings.ini, each with a line of its own: disc, disc_pal)
#ifdef __ANDROID__
    // a phone: the console's own resolution (index 0 is "Native" there, scale_for) and exactly 16:9, the least work for a weak GPU
    int resolution = 0;
    bool widescreen = true;
    bool ultrawide = false;
    bool fill = false;
    int display = kFullscreen;
#else
    int resolution = 1;      // index into kResolutions
    bool widescreen = true;  // 16:9 (the game's widescreen patches on) or 4:3
    bool ultrawide = false;  // with widescreen and not fill: exactly 21:9 instead of 16:9
    bool fill = true;        // with widescreen: the picture takes the window's own shape (the 3D view widens to it), not exactly 16:9
    int display = kWindowed;
#endif
    bool vsync = true;
    bool hints = false;
    bool xbox_icons = false;      // the game's own face-button icons drawn as Xbox A B X Y (PS2_PAD_ICONS, runtime/src/gs/gs.cpp padicons)
    bool xbox_icons_now = false;  // what this run started with (the icons change at the next start)      // a small bar of the pad's confirm / cancel icons over the game (quickmenu::draw_hint_bar)
    int look = 2;            // keymap look (host/keymap.cpp): 2 = Soft; its bit 0 (smooth edges) is the menu's FXAA
    bool fsr = false;        // FSR 1 in place of the Filtering look (look then keeps Crisp, Soft or Sharp, for when FSR is turned off)
    bool ssaa = false;       // supersampling: raise the inner resolution by one step, up to 4x
    bool no_random_encounters = false;
    bool always_escape = false;
    int battle_speed = 1;       // Gameplay > Battle Speed: 1x, 2x or 3x during battles, 1x while the game waits for a command (window.cpp update_skip)
    bool party_switch = false;  // Gameplay > Party switching: a Switch Party button in battle (window.cpp party_button; docs/party-switch-re.md)
    bool skip_arts = false;     // Gameplay > Skip Arts: press L3 / X to skip a fighter's turn or a story scene (window.cpp update_skip)
    bool rainbow_lang = false;  // Gameplay > Rainbow Lang (standalone.ini rainbow_palettes, ps2::set_rainbow)
    int exp_multiplier_tenths = 10;  // 0 to 100: each character's EXP from a battle
    int party_size = 3;              // Gameplay > Party size: 1 to 3 members in a battle (ps2::set_party_size, GAME_PATCHES G13)
    bool hd_textures = false;
    bool hd_textures_now = false;  // the setting at startup (not written)
    bool ambient_occlusion = false;    // Graphics > Ambient occlusion (ps2::video_effects bit 0)
    bool depth_of_field = false;       // Graphics > Depth of field (bit 1)
    bool real_time_lighting = false;  // Graphics > Real-time lighting (bit 2)
    bool taa = false;                  // Graphics > Anti-aliasing: TAA (bit 3, runtime/src/gs/gpu/taa.inc)
    bool third_person = false;         // Gameplay > Camera: Third person instead of the game's (window.cpp third_person)
    bool native_loading = true;        // Gameplay > Native loading: disc reads at this computer's speed (ps2/disc.hpp)
    bool smooth_motion = false;        // Graphics > Smooth motion: in-between pictures on a 120 Hz+ screen (frame_interp.inc)
    bool japanese_voices = false;      // Gameplay > Voices: the Japanese disc's voices (host/undub.cpp, GAME_PATCHES.md G10)
    bool japanese_voices_now = false;  // what this run started with (not written)
    std::string japanese_disc;         // the player's Japanese disc image: the one written here, else one found in disc/ (standalone undub)
    int texture_filter = 0;
    int texture_filter_now = 0;
    int sharp_2d = 1;        // 0 soft, 1 sharp, 2 sharpest, 3 bilinear
    int volume = 10;         // 0 to 10
    double menu_size = 0;    // Display > Menu size: 0 automatic (from the window's height), 1 to 8 (quickmenu::set_menu_size)
    int renderer = kRendererAuto;
    bool anti_blur = true;   // leave out the game's own frame blend (ps2/video.hpp), as PCSX2's Anti-Blur does by default
    int renderer_now = kRendererAuto;  // the one this run started with (not written)
    // Settings > Buttons and keys: the controller button that gives each of the console's Cross, Circle, Square, Triangle, L1, R1, L2,
    // R2 (an SDL game controller button, or kLeftTrigger / kRightTrigger); Select, Start and the d-pad stay where they are
    std::array<int, 8> pad_map = default_pad_map();
    bool renderer_fell_back = false;   // the last start with the saved renderer crashed: this run uses Vulkan (not written)
};

struct Standalone {
    bool on = false;   // a standalone.ini was found and the program was started without a program or --disc of its own
    bool dev = false;  // --dev: the developer's quick menu, keys and title
    std::string title, serial, memcard = "memcard.ps2";
    std::string disc_key = "disc";  // disc_key: the name of the settings.ini line with this version's disc image
    std::string undub_serial;  // undub: the Japanese disc's serial, for Settings > Gameplay > Voices
    unsigned aspect_flag = 0;
    unsigned gameplay_flags = 0;
    // party_limit = LIST,ORDER,FIELD_STATE,WALKING (hex): Party size cuts the battle's party list at every battle (ps2::set_party_limit)
    unsigned party_list = 0, party_order_bytes = 0, field_state = 0, field_walking = 0;
    // party_names: the first character's name in EE RAM, the distance to the next one's, how many characters, letters in a name
    unsigned party_name_address = 0, party_name_stride = 0, party_name_count = 0, party_name_chars = 0;
    // party_order: the party's five character bytes in EE RAM (three in the party, two in the reserve; Settings > Gameplay > Lang)
    unsigned party_order_address = 0;
    // order_help: where the host keeps the ORDER menu's help line and the halfword that switches the game over to it (G9)
    unsigned order_help_address = 0, order_help_flag = 0;
    // pal_fields = 60: the PAL game runs at 59.94 pictures a second but for its film (ps2::Options::pal_at_60)
    bool pal_at_60 = false;
    // keep_words = ADDRESS:VALUE ... (hex): words of EE RAM written at every vertical blank (the numbers in the game's data that go with pal_fields)
    std::vector<std::pair<unsigned, unsigned>> keep_words;
    std::vector<std::uint64_t> rainbow_palettes;  // rainbow_palettes: hashes of the palettes Rainbow Lang tints (ps2/video.hpp)
    unsigned scene_party_from = 0, scene_party_to = 0;  // the battle party list and the copy the battle scenes read (GAME_PATCHES.md G9)
    int render_lines = 448;
    bool wide_ui = false;
    std::string title_extra, title_extra_text;
    std::string config_row, config_row_look, config_row_text;  // the options page's Settings row (ps2/video.hpp config_row)
    std::string menu_sound;   // the game's own sound effects for the settings menu (ps2/video.hpp play_menu_sound)
    std::string menu_assets;  // where the settings menu's art is on the player's disc (host/gamemenu.cpp)
    std::string source_tag, source_commit;
    std::string base_dir;      // the program's folder
    std::string user_dir;      // settings.ini, keys.ini, saves/, logs/
    std::string settings_path;
};

Standalone &standalone();
Settings &current();
// the player sees the settings menu and none of the developer's keys
inline bool player_mode() { return standalone().on && !standalone().dev; }

// Called first thing in main: when this is a standalone program, argv is replaced by the arguments that start the game (the disc, the
// window, the card, the user folder), followed by whatever the player passed. False when the game cannot start (the player was told why).
bool prepare(int &argc, char **&argv);

bool save();  // settings.ini, written whole through a temporary file
// The renderer drew pictures for a while: a crash at the next start is not blamed on it (settings.cpp check_renderer_start).
void renderer_started();
const char *display_mode_name(int mode);
const char *renderer_word(int renderer);   // the word in settings.ini
const char *renderer_label(int renderer);  // the name in the menu
std::vector<int> offered_renderers();      // Direct3D 12 on Windows only
std::string resolution_name(int index);
std::string exp_multiplier_text(int tenths);
// The inner resolution (a whole multiple of the PS2's, 1 to 4: KNOWN_ISSUES B1) for a resolution: the smallest that draws at least 9/10
// of its lines, counted in the lines the game really draws (render_lines). Legaia 2 draws 224: 480 lines -> 2, 720 -> 3, 1080 and up -> 4.
int scale_for(int index);
// whether the renderer of this run has FSR (known once the settings are used at the start)
bool fsr_possible();
// the inner resolution the settings ask for: scale_for(resolution), or the most there is with supersampling on
int inner_scale(const Settings &s);
// the look the picture is drawn with: FSR (looks 6 and 7) when it is on, else the Filtering look; smooth edges (FXAA) either way
int effective_look(const Settings &s);
// The resolutions the menu offers: those that fit the desktop the window is on (all when it cannot be asked), the setting's own always
std::vector<int> offered_resolutions();

}  // namespace pcsettings

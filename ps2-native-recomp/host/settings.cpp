#include "settings.hpp"
#include "mods.hpp"

#include "../runtime/src/gs/backend.hpp"
#include "keymap.hpp"
#include "ps2/memory.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#include <SDL.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string_view>

namespace fs = std::filesystem;

namespace pcsettings {

// "2.5", "3", "3.25": a menu size for settings.ini and the menu's entry (quarter steps)
std::string menu_size_text(double size) {
    char b[16];
    std::snprintf(b, sizeof b, "%.2f", size);
    std::string t = b;
    while (t.back() == '0') t.pop_back();
    if (t.back() == '.') t.pop_back();
    return t;
}

namespace {

Standalone g_standalone;
#ifndef PS2_STANDALONE_INI
#define PS2_STANDALONE_INI "standalone.ini"  // CMakeLists.txt names another one for Legaia 2's PAL program
#endif
Settings g_settings;
std::vector<std::string> g_args;
std::vector<char *> g_argv;

std::string trim(const std::string &text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// name = value lines; '#' and ';' start a comment line
std::vector<std::pair<std::string, std::string>> read_ini(const fs::path &path) {
    std::vector<std::pair<std::string, std::string>> lines;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        lines.emplace_back(trim(line.substr(0, equals)), trim(line.substr(equals + 1)));
    }
    return lines;
}

bool writable_dir(const fs::path &dir) {
    std::error_code error;
    fs::create_directories(dir, error);
    if (!fs::is_directory(dir, error)) return false;
    const fs::path probe = dir / ".write-test";
    {
        std::ofstream out(probe);
        if (!out) return false;
    }
    fs::remove(probe, error);
    return true;
}

// The file SYSTEM.CNF of an ISO 9660 image (a DVD image, 2048-byte sectors), or nothing when it is not one. Reads the root directory
// from the primary volume descriptor at sector 16.
std::string system_cnf(const fs::path &image) {
    std::ifstream in(image, std::ios::binary);
    if (!in) return {};
    const auto read = [&](std::uint64_t offset, std::size_t size) {
        std::string data(size, '\0');
        in.seekg(static_cast<std::streamoff>(offset));
        in.read(data.data(), static_cast<std::streamsize>(size));
        if (in.gcount() != static_cast<std::streamsize>(size)) data.clear();
        in.clear();
        return data;
    };
    const auto u32 = [](const std::string &d, std::size_t at) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(d[at])) | static_cast<std::uint32_t>(static_cast<unsigned char>(d[at + 1])) << 8 |
               static_cast<std::uint32_t>(static_cast<unsigned char>(d[at + 2])) << 16 | static_cast<std::uint32_t>(static_cast<unsigned char>(d[at + 3])) << 24;
    };
    const std::string pvd = read(16 * 2048, 2048);
    if (pvd.size() != 2048 || pvd[0] != 1 || pvd.compare(1, 5, "CD001") != 0) return {};
    const std::uint32_t root = u32(pvd, 156 + 2), root_size = std::min<std::uint32_t>(u32(pvd, 156 + 10), 64 * 2048);
    const std::string dir = read(static_cast<std::uint64_t>(root) * 2048, root_size);
    for (std::size_t at = 0; at + 33 < dir.size();) {
        const std::size_t length = static_cast<unsigned char>(dir[at]);
        if (length == 0) {  // the rest of this sector is empty: the next record starts in the next sector
            at = (at / 2048 + 1) * 2048;
            continue;
        }
        const std::size_t name_length = static_cast<unsigned char>(dir[at + 32]);
        if (at + 33 + name_length > dir.size()) break;
        std::string name = dir.substr(at + 33, name_length);
        name = name.substr(0, name.find(';'));
        if (name == "SYSTEM.CNF") return read(static_cast<std::uint64_t>(u32(dir, at + 2)) * 2048, std::min<std::uint32_t>(u32(dir, at + 10), 4096));
        at += length;
    }
    return {};
}

bool has_serial(const fs::path &image, const std::string &serial) {
    std::error_code error;
    if (serial.empty() || !fs::is_regular_file(image, error)) return false;
    const std::string cnf = system_cnf(image);
    return !cnf.empty() && cnf.find("BOOT2") != std::string::npos && cnf.find(serial) != std::string::npos;
}

bool is_the_game(const fs::path &image) { return has_serial(image, g_standalone.serial); }

// the Japanese disc for Settings > Gameplay > Voices (standalone.ini undub): the one the settings name, else one in disc/ or the program's folder
std::string find_other_disc(const std::string &serial, const std::string &remembered) {
    if (serial.empty()) return {};
    if (!remembered.empty() && has_serial(ps2::os::path(remembered), serial)) return remembered;
    std::error_code error;
    for (const fs::path dir : {ps2::os::path(g_standalone.base_dir) / "disc", ps2::os::path(g_standalone.base_dir)}) {
        if (!fs::is_directory(dir, error)) continue;
        for (const fs::directory_entry &entry : fs::directory_iterator(dir, error)) {
            std::string ending = ps2::os::utf8(entry.path().extension());
            std::transform(ending.begin(), ending.end(), ending.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ending == ".iso" && has_serial(entry.path(), serial)) return ps2::os::utf8(entry.path());
        }
    }
    return {};
}

// The disc image: the one the settings remember, else one in the program's folder or its disc/ folder
std::string find_disc() {
    if (!g_settings.disc.empty() && is_the_game(ps2::os::path(g_settings.disc))) return g_settings.disc;
    std::error_code error;
    for (const fs::path dir : {ps2::os::path(g_standalone.base_dir) / "disc", ps2::os::path(g_standalone.base_dir)}) {
        if (!fs::is_directory(dir, error)) continue;
        for (const fs::directory_entry &entry : fs::directory_iterator(dir, error)) {
            std::string ending = ps2::os::utf8(entry.path().extension());
            std::transform(ending.begin(), ending.end(), ending.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ending == ".iso" && is_the_game(entry.path())) return ps2::os::utf8(entry.path());
        }
    }
    return {};
}

void load_settings() {
    for (const auto &[name, value] : read_ini(ps2::os::path(g_standalone.settings_path))) {
        const int number = std::atoi(value.c_str());
        if (name == g_standalone.disc_key) g_settings.disc = value;
        else if (name == "disc" || name == "disc_pal") g_settings.other_disc = value;
        else if (name == "resolution") {
            for (int i = 0; i < kResolutionCount; ++i)
                if (value == std::to_string(kResolutions[i].width) + "x" + std::to_string(kResolutions[i].height)) g_settings.resolution = i;
        }
        else if (name == "aspect") {
            g_settings.widescreen = value != "4:3";
            g_settings.fill = value == "fill";
            g_settings.ultrawide = value == "21:9";
        }
        else if (name == "display") {
            for (int i = 0; i < kDisplayModeCount; ++i)
                if (value == display_mode_name(i)) g_settings.display = i;
        }
        else if (name == "vsync") g_settings.vsync = value != "off";
        else if (name == "button_hints") g_settings.hints = value == "on";
        else if (name == "button_icons") g_settings.xbox_icons = value == "xbox";
        else if (name == "menu_size") g_settings.menu_size = value == "auto" ? 0.0 : std::clamp(std::atof(value.c_str()), 0.0, 8.0);
        else if (name == "filter") {
            for (int i = 0; i < keymap::kLookCount; ++i)
                if (value == keymap::look_word(i)) g_settings.look = i;
            // an FSR look in "filter" (written before FSR had a line of its own): FSR on, over Sharp
            if (g_settings.look >= 6) g_settings.fsr = true, g_settings.look = 4 | (g_settings.look & 1);
        }
        else if (name == "update_channel") g_settings.dev_updates = value == "dev";
        else if (name == "fsr") g_settings.fsr = value == "on";
        else if (name == "ssaa") g_settings.ssaa = value == "on";
        else if (name == "random_encounters") g_settings.no_random_encounters = value == "off";
        else if (name == "always_escape") g_settings.always_escape = value == "on";
        else if (name == "battle_speed") g_settings.battle_speed = std::clamp(std::atoi(value.c_str()), 1, 3);
        else if (name == "party_switch") g_settings.party_switch = value == "on";
        else if (name == "skip_arts") g_settings.skip_arts = value == "on";
        else if (name == "rainbow_lang") g_settings.rainbow_lang = value == "on";
        else if (name == "party_size") g_settings.party_size = std::clamp(std::atoi(value.c_str()), 1, 3);
        else if (name == "exp_multiplier") {
            const auto dot = value.find('.');
            const auto whole = std::string_view(value).substr(0, dot);
            unsigned multiplier = 0;
            const auto parsed = std::from_chars(whole.data(), whole.data() + whole.size(), multiplier);
            if (parsed.ec == std::errc{} && parsed.ptr == whole.data() + whole.size()) {
                g_settings.exp_multiplier_tenths = static_cast<int>(std::min(multiplier, 10u)) * 10;
                if (!multiplier && dot != std::string::npos && dot + 1 < value.size()) {
                    const char fraction = value[dot + 1];
                    if (fraction >= '0' && fraction <= '9') g_settings.exp_multiplier_tenths = fraction - '0';
                }
            }
        }
        else if (name == "hd_textures") g_settings.hd_textures = value == "on";
        else if (name == "smooth_motion") g_settings.smooth_motion = value == "on";
        else if (name == "taa") g_settings.taa = value == "on";
        else if (name == "camera") g_settings.third_person = value == "third_person";
        else if (name == "native_loading") g_settings.native_loading = value != "off";
        else if (name == "ambient_occlusion") g_settings.ambient_occlusion = value == "on";
        else if (name == "depth_of_field") g_settings.depth_of_field = value == "on";
        else if (name == "real_time_lighting") g_settings.real_time_lighting = value == "on";
        else if (name == "voices") g_settings.japanese_voices = value == "japanese";
        else if (name == "japanese_disc") g_settings.japanese_disc = value;
        else if (name == "texture_filter") g_settings.texture_filter = std::clamp(number, 0, kTextureFilterCount - 1);
        else if (name == "text") g_settings.sharp_2d = std::clamp(number, 0, 3);
        else if (name == "volume") g_settings.volume = std::clamp(number, 0, 10);
        else if (name == "anti_blur") g_settings.anti_blur = value != "off";
        else if (name == "pad_buttons") {  // eight numbers: the controller button for Cross, Circle, Square, Triangle, L1, R1, L2, R2
            std::array<int, 8> map{};
            std::istringstream in(value);
            int n = 0;
            for (std::string word; n < 8 && std::getline(in, word, ',');) map[static_cast<std::size_t>(n++)] = std::atoi(word.c_str());
            bool ok = n == 8;
            for (int i = 0; i < 8 && ok; ++i)
                for (int j = 0; j < i; ++j) ok = ok && map[static_cast<std::size_t>(i)] != map[static_cast<std::size_t>(j)];
            if (ok) g_settings.pad_map = map;
        }
        else if (name == "renderer") {
            for (int i = 0; i < kRendererCount; ++i)
                if (value == renderer_word(i)) g_settings.renderer = i;
        }
    }
}

bool fail(const std::string &message) {
    std::fprintf(stderr, "[standalone] %s\n", message.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, g_standalone.title.c_str(), message.c_str(), nullptr);
    return false;
}

}  // namespace

std::string exp_multiplier_text(int tenths) {
    std::string text = std::to_string(tenths / 10);
    if (tenths % 10) text += "." + std::to_string(tenths % 10);
    return text;
}

Standalone &standalone() { return g_standalone; }
const char *pad_button_name(int slot) {
    static const char *const kNames[8] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2"};
    return slot >= 0 && slot < 8 ? kNames[slot] : "";
}
Settings &current() { return g_settings; }

const char *display_mode_name(int mode) {
    static const char *const kNames[kDisplayModeCount] = {"windowed", "borderless", "fullscreen"};
    return kNames[std::clamp(mode, 0, kDisplayModeCount - 1)];
}

const char *renderer_word(int renderer) {
    static const char *const kWords[kRendererCount] = {"auto", "vulkan", "opengl", "software", "d3d12", "fast"};
    return kWords[std::clamp(renderer, 0, kRendererCount - 1)];
}

const char *renderer_label(int renderer) {
    static const char *const kLabels[kRendererCount] = {"Auto", "Vulkan", "OpenGL", "Software", "Direct3D 12", "Fast"};
    return kLabels[std::clamp(renderer, 0, kRendererCount - 1)];
}

std::vector<int> offered_renderers() {
    std::vector<int> offered{kRendererAuto, kRendererVulkan, kRendererOpenGL, kRendererSoftware};
#ifdef _WIN32
    offered.insert(offered.begin() + 1, kRendererD3D12);
#endif
    if (ps2::gs::offered_backend()) offered.push_back(kRendererFast);
    return offered;
}

std::string resolution_name(int index) {
#ifdef __ANDROID__
    if (index <= 0) return "Native (fastest)";
#endif
    const Resolution &r = kResolutions[std::clamp(index, 0, kResolutionCount - 1)];
    return std::to_string(r.width) + " x " + std::to_string(r.height);
}

int scale_for(int index) {
#ifdef __ANDROID__
    if (index <= 0) return 1;  // a phone's lowest step is the console's own resolution, not 640 x 480's 2x
#endif
    const int height = kResolutions[std::clamp(index, 0, kResolutionCount - 1)].height, lines = g_standalone.render_lines;
    int scale = std::max(1, height / lines);
    if (scale * lines * 10 < height * 9) ++scale;
    return std::min(scale, 4);
}

int effective_look(const Settings &s) { return s.fsr ? 6 | (s.look & 1) : s.look; }

bool fsr_possible() {
#ifdef _WIN32
    // the Fast renderer has it with Vulkan only, and draws with Direct3D here unless told otherwise
    return ps2::os::env("PS2_GS") != "pcsx2" || ps2::os::env("PS2_GS_API") == "vulkan";
#else
    return true;
#endif
}

int inner_scale(const Settings &s) {
    if (s.fsr && fsr_possible()) {
        const Resolution &r = kResolutions[s.resolution];
        // Leave room for FSR to enlarge the 640-pixel scanout in a 4:3 viewport as well.
        const int width = std::min(r.width, r.height * 4 / 3);
        return std::clamp(std::min((width - 1) / 640, (r.height - 1) / g_standalone.render_lines), 1, 4);
    }
    return std::min(scale_for(s.resolution) + (s.ssaa ? 1 : 0), 4);
}

std::vector<int> offered_resolutions() {
    std::vector<int> offered;
    SDL_DisplayMode desktop{};
    const bool known = SDL_WasInit(SDL_INIT_VIDEO) && SDL_GetDesktopDisplayMode(0, &desktop) == 0 && desktop.w > 0;
    for (int i = 0; i < kResolutionCount; ++i)
        if (!known || (kResolutions[i].width <= desktop.w && kResolutions[i].height <= desktop.h) || i == g_settings.resolution) offered.push_back(i);
    return offered;
}

bool save() {
    if (g_standalone.settings_path.empty()) return false;
    const Settings &s = g_settings;
    std::ostringstream text;
    text << "# " << g_standalone.title << " settings, written by the game's settings menu (F1, or Select + Start on a controller)\n"
         << g_standalone.disc_key << " = " << s.disc << "\n"
         << "resolution = " << kResolutions[s.resolution].width << "x" << kResolutions[s.resolution].height << "\n"
         << "aspect = " << (!s.widescreen ? "4:3" : s.fill ? "fill" : s.ultrawide ? "21:9" : "16:9") << "\n"
         << "display = " << display_mode_name(s.display) << "\n"
         << "vsync = " << (s.vsync ? "on" : "off") << "\n"
         << "button_hints = " << (s.hints ? "on" : "off") << "\n"
         << "button_icons = " << (s.xbox_icons ? "xbox" : "playstation") << "\n"
         << "menu_size = " << (s.menu_size > 0 ? menu_size_text(s.menu_size) : std::string("auto")) << "\n"
         << "filter = " << keymap::look_word(s.look) << "\n"
         << "update_channel = " << (s.dev_updates ? "dev" : "stable") << "\n"
         << "fsr = " << (s.fsr ? "on" : "off") << "\n"
         << "ssaa = " << (s.ssaa ? "on" : "off") << "\n"
         << "random_encounters = " << (s.no_random_encounters ? "off" : "on") << "\n"
         << "always_escape = " << (s.always_escape ? "on" : "off") << "\n"
         << "battle_speed = " << s.battle_speed << "\n"
         << "party_switch = " << (s.party_switch ? "on" : "off") << "\n"
         << "skip_arts = " << (s.skip_arts ? "on" : "off") << "\n"
         << "rainbow_lang = " << (s.rainbow_lang ? "on" : "off") << "\n"
         << "exp_multiplier = " << exp_multiplier_text(s.exp_multiplier_tenths) << "\n"
         << "party_size = " << s.party_size << "\n"
         << "hd_textures = " << (s.hd_textures ? "on" : "off") << "\n"
         << "smooth_motion = " << (s.smooth_motion ? "on" : "off") << "\n"
         << "taa = " << (s.taa ? "on" : "off") << "\n"
         << "camera = " << (s.third_person ? "third_person" : "game") << "\n"
         << "native_loading = " << (s.native_loading ? "on" : "off") << "\n"
         << "ambient_occlusion = " << (s.ambient_occlusion ? "on" : "off") << "\n"
         << "depth_of_field = " << (s.depth_of_field ? "on" : "off") << "\n"
         << "real_time_lighting = " << (s.real_time_lighting ? "on" : "off") << "\n"
         << "voices = " << (s.japanese_voices ? "japanese" : "english") << "\n"
         << "japanese_disc = " << s.japanese_disc << "\n"
         << "texture_filter = " << s.texture_filter << "\n"
         << "text = " << s.sharp_2d << "\n"
         << "volume = " << s.volume << "\n"
         << "renderer = " << renderer_word(s.renderer) << "\n"
         << "anti_blur = " << (s.anti_blur ? "on" : "off") << "\n";
    if (!s.other_disc.empty()) text << (g_standalone.disc_key == "disc" ? "disc_pal" : "disc") << " = " << s.other_disc << "\n";
    text << "pad_buttons = ";
    for (int i = 0; i < 8; ++i) text << (i ? "," : "") << s.pad_map[static_cast<std::size_t>(i)];
    text << "\n";
    const fs::path path = ps2::os::path(g_standalone.settings_path), temporary = path.string() + ".new";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!(out << text.str()) || !out.flush()) return false;
    }
    std::error_code error;
    fs::rename(temporary, path, error);
    if (error) std::fprintf(stderr, "[settings] cannot write %s: %s\n", g_standalone.settings_path.c_str(), error.message().c_str());
    return !error;
}

// A renderer other than Vulkan or Software can end the program before the player can reach the menu to change it back (wgpu's
// OpenGL backend aborts in EGL on some Linux desktops, BadAccess, a few frames in). userdata/renderer-check.txt names the renderer
// while a start with it is not yet known to work; renderer_started (2 s of pictures, or a normal end in window.cpp) removes it. Found at the next
// start with the same renderer, it means that start ended in a crash: the setting goes back to Vulkan.
namespace {
fs::path g_renderer_check;

void remove_renderer_check() {
    if (g_renderer_check.empty()) return;
    std::error_code error;
    fs::remove(g_renderer_check, error);
    g_renderer_check.clear();
}

void check_renderer_start(const fs::path &user) {
    const fs::path check = user / "renderer-check.txt";
    std::error_code error;
    if (fs::is_regular_file(check, error)) {
        std::string word;
        std::ifstream(check) >> word;
        fs::remove(check, error);
        if (word == renderer_word(g_settings.renderer) && g_settings.renderer != kRendererVulkan) {
            std::fprintf(stderr, "[settings] the last start with the %s renderer ended in a crash: using Vulkan instead "
                         "(Settings > Graphics > Renderer)\n", renderer_label(g_settings.renderer));
            g_settings.renderer = kRendererVulkan;
            save();
            g_settings.renderer_fell_back = true;
        }
    }
    const int r = g_settings.renderer;
    if (r == kRendererVulkan || r == kRendererSoftware) return;
    if (!(std::ofstream(check, std::ios::trunc) << renderer_word(r) << "\n")) return;
    g_renderer_check = check;
}
}  // namespace

void renderer_started() {  // from the game's thread (pictures) or the window's (the end): once
    static std::once_flag once;
    std::call_once(once, remove_renderer_check);
}

bool prepare(int &argc, char **&argv) {
    std::string base;
#ifdef __ANDROID__
    // No program folder on Android: the app's external files folder (Android/data/<package>/files) stands in for it, reachable
    // over USB for the disc image in disc/. standalone.ini comes from the APK's assets on the first start.
    if (const char *path = SDL_AndroidGetExternalStoragePath()) base = path;
    if (base.empty()) return fail("The app's storage folder cannot be opened.");
    // no C++ compiler on a phone: code the build did not translate runs in the interpreter instead of being compiled live
    // env.txt in the app's folder: NAME=VALUE lines for the runtime's switches (no shell to set them on a phone; adb push puts it there)
    for (const auto &[name, value] : read_ini(ps2::os::path(base) / "env.txt")) ps2::os::set_env(name.c_str(), value);
    if (ps2::os::env("PS2_VU_LIVE").empty()) ps2::os::set_env("PS2_VU_LIVE", "0");
    if (ps2::os::env("PS2_EE_LIVE").empty()) ps2::os::set_env("PS2_EE_LIVE", "0");
    {
        std::error_code made;
        fs::create_directories(ps2::os::path(base) / "disc", made);
        const fs::path ini = ps2::os::path(base) / "standalone.ini";
        if (!fs::is_regular_file(ini, made))
            if (SDL_RWops *asset = SDL_RWFromFile("standalone.ini", "rb")) {
                std::string text(static_cast<std::size_t>(std::max<Sint64>(SDL_RWsize(asset), 0)), '\0');
                text.resize(SDL_RWread(asset, text.data(), 1, text.size()));
                SDL_RWclose(asset);
                std::ofstream(ini, std::ios::binary) << text;
            }
    }
#else
    if (char *path = SDL_GetBasePath()) {
        base = path;
        SDL_free(path);
    }
#endif
    if (base.empty()) return true;
    const fs::path base_dir = ps2::os::path(base);
    std::error_code error;
    if (!fs::is_regular_file(base_dir / PS2_STANDALONE_INI, error)) return true;
    // a developer's start (an ELF of its own, a --disc) is left alone
    std::vector<std::string> passed;
    std::string dropped;
    bool mods_enabled = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--disc") return true;
        if (a == "--no-mods") mods_enabled = false;
        else if (a == "--dev") g_standalone.dev = true;
        else if (i == 1 && !a.empty() && a[0] != '-') {
            std::string ending = ps2::os::utf8(ps2::os::path(a).extension());
            std::transform(ending.begin(), ending.end(), ending.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ending != ".iso") return true;
            dropped = a;  // a disc image dropped on the program
        }
        else passed.push_back(a);
    }
    for (const auto &[name, value] : read_ini(base_dir / PS2_STANDALONE_INI)) {
        if (name == "title") g_standalone.title = value;
        else if (name == "serial") g_standalone.serial = value;
        else if (name == "disc_key" && value == "disc_pal") g_standalone.disc_key = value;
        else if (name == "source_tag") g_standalone.source_tag = value;
        else if (name == "source_commit") g_standalone.source_commit = value;
        else if (name == "aspect_flag") g_standalone.aspect_flag = static_cast<unsigned>(std::strtoul(value.c_str(), nullptr, 16));
        else if (name == "gameplay_flags") g_standalone.gameplay_flags = static_cast<unsigned>(std::strtoul(value.c_str(), nullptr, 16));
        else if (name == "party_limit") {
            unsigned v[4] = {};
            std::size_t at = 0;
            for (int i = 0; i < 4 && at <= value.size(); ++i) {
                const std::size_t comma = value.find(',', at);
                v[i] = static_cast<unsigned>(std::strtoul(value.substr(at, comma == std::string::npos ? std::string::npos : comma - at).c_str(), nullptr, 16));
                if (comma == std::string::npos) break;
                at = comma + 1;
            }
            g_standalone.party_list = v[0], g_standalone.party_order_bytes = v[1], g_standalone.field_state = v[2], g_standalone.field_walking = v[3];
        }
        else if (name == "party_names") {
            unsigned v[4] = {};
            std::istringstream fields(value);
            std::string field;
            for (unsigned &x : v)
                if (std::getline(fields, field, ',')) x = static_cast<unsigned>(std::strtoul(field.c_str(), nullptr, 16));
            g_standalone.party_name_address = v[0];
            g_standalone.party_name_stride = v[1];
            g_standalone.party_name_count = std::min(v[2], 16u);
            g_standalone.party_name_chars = std::min(v[3], 31u);
        }
        else if (name == "rainbow_palettes") {
            g_standalone.rainbow_palettes.clear();
            const char *p = value.c_str();
            while (*p) {
                char *end = nullptr;
                const unsigned long long h = std::strtoull(p, &end, 16);
                if (end == p) break;
                g_standalone.rainbow_palettes.push_back(h);
                p = end;
                while (*p == ',' || *p == ' ') ++p;
            }
        }
        else if (name == "party_order") g_standalone.party_order_address = static_cast<unsigned>(std::strtoul(value.c_str(), nullptr, 16));
        else if (name == "pal_fields") g_standalone.pal_at_60 = value == "60";
        else if (name == "keep_words") {
            std::istringstream words(value);
            for (std::string word; words >> word;) {
                const std::size_t colon = word.find(':');
                if (colon == std::string::npos) continue;
                g_standalone.keep_words.emplace_back(static_cast<unsigned>(std::strtoul(word.c_str(), nullptr, 16)),
                                                     static_cast<unsigned>(std::strtoul(word.c_str() + colon + 1, nullptr, 16)));
            }
        }
        else if (name == "order_help") {
            char *rest = nullptr;
            g_standalone.order_help_address = static_cast<unsigned>(std::strtoul(value.c_str(), &rest, 16));
            if (rest && *rest == ',') g_standalone.order_help_flag = static_cast<unsigned>(std::strtoul(rest + 1, nullptr, 16));
        }
        else if (name == "scene_party") {
            char *rest = nullptr;
            g_standalone.scene_party_from = static_cast<unsigned>(std::strtoul(value.c_str(), &rest, 16));
            if (rest && *rest == ',') g_standalone.scene_party_to = static_cast<unsigned>(std::strtoul(rest + 1, nullptr, 16));
        }
        else if (name == "memcard") g_standalone.memcard = value;
        else if (name == "undub") g_standalone.undub_serial = value;
        else if (name == "wide_ui") g_standalone.wide_ui = value == "1";
        else if (name == "title_extra") g_standalone.title_extra = value;
        else if (name == "title_extra_text") g_standalone.title_extra_text = value;
        else if (name == "config_row") g_standalone.config_row = value;
        else if (name == "config_row_look") g_standalone.config_row_look = value;
        else if (name == "config_row_text") g_standalone.config_row_text = value;
        else if (name == "menu_sound") g_standalone.menu_sound = value;
        else if (name == "menu_assets") g_standalone.menu_assets = value;
        else if (name == "render_lines") g_standalone.render_lines = std::clamp(std::atoi(value.c_str()), 112, 1024);
    }
    if (g_standalone.title.empty()) g_standalone.title = "PS2 game";
    if (g_standalone.serial.empty()) return fail(PS2_STANDALONE_INI " names no serial: the program does not know which game it is.");
    g_standalone.on = true;
    g_standalone.base_dir = ps2::os::utf8(base_dir.lexically_normal());
    fs::path user = base_dir / "userdata";
    if (!writable_dir(user)) {
        char *pref = SDL_GetPrefPath(nullptr, g_standalone.title.c_str());
        if (!pref) return fail("No folder can be written for the settings and saves.");
        user = ps2::os::path(pref);
        SDL_free(pref);
    }
    fs::create_directories(user / "saves", error);
    g_standalone.user_dir = ps2::os::utf8(user.lexically_normal());
    g_standalone.settings_path = ps2::os::utf8(user / "settings.ini");
    load_settings();

    if (!dropped.empty()) {
        if (!is_the_game(ps2::os::path(dropped))) return fail("This disc image is not " + g_standalone.title + " (" + g_standalone.serial + "):\n" + dropped);
        g_settings.disc = ps2::os::utf8(fs::absolute(ps2::os::path(dropped), error));
    } else {
        g_settings.disc = find_disc();
    }
    if (g_settings.disc.empty())
        return fail(g_standalone.title + " needs a disc image of your own copy of the game (" + g_standalone.serial + ", .iso).\n\n"
                    "Put it in this folder:\n" + ps2::os::utf8(base_dir / "disc") + "\n\nor drop the .iso file onto the program.");
    save();
    std::fprintf(stderr, "[standalone] %s from %s; settings and saves in %s%s\n", g_standalone.title.c_str(), g_settings.disc.c_str(),
                 g_standalone.user_dir.c_str(), g_standalone.dev ? " (--dev: developer menu and keys)" : "");

    // what the window and the graphics read when they start
    const Settings &s = g_settings;
    ps2::os::set_env("PS2_WINDOW_TITLE", g_standalone.title);
    if (ps2::os::env("PS2_SHARP_2D").empty()) ps2::os::set_env("PS2_SHARP_2D", std::to_string(s.sharp_2d));
    if (ps2::os::env("PS2_LOOK").empty()) ps2::os::set_env("PS2_LOOK", keymap::look_word(effective_look(s)));
    if (s.vsync && ps2::os::env("PS2_PRESENT_MODE").empty()) ps2::os::set_env("PS2_PRESENT_MODE", "fifo");
    if (!g_standalone.dev && ps2::os::env("PS2_RECORD").empty()) ps2::os::set_env("PS2_RECORD", "0");  // no pad recordings for players
    if (g_standalone.wide_ui && ps2::os::env("PS2_WIDE_UI").empty()) ps2::os::set_env("PS2_WIDE_UI", "1");
    // the title menu's SETTINGS line, only where the player's settings menu is (not with --dev)
    if (!g_standalone.title_extra.empty() && !g_standalone.dev && ps2::os::env("PS2_TITLE_EXTRA").empty()) ps2::os::set_env("PS2_TITLE_EXTRA", g_standalone.title_extra);
    if (!g_standalone.title_extra_text.empty() && !g_standalone.dev && ps2::os::env("PS2_TITLE_EXTRA_TEXT").empty())
        ps2::os::set_env("PS2_TITLE_EXTRA_TEXT", g_standalone.title_extra_text);
    // the options page's Settings row (ps2/video.hpp config_row) and the game's own menu sounds, also only for the player's settings menu
    if (!g_standalone.dev && !g_standalone.config_row.empty()) {
        const std::pair<const char *, const std::string *> rows[] = {{"PS2_CONFIG_ROW", &g_standalone.config_row},
                                                                     {"PS2_CONFIG_ROW_LOOK", &g_standalone.config_row_look},
                                                                     {"PS2_CONFIG_ROW_TEXT", &g_standalone.config_row_text}};
        for (const auto &[env, value] : rows)
            if (!value->empty() && ps2::os::env(env).empty()) ps2::os::set_env(env, *value);
    }
    if (!g_standalone.menu_sound.empty() && ps2::os::env("PS2_MENU_SOUND").empty()) ps2::os::set_env("PS2_MENU_SOUND", g_standalone.menu_sound);
    g_settings.xbox_icons_now = s.xbox_icons;
    if (s.xbox_icons && ps2::os::env("PS2_PAD_ICONS").empty()) ps2::os::set_env("PS2_PAD_ICONS", "xbox");
    if (ps2::os::env("PS2_ANTI_BLUR").empty()) ps2::os::set_env("PS2_ANTI_BLUR", s.anti_blur ? "1" : "0");
    // mods (host/mods.hpp, docs/MODDING.md): read before the gameplay values go to the game, as a mod's [settings] set them for this run
    // (the player's own settings stay as they are in settings.ini)
    if (mods_enabled && ps2::os::env("PS2_DISABLE_MODS") != "1") mods::load(user / "mods");
    else std::fprintf(stderr, "[mods] off for this start (%s)\n", mods_enabled ? "PS2_DISABLE_MODS" : "--no-mods");
    bool no_encounters = s.no_random_encounters, escape = s.always_escape;
    int exp_tenths = s.exp_multiplier_tenths, party_size = s.party_size;
    {
        std::string v;
        const auto on = [](const std::string &x) { return x == "on" || x == "true" || x == "1"; };
        if (mods::setting("random_encounters", v)) no_encounters = !on(v);
        if (mods::setting("always_escape", v)) escape = on(v);
        if (mods::setting("exp_multiplier", v)) exp_tenths = std::clamp(static_cast<int>(std::lround(std::strtod(v.c_str(), nullptr) * 10)), 0, 100);
        if (mods::setting("party_size", v)) party_size = std::clamp(std::atoi(v.c_str()), 1, 3);
        if (no_encounters != s.no_random_encounters || escape != s.always_escape || exp_tenths != s.exp_multiplier_tenths || party_size != s.party_size)
            std::fprintf(stderr, "[mods] gameplay for this run: random encounters %s, always escape %s, EXP x%.1f, party size %d\n", no_encounters ? "off" : "on",
                         escape ? "on" : "off", exp_tenths / 10.0, party_size);
    }
    ps2::set_gameplay_assists(g_standalone.gameplay_flags, no_encounters, escape, exp_tenths);
    ps2::set_party_limit(g_standalone.party_list, g_standalone.party_order_bytes, g_standalone.field_state, g_standalone.field_walking);
    ps2::set_party_size(static_cast<unsigned>(party_size));
    ps2::set_party_switch(s.party_switch);
    ps2::set_rainbow_palettes(g_standalone.rainbow_palettes.data(), g_standalone.rainbow_palettes.size());
    ps2::set_rainbow(s.rainbow_lang && !g_standalone.rainbow_palettes.empty());
    ps2::g_options.pal_at_60 = g_standalone.pal_at_60;
    for (const auto &[address, value] : g_standalone.keep_words)
        ps2::keep_ee(address, {static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)});
    if (g_standalone.order_help_address && g_standalone.order_help_flag) {  // the ORDER menu's help line warns about the Lang setting (G9)
        static const std::string kOrderHelp = "Change party order (Lang: experimental)";
        std::vector<std::uint8_t> text(kOrderHelp.begin(), kOrderHelp.end());
        text.push_back(0);
        ps2::keep_ee(g_standalone.order_help_address, std::move(text));
        if (g_standalone.scene_party_from && g_standalone.scene_party_to) ps2::keep_scene_party(g_standalone.scene_party_from, g_standalone.scene_party_to);
        ps2::keep_ee(g_standalone.order_help_flag, {1, 0});
    }
    // the Japanese voices (Settings > Gameplay > Voices): host/main.cpp gives the Japanese disc to host/undub.cpp once the disc is open
    g_settings.japanese_disc = find_other_disc(g_standalone.undub_serial, g_settings.japanese_disc);
    g_settings.japanese_voices_now = s.japanese_voices && !g_settings.japanese_disc.empty();
    if (g_settings.japanese_voices_now && ps2::os::env("PS2_UNDUB").empty()) ps2::os::set_env("PS2_UNDUB", g_settings.japanese_disc);
    // the PAL version at 60 pictures a second takes its voices from the USA disc, when there is one (host/palvoice.hpp)
    if (g_standalone.pal_at_60 && ps2::os::env("PS2_USA_VOICES").empty())
        if (const std::string usa = find_other_disc("SLUS_204.14", g_settings.other_disc); !usa.empty()) ps2::os::set_env("PS2_USA_VOICES", usa);
    g_settings.hd_textures_now = s.hd_textures;
    if (s.hd_textures && ps2::os::env("PS2_TEX_OVERRIDES").empty() && ps2::os::env("PS2_TEX_OVERRIDE_DIR").empty()) {
        const fs::path textures = user / "textures";
        const fs::path index = textures / "textures_index.tsv";
        std::error_code texture_error;
        fs::create_directories(textures, texture_error);
        if (fs::is_regular_file(index, texture_error))
            ps2::os::set_env("PS2_TEX_OVERRIDES", ps2::os::utf8(index));
        else
            std::fprintf(stderr, "[standalone] HD textures need a pack index at %s\n", ps2::os::utf8(index).c_str());
    }
    // the renderer, unless the developer's switches already choose one; then the inner resolution, which FSR lowers where the renderer has it
    if (ps2::os::env("PS2_GPU_BACKEND").empty() && ps2::os::env("PS2_GS").empty() && ps2::os::env("PS2_SDL_RENDERER").empty())
        check_renderer_start(user);
    g_settings.renderer_now = s.renderer;
    g_settings.texture_filter_now = s.texture_filter;
    if (ps2::os::env("PS2_TEXTURE_FILTER").empty())
        ps2::os::set_env("PS2_TEXTURE_FILTER", std::to_string(kTextureFilters[s.texture_filter].taps));
    if (ps2::os::env("PS2_GPU_BACKEND").empty() && ps2::os::env("PS2_GS").empty() && ps2::os::env("PS2_SDL_RENDERER").empty()) {
        switch (s.renderer) {
        case kRendererVulkan: ps2::os::set_env("PS2_GPU_BACKEND", "vulkan"); break;
        case kRendererOpenGL: ps2::os::set_env("PS2_GPU_BACKEND", "gl"); break;
        case kRendererD3D12: ps2::os::set_env("PS2_GPU_BACKEND", "dx12"); break;
        case kRendererFast:  // not in this program, or it cannot start here (no shaderc library): the classic renderer draws
            if (const char *name = ps2::gs::offered_backend()) ps2::os::set_env("PS2_GS", name);
            break;
        case kRendererSoftware:
            ps2::os::set_env("PS2_GS", "cpu");          // the C++ GS, no graphics API (runtime/src/gs/gs.cpp)
            ps2::os::set_env("PS2_SDL_RENDERER", "1");  // the picture through SDL's own renderer
            break;
        default:
#ifdef _WIN32
            // Auto would try Direct3D 12 first, whose shaders only compile with Microsoft's DXC (dxcompiler.dll beside the program;
            // the old built-in FXC rejects them). A standalone game is passed on without DXC (scripts/fetch_dxc.sh: its licence has
            // conditions for that), so without the DLL Auto means Vulkan. With it, Auto keeps the runtime's own order.
            if (!fs::is_regular_file(base_dir / "dxcompiler.dll", error)) ps2::os::set_env("PS2_GPU_BACKEND", "vulkan");
#endif
            break;
        }
    }
    if (ps2::os::env("PS2_SCALE").empty()) ps2::os::set_env("PS2_SCALE", std::to_string(inner_scale(s)));

    g_args = {argv[0], "--disc", s.disc, "--window", "--game-dir", g_standalone.user_dir, "--quick-dir", g_standalone.user_dir,
              "--memcard", ps2::os::utf8(user / "saves" / ps2::os::path(g_standalone.memcard))};
    if (g_standalone.aspect_flag) {
        char hex[16];
        std::snprintf(hex, sizeof hex, "%x", g_standalone.aspect_flag);
        g_args.insert(g_args.end(), {"--aspect-flag", hex});
    }
    if (s.widescreen) g_args.push_back("--widescreen");
    g_args.insert(g_args.end(), passed.begin(), passed.end());
    g_argv.clear();
    for (std::string &a : g_args) g_argv.push_back(a.data());
    g_argv.push_back(nullptr);
    argc = static_cast<int>(g_args.size());
    argv = g_argv.data();
    return true;
}

}  // namespace pcsettings

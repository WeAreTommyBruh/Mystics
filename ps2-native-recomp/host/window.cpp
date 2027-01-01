#include "window.hpp"
#include "big_stack_thread.hpp"
#include "stick_map.hpp"
#ifndef __ANDROID__
#include "updates.hpp"
#ifdef PS2_RETROACHIEVEMENTS
#include "achievements.hpp"
#endif
#include <future>
#endif

#include "ps2/legaia.hpp"
#include "ps2/system.hpp"

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <shellapi.h>
#endif
#include <SDL.h>
#include <SDL_syswm.h>
#ifdef __APPLE__
#include <SDL_metal.h>
#include <mach/mach.h>
#endif
#ifndef _WIN32
#include <sys/resource.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#ifdef __linux__
#include <csignal>
#include <cerrno>
#include <cstring>
#include <sys/prctl.h>
#include <sys/syscall.h>
#ifdef __GLIBC__
#include <execinfo.h>
#endif
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <map>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "keymap.hpp"
#include "quickmenu.hpp"
#include "gamemenu.hpp"
#include "cheats.hpp"
#include "third_person.hpp"
#include "touch.hpp"
#include "settings.hpp"
#include "mods.hpp"
#include "ps2/crash.hpp"
#include "ps2/disc.hpp"
#include "ps2/hitch.hpp"
#include "ps2/os.hpp"
#include "ps2/video.hpp"
#include "stretch.hpp"
#include "../runtime/src/gs/backend.hpp"
#include "../runtime/src/gs/gs.hpp"
#ifdef PS2_GPU
#include "../runtime/src/gs/gpu/overlay.hpp"  // the quick menu's panel in the WebGPU present pass

#include "window_icon.inc"  // docs/icon.png at 128 x 128 (host/make_window_icon.py)

// The icon of the window and its taskbar button.
static void set_window_icon(SDL_Window *window) {
    SDL_Surface *icon = SDL_CreateRGBSurfaceWithFormatFrom(const_cast<unsigned char *>(kWindowIcon), kWindowIconSize, kWindowIconSize, 32, kWindowIconSize * 4,
                                                           SDL_PIXELFORMAT_RGBA32);
    if (!icon) return;
    SDL_SetWindowIcon(window, icon);
    SDL_FreeSurface(icon);
}
#endif

// --- Return to title screen (quickmenu Command::to_title): the program ends as for Quit, then starts again with the arguments,
// environment and working folder it was first given, so it boots to the game's title screen with the card written and released.
// The environment must be the first one: the run set PS2_SCALE, PS2_GPU_BACKEND and the rest from the settings, and those would
// otherwise win over the settings file at the next start (and leave out its renderer check). Linux and macOS replace the program in
// place (the card's lock file is opened O_CLOEXEC, so it is free); Windows starts a new process that waits for this one to end first.
namespace restart {
std::vector<std::string> g_args;
std::string g_folder;
#ifdef _WIN32
std::wstring g_environment;  // the block as GetEnvironmentStringsW gave it (NUL-separated, two NULs at the end)
std::wstring g_command_line;
#else
std::vector<std::string> g_environment;
#endif
std::atomic<bool> g_asked{false};

void relaunch() {
    if (!g_asked.load()) return;
    std::fflush(nullptr);
#ifdef _WIN32
    wchar_t program[32768];
    const DWORD n = GetModuleFileNameW(nullptr, program, 32768);
    if (n == 0 || n >= 32768) return;
    std::wstring environment = g_environment;
    if (environment.size() >= 2) environment.pop_back();  // the block's final NUL: one more entry goes after the last
    environment += L"PS2_WAIT_PID=" + std::to_wstring(GetCurrentProcessId());
    environment.push_back(L'\0');
    environment.push_back(L'\0');
    std::wstring line = g_command_line;
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    const std::wstring folder = ps2::os::path(g_folder).wstring();
    if (CreateProcessW(program, line.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, environment.data(),
                       folder.empty() ? nullptr : folder.c_str(), &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
#else
    std::vector<char *> argv, envp;
    for (std::string &a : g_args) argv.push_back(a.data());
    argv.push_back(nullptr);
    for (std::string &e : g_environment) envp.push_back(e.data());
    envp.push_back(nullptr);
    if (!g_folder.empty() && chdir(g_folder.c_str()) != 0) {}
    std::string program = "/proc/self/exe";
#ifdef __APPLE__
    char buffer[4096];
    uint32_t size = sizeof buffer;
    program = _NSGetExecutablePath(buffer, &size) == 0 ? std::string(buffer) : g_args.empty() ? std::string() : g_args[0];
#endif
    execve(program.c_str(), argv.data(), envp.data());
    std::fprintf(stderr, "[menu] could not start the game again (%s)\n", std::strerror(errno));
#endif
}
}  // namespace restart

#ifndef _WIN32
extern "C" char **environ;
#endif

void remember_start(int argc, char **argv) {
#ifdef _WIN32
    // started by Return to title screen: the run that started this one still holds the memory card until it ends
    if (const char *pid = std::getenv("PS2_WAIT_PID")) {
        if (const HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(std::strtoul(pid, nullptr, 10)))) {
            WaitForSingleObject(h, 15000);
            CloseHandle(h);
        }
        SetEnvironmentVariableW(L"PS2_WAIT_PID", nullptr);
        _putenv("PS2_WAIT_PID=");
    }
    if (wchar_t *block = GetEnvironmentStringsW()) {
        const wchar_t *p = block;
        while (*p) p += std::wcslen(p) + 1;
        restart::g_environment.assign(block, static_cast<std::size_t>(p - block) + 1);
        FreeEnvironmentStringsW(block);
    }
    restart::g_command_line = GetCommandLineW();
#else
    for (char **e = environ; e && *e; ++e) restart::g_environment.emplace_back(*e);
#endif
    for (int i = 0; i < argc; ++i) restart::g_args.emplace_back(argv[i]);
    std::error_code error;
    restart::g_folder = ps2::os::utf8(std::filesystem::current_path(error));
}

namespace {

enum Button : std::uint16_t {
    kSelect = 1u << 0, kL3 = 1u << 1, kR3 = 1u << 2, kStart = 1u << 3,
    kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7,
    kL2 = 1u << 8, kR2 = 1u << 9, kL1 = 1u << 10, kR1 = 1u << 11,
    kTriangle = 1u << 12, kCircle = 1u << 13, kCross = 1u << 14, kSquare = 1u << 15,
};

struct PadBinding {
    SDL_GameControllerButton button;
    std::uint16_t mask;
};

constexpr PadBinding kPadButtons[] = {
    {SDL_CONTROLLER_BUTTON_A, kCross},          {SDL_CONTROLLER_BUTTON_B, kCircle},
    {SDL_CONTROLLER_BUTTON_X, kSquare},         {SDL_CONTROLLER_BUTTON_Y, kTriangle},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, kL1},  {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, kR1},
    {SDL_CONTROLLER_BUTTON_LEFTSTICK, kL3},     {SDL_CONTROLLER_BUTTON_RIGHTSTICK, kR3},
    {SDL_CONTROLLER_BUTTON_BACK, kSelect},      {SDL_CONTROLLER_BUTTON_START, kStart},
    {SDL_CONTROLLER_BUTTON_DPAD_UP, kUp},       {SDL_CONTROLLER_BUTTON_DPAD_DOWN, kDown},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, kLeft},   {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, kRight},
};

SDL_Window *g_window = nullptr;
#ifdef __APPLE__
SDL_MetalView g_metal_view = nullptr;
#endif
SDL_Renderer *g_renderer = nullptr;
SDL_Texture *g_texture = nullptr;
SDL_AudioDeviceID g_audio = 0;
ps2sound::SoundPipe *g_pipe = nullptr;  // the game's sound: pushed by the emulation thread, played (and stretched) by the device thread, host/stretch.hpp
// the keyboard drives the first controller port along with the first game controller, a second one is player 2; with
// PS2_MULTITAP=1 the first four controllers fill the first port's four multitap slots
SDL_GameController *g_pads[4] = {};
// PS2_PAD_LOG=1 prints every change of what the controller ports send to the game, and every rumble request
bool g_pad_log = false;
std::uint32_t g_tex_w = 0, g_tex_h = 0;
std::uint64_t g_last = 0;
std::vector<std::uint32_t> g_pixels;
bool g_gpu_present = false;

// Where the window thread is in its own loop ("asking the system for events", "drawing") and since when. Always on: two stores per
// step. The Linux watchdog prints it when no frame comes, so a window thread that is stuck in one call names the call (docs/linux.md,
// "The window freeze").
std::atomic<const char *> g_window_stage{nullptr};
std::atomic<std::int64_t> g_window_stage_since_ns{0};
void window_stage(const char *name) {
    g_window_stage_since_ns.store(ps2::hitch::now_ns(), std::memory_order_relaxed);
    g_window_stage.store(name, std::memory_order_release);
}

// --- keyboard and mouse (host/keymap.cpp, docs/keys.md) ---
//
// Which key works which button comes from keys.ini (written with the defaults on the first start, read again when the window
// gets the focus back after the file changed). The arrow keys are the D-pad only: they used to push the left stick as well, and
// a menu that reads both moved two entries for one press.
keymap::Config g_keys = keymap::defaults();
std::string g_keys_path;
std::filesystem::file_time_type g_keys_time{};
int g_mouse_sum_x = 0, g_mouse_sum_y = 0;  // mouse counts since the last sample (only while the mouse pushes a stick)
Uint32 g_mouse_sample = 0;
double g_mouse_vx = 0.0, g_mouse_vy = 0.0;  // counts per millisecond, smoothed
Uint32 g_wheel_up_until = 0, g_wheel_down_until = 0;
int g_last_dx = 0, g_last_dy = -1;  // the last direction the walk keys gave, for a roll without one

// The picture look (F2): how the picture is enlarged and smoothed for the window (display only, the game and the saved pictures do not
// change). The choice sits in keys.ini ('look = ...'); PS2_LOOK=0..5 or a look word overrides it for a run and is not written.
int g_look = keymap::kDefaultLook;
bool g_look_forced = false;
constexpr int kOverscanCount = 5;  // 0=off, 1=3%, 2=5%, 3=7%, 4=10%
int g_overscan = 0;

void apply_video_options() {
    ps2::set_video_options(static_cast<std::uint32_t>(g_look) | (static_cast<std::uint32_t>(g_overscan) << 8));
}

// The title shows the speed; for a few seconds after F5, F8 or F9 a message is put in front of it.
std::string g_speed_title = "ps2-native-recomp";
std::string g_game_title;  // optional PS2_WINDOW_TITLE, supplied by the launcher
std::string g_notice_text;
const char *const kStartNotice = "F1 = menu";  // the title for the first 30 s
Uint32 g_notice_until = 0;
// A short tone mixed into the game's sound says that a key worked, which the title cannot do in full screen. 0 none, else the kind of
// the message (1 saved, 2 loaded, 3 report written, 4 trouble). PS2_NO_BEEP=1 turns it off.
std::atomic<int> g_beep_request{0};
bool g_beep_on = true;

// The quick menu (F1, the extra menu key of keys.ini (none by default), hold Select then press Start or the Guide button on a controller;
// host/quickmenu.cpp). It is a small window over the game, which goes on running under it (it can be dragged by its title). Only while
// an entry does its work does the emulation thread wait, at the end of its frame (hold_for_menu), so a setting or a cheat never changes
// what the game is using in the middle of a frame. The game's controller ports get nothing while it is open, and after it a port gets
// nothing until its buttons are all let go (the Enter or Cross that chose "Resume" must not reach the game).
quickmenu::Menu g_menu;
// The settings menu in the game's own look (host/gamemenu.hpp): Settings in the game's CONFIG page and SETTINGS on its title screen open
// it; it is drawn and fed like the quick menu (the game runs under it and gets no input), F1 keeps the quick menu
gamemenu::Menu g_game;
bool any_menu_open() { return g_menu.is_open() || g_game.is_open(); }
// the debug page's highlighted line (host/cheats.hpp): the game-look menu's when it is open, else the quick menu's
int cheat_row() {
    if (g_game.is_open()) {
        const gamemenu::Row *r = g_game.chosen();
        return r && r->kind == gamemenu::Row::cheat ? r->index : -1;
    }
    return g_menu.debug_row();
}
// SETTINGS on the title screen goes as CONTINUE does: the game's other rows fade out (system.cpp title), the chosen one stays a moment,
// then the picture fades to black and the settings open over black. Closed, the title comes back out of black.
constexpr int kTitleHold = 84, kTitleFade = 48;  // pictures (1/60 s) as the game's CONTINUE: until the fade starts, and the fade
Uint32 g_title_leave_at = 0;  // SDL ticks SETTINGS was confirmed (0: it was not)
Uint32 g_title_back_at = 0;   // SDL ticks the settings opened from the title closed (0: they did not)
bool g_game_from_title = false;  // the open settings came from the title: they are drawn over black
// Debug & cheats opens from the field as the game's own field menu does (measured on Circle): the field fades to black in 8 pictures,
// stays black 4, then the menu fades in over 21 (fast, then slower), over black. Leaving: the menu fades out in 15, black 4, the field
// fades back in 8. The game waits throughout.
constexpr int kFieldOut = 8, kFieldHold = 4, kFieldIn = 21, kMenuOut = 15;
bool g_game_from_field = false;  // the open menu came from the field: drawn over black, with the fades above
Uint32 g_field_open_at = 0;      // SDL ticks it opened from the field
Uint32 g_field_close_at = 0;     // SDL ticks it began to close (0: not closing); it is open (and takes no input) until the fade ends
double field_frames(Uint32 since) {  // (since can be a tick ahead: the times are marked with | 1)
    const Uint32 now = SDL_GetTicks();
    return now > since ? (now - since) * 60.0 / 1000.0 : 0.0;
}
// how dark the whole picture is now (0 the game as it is, 1 black)
double screen_dark() {
    const Uint32 now = SDL_GetTicks();
    if (g_title_leave_at) return std::clamp(((now - g_title_leave_at) * 60.0 / 1000.0 - kTitleHold) / kTitleFade, 0.0, 1.0);
    if (g_game.is_open() && g_game_from_title) return 1.0;
    if (g_title_back_at) return std::clamp(1.0 - (now - g_title_back_at) * 60.0 / 1000.0 / kTitleFade, 0.0, 1.0);
    return 0.0;
}
void close_game_menu(const char *why);
void drop_game_menu(const char *why);
std::atomic<bool> g_menu_hold{false};
std::atomic<bool> g_field_hold{false};  // Debug & cheats from the field: the game waits from the press until the field is back
std::atomic<bool> g_menu_parked{false};          // the emulation thread is waiting in hold_for_menu
std::atomic<Uint32> g_game_shown_ticks{0};        // when the game last sent a picture (it carries the panel: no extra present needed)
bool g_threads = false;                           // the game runs on its own thread (run_window)
bool g_menu_dragging = false;                     // the left button went down on the menu's title and is still down
bool g_menu_resizing = false;                     // the left button went down on the menu's resize grip and is still down
bool g_sizer_cursor = false;                      // the pointer shows the resize arrows (over the grip, or resizing)
int g_drag_x = 0, g_drag_y = 0;                   // where the pointer was, in window pixels
std::string g_key_note;  // the keys page's message line: what the last change did
// the names page: the name being typed, and names written since the menu opened (the game writes them at its next vertical blank,
// which comes only once the menu lets it go on)
std::string g_name_edit;
std::string g_debug_note;  // what the debug page's last line did (host/cheats.hpp)
std::string g_debug_number;
std::map<int, std::string> g_new_names;
bool g_menu_redraw = false;  // show the picture again: the panel changed while the game sends none
quickmenu::Picture g_menu_picture;
quickmenu::Picture g_touch_picture;  // the on-screen controller (host/touch.hpp), shown while the menu is closed
SDL_Texture *g_menu_texture = nullptr;  // the panel for the SDL renderer (PS2_SDL_RENDERER=1)
int g_menu_texture_w = 0, g_menu_texture_h = 0;
Uint32 g_menu_opened_ticks = 0;
bool g_block_input[4] = {};
int g_stick_step[4] = {};  // the left stick moving the highlight: -1 up, 1 down, 0 near the middle
// The inner resolution (PS2_SCALE): the one of this run, and the one keys.ini holds for the next start (the menu changes that one).
int g_scale_now = 1, g_scale_next = 1;
bool g_renderer_locked = false, g_other_renderer = false;  // PS2_GS was set before the start; PCSX2's renderer drew when the scale was last looked at
bool g_scale_locked = false;  // PS2_SCALE was set before the start: keys.ini does not count
// The filter of upscaled 2D art (PS2_SHARP_2D: 0 soft, 1 sharp, 2 sharpest), the same way: this run's and keys.ini's for the next start.
int g_sharp_now = 1, g_sharp_next = 1;
bool g_sharp_locked = false;
// A short note drawn over the picture for a moment after the menu is closed ("Saved", "Loaded"): the menu asked for a quick save or load
bool g_note_wanted = false;  // a save or load was asked by the menu: the next message about it is shown over the picture
std::string g_note_text;  // not empty while the note is up
bool g_save_note = false;  // the note up is the "Saving to" one (poll_save_note)
Uint32 g_note_until = 0;
bool g_start_note = false;
// Speed-up (a standalone game's F3, or R3 on a controller): while it is on, frames are 1/g_speedup as long, the game does not wait for
// the sound (which plays faster, host/stretch.hpp) and a picture is shown only once about a refresh of the screen has gone by
// (g_speedup_gap), so the screen's refresh cannot hold it to 1x. 1: off, kSpeedup: on. A PC that cannot keep 4x runs as fast as it
// can; showing every g_speedup-th picture instead gave fewer, uneven pictures (27 a second at 4x resolution).
constexpr int kSpeedup = 4;
int g_party_in = 0;  // the battle's Switch Party menu: which reserve comes in, 0 the first, 1 the second (window thread)
std::atomic<int> g_speedup{1};  // a standalone game's first note ("F1: Settings") waits for the window's picture to be ready
std::atomic<std::uint64_t> g_speedup_gap{0};  // performance counter ticks between shown pictures while the speed-up is on
bool g_overlay_on = false;  // g_menu_picture is laid over the game's picture (the menu, or the note)
std::uint64_t g_script_extra = 0;  // the pad script's clock goes on while the menu is open (the game's frames stand still)

void refresh_title() {
    if (pcsettings::player_mode()) {  // a standalone game's window shows its name only (--dev: the speed and notices as below)
        SDL_SetWindowTitle(g_window, g_game_title.c_str());
        return;
    }
    std::string title = g_speed_title;
    if (!g_notice_text.empty()) title = g_notice_text + "   |   " + title;
    if (!g_game_title.empty()) title = g_game_title + "   |   " + title;
    SDL_SetWindowTitle(g_window, title.c_str());
}

bool create_renderer() {
    // a standalone game's VSync setting holds for the SDL renderer too (Renderer = Software); the developer's runs keep it off
    const Uint32 vsync = pcsettings::standalone().on && pcsettings::current().vsync ? SDL_RENDERER_PRESENTVSYNC : 0u;
    // OpenGL that could not take the window: a second OpenGL (SDL's) beside it crashed inside Mesa, so the picture goes the plain way
    std::string api = ps2::os::env("PS2_GPU_BACKEND");
    for (char &c : api) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if ((api != "gl" && api != "opengl") || ps2::os::env("PS2_SDL_RENDERER") == "1")
        g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED | vsync);
    if (!g_renderer) g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    if (!g_renderer) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    return true;
}

#ifdef __APPLE__
void destroy_metal_view() {
    if (!g_metal_view) return;
    SDL_Metal_DestroyView(g_metal_view);
    g_metal_view = nullptr;
}
#endif

// The window's connection to the desktop, for the graphics to start on (before ps2::init_graphics)
void give_display() {
#ifdef __linux__
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(g_window, &info)) return;
#if defined(SDL_VIDEO_DRIVER_X11)
    if (info.subsystem == SDL_SYSWM_X11) ps2::set_window_display(ps2::WindowTarget::X11, info.info.x11.display);
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
    if (info.subsystem == SDL_SYSWM_WAYLAND) ps2::set_window_display(ps2::WindowTarget::Wayland, info.info.wl.display);
#endif
#endif
}

bool attach_gpu() {
    if (std::getenv("PS2_SDL_RENDERER")) return false;
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(g_window, &info)) return false;
    ps2::WindowTarget target;
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(g_window, &w, &h);
    target.width = static_cast<std::uint32_t>(w);
    target.height = static_cast<std::uint32_t>(h);
    switch (info.subsystem) {
#if defined(__APPLE__) && defined(SDL_VIDEO_DRIVER_COCOA)
    case SDL_SYSWM_COCOA:
        g_metal_view = SDL_Metal_CreateView(g_window);
        if (!g_metal_view) return false;
        target.kind = ps2::WindowTarget::Metal;
        target.surface = SDL_Metal_GetLayer(g_metal_view);
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_X11)
    case SDL_SYSWM_X11:
        target.kind = ps2::WindowTarget::X11;
        target.display = info.info.x11.display;
        target.window = static_cast<std::uint64_t>(info.info.x11.window);
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
    case SDL_SYSWM_WAYLAND:
        target.kind = ps2::WindowTarget::Wayland;
        target.display = info.info.wl.display;
        target.surface = info.info.wl.surface;
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_WINDOWS)
    case SDL_SYSWM_WINDOWS:
        target.kind = ps2::WindowTarget::Win32;
        target.display = info.info.win.hinstance;
        target.surface = info.info.win.window;
        break;
#endif
#if defined(SDL_VIDEO_DRIVER_ANDROID)
    case SDL_SYSWM_ANDROID:
        target.kind = ps2::WindowTarget::Android;
        target.surface = info.info.android.window;
        break;
#endif
    default: return false;
    }
    const bool attached = ps2::attach_window(target);
#ifdef __APPLE__
    if (!attached) destroy_metal_view();
#endif
    return attached;
}

// A controller's stick, stretched from the pad's round gate to the console's square one (host/stick_map.hpp). An axis the keyboard
// or the mouse already pushed (not 0x80) is left alone; the keyboard's diagonal is in the corner too (push_stick).
void stick(SDL_GameController *pad, SDL_GameControllerAxis ax, SDL_GameControllerAxis ay, std::uint8_t &x, std::uint8_t &y) {
    std::uint8_t px, py;
    stick_map::to_bytes(SDL_GameControllerGetAxis(pad, ax), SDL_GameControllerGetAxis(pad, ay), px, py);
    if (x == 0x80) x = px;
    if (y == 0x80) y = py;
}

void rumble(int port) {
    static double last_strong[4] = {};
    static bool last_weak[4] = {};
    static Uint32 sent[4] = {};
    SDL_GameController *pad = g_pads[port];
    if (!pad) return;
    const std::uint16_t motors = ps2::pad_rumble(port);
    const double strong = (motors >> 8) < 16 ? 0.0 : std::sqrt((motors >> 8) / 255.0);
    const bool weak = motors & 1u;
    const Uint32 now = SDL_GetTicks();
    if (std::fabs(strong - last_strong[port]) <= 0.08 && weak == last_weak[port] && (!(strong > 0.0 || weak) || now - sent[port] < 100)) return;
    if (g_pad_log && (strong != last_strong[port] || weak != last_weak[port]))
        std::fprintf(stderr, "[pad] frame %llu port %d rumble: large motor %u, small motor %s\n", static_cast<unsigned long long>(ps2::frames_run()), port + 1,
                     motors >> 8, weak ? "on" : "off");
    last_strong[port] = strong;
    last_weak[port] = weak;
    sent[port] = now;
    SDL_GameControllerRumble(pad, static_cast<Uint16>(strong * 65535.0), weak ? 0xFFFF : 0, strong > 0.0 || weak ? 200 : 0);
}

const char *pad_kind(SDL_GameController *pad) {
    switch (SDL_GameControllerGetType(pad)) {
    case SDL_CONTROLLER_TYPE_XBOX360: return "Xbox 360";
    case SDL_CONTROLLER_TYPE_XBOXONE: return "Xbox One/Series";
    case SDL_CONTROLLER_TYPE_PS3: return "DualShock 3";
    case SDL_CONTROLLER_TYPE_PS4: return "DualShock 4";
    case SDL_CONTROLLER_TYPE_PS5: return "DualSense";
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: return "Switch Pro";
    case SDL_CONTROLLER_TYPE_VIRTUAL: return "virtual";
    default: return "generic";
    }
}

const char *or_unknown(const char *name) { return name ? name : "a controller"; }

// a new controller takes the first free port, the second one plugs in player 2; with a multitap there are four
void open_pad(int device) {
    // The pad test (host/pad_test.cpp) plugs virtual controllers in and expects them in the first ports: with PS2_PAD_NO_HARDWARE=1
    // a real controller that is plugged in stays out, so it cannot take a port from the test's own pads.
    static const bool no_hardware = [] {
        const std::string value = ps2::os::env("PS2_PAD_NO_HARDWARE");
        return !value.empty() && value != "0";
    }();
    if (no_hardware && !SDL_JoystickIsVirtual(device)) return;
    const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(device);
    for (SDL_GameController *pad : g_pads)
        if (pad && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad)) == id) return;
    for (int port = 0; port < ps2::pad_count(); ++port)
        if (!g_pads[port]) {
            g_pads[port] = SDL_GameControllerOpen(device);
            if (g_pads[port]) std::fprintf(stderr, "[pad] %s (%s) in port %d\n", or_unknown(SDL_GameControllerName(g_pads[port])), pad_kind(g_pads[port]), port + 1);
            else std::fprintf(stderr, "[pad] cannot open controller %d: %s\n", device, SDL_GetError());
            return;
        }
    std::fprintf(stderr, "[pad] %s is not used: %s have a controller\n", or_unknown(SDL_GameControllerNameForIndex(device)),
                 ps2::pad_count() == 4 ? "the four ports" : "both ports");
}

void close_pad(SDL_JoystickID id) {
    for (int port = 0; port < ps2::pad_count(); ++port) {
        SDL_GameController *&pad = g_pads[port];
        if (!pad || SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad)) != id) continue;
        std::fprintf(stderr, "[pad] %s unplugged from port %d\n", or_unknown(SDL_GameControllerName(pad)), port + 1);
        SDL_GameControllerClose(pad);
        pad = nullptr;
    }
}

// --- PS2_PAD_SCRIPT: virtual controllers, to test without hardware ---
//
// PS2_PAD_SCRIPT=<file> plugs in virtual game controllers (SDL's virtual joysticks, which go through the same game controller
// code as a real pad) and plays a sequence on them, one step per line, at a video frame of the game:
//   <frame> plug <n>                          plugs in virtual controller n (0 to 3)
//   <frame> unplug <n>                        pulls it out again
//   <frame> button <n> <name> <frames>        holds a button: a b x y back guide start leftstick rightstick leftshoulder
//                                             rightshoulder dpup dpdown dpleft dpright
//   <frame> axis <n> <name> <value> <frames>  holds a stick or a trigger: leftx lefty rightx righty from -32768 to 32767 (0 is
//                                             the middle, negative is left or up), lefttrigger righttrigger from 0 to 32767
//   <frame> key 0 <SDL key name> <frames>     a key of the keyboard (Return, Escape, Down, ...): pressed, let go that many frames later
//   <frame> click 0 <left|right>:<x>:<y> 0   the mouse moved there (window pixels) and clicked
//   <frame> move 0 <x>:<y> 0                  the mouse moved there
//   <frame> wheel 0 <steps> 0                 the wheel turned (positive away from the player)
// Lines starting with # are comments. Controller input then counts while the window is in the background too, so a test
// does not depend on which window has the focus.
struct Step {
    enum Kind { kPlug, kUnplug, kButton, kAxis, kKey, kClick, kMove, kWheel, kKeyUp };
    std::uint64_t frame = 0, frames = 0;
    Kind kind = kPlug;
    int pad = 0, control = 0, value = 0, x = 0, y = 0;
};

struct Hold {
    std::uint64_t until = 0;
    int pad = 0, control = 0;
    bool axis = false;
};

struct VirtualPad {
    SDL_Joystick *joystick = nullptr;
    Uint16 low = 0, high = 0;
};

std::vector<Step> g_script;
std::size_t g_next_step = 0;
std::vector<Hold> g_holds;
VirtualPad g_virtual[4];

int SDLCALL virtual_rumble(void *user, Uint16 low, Uint16 high) {
    const int n = static_cast<int>(reinterpret_cast<std::intptr_t>(user));
    VirtualPad &v = g_virtual[n];
    if (low != v.low || high != v.high)
        std::fprintf(stderr, "[pad] frame %llu virtual controller %d rumbles: low %u high %u\n", static_cast<unsigned long long>(ps2::frames_run()), n, low, high);
    v.low = low;
    v.high = high;
    return 0;
}

Sint16 raw_axis(int control, int value) {
    // the game controller layer maps a trigger's whole joystick range onto 0..32767, so a trigger at rest is the joystick minimum
    if (control == SDL_CONTROLLER_AXIS_TRIGGERLEFT || control == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)
        return static_cast<Sint16>(std::clamp(value * 2 - 32768, -32768, 32767));
    return static_cast<Sint16>(std::clamp(value, -32768, 32767));
}

void load_pad_script(const std::string &path) {
    std::FILE *f = ps2::os::open(path, "r");
    if (!f) {
        std::fprintf(stderr, "[pad] cannot read %s\n", path.c_str());
        return;
    }
    char line[256];
    int number = 0;
    while (std::fgets(line, sizeof line, f)) {
        ++number;
        char what[32] = {}, name[32] = {};
        unsigned long long frame = 0, frames = 0;
        int pad = 0, value = 0;
        if (line[0] == '#') continue;
        const int fields = std::sscanf(line, "%llu %31s %d %31s", &frame, what, &pad, name);
        if (fields <= 0) continue;
        Step step;
        step.frame = frame;
        step.pad = pad;
        const std::string w = what;
        bool ok = fields >= 3 && pad >= 0 && pad < 4;
        if (ok && (w == "plug" || w == "unplug")) step.kind = w == "plug" ? Step::kPlug : Step::kUnplug;
        else if (ok && w == "button" && std::sscanf(line, "%*u %*s %*d %*s %llu", &frames) == 1) {
            step.kind = Step::kButton;
            step.control = SDL_GameControllerGetButtonFromString(name);
            ok = step.control != SDL_CONTROLLER_BUTTON_INVALID;
        } else if (ok && w == "axis" && std::sscanf(line, "%*u %*s %*d %*s %d %llu", &value, &frames) == 2) {
            step.kind = Step::kAxis;
            step.control = SDL_GameControllerGetAxisFromString(name);
            step.value = value;
            ok = step.control != SDL_CONTROLLER_AXIS_INVALID;
        } else if (ok && w == "key" && std::sscanf(line, "%*u %*s %*d %*s %llu", &frames) == 1) {
            step.kind = Step::kKey;
            step.control = SDL_GetScancodeFromName(name);
            ok = step.control != SDL_SCANCODE_UNKNOWN;
        } else if (ok && w == "click") {
            char which[16] = {};
            step.kind = Step::kClick;
            ok = std::sscanf(name, "%15[a-z]:%d:%d", which, &step.x, &step.y) == 3;
            step.control = std::string(which) == "right" ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
        } else if (ok && w == "move") {
            step.kind = Step::kMove;
            ok = std::sscanf(name, "%d:%d", &step.x, &step.y) == 2;
        } else if (ok && w == "wheel") {
            step.kind = Step::kWheel;
            step.value = std::atoi(name);
        } else ok = false;
        if (!ok) {
            std::fprintf(stderr, "[pad] %s line %d is not a step: %s", path.c_str(), number, line);
            continue;
        }
        step.frames = frames;
        g_script.push_back(step);
    }
    std::fclose(f);
    std::stable_sort(g_script.begin(), g_script.end(), [](const Step &a, const Step &b) { return a.frame < b.frame; });
    std::fprintf(stderr, "[pad] playing %zu steps from %s on virtual controllers\n", g_script.size(), path.c_str());
}

void plug_virtual(int n, bool on) {
    VirtualPad &v = g_virtual[n];
    if (on == (v.joystick != nullptr)) return;
    if (!on) {
        const SDL_JoystickID id = SDL_JoystickInstanceID(v.joystick);
        SDL_JoystickClose(v.joystick);
        v.joystick = nullptr;
        for (int i = 0; i < SDL_NumJoysticks(); ++i)
            if (SDL_JoystickGetDeviceInstanceID(i) == id) {
                SDL_JoystickDetachVirtual(i);
                break;
            }
        return;
    }
    static const char *const kNames[4] = {"ps2run virtual controller 0", "ps2run virtual controller 1", "ps2run virtual controller 2",
                                          "ps2run virtual controller 3"};
    SDL_VirtualJoystickDesc desc;
    SDL_zero(desc);
    desc.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    desc.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    desc.naxes = SDL_CONTROLLER_AXIS_MAX;
    desc.nbuttons = SDL_CONTROLLER_BUTTON_DPAD_RIGHT + 1;
    desc.name = kNames[n];
    desc.userdata = reinterpret_cast<void *>(static_cast<std::intptr_t>(n));
    desc.Rumble = virtual_rumble;
    const int device = SDL_JoystickAttachVirtualEx(&desc);
    v.joystick = device >= 0 ? SDL_JoystickOpen(device) : nullptr;
    if (!v.joystick) {
        std::fprintf(stderr, "[pad] cannot attach virtual controller %d: %s\n", n, SDL_GetError());
        return;
    }
    SDL_JoystickSetVirtualAxis(v.joystick, SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_JOYSTICK_AXIS_MIN);
    SDL_JoystickSetVirtualAxis(v.joystick, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, SDL_JOYSTICK_AXIS_MIN);
}

// runs before SDL reads its events, which apply the values set here (and bring the plug and unplug events)
void play_pad_script() {
    {  // while the game waits for a menu its frames stand still: the script's clock goes on in pictures of 1/60 s
        static Uint32 last = 0, rest = 0;
        const Uint32 t = SDL_GetTicks();
        if (last && (g_menu_hold.load() || g_field_hold.load())) {
            rest += (t - last) * 60;
            g_script_extra += rest / 1000;
            rest %= 1000;
        } else rest = 0;
        last = t;
    }
    const std::uint64_t now = ps2::frames_run() + g_script_extra;
    for (auto h = g_holds.begin(); h != g_holds.end();) {
        if (now < h->until) {
            ++h;
            continue;
        }
        if (SDL_Joystick *j = g_virtual[h->pad].joystick) {
            if (h->axis) SDL_JoystickSetVirtualAxis(j, h->control, raw_axis(h->control, 0));
            else SDL_JoystickSetVirtualButton(j, h->control, SDL_RELEASED);
        }
        h = g_holds.erase(h);
    }
    for (; g_next_step < g_script.size() && g_script[g_next_step].frame <= now; ++g_next_step) {
        const Step &s = g_script[g_next_step];
        if (s.kind >= Step::kKey) {  // the keyboard and the mouse: events as SDL would send them
            SDL_Event e;
            SDL_zero(e);
            if (s.kind == Step::kKey || s.kind == Step::kKeyUp) {
                e.type = s.kind == Step::kKey ? SDL_KEYDOWN : SDL_KEYUP;
                e.key.state = s.kind == Step::kKey ? SDL_PRESSED : SDL_RELEASED;
                e.key.keysym.scancode = static_cast<SDL_Scancode>(s.control);
                e.key.keysym.sym = SDL_GetKeyFromScancode(e.key.keysym.scancode);
                e.key.windowID = SDL_GetWindowID(g_window);
                SDL_PushEvent(&e);
                if (s.kind == Step::kKey) {  // let go later, by a step of its own
                    Step up = s;
                    up.kind = Step::kKeyUp;
                    up.frame = now + std::max<std::uint64_t>(s.frames, 1);
                    g_script.insert(std::upper_bound(g_script.begin() + static_cast<std::ptrdiff_t>(g_next_step) + 1, g_script.end(), up,
                                                     [](const Step &a, const Step &b) { return a.frame < b.frame; }),
                                    up);
                }
                continue;
            }
            if (s.kind == Step::kWheel) {
                e.type = SDL_MOUSEWHEEL;
                e.wheel.y = s.value;
                e.wheel.windowID = SDL_GetWindowID(g_window);
                SDL_PushEvent(&e);
                continue;
            }
            SDL_WarpMouseInWindow(g_window, s.x, s.y);
            e.type = SDL_MOUSEMOTION;
            e.motion.x = s.x, e.motion.y = s.y, e.motion.xrel = 1, e.motion.windowID = SDL_GetWindowID(g_window);
            SDL_PushEvent(&e);
            if (s.kind == Step::kClick) {
                SDL_Event b;
                SDL_zero(b);
                b.type = SDL_MOUSEBUTTONDOWN;
                b.button.button = static_cast<Uint8>(s.control), b.button.state = SDL_PRESSED, b.button.x = s.x, b.button.y = s.y, b.button.clicks = 1;
                b.button.windowID = SDL_GetWindowID(g_window);
                SDL_PushEvent(&b);
                b.type = SDL_MOUSEBUTTONUP, b.button.state = SDL_RELEASED;
                SDL_PushEvent(&b);
            }
            continue;
        }
        if (s.kind == Step::kPlug || s.kind == Step::kUnplug) {
            plug_virtual(s.pad, s.kind == Step::kPlug);
            continue;
        }
        SDL_Joystick *j = g_virtual[s.pad].joystick;
        if (!j) {
            std::fprintf(stderr, "[pad] frame %llu: virtual controller %d is not plugged in\n", static_cast<unsigned long long>(now), s.pad);
            continue;
        }
        if (s.kind == Step::kAxis) SDL_JoystickSetVirtualAxis(j, s.control, raw_axis(s.control, s.value));
        else SDL_JoystickSetVirtualButton(j, s.control, SDL_PRESSED);
        g_holds.push_back(Hold{now + s.frames, s.pad, s.control, s.kind == Step::kAxis});
    }
}

// --- the key file and the key card ---

void apply_mouse_mode() {
    // a mouse that pushes a stick needs the pointer locked in the window, else it runs into the window's edge
    const bool want = g_window && (g_keys.mouse_stick != 0 || third_person::active()) && !any_menu_open() && (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS);
    if ((SDL_GetRelativeMouseMode() == SDL_TRUE) != want) SDL_SetRelativeMouseMode(want ? SDL_TRUE : SDL_FALSE);
    g_mouse_sum_x = g_mouse_sum_y = 0;
    g_mouse_vx = g_mouse_vy = 0.0;
}

void remember_keys_time() {
    std::error_code error;
    const auto t = std::filesystem::last_write_time(ps2::os::path(g_keys_path), error);
    if (!error) g_keys_time = t;
}

// Reads keys.ini; writes it with the defaults when it is missing. A line that cannot be read is logged and ignored.
void load_keys() {
    std::string text;
    bool have = false;
    if (std::FILE *f = ps2::os::open(g_keys_path, "rb")) {
        char buffer[4096];
        std::size_t n;
        while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0) text.append(buffer, n);
        std::fclose(f);
        have = true;
    } else if (std::FILE *out = ps2::os::open(g_keys_path, "w")) {
        const std::string defaults = keymap::default_file_text();
        std::fwrite(defaults.data(), 1, defaults.size(), out);
        std::fclose(out);
        std::fprintf(stderr, "[keys] wrote %s with the default keys\n", g_keys_path.c_str());
    } else {
        std::fprintf(stderr, "[keys] cannot write %s: the default keys are used and cannot be changed\n", g_keys_path.c_str());
    }
    keymap::Config config = keymap::defaults();
    std::vector<std::string> problems;
    if (have) keymap::parse(text, config, problems);
    // The app may write its choice of the renderer before the game's first start: then the file becomes the full one with that choice.
    if (have && text.starts_with(keymap::kAppMark)) {
        if (std::FILE *out = ps2::os::open(g_keys_path, "w")) {
            const std::string full = keymap::with_renderer(keymap::default_file_text(), config.renderer == 1);
            std::fwrite(full.data(), 1, full.size(), out);
            std::fclose(out);
        }
    }
    for (const std::string &p : problems) std::fprintf(stderr, "[keys] %s, %s\n", g_keys_path.c_str(), p.c_str());
    g_keys = config;
    if (!g_look_forced && config.look >= 0) g_look = config.look;
    g_keys.look = g_look;
    apply_video_options();
    remember_keys_time();
    std::fprintf(stderr, "[keys] %s: %s%zu problem%s; mouse stick %s\n", g_keys_path.c_str(), have ? "read, " : "defaults, ", problems.size(),
                 problems.size() == 1 ? "" : "s", g_keys.mouse_stick == 0 ? "off" : g_keys.mouse_stick == 1 ? "left" : "right");
    apply_mouse_mode();
}

// when the window gets the focus back, and when the key card opens: pick up changes the player made to keys.ini
void reload_keys_if_changed() {
    if (g_keys_path.empty()) return;
    std::error_code error;
    const auto t = std::filesystem::last_write_time(ps2::os::path(g_keys_path), error);
    if (error || t != g_keys_time) load_keys();  // missing: written again with the defaults
}

#ifdef _WIN32
void edit_keys_file() {
    const std::wstring path = ps2::os::path(g_keys_path).wstring();
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}
#endif

// F1 (or the help key, H by default): the key card. A message box of the system. The buttons are the quick save and the quick load,
// for laptops where F5 and F8 need the Fn key.
//
// Windows and macOS: the box blocks the window thread while it is open (Windows keeps answering the window's messages inside the box;
// the game holds: the picture stands, the sound goes quiet, and it goes on where it was when the box closes).
//
// Everywhere else (Linux, the BSDs): the box runs on a thread of its own and the game keeps running behind it. SDL's box there is a
// separate program (zenity) or a window of the compositor, and the window thread must never wait for it: a box that is hidden by the
// compositor, opened on another workspace, or simply not noticed stopped the whole game for as long as it stood (the window thread
// answers the compositor, draws the pictures and takes the emulation's frames; GTA III froze 14 s that way on 2026-10-29,
// docs/linux.md "The window freeze"). The answer is taken in poll(), on the window thread.
#if !defined(_WIN32) && !defined(__APPLE__)
#define PS2_KEY_CARD_ON_A_THREAD 1
#endif

enum KeyCardChoice { kCardClose, kCardSave, kCardLoad, kCardEdit };

struct KeyCard {
    std::string text;
    std::atomic<int> state{0};  // 0 no box, 1 the box is open (its thread is in SDL_ShowMessageBox), 2 closed, the answer waits in poll()
    std::atomic<int> chosen{kCardClose};
    std::atomic<bool> failed{false};
    ps2::hitch::Clock::time_point opened{};
};
// never destroyed: a box that is still open when the program ends must not meet a destroyed object
KeyCard &g_card = *new KeyCard;
Uint32 g_focus_gained_ticks = 0;  // when the window last got the keyboard focus, for the log line when the card opens

void close_menu_if_open(const char *why);

// what happens after the box: the cursor back, the mouse mode again, the button that was chosen
void key_card_answer(int chosen) {
    SDL_ShowCursor(any_menu_open() ? SDL_ENABLE : SDL_DISABLE);
    apply_mouse_mode();
    if (chosen == kCardSave || chosen == kCardLoad) {
        close_menu_if_open("a button of the key card");  // the card was opened from the menu, which still holds the game
        g_note_wanted = true;
        ps2::quick_request(chosen == kCardSave ? ps2::QuickKey::save : ps2::QuickKey::load);
    }
#ifdef _WIN32
    else if (chosen == kCardEdit) edit_keys_file();
#endif
}

// the window thread, once per pass of poll(): the box on its thread has closed
void take_key_card_answer() {
#ifdef PS2_KEY_CARD_ON_A_THREAD
    if (g_card.state.load(std::memory_order_acquire) != 2) return;
    const double seconds = ps2::hitch::ms_since(g_card.opened) / 1000.0;
    if (!g_card.failed.load()) std::fprintf(stderr, "[keys] the key card was closed after %.1f s (the game ran on behind it)\n", seconds);
    const int chosen = g_card.chosen.load();
    g_card.state.store(0, std::memory_order_release);
    key_card_answer(chosen);
#endif
}

// why: the name of the key that opened it, for the log (how a card opens that nobody meant to open is the question this answers)
void show_key_card(const char *why) {
#ifdef PS2_KEY_CARD_ON_A_THREAD
    if (g_card.state.load(std::memory_order_acquire) != 0) return;  // one box at a time
#endif
    reload_keys_if_changed();
    g_card.text = keymap::card_text(g_keys);
    if (!g_keys_path.empty())
        g_card.text += "\nTo change keys: \"Change keys\" in the quick menu, or edit this file (the game reads it again when you come back):\n" + g_keys_path + "\n";
    if (g_notice_text == kStartNotice) {
        g_notice_text.clear();
        refresh_title();
    }
    const Uint32 since_focus = SDL_GetTicks() - g_focus_gained_ticks;
    std::fprintf(stderr, "[keys] the key card opens (%s; the window got the keyboard focus %s)\n", why,
                 g_focus_gained_ticks && since_focus < 3000 ? (std::to_string(since_focus) + " ms before").c_str() : "more than 3 s before or never");
    SDL_SetRelativeMouseMode(SDL_FALSE);  // the box needs the pointer
    SDL_ShowCursor(SDL_ENABLE);
    g_card.opened = ps2::hitch::Clock::now();
#ifdef PS2_KEY_CARD_ON_A_THREAD
    g_card.failed.store(false);
    g_card.chosen.store(kCardClose);
    g_card.state.store(1, std::memory_order_release);
    std::thread([] {
        SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, kCardClose, "Close"},
            {0, kCardSave, "Quick save (F5)"},
            {0, kCardLoad, "Quick load (F8)"},
        };
        SDL_MessageBoxData box{};
        box.flags = SDL_MESSAGEBOX_INFORMATION;
        box.window = nullptr;  // the box is not tied to the game window, whose thread is not the one that waits for it
        box.title = "Keys";
        box.message = g_card.text.c_str();
        box.numbuttons = static_cast<int>(std::size(buttons));
        box.buttons = buttons;
        int chosen = kCardClose;
        if (SDL_ShowMessageBox(&box, &chosen) != 0) {
            std::fprintf(stderr, "[keys] cannot show the key card: %s\n", SDL_GetError());
            g_card.failed.store(true);
            chosen = kCardClose;
        }
        g_card.chosen.store(chosen);
        g_card.state.store(2, std::memory_order_release);
    }).detach();
#else
    SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, kCardClose, "Close"},
        {0, kCardSave, "Quick save (F5)"},
        {0, kCardLoad, "Quick load (F8)"},
#ifdef _WIN32
        {0, kCardEdit, "Edit keys.ini"},
#endif
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_INFORMATION;
    box.window = g_window;
    box.title = "Keys";
    box.message = g_card.text.c_str();
    box.numbuttons = static_cast<int>(std::size(buttons));
    box.buttons = buttons;
    int chosen = kCardClose;
    if (SDL_ShowMessageBox(&box, &chosen) != 0) {
        std::fprintf(stderr, "[keys] cannot show the key card: %s\n", SDL_GetError());
        chosen = kCardClose;
    }
    key_card_answer(chosen);
#endif
}

// A stick pushed by keys: all the way in a direction. Two keys make a diagonal in the corner of the square, as a console pad (and a
// controller here, host/stick_map.hpp) reads it: a shorter diagonal (about 0.7 on each axis) is a half push to a game that tests each
// axis on its own, and Legaia 2 walked instead of running on W + A.
void push_stick(int dx, int dy, std::uint8_t &x, std::uint8_t &y) {
    if (dx) x = dx < 0 ? 0x00 : 0xFF;
    if (dy) y = dy < 0 ? 0x00 : 0xFF;
}

// the mouse as a stick: how fast it moves, sampled every 16 ms (the window thread runs more often than the game's frames)
void mouse_stick_value(std::uint8_t &x, std::uint8_t &y) {
    const Uint32 now = SDL_GetTicks();
    const Uint32 dt = now - g_mouse_sample;
    if (dt >= 16) {
        g_mouse_vx = g_mouse_vx * 0.5 + 0.5 * g_mouse_sum_x / dt;
        g_mouse_vy = g_mouse_vy * 0.5 + 0.5 * g_mouse_sum_y / dt;
        g_mouse_sum_x = g_mouse_sum_y = 0;
        g_mouse_sample = now;
    }
    const auto level = [&](double v) {
        double d = v * 60.0 * g_keys.mouse_speed;
        // past the game's own dead zone at once, so slow mouse moves still turn the camera
        if (std::abs(d) > 2.0) d += std::copysign(g_keys.mouse_deadzone * 127.0, d);
        return static_cast<std::uint8_t>(std::clamp(128.0 + d, 0.0, 255.0));
    };
    x = level(g_keys.mouse_invert & 1 ? -g_mouse_vx : g_mouse_vx);
    y = level(g_keys.mouse_invert & 2 ? -g_mouse_vy : g_mouse_vy);
}

// the keyboard and the mouse as the first controller
void read_keyboard(std::uint16_t &pressed, std::uint8_t &lx, std::uint8_t &ly, std::uint8_t &rx, std::uint8_t &ry) {
    static const std::uint16_t kDpad[] = {kUp, kDown, kLeft, kRight};
    const Uint8 *keys = SDL_GetKeyboardState(nullptr);
    // mouse buttons only count while the window is the one in front (a click on another window is not for the game)
    const bool focus = !g_window || (SDL_GetWindowFlags(g_window) & SDL_WINDOW_INPUT_FOCUS);
#ifdef __ANDROID__
    const Uint32 mouse = 0;  // SDL turns each touch into a mouse press too: the fingers are the touch controls' (host/touch.cpp)
    (void)focus;
#else
    const Uint32 mouse = focus ? SDL_GetMouseState(nullptr, nullptr) : 0;
#endif
    const Uint32 now = SDL_GetTicks();
    const auto down = [&](int input) {
        switch (input) {
        case keymap::kMouseLeft: return (mouse & SDL_BUTTON_LMASK) != 0;
        case keymap::kMouseMiddle: return (mouse & SDL_BUTTON_MMASK) != 0;
        case keymap::kMouseRight: return (mouse & SDL_BUTTON_RMASK) != 0;
        case keymap::kMouseX1: return (mouse & SDL_BUTTON_X1MASK) != 0;
        case keymap::kMouseX2: return (mouse & SDL_BUTTON_X2MASK) != 0;
        case keymap::kWheelUp: return static_cast<Sint32>(g_wheel_up_until - now) > 0;
        case keymap::kWheelDown: return static_cast<Sint32>(g_wheel_down_until - now) > 0;
        default: return input > 0 && input < SDL_NUM_SCANCODES && keys[input] != 0;
        }
    };
    const auto any = [&](int action) {
        for (int input : g_keys.inputs[action])
            if (down(input)) return true;
        return false;
    };
    for (int i = 0; i < 4; ++i)
        if (any(keymap::DpadUp + i)) pressed |= kDpad[i];
    static const struct {
        int action;
        std::uint16_t mask;
    } kButtons[] = {
        {keymap::Cross, kCross}, {keymap::Circle, kCircle}, {keymap::Square, kSquare}, {keymap::Triangle, kTriangle},
        {keymap::L1, kL1},       {keymap::R1, kR1},         {keymap::L2, kL2},         {keymap::R2, kR2},
        {keymap::L3, kL3},       {keymap::R3, kR3},         {keymap::Start, kStart},   {keymap::Select, kSelect},
    };
    for (const auto &b : kButtons)
        if (any(b.action)) pressed |= b.mask;
    if (any(keymap::Rage)) pressed |= kL3 | kR3;
    // two opposite keys together cancel each other
    const int ldx = (any(keymap::LeftRight) ? 1 : 0) - (any(keymap::LeftLeft) ? 1 : 0);
    const int ldy = (any(keymap::LeftDown) ? 1 : 0) - (any(keymap::LeftUp) ? 1 : 0);
    const int rdx = (any(keymap::RightRight) ? 1 : 0) - (any(keymap::RightLeft) ? 1 : 0);
    const int rdy = (any(keymap::RightDown) ? 1 : 0) - (any(keymap::RightUp) ? 1 : 0);
    push_stick(ldx, ldy, lx, ly);
    push_stick(rdx, rdy, rx, ry);
    if (ldx || ldy) {
        g_last_dx = ldx;
        g_last_dy = ldy;
    }
    // The roll: God of War's evade is a push of the right stick. While the roll key is held the walk keys push it too (the left
    // stick keeps its push, so Kratos faces the way he rolls); held with no walk key, it rolls the way he was last walking.
    if (any(keymap::Roll)) {
        const bool walking = ldx || ldy;
        push_stick(walking ? ldx : g_last_dx, walking ? ldy : g_last_dy, rx, ry);
    }
    if (g_keys.mouse_stick && !third_person::active()) {
        std::uint8_t mx = 0x80, my = 0x80;
        mouse_stick_value(mx, my);
        std::uint8_t &sx = g_keys.mouse_stick == 1 ? lx : rx, &sy = g_keys.mouse_stick == 1 ? ly : ry;
        if (sx == 0x80) sx = mx;
        if (sy == 0x80) sy = my;
    }
}

// Freecam (GAME_PATCHES.md G7). The game builds the camera's view matrix at 0x41C840 (4x4 floats: three rotation rows, then the position row
// at 0x41C870) and copies it to the scratchpad at 0x2B0588. While the freecam is on, the toggle in port/legaia2.toggles makes that copy read
// a matrix at 0x8000 instead, which this block fills every frame: the game's view moved by a position offset and turned by a yaw and pitch,
// all in the game camera's own space (so it follows the game camera, and the game's own pad input is held back).
struct FreeCam {
    int mode = 0;  // 0 off, 1 look around (the game keeps its pad; right stick or I J K L swing the view around the player)
    float yaw = 0, pitch = 0;
    float pivot = 0;  // look around: how far ahead of the camera the view turns around (the player, about the camera struct's distance at 0x41C890)
} g_free;
constexpr ps2::legaia::Address kViewAddress{0x41C840};
constexpr std::uint32_t kFreeViewAddress = 0x8000, kFreeFlagAddress = 0x1001C;

void freecam_matrix(float out[16], const float view[16]) {
    const float cy = std::cos(g_free.yaw), sy = std::sin(g_free.yaw), cp = std::cos(g_free.pitch), sp = std::sin(g_free.pitch);
    // row-vector convention: Q = Ry * Rx
    const float ry[3][3] = {{cy, 0, -sy}, {0, 1, 0}, {sy, 0, cy}}, rx[3][3] = {{1, 0, 0}, {0, cp, sp}, {0, -sp, cp}};
    float q[3][3] = {};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) q[i][j] += ry[i][k] * rx[k][j];
    std::copy(view, view + 16, out);
    const float pivot[3] = {0, 0, g_free.pivot};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            float rot = 0, pos = pivot[j];
            for (int k = 0; k < 3; ++k) {
                rot += view[i * 4 + k] * q[k][j];
                pos += (view[12 + k] - pivot[k]) * q[k][j];
            }
            out[i * 4 + j] = rot;
            if (i == 0) out[12 + j] = pos;
        }
}

void freecam_push() {
    float view[16];
    if (!ps2::read_ee(kViewAddress, view, sizeof view)) return;
    float out[16];
    freecam_matrix(out, view);
    std::vector<std::uint8_t> bytes(64);
    std::memcpy(bytes.data(), out, 64);
    ps2::write_ee_later(kFreeViewAddress, std::move(bytes));
}

void freecam_set(int mode) {
    if (g_free.mode == mode) return;
    g_free = FreeCam{};
    g_free.mode = mode;
    third_person::hold(mode != 0);
    if (mode == 1) {
        float distance = 0;
        g_free.pivot = ps2::read_ee(ps2::legaia::Address{0x41C890}, &distance, sizeof distance) && distance > 1000.0f && distance < 1.0e6f ? distance : 100000.0f;
    }
    if (!mode) {
        ps2::write_ee_later(kFreeFlagAddress, {0, 0});
        std::fprintf(stderr, "[freecam] off\n");
        return;
    }
    freecam_push();
    ps2::write_ee_later(kFreeFlagAddress, {1, 0});
    std::fprintf(stderr, "[freecam] look around (right stick / I J K L swing the view around the player; F6 off)\n");
}

// once per frame, before the pads are read
void freecam_update() {
    if (!g_free.mode || any_menu_open()) return;
    float lookx = 0, looky = 0;
    const Uint8 *k = SDL_GetKeyboardState(nullptr);
    SDL_GameController *pad = g_pads[0];
    const auto axis = [&](SDL_GameControllerAxis a) {
        const float f = pad ? SDL_GameControllerGetAxis(pad, a) / 32767.0f : 0.0f;
        return std::fabs(f) < 0.15f ? 0.0f : f;
    };
    {
        lookx = (k[SDL_SCANCODE_L] ? 1 : 0) - (k[SDL_SCANCODE_J] ? 1 : 0) + axis(SDL_CONTROLLER_AXIS_RIGHTX);
        looky = (k[SDL_SCANCODE_I] ? 1 : 0) - (k[SDL_SCANCODE_K] ? 1 : 0) - axis(SDL_CONTROLLER_AXIS_RIGHTY);
        // orbit: the view swings around the player and stays where it is put until F6 turns it off
        g_free.yaw = std::max(-3.1f, std::min(3.1f, g_free.yaw + lookx * 0.02f));
        g_free.pitch = std::max(-1.2f, std::min(1.2f, g_free.pitch - looky * 0.012f));
    }
    freecam_push();
}

// The third person camera's (third_person.hpp) setting and its look controls: the right stick, I J K L and the mouse. Once per pass of the
// window's loop, which runs more often than the game's frames, so the turn goes by time.
void third_person_update() {
    if (pcsettings::standalone().on) third_person::set_enabled(pcsettings::current().third_person);
    static bool was = false;
    static Uint64 before = 0;
    const Uint64 now = SDL_GetPerformanceCounter();
    const float seconds = std::min(0.1f, static_cast<float>(now - before) / static_cast<float>(SDL_GetPerformanceFrequency()));
    before = now;
    const bool active = third_person::active() && !any_menu_open();
    if (active != was) {
        was = active;
        apply_mouse_mode();  // the pointer is locked in the window while it turns the view
    }
    if (!active) return;
    SDL_GameController *pad = g_pads[0];
    const auto axis = [&](SDL_GameControllerAxis a) {
        const float f = pad ? SDL_GameControllerGetAxis(pad, a) / 32767.0f : 0.0f, m = std::min(1.0f, std::fabs(f));
        return m < 0.15f ? 0.0f : std::copysign((m - 0.15f) / 0.85f * ((m - 0.15f) / 0.85f * 0.6f + 0.4f), f);  // finer near the middle
    };
    const Uint8 *k = SDL_GetKeyboardState(nullptr);
    float yaw = axis(SDL_CONTROLLER_AXIS_RIGHTX) + (k[SDL_SCANCODE_L] ? 1 : 0) - (k[SDL_SCANCODE_J] ? 1 : 0);
    float pitch = -axis(SDL_CONTROLLER_AXIS_RIGHTY) + (k[SDL_SCANCODE_I] ? 1 : 0) - (k[SDL_SCANCODE_K] ? 1 : 0);
    yaw = std::clamp(yaw, -1.0f, 1.0f) * 2.6f * seconds;
    pitch = std::clamp(pitch, -1.0f, 1.0f) * 1.7f * seconds;
    if (SDL_GetRelativeMouseMode() == SDL_TRUE) {
        const float speed = 0.0022f * static_cast<float>(g_keys.mouse_speed > 0 ? g_keys.mouse_speed : 1.0);
        yaw += (g_keys.mouse_invert & 1 ? -1.0f : 1.0f) * speed * static_cast<float>(g_mouse_sum_x);
        pitch -= (g_keys.mouse_invert & 2 ? -1.0f : 1.0f) * speed * static_cast<float>(g_mouse_sum_y);
    }
    g_mouse_sum_x = g_mouse_sum_y = 0;
    if (yaw || pitch) third_person::look(yaw, pitch);
}

void poll_port(int port) {
    static bool plugged[4] = {};
    SDL_GameController *pad = g_pads[port];
    if (port > 0 && plugged[port] != (pad != nullptr)) {
        plugged[port] = pad != nullptr;
        ps2::set_pad_connected(port, plugged[port]);
    }
    std::uint16_t pressed = 0;
    std::uint8_t l2 = 0xFF, r2 = 0xFF;
    std::uint8_t lx = 0x80, ly = 0x80, rx = 0x80, ry = 0x80;
    if (port == 0) {
        read_keyboard(pressed, lx, ly, rx, ry);
        touch::read(pressed, lx, ly);
    }
    if (pad) {
        // Cross to R2 come from the buttons the player gave them (Settings > Buttons and keys, pcsettings pad_map); the rest are fixed
        static constexpr std::uint16_t kMapped[pcsettings::kPadButtons] = {kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL2, kR2};
        const auto &map = pcsettings::current().pad_map;
        for (const PadBinding &b : kPadButtons)
            if (b.button != SDL_CONTROLLER_BUTTON_BACK && !(b.button == SDL_CONTROLLER_BUTTON_RIGHTSTICK && pcsettings::player_mode()) &&
                std::find(std::begin(kMapped), std::end(kMapped), b.mask) == std::end(kMapped) && SDL_GameControllerGetButton(pad, b.button))
                pressed |= b.mask;  // (R3 is a standalone game's speed-up button, not the game's)
        for (int slot = 0; slot < pcsettings::kPadButtons; ++slot) {
            const int from = map[static_cast<std::size_t>(slot)];
            if (from == pcsettings::kLeftTrigger || from == pcsettings::kRightTrigger) continue;  // below, with their pressure
            if (from >= 0 && from < SDL_CONTROLLER_BUTTON_MAX && !(from == SDL_CONTROLLER_BUTTON_RIGHTSTICK && pcsettings::player_mode()) &&
                SDL_GameControllerGetButton(pad, static_cast<SDL_GameControllerButton>(from)))
                pressed |= kMapped[slot];
        }
        // Select, then Start opens the quick menu, and the game must get neither. So the game gets this Select late: once it has been
        // held for 300 ms without Start, or as a short press when it is let go without Start. (Start first and then Select would
        // already have reached the game: the way is Select first.) A Select of the keyboard (Tab) is not held back.
        static Uint32 select_since[4] = {}, select_tap_until[4] = {};
        static bool select_combo[4] = {};
        const bool sel = SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK), st = SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_START);
        const Uint32 now = SDL_GetTicks();
        bool select_to_game = false;
        if (sel) {
            if (!select_since[port]) select_since[port] = now ? now : 1;
            if (st) select_combo[port] = true;
            select_to_game = !select_combo[port] && now - select_since[port] >= 300;
        } else {
            if (select_since[port] && !select_combo[port]) select_tap_until[port] = now + 80;
            select_since[port] = 0;
            select_combo[port] = false;
        }
        if (select_to_game || static_cast<Sint32>(select_tap_until[port] - now) > 0) pressed |= kSelect;
        if (sel && st) pressed &= ~kStart;
        const auto trigger = [&](SDL_GameControllerAxis a, std::uint16_t bit, std::uint8_t &pressure) {
            const int v = SDL_GameControllerGetAxis(pad, a);
            if (v <= 2000 || (pressed & bit)) return;
            pressed |= bit;
            pressure = static_cast<std::uint8_t>(std::max(1, v * 255 / 32767));
        };
        for (int slot = 0; slot < pcsettings::kPadButtons; ++slot) {
            const int from = map[static_cast<std::size_t>(slot)];
            if (from != pcsettings::kLeftTrigger && from != pcsettings::kRightTrigger) continue;
            std::uint8_t unused = 0xFF;
            trigger(from == pcsettings::kLeftTrigger ? SDL_CONTROLLER_AXIS_TRIGGERLEFT : SDL_CONTROLLER_AXIS_TRIGGERRIGHT, kMapped[slot],
                    kMapped[slot] == kL2 ? l2 : kMapped[slot] == kR2 ? r2 : unused);
        }
        stick(pad, SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, lx, ly);
        stick(pad, SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY, rx, ry);
    }
    if (port == 0 && g_free.mode) rx = ry = 0x80;  // the right stick turns the view instead
    if (any_menu_open() || false) g_block_input[port] = true;
    if (g_block_input[port]) {
        if (!pressed) g_block_input[port] = false;  // all let go: from the next pass on the game gets this port again
        pressed = 0;
        lx = ly = rx = ry = 0x80;
        l2 = r2 = 0xFF;
    } else {
        rumble(port);  // while the game waits its rumble is not sent again, so it stops after 200 ms
    }
    static std::uint64_t last[4] = {~0ull, ~0ull, ~0ull, ~0ull};
    const std::uint64_t state = pressed | (static_cast<std::uint64_t>(rx) << 16) | (static_cast<std::uint64_t>(ry) << 24) | (static_cast<std::uint64_t>(lx) << 32) |
                                (static_cast<std::uint64_t>(ly) << 40) | (static_cast<std::uint64_t>(l2) << 48) | (static_cast<std::uint64_t>(r2) << 56);
    if (state == last[port]) return;
    last[port] = state;
    if (g_pad_log) {
        static const char *const kNames[16] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                               "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
        std::string names;
        for (int i = 0; i < 16; ++i)
            if (pressed & (1u << i)) names += std::string(" ") + kNames[i];
        std::fprintf(stderr, "[pad] frame %llu port %d buttons %04X%s, left stick %u %u, right stick %u %u, l2 %u r2 %u\n",
                     static_cast<unsigned long long>(ps2::frames_run()), port + 1, pressed, names.empty() ? " none" : names.c_str(), lx, ly, rx, ry,
                     pressed & kL2 ? l2 : 0, pressed & kR2 ? r2 : 0);
    }
    ps2::set_pad_pressure(8, l2, port);
    ps2::set_pad_pressure(9, r2, port);
    ps2::set_pad_buttons(pressed, port);
    ps2::set_pad_axis(0, rx, port);
    ps2::set_pad_axis(1, ry, port);
    ps2::set_pad_axis(2, lx, port);
    ps2::set_pad_axis(3, ly, port);
}

// keys.ini with some lines changed (`change` maps the file's text to the new text, e.g. with keymap::with_look), the other lines as they are
void rewrite_keys_file(const std::function<std::string(const std::string &)> &change, const char *what) {
    if (g_keys_path.empty()) return;
    std::string text;
    if (std::FILE *f = ps2::os::open(g_keys_path, "rb")) {
        char buffer[4096];
        std::size_t n;
        while ((n = std::fread(buffer, 1, sizeof buffer, f)) > 0) text.append(buffer, n);
        std::fclose(f);
    } else {
        text = keymap::default_file_text();
    }
    text = change(text);
    if (std::FILE *out = ps2::os::open(g_keys_path, "wb")) {
        std::fwrite(text.data(), 1, text.size(), out);
        std::fclose(out);
        remember_keys_time();
    } else {
        std::fprintf(stderr, "[keys] cannot write %s: the %s is kept until the game closes\n", g_keys_path.c_str(), what);
    }
}

// F2: the next look (step -1: the one before, from the quick menu). The title says which one, and the choice goes into keys.ini (the
// other lines of the file stay as they are).
void cycle_look(int step = 1) {
    if (ps2::gs::backend_on()) {  // PCSX2's renderer has no such looks
        g_notice_text = "Picture look (F2): not with this renderer";
        g_notice_until = SDL_GetTicks() + 4000;
        refresh_title();
        return;
    }
    g_look = (g_look + step + keymap::kLookCount) % keymap::kLookCount;
    g_keys.look = g_look;
    apply_video_options();
    g_notice_text = std::string("Picture look (F2): ") + keymap::look_name(g_look);
    g_notice_until = SDL_GetTicks() + 4000;
    refresh_title();
    std::fprintf(stderr, "[video] picture look %d: %s\n", g_look, keymap::look_name(g_look));
    if (g_look_forced) return;
    rewrite_keys_file([](const std::string &t) { return keymap::with_look(t, g_look); }, "look");
}

// --- the quick menu ---

void apply_display_settings();
void update_display_aspect();

void toggle_fullscreen() {
    if (pcsettings::player_mode()) {
        pcsettings::Settings &s = pcsettings::current();
        s.display = s.display == pcsettings::kWindowed ? pcsettings::kBorderless : pcsettings::kWindowed;
        apply_display_settings();
        pcsettings::save();
        return;
    }
    const bool full = SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN;
    SDL_SetWindowFullscreen(g_window, full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
}

void window_pixels(int &w, int &h) {
    w = h = 0;
    if (g_renderer) SDL_GetRendererOutputSize(g_renderer, &w, &h);
    else SDL_GetWindowSizeInPixels(g_window, &w, &h);
}

void menu_paint(bool show_again);

// F7, L1 + R3: Gameplay > Camera without opening the settings
void switch_camera() {
    pcsettings::Settings &s = pcsettings::current();
    s.third_person = !s.third_person;
    pcsettings::save();
    std::fprintf(stderr, "[camera] %s\n", s.third_person ? "third person" : "the game's own");
}

double screen_hz();
std::uint32_t interpolation_steps();
void apply_interpolation();
void apply_vsync();

// The target time between shown pictures during speed-up, based on the display refresh. On a
// fast screen, halve the rate until it is at most 90 Hz (a 144 Hz screen targets 72 pictures/s).
void note_speedup_gap() {
    double hz = screen_hz();
    while (hz > 90.0) hz /= 2.0;
    g_speedup_gap.store(static_cast<std::uint64_t>(static_cast<double>(SDL_GetPerformanceFrequency()) / hz), std::memory_order_relaxed);
}

// Skip Arts (Settings > Gameplay): one press of L3 (the pad's, or the keys keys.ini gives L3: X) skips the turn being played in a battle, or
// the story scene; held, it goes on with the turns after it, and a second press stops it. Meanwhile the game runs kSkipSpeed times as fast, its
// sound is dropped and a picture is shown once per screen refresh. The game's own code runs every frame as it always does, so
// damage, healing, status, turn order, rewards and story flags are exactly those of a normal run, and the turn or the scene
// ending is back to normal speed at once: nothing can be left half-skipped. Off (the default): L3 does nothing more.
constexpr int kSkipSpeed = 16;
std::atomic<bool> g_skipping{false};
// Battle Speed (Settings > Gameplay): 2 or 3 while a battle plays out, 1 elsewhere and while the game waits for a command or target,
// so menus and inputs keep their own pace. Like Skip Arts it only runs the game's frames faster.
std::atomic<int> g_battle_speed{1};
int current_speed() {
    if (g_skipping.load(std::memory_order_relaxed)) return kSkipSpeed;
    return std::max(g_speedup.load(std::memory_order_relaxed), g_battle_speed.load(std::memory_order_relaxed));
}

void toggle_speedup() {
    const int speed = g_speedup.load(std::memory_order_relaxed) > 1 ? 1 : kSpeedup;
    note_speedup_gap();
    g_speedup.store(speed, std::memory_order_relaxed);
    if (pcsettings::standalone().on) apply_vsync();  // also applies the interpolation
    else apply_interpolation();
    if (g_pipe && speed <= 1) g_pipe->flush();  // no fast-forwarded sound left over after it
    g_note_text = speed > 1 ? "Speed-up " + std::to_string(speed) + "x" : "Normal speed";
    g_save_note = false;
    g_note_until = SDL_GetTicks() + 1500;
    menu_paint(false);
    std::fprintf(stderr, "[speed] %s at frame %llu\n", speed > 1 ? ("speed-up " + std::to_string(speed) + "x").c_str() : "normal speed",
                 static_cast<unsigned long long>(ps2::frames_run()));
}

// --- the settings menu of a standalone game (host/settings.hpp): what it shows, and what its entries change ---

// the inner resolution the settings ask for (Resolution, and SSAA), used at once
void apply_inner_scale(const pcsettings::Settings &s) {
    const int scale = pcsettings::inner_scale(s);
    if (scale != static_cast<int>(ps2::video_scale())) {
        ps2::set_video_scale(static_cast<std::uint32_t>(scale));
        g_scale_now = g_scale_next = scale;
    }
}

// The party's names as the game has them (standalone.ini party_names), with those written since the menu opened
std::vector<std::string> party_names() {
    const pcsettings::Standalone &st = pcsettings::standalone();
    std::vector<std::string> names;
    for (unsigned i = 0; i < st.party_name_count; ++i) {
        if (const auto at = g_new_names.find(static_cast<int>(i)); at != g_new_names.end()) {
            names.push_back(at->second);
            continue;
        }
        char name[32] = {};
        if (!ps2::read_ee(st.party_name_address + i * st.party_name_stride, name, st.party_name_chars)) break;
        std::string shown;
        for (unsigned j = 0; j < st.party_name_chars && name[j]; ++j) shown += name[j] >= 32 && name[j] <= 126 ? name[j] : '?';
        names.push_back(shown);
    }
    return names;
}

// The letters a name can have: the game's own name entry has these among its own (plus accented letters and symbols ours does not)
constexpr std::string_view kNameLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 .,:;!?'+-=&()";

#ifndef __ANDROID__
std::future<updates::Result> g_update_check;
std::string g_update_status = "Not checked";
bool g_checking_dev = false;
bool g_update_available = false;  // the last check found a newer version: the title screen shows "New update available" and its button

void check_for_updates() {
    g_update_status = "Checking...";
    if (g_update_check.valid()) return;
    g_checking_dev = pcsettings::current().dev_updates;
    const auto &st = pcsettings::standalone();
    // PS2_FAKE_UPDATE=<status>: tests: the check finds that update at once, without the network (the title's notice and button)
    if (const std::string fake = ps2::os::env("PS2_FAKE_UPDATE"); !fake.empty()) {
        g_update_check = std::async(std::launch::async, [fake] { return updates::Result{fake, true}; });
        return;
    }
    g_update_check = std::async(std::launch::async, updates::check, g_checking_dev, st.source_tag, st.source_commit);
}

// The title screen's Update button (and U, Select, a click): the update's download page in the browser, the existing way to update (the
// releases are source: the player builds the new one with their disc, or RecompLauncher does it). A note says what happened, and where
// to get the update when no browser could be opened.
void open_update_page(const char *from) {
    const char *url = updates::source_page(pcsettings::current().dev_updates);
    const bool opened = SDL_OpenURL(url) == 0;
    std::fprintf(stderr, "[updates] %s: %s %s%s%s\n", from, opened ? "opened" : "could not open", url, opened ? "" : ": ", opened ? "" : SDL_GetError());
    if (!opened) g_update_status = "Could not open browser";
    g_note_text = opened ? "Opened the download page in your browser. Build the new version with your disc"
                         : std::string("Could not open your browser. Get the update at ") + url;
    g_save_note = false;
    g_note_until = SDL_GetTicks() + (opened ? 6000 : 12000);
    g_start_note = false;
    menu_paint(false);
}

// "Saving to: <file>" over the picture while the game saves to the memory card, then "Saved to: <file>" for a moment once the file is
// written. The path is the card file the runtime writes (ps2::memory_card_activity: the --memcard file, or the fresh card beside it
// when that one could not be used), so it is always where the save goes. A save is "going on" from the game's first change to the card
// until the file is written (50 frames after its last change). Other notes are left alone; the menus' own pictures come first.
std::string save_note_path(std::string path) {
    if (const char *home = std::getenv(
#ifdef _WIN32
            "USERPROFILE"
#else
            "HOME"
#endif
        ); home && *home && path.rfind(home, 0) == 0 && path.size() > std::strlen(home) && (path[std::strlen(home)] == '/' || path[std::strlen(home)] == '\\'))
        path = "~" + path.substr(std::strlen(home));
    for (char &ch : path)
        if (static_cast<unsigned char>(ch) < 0x20 || static_cast<unsigned char>(ch) > 0x7E) ch = '?';  // the note's font is ASCII
    constexpr std::size_t kMost = 60;  // longer: the start goes, the file's name stays (the note is drawn larger the shorter it is)
    if (path.size() > kMost) path = "..." + path.substr(path.size() - (kMost - 3));
    return path;
}
void poll_save_note() {
    static std::uint64_t written_seen = 0;
    static bool saving = false;
    const ps2::MemoryCardActivity card = ps2::memory_card_activity();
    const bool written = card.files_written != written_seen;
    written_seen = card.files_written;
    if (card.file.empty()) return;
    const bool mine = g_save_note || g_note_text.empty();
    std::string text;
    Uint32 for_ms = 0;
    if (card.unsaved) {
        if (!saving) std::fprintf(stderr, "[mc] saving to %s\n", card.file.c_str());
        saving = true;
        text = "Saving to: " + save_note_path(card.file);
        for_ms = 1500;  // kept up while the save goes on
    } else if (written && saving) {
        saving = false;
        text = "Saved to: " + save_note_path(card.file);
        for_ms = 2500;
    } else {
        return;  // (saving stays set until the file is written: the card is marked written just before the file is)
    }
    if (!mine || any_menu_open()) return;
    const bool changed = g_note_text != text;
    g_note_text = text;
    g_note_until = SDL_GetTicks() + for_ms;
    g_save_note = true;
    g_start_note = false;
    if (changed) menu_paint(false);
}

// RetroAchievements (host/achievements.hpp): its notes (unlocks, sign-in) one at a time, each for 5 s, never over a menu or another note
void poll_achievements() {
#ifdef PS2_RETROACHIEVEMENTS
    achievements::idle();
    if (any_menu_open() || (!g_note_text.empty() && SDL_GetTicks() < g_note_until)) return;
    std::string text;
    if (!achievements::next_note(text)) return;
    g_note_text = text;
    g_save_note = false;
    g_start_note = false;
    g_note_until = SDL_GetTicks() + 5000;
    menu_paint(false);
#endif
}

void poll_updates() {
    if (!g_update_check.valid() || g_update_check.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const auto result = g_update_check.get();
    if (g_checking_dev != pcsettings::current().dev_updates) {
        check_for_updates();
        return;
    }
    g_update_status = result.status;
    g_update_available = result.available;
    // (no note at start: the title screen shows the update and its button)
    if (result.available || g_menu.is_open()) menu_paint(true);
    std::fprintf(stderr, "[updates] %s: %s\n", g_checking_dev ? "dev" : "stable", result.status.c_str());
}
#endif

// Lang in the party (Settings > Gameplay, GAME_PATCHES.md G9). Legaia 2 keeps the party's order as five character bytes (standalone.ini
// party_order): three in the party, then two in the reserve, 0 is Lang, FF none. This swaps Lang with the
// first reserve member, or back into the first slot. Lang's place (0-2 party, 3-4 reserve), or -1 when there is no party yet.
int lang_place(std::uint8_t order[5]) {
    const unsigned address = pcsettings::standalone().party_order_address;
    if (!address || !ps2::read_ee(address, order, 5)) return -1;
    int at = -1, members = 0;
    for (int i = 0; i < 5; ++i) {
        if (order[i] > 4 && order[i] != 0xFF) return -1;  // not a party (no game loaded)
        if (order[i] != 0xFF) ++members;
        if (order[i] == 0) at = i;
    }
    return members >= 2 ? at : -1;
}

void toggle_lang() {
    std::uint8_t order[5];
    const int at = lang_place(order);
    if (at < 0) return;
    int with = 0;
    if (at < 3) {
        with = -1;
        for (int i = 3; i < 5 && with < 0; ++i)
            if (order[i] != 0xFF) with = i;
        if (with < 0) return;  // nobody in the reserve to take his place
    }
    std::swap(order[at], order[with]);
    ps2::write_ee_later(pcsettings::standalone().party_order_address, std::vector<std::uint8_t>(order, order + 5));
    std::fprintf(stderr, "[settings] Lang %s (party order %02X %02X %02X | %02X %02X)\n", at < 3 ? "to the reserve" : "back in the party", order[0], order[1],
                 order[2], order[3], order[4]);
}

void player_values(quickmenu::Values &v) {
    const pcsettings::Settings &s = pcsettings::current();
#ifndef __ANDROID__
    v.update_channel = s.dev_updates ? "Dev build" : "Stable";
    v.update_status = g_update_status;
#endif
    v.resolution = pcsettings::resolution_name(s.resolution);
    if (s.renderer_now == pcsettings::kRendererSoftware) v.resolution += " (1x software)";
    else v.resolution += " (" + std::to_string(pcsettings::inner_scale(s)) + "x render)";
    v.display_mode = s.display == pcsettings::kWindowed ? "Windowed" : s.display == pcsettings::kBorderless ? "Borderless (desktop)" : "Full screen";
    v.widescreen = s.widescreen;
    v.fill = s.fill;
    v.ultrawide = s.ultrawide;
    v.vsync = s.vsync;
    v.hints = s.hints;
    {
        int w = 0, h = 0;
        window_pixels(w, h);
        (void)w;
        const double shown = quickmenu::shown_menu_scale();
        v.menu_size = s.menu_size > 0 ? pcsettings::menu_size_text(shown) + "x" : "Auto (" + pcsettings::menu_size_text(std::round(shown * 4) / 4) + "x)";
    }
    v.button_icons = s.xbox_icons ? "Xbox" : "PlayStation";
    if (s.xbox_icons != s.xbox_icons_now) v.button_icons += " (next start)";
    v.volume = s.volume;
    v.anti_blur = s.anti_blur;
    v.renderer = pcsettings::renderer_label(s.renderer);
    v.look = keymap::look_name(s.look & ~1);  // smooth edges is shown under Anti-aliasing, FSR on its own line
    v.fsr = s.fsr;
    v.antialias.clear();
    const auto add_aa = [&v](bool on, const char *name) {
        if (on) v.antialias += (v.antialias.empty() ? "" : " + ") + std::string(name);
    };
    add_aa(s.ssaa, "SSAA");
    add_aa(s.taa, "TAA");
    add_aa(g_look & 1, "FXAA");
    if (v.antialias.empty()) v.antialias = "Off";
    // the inner resolution is already at its most (4x, KNOWN_ISSUES B1) from 1080p up: SSAA adds nothing there, and the menu says so
    if (s.taa && !g_gpu_present) v.antialias += " (TAA: GPU only)";
    else if (s.taa && ps2::gs::backend_on() && !ps2::gs::backend_effects()) v.antialias += " (no TAA here)";  // the Fast renderer with Direct3D
    else if (s.ssaa && s.fsr) v.antialias += " (no SSAA: FSR)";
    else if (s.ssaa && pcsettings::scale_for(s.resolution) >= 4) v.antialias += " (max here)";
    if (s.renderer != s.renderer_now) v.renderer += " (next start)";
    else if (s.renderer == pcsettings::kRendererFast && !ps2::gs::backend_on()) v.renderer += " (did not start)";
    v.random_encounters = !s.no_random_encounters;
    v.always_escape = s.always_escape;
    v.skip_arts = s.skip_arts;
    v.party_switch = s.party_switch;
    v.battle_speed = std::to_string(s.battle_speed) + "x";
    v.rainbow_lang = s.rainbow_lang;
    v.exp_multiplier = pcsettings::exp_multiplier_text(s.exp_multiplier_tenths) + "x";
    v.party_size = s.party_size >= 3 ? "3 (all)" : s.party_size == 2 ? "2" : "1 (solo)";
    v.solo_battles = s.party_size == 1 ? "On" : "Off";
    v.duo_battles = s.party_size == 2 ? "On" : "Off";
    v.names = party_names();
    {
        std::uint8_t order[5];
        const int at = lang_place(order);
        v.lang_party = at < 0 ? "" : at < 3 ? "In the party" : "In the reserve";
    }
    v.name_edit = g_name_edit;
    if (g_menu.on_debug_page()) {
        if (cheats::available(pcsettings::standalone().serial)) {
            for (const cheats::Row &r : cheats::rows()) v.debug_rows.push_back({r.name, r.value, r.section});
            v.debug_help = cheats::help(g_menu.debug_row());
            v.debug_note = g_debug_note;
            v.debug_number = g_debug_number;
        } else v.debug_note = "Nothing here for this game";
    }
    v.texture_filter = pcsettings::kTextureFilters[s.texture_filter].label;
    if (s.renderer == pcsettings::kRendererSoftware) v.texture_filter += " (GPU required)";
    else if (s.texture_filter != s.texture_filter_now || s.renderer_now == pcsettings::kRendererSoftware)
        v.texture_filter += " (next start)";
    v.hd_textures = s.hd_textures ? "On" : "Off";
    if (s.hd_textures && s.renderer == pcsettings::kRendererSoftware) v.hd_textures += " (GPU required)";
    else if (s.hd_textures != s.hd_textures_now) v.hd_textures += " (next start)";
    if (!s.smooth_motion) v.smooth_motion = "Off";
    else if (!g_gpu_present) v.smooth_motion = "On (GPU required)";
    else if (!s.vsync) v.smooth_motion = "On (needs VSync)";
    else if (!interpolation_steps()) v.smooth_motion = "On (needs a 120 Hz screen)";
    else v.smooth_motion = "On (" + std::to_string(static_cast<int>(screen_hz() + 0.5)) + " Hz)";
    v.camera_mode = s.third_person ? "Third person" : "Game";
    v.native_loading = s.native_loading;
    v.ambient_occlusion = !s.ambient_occlusion ? "Off" : g_gpu_present ? "On" : "On (GPU required)";
    v.depth_of_field = !s.depth_of_field ? "Off" : g_gpu_present ? "On" : "On (GPU required)";
    v.real_time_lighting = !s.real_time_lighting ? "Off" : g_gpu_present ? "On" : "On (GPU required)";
    // Voices (host/undub.cpp): the Japanese disc is looked for at the start, and the game reads its file index once, so a change waits
    v.voices = s.japanese_voices ? "Japanese" : "English";
    v.voices_need_disc = s.japanese_voices && s.japanese_disc.empty();
    if (v.voices_need_disc) v.voices += " (no Japanese disc)";
    else if (s.japanese_voices != s.japanese_voices_now) v.voices += " (next start)";
    v.sharp_now = g_sharp_now;
    v.sharp_next = g_sharp_next;
    v.controller.clear();
    v.pad_style = 0;
    for (SDL_GameController *pad : g_pads)
        if (pad) {
            const char *name = SDL_GameControllerName(pad);
            v.controller = name ? name : "connected";
            switch (SDL_GameControllerGetType(pad)) {
            case SDL_CONTROLLER_TYPE_XBOX360: case SDL_CONTROLLER_TYPE_XBOXONE: v.pad_style = 1; break;
            case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: v.pad_style = 2; break;
            default: v.pad_style = 0; break;
            }
            break;
        }
}

// The shape the picture is shown at in 16:9 mode (ps2/video.hpp): the window's own with "Fill window" (the game's widescreen patch
// and the 16:9 UI follow it, so a window wider than 16:9 has no black sides), else 16:9. Called whenever the window changes size.
void update_display_aspect() {
    if (!pcsettings::standalone().on) return;
    const pcsettings::Settings &s = pcsettings::current();
    float shape = s.widescreen && s.ultrawide ? 64.0f / 27.0f : 16.0f / 9.0f;
    int w = 0, h = 0;
    if (s.widescreen && s.fill && g_window) SDL_GetWindowSizeInPixels(g_window, &w, &h);
    if (w > 0 && h > 0) shape = static_cast<float>(w) / static_cast<float>(h);
    if (std::fabs(shape - ps2::display_aspect()) > 0.001f) {
        ps2::set_display_aspect(shape);
        std::fprintf(stderr, "[settings] picture shape %.3f (%s)\n", static_cast<double>(ps2::display_aspect()), s.widescreen && s.fill ? "the window's" : s.ultrawide ? "21:9" : "16:9");
    }
}

// The window's size for the chosen resolution and picture shape in a window, or the screen's mode in full screen. Borderless covers the
// desktop at its own size (the picture is drawn at the chosen inner resolution and scaled to it).
void apply_display_settings() {
    const pcsettings::Settings &s = pcsettings::current();
    const pcsettings::Resolution &r = pcsettings::kResolutions[s.resolution];
#if defined(PS2_GPU) && !defined(__ANDROID__)
    // the picture is drawn at the resolution, and stretched when the window is bigger (borderless or fullscreen on a bigger screen)
    ps2::gs::gpu::set_output_size(static_cast<std::uint32_t>(r.width), static_cast<std::uint32_t>(r.height));
#endif
    if (s.display == pcsettings::kBorderless) {
        SDL_SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN_DESKTOP);
    } else if (s.display == pcsettings::kFullscreen) {
        SDL_DisplayMode want{}, got{};
        want.w = r.width;
        want.h = r.height;
        if (SDL_GetClosestDisplayMode(SDL_GetWindowDisplayIndex(g_window), &want, &got)) SDL_SetWindowDisplayMode(g_window, &got);
        SDL_SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN);
    } else {
        SDL_SetWindowFullscreen(g_window, 0);
        // the window's inside at the resolution's height and the picture's shape, smaller when the desktop has no room for it
        int h = r.height, w = s.widescreen ? (s.ultrawide && !s.fill ? h * 64 / 27 : h * 16 / 9) : h * 4 / 3;
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(g_window), &usable) == 0 && usable.w > 0 && usable.h > 0) {
            const double fit = std::min({1.0, usable.w * 0.95 / w, usable.h * 0.92 / h});
            w = static_cast<int>(w * fit);
            h = static_cast<int>(h * fit);
        }
        SDL_SetWindowSize(g_window, w, h);
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(SDL_GetWindowDisplayIndex(g_window)),
                              SDL_WINDOWPOS_CENTERED_DISPLAY(SDL_GetWindowDisplayIndex(g_window)));
    }
    std::fprintf(stderr, "[settings] display %s, %s, %s\n", pcsettings::display_mode_name(s.display), pcsettings::resolution_name(s.resolution).c_str(),
                 s.widescreen ? "16:9" : "4:3");
}

// Smooth motion (Settings > Graphics, frame_interp.inc): in-between pictures when the screen refreshes 2, 3 or 4 times per game frame
// (120 Hz takes one, 240 Hz three; 144 Hz one). None while the speed-up runs or without vsync, whose wait for the screen paces them.
double screen_hz() {
    SDL_DisplayMode mode{};
    return g_window && SDL_GetWindowDisplayMode(g_window, &mode) == 0 && mode.refresh_rate > 0 ? mode.refresh_rate : 60.0;
}

std::uint32_t interpolation_steps() {
    // PS2_SMOOTH_STEPS=<1 to 3>: as if the screen were that much faster, to test without one (a real 60 Hz window then slows the game down)
    static const int forced = [] { const char *n = std::getenv("PS2_SMOOTH_STEPS"); return n ? std::clamp(std::atoi(n), 0, 3) : 0; }();
    if (forced) return static_cast<std::uint32_t>(forced);
    const double game = ps2::g_options.pal ? 50.0 : 59.94;
    return static_cast<std::uint32_t>(std::clamp(static_cast<int>(screen_hz() / game + 0.1) - 1, 0, 3));
}

void apply_interpolation() {
    const pcsettings::Settings &s = pcsettings::current();
    ps2::set_video_effects((s.ambient_occlusion ? 1u : 0u) | (s.depth_of_field ? 2u : 0u) | (s.real_time_lighting ? 4u : 0u) | (s.taa ? 8u : 0u));
#ifdef PS2_GPU
    const bool on = g_gpu_present && s.smooth_motion && s.vsync && current_speed() <= 1;
    if (g_gpu_present) ps2::gs::gpu::set_interpolation(on ? interpolation_steps() : 0);
    ps2::gs::set_backend_between(on ? interpolation_steps() : 0);
#endif
}

// VSync follows the player's setting during speed-up too, so the picture does not tear while it runs: set_vsync then uses Mailbox
// (tear-free without waiting for each refresh) where the driver offers it. With VSync off, speed-up prefers Immediate to Mailbox:
// even a Mailbox acquire can hold up the game while the compositor returns a buffer.
void apply_vsync() {
    const bool fast = current_speed() > 1;
    const bool on = pcsettings::current().vsync;
#ifdef PS2_GPU
    if (g_gpu_present) ps2::gs::gpu::set_vsync(on, fast);
#endif
    ps2::gs::set_backend_vsync(on, fast);
    if (g_renderer) SDL_RenderSetVSync(g_renderer, on ? 1 : 0);
    apply_interpolation();
}

// left/right (step -1/1) or Enter (1) on an entry of the settings menu; every change is used at once and written to settings.ini
void player_command(quickmenu::Command c, int step) {
    using quickmenu::Command;
    pcsettings::Settings &s = pcsettings::current();
    const auto cycle = [&](int value, int count) { return (value + step % count + count) % count; };
    switch (c) {
    case Command::resolution: {
        const std::vector<int> offered = pcsettings::offered_resolutions();
        const auto at = std::find(offered.begin(), offered.end(), s.resolution);
        const int index = at == offered.end() ? 0 : static_cast<int>(at - offered.begin());
        s.resolution = offered[static_cast<std::size_t>(cycle(index, static_cast<int>(offered.size())))];
        apply_inner_scale(s);
        apply_display_settings();
        break;
    }
    case Command::aspect:
        // 4:3 -> 16:9 -> 21:9 -> Fill window -> 4:3 (left goes the other way)
        {
            int mode = !s.widescreen ? 0 : s.fill ? 3 : s.ultrawide ? 2 : 1;
            mode = (mode + (step >= 0 ? 1 : 3)) % 4;
            s.widescreen = mode != 0;
            s.fill = mode == 3;
            s.ultrawide = mode == 2;
        }
        ps2::g_options.widescreen = s.widescreen;
        update_display_aspect();  // the picture's shape at once; the game's own patches follow at the next vertical blank (--aspect-flag)
        if (s.display == pcsettings::kWindowed) apply_display_settings();
        break;
    case Command::display_mode:
        s.display = cycle(s.display, pcsettings::kDisplayModeCount);
        apply_display_settings();
        break;
    case Command::vsync:
        s.vsync = !s.vsync;
        apply_vsync();
        break;
    case Command::button_icons:
        s.xbox_icons = !s.xbox_icons;  // the game uploads its icons once a scene: used from the next start
        break;
    case Command::menu_size: {  // quarter steps from the size shown, up to the largest that fits; past that, back to Auto
        const double now = std::round(quickmenu::shown_menu_scale() * 4) / 4, largest = std::floor(quickmenu::largest_menu_scale() * 4) / 4;
        if (step > 0) s.menu_size = now + 0.25 > largest + 0.001 ? 0.0 : now + 0.25;
        else s.menu_size = s.menu_size <= 0.0 ? largest : std::max(1.0, now - 0.25);
        quickmenu::set_menu_size(s.menu_size);
        break;
    }
    case Command::button_hints:
        s.hints = !s.hints;
        g_touch_picture.width = 0;  // painted again (touch_paint)
        break;
    case Command::look:
        // Filtering goes through Crisp, Soft and Sharp (looks 0, 2, 4); smooth edges (bit 0) is Anti-aliasing's FXAA and stays. With FSR
        // on the choice is kept for when it is turned off
        s.look = cycle(s.look / 2, 3) * 2 + (s.look & 1);
        g_look = pcsettings::effective_look(s);
        ps2::set_video_options(static_cast<std::uint32_t>(g_look));
        break;
    case Command::fsr:
        s.fsr = !s.fsr;
        g_look = pcsettings::effective_look(s);
        ps2::set_video_options(static_cast<std::uint32_t>(g_look));
        apply_inner_scale(s);
        break;
    case Command::antialias: {
        // Off, FXAA, TAA, TAA + FXAA, then the same four with SSAA: FXAA is the look's smooth edges (bit 0), TAA the video effect (bit 3,
        // GPU renderer only, and the Fast one only with Vulkan, so passed over without), SSAA raises the inner resolution one step
        int at = (g_look & 1) + (s.taa ? 2 : 0) + (s.ssaa ? 4 : 0);
        do at = cycle(at, 8);
        while ((at & 2) && (!g_gpu_present || (ps2::gs::backend_on() && !ps2::gs::backend_effects())));
        s.look = (s.look & ~1) | (at & 1);
        s.taa = (at & 2) != 0;
        s.ssaa = (at & 4) != 0;
        apply_interpolation();  // the video effects
        g_look = pcsettings::effective_look(s);
        ps2::set_video_options(static_cast<std::uint32_t>(g_look));
        apply_inner_scale(s);
        break;
    }
    case Command::sharp_2d:
        // the 2D filter is read when the graphics start: the menu shows the choice, the next start uses it
        g_sharp_next = cycle(g_sharp_next, 4);
        s.sharp_2d = g_sharp_next;
        break;
    case Command::volume: s.volume = std::clamp(s.volume + (step < 0 ? -1 : 1), 0, 10); break;
    case Command::anti_blur:
        s.anti_blur = !s.anti_blur;
        ps2::set_anti_blur(s.anti_blur);  // the next frame the game draws
        break;
    case Command::random_encounters:
    case Command::always_escape:
    case Command::exp_multiplier:
        if (c == Command::random_encounters) s.no_random_encounters = !s.no_random_encounters;
        else if (c == Command::always_escape) s.always_escape = !s.always_escape;
        else {
            const int rate = s.exp_multiplier_tenths;
            const int increment = (step < 0 ? rate > 10 : rate >= 10) ? 10 : 1;
            s.exp_multiplier_tenths = std::clamp(rate + (step < 0 ? -increment : increment), 0, 100);
        }
        ps2::set_gameplay_assists(pcsettings::standalone().gameplay_flags, s.no_random_encounters, s.always_escape,
                                  s.exp_multiplier_tenths);
        break;
    case Command::skip_arts:
        s.skip_arts = !s.skip_arts;
        break;
    case Command::party_switch:
        s.party_switch = !s.party_switch;
        ps2::set_party_switch(s.party_switch);  // written outside battles: from the next battle
        break;
    case Command::battle_speed:
        s.battle_speed = (s.battle_speed - 1 + (step < 0 ? 2 : 1)) % 3 + 1;  // 1 -> 2 -> 3 -> 1 (Left the other way)
        break;
    case Command::party_size:
        // Enter, a click or Right steps 3 -> 2 -> 1 -> 3 (the default is 3, so counting up from it did nothing); Left goes the other way
        s.party_size = step < 0 ? (s.party_size >= 3 ? 1 : s.party_size + 1) : (s.party_size <= 1 ? 3 : s.party_size - 1);
        ps2::set_party_size(static_cast<unsigned>(s.party_size));  // read by the next battle's setup
        break;
    case Command::solo_battles:
    case Command::duo_battles: {  // the same setting as Party size: on picks 1 or 2, off goes back to 3
        const int size = c == Command::solo_battles ? 1 : 2;
        s.party_size = s.party_size == size ? 3 : size;
        ps2::set_party_size(static_cast<unsigned>(s.party_size));
        break;
    }
    case Command::lang_party: toggle_lang(); break;
    case Command::rainbow_lang:
        s.rainbow_lang = !s.rainbow_lang;
        ps2::set_rainbow(s.rainbow_lang && !pcsettings::standalone().rainbow_palettes.empty());  // the next triangle drawn
        break;
    case Command::voices: s.japanese_voices = !s.japanese_voices; break;
    case Command::texture_filter:
        s.texture_filter = cycle(s.texture_filter, pcsettings::kTextureFilterCount);
        break;
    case Command::hd_textures: s.hd_textures = !s.hd_textures; break;
    case Command::smooth_motion:
        s.smooth_motion = !s.smooth_motion;
        apply_interpolation();
        break;
    case Command::camera_mode:
        s.third_person = !s.third_person;  // third_person_update follows it at the next frame
        break;
    case Command::native_loading:
        s.native_loading = !s.native_loading;
        ps2::disc::set_native_loading(s.native_loading);  // the next read
        break;
    case Command::ambient_occlusion:
        s.ambient_occlusion = !s.ambient_occlusion;
        apply_interpolation();
        break;
    case Command::depth_of_field:
        s.depth_of_field = !s.depth_of_field;
        apply_interpolation();
        break;
    case Command::real_time_lighting:
        s.real_time_lighting = !s.real_time_lighting;
        apply_interpolation();
        break;
    case Command::renderer: {
        // the graphics device is opened when the game starts: the choice is written now and used from the next start
        const std::vector<int> offered = pcsettings::offered_renderers();
        const auto at = std::find(offered.begin(), offered.end(), s.renderer);
        const int index = at == offered.end() ? 0 : static_cast<int>(at - offered.begin());
        s.renderer = offered[static_cast<std::size_t>(cycle(index, static_cast<int>(offered.size())))];
        break;
    }
    default: return;
    }
    pcsettings::save();
}

// How far the menu's resolution goes: the painter's memory for more than 4x would be too large, PCSX2's renderer takes 8.
int max_scale() {
    const ps2::gs::Backend *b = ps2::gs::backend_on() ? ps2::gs::g_backend.load() : nullptr;
    return b ? static_cast<int>(b->max_scale) : 4;
}

// The resolution of now into keys.ini for the next start.
void keep_scale(int scale) {
    g_keys.scale = scale;
    rewrite_keys_file([scale](const std::string &t) { return keymap::with_scale(t, scale); }, "resolution");
}

// The panel to the one who draws the window, nullptr: none.
void show_panel(const quickmenu::Picture *p) {
    const std::uint32_t *rgba = p ? p->rgba.data() : nullptr;
    const std::uint32_t w = p ? static_cast<std::uint32_t>(p->width) : 0, h = p ? static_cast<std::uint32_t>(p->height) : 0;
    const std::uint32_t x = p ? static_cast<std::uint32_t>(p->x) : 0, y = p ? static_cast<std::uint32_t>(p->y) : 0;
    if (const ps2::gs::Backend *b = ps2::gs::backend()) {
        b->overlay(rgba, w, h, x, y);
        return;
    }
#ifdef PS2_GPU
    ps2::gs::gpu::set_overlay(rgba, w, h, x, y);
#endif
}

// Makes the panel (the menu, or the note after it) for the window's size and hands it to the one who draws (or takes it away).
void game_menu_draw(int w, int h);
bool g_game_content = true;  // the game-look menu's page changed since it was drawn (else only its hand and bar move)

// The title screen's SETTINGS row (port/standalone.ini title_extra): the runtime finds the game's menu rows and says where the word goes and
// how bright the game's rows are (ps2::title_extra_place); the word is drawn here over the picture in the game's menu font, as tall as
// the title's own words and as far apart, moved and squeezed as the 16:9 UI moves the menu. With PS2_TITLE_EXTRA_TEXT set the runtime
// draws letters cut from the title's texture instead.
bool g_title_word_on = false;  // poll(): the word is to be shown (the menu up, no menu or note of ours over it, the art read)
quickmenu::Picture g_title_word;
SDL_Rect g_update_button{};  // the title's Update button in window pixels while it is drawn (title_word_draw), else empty
// The program's name under the title's logo, at the end of its subtitle line (the game's frame: 640 pixels, 224 lines; the logo's
// katakana line ends about x 632, line 127, and NEW GAME starts at line 140 in the middle), in the menu font, as tall as the menu's words.
// The version the title shows in its top left corner, over the sky (the logo starts about line 20): the release tag and commit
// build.sh writes into standalone.ini (source_tag, source_commit, the ones the update check compares), "v0.1.9" for a release and
// "dev 1a2b3c4" for a build between them; empty (nothing shown) when the file names neither.
// Under it, the version of the game this program was made from: USA or PAL.
constexpr double kTitleVersionLeft = 20.0, kTitleVersionTop = 2.0, kTitleRowHeight = 13.0;
std::string title_version() {
    const pcsettings::Standalone &st = pcsettings::standalone();
    std::string v;  // in capitals, as the title's words are
    if (!st.source_tag.empty()) v = st.source_tag;
    else if (!st.source_commit.empty()) v = "dev " + st.source_commit.substr(0, 7);
    for (char &ch : v) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return v;
}
// the word onto a picture of the whole window; false when it is not shown
void title_extras_draw(int w, int h, double pic_x, double pic_y, double pic_w, double px, double py, double squeeze, double height,
                       const ps2::TitleExtraPlace &place, quickmenu::Picture &out);

bool title_word_draw(int w, int h, quickmenu::Picture &out) {
    g_update_button = {};
    if (!g_title_word_on) return false;
    const ps2::TitleExtraPlace place = ps2::title_extra_place();
    if (!place.shown || place.alpha <= 0) return false;
    // the game's picture in the window: the largest of its shape that fits, in the middle (as the presenting does)
    const double shape = ps2::g_options.widescreen ? ps2::display_aspect() : 4.0 / 3.0;
    const double pic_h = std::min<double>(w, h * shape) / shape, pic_w = pic_h * shape;
    const double pic_x = (w - pic_w) / 2, pic_y = (h - pic_h) / 2;
    static const bool wide_ui = ps2::os::env("PS2_WIDE_UI") == "1";
    const double squeeze = ps2::g_options.widescreen && wide_ui ? (4.0 / 3.0) / ps2::display_aspect() : 1.0;
    const double px = pic_w / 640.0 * squeeze, py = pic_h / 224.0;
    static std::vector<std::uint32_t> word;
    int ww = 0, wh = 0;
    if (place.texels > 0 && ps2::title_extra_word(word, ww, wh)) {  // the game's own letters: drawn as the game draws its rows (a texel a
        // pixel across, `texels` of them down the row's height), filtered smoothly as the window enlarges them
        const double x0 = pic_x + (320.0 + (place.word_x - 320.0) * squeeze) * pic_w / 640.0, y0 = pic_y + place.y * py;
        const double tx = px, ty = place.height * py / place.texels;  // window pixels a texel
        const int ox0 = std::max(0, static_cast<int>(std::floor(x0))), ox1 = std::min(w, static_cast<int>(std::ceil(x0 + ww * tx)));
        const int oy0 = std::max(0, static_cast<int>(std::floor(y0))), oy1 = std::min(h, static_cast<int>(std::ceil(y0 + wh * ty)));
        const auto at = [&](int x, int y) -> std::uint32_t {
            if (x < 0 || y < 0 || x >= ww || y >= wh) return 0;
            return word[static_cast<std::size_t>(y) * static_cast<std::size_t>(ww) + static_cast<std::size_t>(x)];
        };
        for (int oy = oy0; oy < oy1; ++oy)
            for (int ox = ox0; ox < ox1; ++ox) {
                const double u = (ox + 0.5 - x0) / tx - 0.5, v = (oy + 0.5 - y0) / ty - 0.5;
                const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
                const double fu = u - iu, fv = v - iv;
                double r = 0, g = 0, b = 0, a = 0;  // premultiplied
                const std::uint32_t t[4] = {at(iu, iv), at(iu + 1, iv), at(iu, iv + 1), at(iu + 1, iv + 1)};
                const double k[4] = {(1 - fu) * (1 - fv), fu * (1 - fv), (1 - fu) * fv, fu * fv};
                for (int i = 0; i < 4; ++i) {
                    const double ta = (t[i] >> 24) / 255.0 * k[i];
                    r += (t[i] & 0xFF) * ta, g += ((t[i] >> 8) & 0xFF) * ta, b += ((t[i] >> 16) & 0xFF) * ta, a += ta;
                }
                a *= place.alpha;
                if (a <= 0.002) continue;
                const double shade = place.grey * place.alpha;  // colours premultiplied by the texel alpha already; the vertex colour too
                r *= shade, g *= shade, b *= shade;
                std::uint32_t &d = out.rgba[static_cast<std::size_t>(oy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(ox)];
                const double da = (d >> 24) / 255.0;  // the word under the black of a fade already there
                const double na = da + a * (1 - da);
                const auto mix = [&](double c) { return static_cast<std::uint32_t>(std::clamp(std::lround(c * (1 - da) / na), 0l, 255l)); };
                d = mix(r) | mix(g) << 8 | mix(b) << 16 | static_cast<std::uint32_t>(std::lround(na * 255)) << 24;
            }
        title_extras_draw(w, h, pic_x, pic_y, pic_w, px, py, squeeze, place.height * 0.39 / 0.6875, place, out);
        return true;
    }
    // the title's words: capitals about 6 of their 16-line row's lines tall and 13 pixels apart (NEW GAME, CONTINUE); the font's capitals
    // fill about 11 of its cells' 16 texels
    const double height = place.height * 0.39 / 0.6875, advance = 13.0;
    if (!gamemenu::title_word("SETTINGS", height, advance, px, py, place.grey, place.alpha, 3, g_title_word)) return false;
    const double x = pic_x + (320.0 + (place.x - 320.0) * squeeze) * pic_w / 640.0;
    const double y = pic_y + (place.y + (place.height - height) / 2) * py;
    const int ox = static_cast<int>(std::lround(x)) + g_title_word.x, oy = static_cast<int>(std::lround(y)) + g_title_word.y;
    for (int yy = 0; yy < g_title_word.height; ++yy) {
        const int ty = oy + yy;
        if (ty < 0 || ty >= h) continue;
        for (int xx = 0; xx < g_title_word.width; ++xx) {
            const int tx = ox + xx;
            if (tx < 0 || tx >= w) continue;
            const std::uint32_t s = g_title_word.rgba[static_cast<std::size_t>(yy) * static_cast<std::size_t>(g_title_word.width) + static_cast<std::size_t>(xx)];
            if (!(s >> 24)) continue;
            std::uint32_t &d = out.rgba[static_cast<std::size_t>(ty) * static_cast<std::size_t>(w) + static_cast<std::size_t>(tx)];
            // the word under the black of a fade already there: black alpha d over the word
            const double da = (d >> 24) / 255.0, sa = (s >> 24) / 255.0, na = da + sa * (1 - da);
            const auto mix = [&](int shift) { return static_cast<std::uint32_t>(std::lround(((s >> shift) & 0xFF) * sa * (1 - da) / na)) << shift; };
            d = mix(0) | mix(8) | mix(16) | static_cast<std::uint32_t>(std::lround(na * 255)) << 24;
        }
    }
    title_extras_draw(w, h, pic_x, pic_y, pic_w, px, py, squeeze, height, place, out);
    return true;
}

// A word's picture (gamemenu::title_word) onto the window's picture at window pixel ox, oy: under what is there (the black of a fade
// over it), or over it (on_top: a button's own box under the word)
void title_put(const quickmenu::Picture &word, int ox, int oy, int w, int h, quickmenu::Picture &out, bool on_top = false) {
    for (int yy = 0; yy < word.height; ++yy) {
        const int ty = oy + word.y + yy;
        if (ty < 0 || ty >= h) continue;
        for (int xx = 0; xx < word.width; ++xx) {
            const int tx = ox + word.x + xx;
            if (tx < 0 || tx >= w) continue;
            const std::uint32_t s = word.rgba[static_cast<std::size_t>(yy) * static_cast<std::size_t>(word.width) + static_cast<std::size_t>(xx)];
            if (!(s >> 24)) continue;
            std::uint32_t &d = out.rgba[static_cast<std::size_t>(ty) * static_cast<std::size_t>(w) + static_cast<std::size_t>(tx)];
            const double da = (d >> 24) / 255.0, sa = (s >> 24) / 255.0, na = da + sa * (1 - da);
            const auto mix = [&](int shift) {
                const double src = ((s >> shift) & 0xFF) * sa, dst = ((d >> shift) & 0xFF) * da;
                const double v = on_top ? src + dst * (1 - sa) : src * (1 - da);  // (under: the black of the fade stays black)
                return static_cast<std::uint32_t>(std::clamp(std::lround(v / na), 0l, 255l)) << shift;
            };
            d = mix(0) | mix(8) | mix(16) | static_cast<std::uint32_t>(std::lround(na * 255)) << 24;
        }
    }
}

// The title's own additions in the game's menu font, faded with its rows: the program's name under the logo, and when a newer version
// is out, NEW UPDATE AVAILABLE and under it the game's Triangle icon and UPDATE in the top right corner (Triangle, U or a click:
// open_update_page).
int pad_style_now();
void title_extras_draw(int w, int h, double pic_x, double pic_y, double pic_w, double px, double py, double squeeze, double height,
                       const ps2::TitleExtraPlace &place, quickmenu::Picture &out) {
    const double advance = 13.0;
    const auto to_x = [&](double game_x) { return pic_x + (320.0 + (game_x - 320.0) * squeeze) * pic_w / 640.0; };
    static quickmenu::Picture version, region, notice, label;
    // a word right-aligned at right_x (game pixels), its top at line `top`: where its picture goes (title_put), false without the art
    const auto make = [&](const std::string &text, quickmenu::Picture &word, double right_x, double top, int &ox, int &oy) {
        if (!gamemenu::title_word(gamemenu::font_safe(text), height, advance, px, py, place.grey, place.alpha, 3, word)) return false;
        ox = static_cast<int>(std::lround(to_x(right_x))) - word.x - word.width;
        oy = static_cast<int>(std::lround(pic_y + top * py));
        return true;
    };
    int ox = 0, oy = 0;
    static const std::string version_text = title_version();
    const std::string &serial = pcsettings::standalone().serial;
    static const std::string region_text = ps2::legaia::is_pal(serial) ? "PAL" : ps2::legaia::is_usa(serial) ? "USA" : "";
    // left-aligned at the picture's own left edge: not drawn in with the game's 4:3 art (squeeze), so in widescreen it sits in
    // the corner of the screen rather than above the logo
    const auto left_corner = [&](const std::string &text, quickmenu::Picture &word, double top) {
        if (text.empty() || !make(text, word, 0.0, top, ox, oy)) return;
        title_put(word, static_cast<int>(std::lround(pic_x + kTitleVersionLeft * pic_w / 640.0)) - word.x, oy, w, h, out);
    };
    left_corner(version_text, version, kTitleVersionTop);
    left_corner(region_text, region, kTitleVersionTop + (version_text.empty() ? 0.0 : kTitleRowHeight));
#ifndef __ANDROID__
    if (!g_update_available) return;
    // the corner over the sky, clear of the logo (its top is about line 28): the notice, and under it the button, framed
    // right-aligned at the picture's own right edge, as the version is at its left: the screen's corner in widescreen too
    const auto corner = [&](const quickmenu::Picture &word, double inset) {
        return static_cast<int>(std::lround(pic_x + pic_w - (kTitleVersionLeft + inset) * pic_w / 640.0)) - word.x - word.width;
    };
    // as the title's own rows: capitals in the menu font, and the game's own Triangle icon before UPDATE, as its battle text puts a
    // button's icon before what it does ("<circle> BUTTON DISPLAYS ARTS LIST")
    if (make("NEW UPDATE AVAILABLE", notice, 628.0, kTitleVersionTop, ox, oy)) title_put(notice, corner(notice, 0.0), oy, w, h, out);
    if (!make("UPDATE", label, 622.0, kTitleVersionTop + kTitleRowHeight, ox, oy)) return;
    ox = corner(label, 0.0);
    static quickmenu::Picture icon;
    const double icon_h = height * 1.9;  // the icon a little taller than the capitals, as in the game's text
    int x0 = ox + label.x, y0 = oy + label.y;
    if (gamemenu::button_icon(1, pad_style_now(), icon_h, px, py, place.alpha, 3, icon)) {
        const int ix = ox + label.x - static_cast<int>(std::lround(5.0 * px)) - icon.width;
        const int iy = oy + static_cast<int>(std::lround((height - icon_h) / 2 * py));
        title_put(icon, ix, iy, w, h, out);
        x0 = ix, y0 = std::min(y0, iy);
    }
    title_put(label, ox, oy, w, h, out, true);
    const int x1 = ox + label.x + label.width, y1 = std::max(oy + label.y + label.height, y0 + icon.height);
    g_update_button = {x0, y0, x1 - x0, y1 - y0};
#endif
}

// PS2_MENU_PPM=<folder>: every drawing of the menu and of the title's words as menu_NNN.ppm there, for checking them without a screen (a test
// run's), over black, as the panel is over a dark game picture
void write_menu_picture() {
    static const std::string folder = ps2::os::env("PS2_MENU_PPM");
    if (folder.empty()) return;
    static int number = 0;
    char name[32];
    std::snprintf(name, sizeof name, "/menu_%03d.ppm", number++);
    std::FILE *f = ps2::os::open(folder + name, "wb");
    if (!f) return;
    const quickmenu::Picture &p = g_menu_picture;
    std::fprintf(f, "P6\n%d %d\n255\n", p.width, p.height);
    std::vector<unsigned char> rgb;
    rgb.reserve(p.rgba.size() * 3);
    for (const std::uint32_t px : p.rgba)
        for (const int shift : {0, 8, 16}) rgb.push_back(static_cast<unsigned char>((px >> shift & 0xFF) * (px >> 24) / 255));
    std::fwrite(rgb.data(), 1, rgb.size(), f);
    std::fclose(f);
}

// Party switching (Settings > Gameplay): the battle's Switch Party button, drawn by the GS as one of the game's own command boxes
// (gs.cpp battlebtn), a row under them, only on the round's party menu (SELECT PARTY ACTION: TACTICS, BATTLE, RUN, AUTO), where a
// switch is made at once. L2 (keys.ini's L2 keys) or a click opens the Switch Party menu (gamemenu Page::party).
bool g_party_button_on = false;
std::string g_party_button_text;
SDL_Rect g_party_button{};  // window pixels while drawn
// the button's box in window pixels, from where the GS drew it in the game's page (gs.cpp battlebtn): for a click on it
void party_button_place() {
    g_party_button = {};
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    if (!ps2::gs::battle_button_seen(bx0, by0, bx1, by1)) return;
    int w = 0, h = 0;
    window_pixels(w, h);
    const double shape = ps2::g_options.widescreen ? ps2::display_aspect() : 4.0 / 3.0;
    const double pic_h = std::min<double>(w, h * shape) / shape, pic_w = pic_h * shape;
    const double pic_x = (w - pic_w) / 2, pic_y = (h - pic_h) / 2;
    static const bool wide_ui = ps2::os::env("PS2_WIDE_UI") == "1";
    const double squeeze = ps2::g_options.widescreen && wide_ui ? (4.0 / 3.0) / ps2::display_aspect() : 1.0;
    const auto to_x = [&](double game_x) { return pic_x + (320.0 + (game_x - 320.0) * squeeze) * pic_w / 640.0; };
    const int x0 = static_cast<int>(std::lround(to_x(bx0))), x1 = static_cast<int>(std::lround(to_x(bx1)));
    const int y0 = static_cast<int>(std::lround(pic_y + by0 * pic_h / 224.0)), y1 = static_cast<int>(std::lround(pic_y + by1 * pic_h / 224.0));
    g_party_button = {x0, y0, x1 - x0, y1 - y0};
}

void menu_paint(bool show_again = true) {
    if (show_again) g_menu_redraw = true;
    const double dark = screen_dark();
    static const bool log_title_fade = !ps2::os::env("PS2_FADE_LOG").empty();  // tests: the title's fade, each drawing
    if (log_title_fade && (g_title_leave_at || g_title_back_at))
        std::fprintf(stderr, "[fade] %u ms title dark %.2f%s\n", SDL_GetTicks(), dark, g_title_back_at ? " (back)" : "");
    g_overlay_on = any_menu_open() || !g_note_text.empty() || dark > 0 || (g_title_word_on && ps2::title_extra_place().shown);
    if (!g_overlay_on) {
        if (g_gpu_present) show_panel(nullptr);
        g_touch_picture.width = 0;  // painted again on the next pass (touch_paint), over the game alone
        return;
    }
    int w = 0, h = 0;
    window_pixels(w, h);
    if (g_game.is_open()) {
        game_menu_draw(w, h);
    } else if (g_menu.is_open()) {
        g_scale_now = g_scale_next = static_cast<int>(ps2::video_scale());
        quickmenu::Values v;
        v.look = keymap::look_name(g_look);
        v.renderer = ps2::gs::backend_on() ? "new (PCSX2)" : "classic";
        v.scale_now = g_scale_now;
        v.scale_next = g_scale_next;
        v.scale_locked = false;
        v.sharp_now = g_sharp_now;
        v.sharp_next = g_sharp_next;
        v.sharp_locked = g_sharp_locked;
        v.overscan = g_overscan;
        v.widescreen = ps2::widescreen_wanted();
        v.widescreen_built = ps2::g_options.widescreen_built;
        v.fullscreen = SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN;
        if (g_menu.player()) player_values(v);
        if (g_menu.on_keys_page()) {
            for (int a = 0; a < keymap::kChangeableCount; ++a) v.key_rows.push_back({keymap::action_label(a), keymap::keys_text(g_keys, a)});
            v.key_note = g_key_note;
        }
        g_menu.draw(w, h, v, g_menu_picture);
        write_menu_picture();
    } else if (dark > 0 || g_title_word_on) {  // black over the whole picture as the title goes to or comes from the
        // settings, and the title's SETTINGS word under it
        g_menu_picture.width = w, g_menu_picture.height = h, g_menu_picture.x = g_menu_picture.y = 0;
        g_menu_picture.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), static_cast<std::uint32_t>(std::lround(dark * 255)) << 24);
        if (!title_word_draw(w, h, g_menu_picture) && dark <= 0 && g_note_text.empty()) {
            g_menu_picture.width = 0;  // nothing to show after all
            g_overlay_on = false;
#ifdef PS2_GPU
            if (g_gpu_present) show_panel(nullptr);
#endif
            return;
        }
        write_menu_picture();
        if (!g_note_text.empty()) {  // a note (sign-in, saving) over the title's words, not in their place
            if (g_menu_picture.width == 0) {
                g_menu_picture.width = w, g_menu_picture.height = h, g_menu_picture.x = g_menu_picture.y = 0;
                g_menu_picture.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
            }
            quickmenu::Picture note;
            quickmenu::Menu::draw_note(w, h, g_note_text, note, pcsettings::player_mode());
            for (int y = 0; y < note.height && note.y + y < h; ++y)
                for (int x = 0; x < note.width && note.x + x < w; ++x)
                    g_menu_picture.rgba[static_cast<std::size_t>(note.y + y) * w + note.x + x] = note.rgba[static_cast<std::size_t>(y) * note.width + x];
        }
    } else {
        quickmenu::Menu::draw_note(w, h, g_note_text, g_menu_picture, pcsettings::player_mode());
    }
    // PS2_OVERLAY_PAM=<folder>: tests: the first 400 overlay pictures that are not a menu's (the title's words, notes, fades) as
    // overlay_NNN_<x>_<y>.pam there (RGBA, colours not premultiplied), to check them over a frame capture without a screen
    if (static const std::string folder = ps2::os::env("PS2_OVERLAY_PAM"); !folder.empty() && !any_menu_open()) {
        static int number = 0;
        if (number < 400) {
            char name[64];
            std::snprintf(name, sizeof name, "/overlay_%03d_%d_%d.pam", number++, g_menu_picture.x, g_menu_picture.y);
            if (std::FILE *f = ps2::os::open(folder + name, "wb")) {
                std::fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", g_menu_picture.width, g_menu_picture.height);
                std::fwrite(g_menu_picture.rgba.data(), 4, g_menu_picture.rgba.size(), f);  // R G B A bytes, as the panel is made
                std::fclose(f);
            }
        }
    }
    const quickmenu::Picture &p = g_menu_picture;
    if (g_gpu_present) {
        show_panel(&p);
        return;
    }
    if (!g_renderer) return;
    if (!g_menu_texture || g_menu_texture_w != p.width || g_menu_texture_h != p.height) {
        if (g_menu_texture) SDL_DestroyTexture(g_menu_texture);
        // ABGR8888 is a packed format: red in the low byte of the 32-bit value, as the panel is made
        g_menu_texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, p.width, p.height);
        if (g_menu_texture) SDL_SetTextureBlendMode(g_menu_texture, SDL_BLENDMODE_BLEND);
        g_menu_texture_w = p.width;
        g_menu_texture_h = p.height;
    }
    if (g_menu_texture) SDL_UpdateTexture(g_menu_texture, nullptr, p.rgba.data(), p.width * 4);
}

// the SDL renderer: the panel on top of the game's picture, in window pixels (the game's picture is drawn with a logical size)
void draw_menu_sdl() {
    if (!g_overlay_on || !g_menu_texture) return;
    int lw = 0, lh = 0;
    SDL_RenderGetLogicalSize(g_renderer, &lw, &lh);
    SDL_RenderSetLogicalSize(g_renderer, 0, 0);
    const SDL_Rect place{g_menu_picture.x, g_menu_picture.y, g_menu_picture.width, g_menu_picture.height};
    SDL_RenderCopy(g_renderer, g_menu_texture, nullptr, &place);
    if (lw && lh) SDL_RenderSetLogicalSize(g_renderer, lw, lh);
}

// the last picture once more, with the panel as it is now: the game sends no new ones while it waits
void menu_show_again() {
    g_menu_redraw = false;
    // the game is running and sending pictures: its next one carries the panel (a picture of our own now would race the game's)
    if (!g_menu_hold.load(std::memory_order_acquire) && !g_field_hold.load(std::memory_order_acquire) && SDL_GetTicks() - g_game_shown_ticks.load(std::memory_order_relaxed) < 150) return;
#ifdef PS2_GPU
    if (g_gpu_present) {
        if (const ps2::gs::Backend *b = ps2::gs::backend()) b->present_again();
        else ps2::gs::gpu::present_again();
        return;
    }
#endif
    if (!g_renderer || !g_texture) return;
    SDL_RenderClear(g_renderer);
    SDL_RenderCopy(g_renderer, g_texture, nullptr, nullptr);
    draw_menu_sdl();
    SDL_RenderPresent(g_renderer);
}

// The touch controls over the game while no menu or note is up: handed to the overlay only when their picture changed
void touch_paint() {
    if (g_overlay_on) return;
    const bool hints = pcsettings::current().hints && !touch::visible();
    if (!touch::visible() && !hints && !g_touch_picture.width) return;
    int w = 0, h = 0;
    window_pixels(w, h);
    bool changed = true;
    if (touch::visible()) changed = touch::paint(w, h, g_touch_picture);
    else if (hints) {
        int style = 0;
        for (SDL_GameController *pad : g_pads)
            if (pad) {
                const SDL_GameControllerType type = SDL_GameControllerGetType(pad);
                style = type == SDL_CONTROLLER_TYPE_XBOX360 || type == SDL_CONTROLLER_TYPE_XBOXONE ? 1 : type == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO ? 2 : 0;
                break;
            }
        changed = quickmenu::draw_hint_bar(w, h, style, g_free.mode, g_touch_picture);
    } else g_touch_picture.width = 0;  // hidden: no overlay at all, not a transparent one
    if (!changed) return;
#ifdef PS2_GPU
    if (g_gpu_present) {
        const quickmenu::Picture &p = g_touch_picture;
        if (!p.width) ps2::gs::gpu::set_overlay(nullptr, 0, 0, 0, 0);
        else ps2::gs::gpu::set_overlay(p.rgba.data(), static_cast<std::uint32_t>(p.width), static_cast<std::uint32_t>(p.height), 0, 0);
    }
#endif
}

void open_menu(const char *why) {
    if (g_menu.is_open()) return;
    reload_keys_if_changed();
    g_note_text.clear();
    g_key_note.clear();
    g_new_names.clear();  // the game has written them by now
    g_menu.set_player(pcsettings::player_mode());
    quickmenu::set_menu_size(pcsettings::current().menu_size);
    touch::release_all();  // a button held on the screen must not stay held behind the menu
    g_menu.open();
    g_menu.set_picture_entries(!ps2::gs::backend_on());
    g_menu.set_renderer_entry(ps2::gs::offered_backend() && g_gpu_present);
    g_menu.set_key_rows(keymap::kChangeableCount);
    g_menu_dragging = false;
    g_menu_resizing = false;
    if (g_sizer_cursor) SDL_SetCursor(SDL_GetDefaultCursor()), g_sizer_cursor = false;
    g_menu_opened_ticks = SDL_GetTicks();
    SDL_SetRelativeMouseMode(SDL_FALSE);  // the pointer can click the entries
    SDL_ShowCursor(SDL_ENABLE);
    if (g_notice_text == kStartNotice) {
        g_notice_text.clear();
        refresh_title();
    }
    std::fprintf(stderr, "[menu] the quick menu opens (%s) at frame %llu; the game goes on under it\n", why, static_cast<unsigned long long>(ps2::frames_run()));
    menu_paint();
}

void close_menu(const char *why) {
    g_debug_number.clear();
    if (!g_menu.is_open()) return;
    g_menu.close();
    for (bool &blocked : g_block_input) blocked = true;
    menu_paint();  // takes the panel away (shown at once, before the game's next picture)
    SDL_ShowCursor(SDL_DISABLE);
    apply_mouse_mode();
    g_menu_dragging = false;
    g_menu_resizing = false;
    if (g_sizer_cursor) SDL_SetCursor(SDL_GetDefaultCursor()), g_sizer_cursor = false;
    std::fprintf(stderr, "[menu] the quick menu closes (%s) after %.1f s\n", why, (SDL_GetTicks() - g_menu_opened_ticks) / 1000.0);
}

void close_menu_if_open(const char *why) { close_menu(why); }

void set_notice(const std::string &text) {
    g_notice_text = text;
    g_notice_until = SDL_GetTicks() + 5000;
    refresh_title();
}

// the lines of keys.ini for these buttons, written with the keys now in force (comments and every other line stay as they are)
void write_key_lines(const std::vector<int> &actions) {
    if (actions.empty()) return;
    rewrite_keys_file(
        [&](const std::string &text) {
            std::string out = text;
            for (int a : actions) out = keymap::with_inputs(out, a, g_keys.inputs[a]);
            return out;
        },
        "new keys");
}

// the key card's and the menu's idea of a mouse button
int mouse_input(Uint8 button) {
    switch (button) {
    case SDL_BUTTON_LEFT: return keymap::kMouseLeft;
    case SDL_BUTTON_MIDDLE: return keymap::kMouseMiddle;
    case SDL_BUTTON_RIGHT: return keymap::kMouseRight;
    case SDL_BUTTON_X1: return keymap::kMouseX1;
    case SDL_BUTTON_X2: return keymap::kMouseX2;
    default: return 0;
    }
}

// The keys page waits for a key: the next key or mouse button (wheel too) is the highlighted button's new key. Esc or a controller button
// cancels. Always true for the events that belong to input (nothing reaches the game).
bool capture_event(const SDL_Event &e) {
    int input = 0;
    switch (e.type) {
    case SDL_KEYDOWN:
        if (e.key.repeat) return true;
        if (e.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
            g_menu.stop_capture();
            g_key_note = "Nothing changed.";
            menu_paint();
            return true;
        }
        input = e.key.keysym.scancode;
        break;
    case SDL_MOUSEBUTTONDOWN: input = mouse_input(e.button.button); break;
    case SDL_MOUSEWHEEL: input = e.wheel.y > 0 ? keymap::kWheelUp : e.wheel.y < 0 ? keymap::kWheelDown : 0; break;
    case SDL_CONTROLLERBUTTONDOWN:
        g_menu.stop_capture();
        g_key_note = "Nothing changed.";
        menu_paint();
        return true;
    case SDL_KEYUP: case SDL_MOUSEBUTTONUP: case SDL_MOUSEMOTION: case SDL_CONTROLLERBUTTONUP: case SDL_CONTROLLERAXISMOTION: return true;
    default: return false;
    }
    if (input == 0) return true;
    std::vector<int> changed;
    std::string message;
    const int action = g_menu.key_row();
    if (!keymap::assign_input(g_keys, action, input, changed, message)) {
        g_key_note = message;  // (it stays waiting)
    } else {
        g_menu.stop_capture();
        g_key_note = message;
        write_key_lines(changed);
        std::fprintf(stderr, "[menu] keys: %s\n", message.c_str());
    }
    menu_paint();
    return true;
}

// The names page takes a name: typed letters (SDL text input) or, on a controller, Up / Down through the letters of the last one, Right
// for one more and Left for one less. Enter or Cross writes it into the game, Esc or Circle leaves it as it was. Always true for the
// events that belong to input (nothing reaches the game).
bool name_event(const SDL_Event &e) {
    const pcsettings::Standalone &st = pcsettings::standalone();
    const std::size_t most = st.party_name_chars;
    const auto finish = [](bool write) {
        const pcsettings::Standalone &st = pcsettings::standalone();
        const int row = g_menu.name_row();
        g_menu.stop_edit();
        SDL_StopTextInput();
        if (write && !g_name_edit.empty()) {
            std::vector<std::uint8_t> bytes(st.party_name_chars + 1, 0);  // the name and the zeros after it
            std::copy(g_name_edit.begin(), g_name_edit.end(), bytes.begin());
            ps2::write_ee_later(st.party_name_address + static_cast<unsigned>(row) * st.party_name_stride, std::move(bytes));
            g_new_names[row] = g_name_edit;
            std::fprintf(stderr, "[menu] character %d is named %s\n", row + 1, g_name_edit.c_str());
        }
        g_name_edit.clear();
        menu_paint();
    };
    const auto letter = [&](int step) {
        if (g_name_edit.empty()) g_name_edit = "A";
        const std::size_t at = kNameLetters.find(g_name_edit.back());
        const int n = static_cast<int>(kNameLetters.size());
        const int now = at == std::string_view::npos ? 0 : (static_cast<int>(at) + step + n) % n;
        g_name_edit.back() = kNameLetters[static_cast<std::size_t>(now)];
    };
    switch (e.type) {
    case SDL_TEXTINPUT:
        for (const char *p = e.text.text; *p; ++p)
            if (g_name_edit.size() < most && kNameLetters.find(*p) != std::string_view::npos) g_name_edit += *p;
        break;
    case SDL_KEYDOWN:
        switch (e.key.keysym.scancode) {
        case SDL_SCANCODE_BACKSPACE: if (!g_name_edit.empty()) g_name_edit.pop_back(); break;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: if (!e.key.repeat) finish(true); return true;
        case SDL_SCANCODE_ESCAPE: if (!e.key.repeat) finish(false); return true;
        default: return true;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (e.cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: letter(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: letter(1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: if (g_name_edit.size() < most) g_name_edit += 'A'; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: if (!g_name_edit.empty()) g_name_edit.pop_back(); break;
        case SDL_CONTROLLER_BUTTON_A: finish(true); return true;
        case SDL_CONTROLLER_BUTTON_B: finish(false); return true;
        default: return true;
        }
        break;
    case SDL_KEYUP: case SDL_TEXTEDITING: case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEMOTION: case SDL_MOUSEWHEEL:
    case SDL_CONTROLLERBUTTONUP: case SDL_CONTROLLERAXISMOTION: return true;
    default: return false;
    }
    menu_paint();
    return true;
}

void menu_command_now(quickmenu::Command c, int step);

// what an entry does; step is -1 or 1 for left and right (Enter and a click go forward). The game runs under the menu, so it is
// stopped at the end of its frame for the change (a setting, a cheat that writes its memory) and goes on right after it. With one
// thread the window's events are taken between the game's frames already.
void menu_command(quickmenu::Command c, int step) {
    static bool inside = false;
    if (!g_threads || inside || c == quickmenu::Command::none) {
        menu_command_now(c, step);
        return;
    }
    inside = true;
    g_menu_hold.store(true, std::memory_order_release);
    const Uint32 start = SDL_GetTicks();
    while (!g_menu_parked.load(std::memory_order_acquire) && SDL_GetTicks() - start < 300) SDL_Delay(1);
    if (!g_menu_parked.load(std::memory_order_acquire)) std::fprintf(stderr, "[menu] the game did not stop within 300 ms; the change is made while it runs\n");
    menu_command_now(c, step);
    g_menu_hold.store(false, std::memory_order_release);
    inside = false;
}

void menu_command_now(quickmenu::Command c, int step) {
    using quickmenu::Command;
    if (g_menu.player() && (c == Command::look || c == Command::sharp_2d || c == Command::resolution || c == Command::aspect ||
                            c == Command::display_mode || c == Command::vsync || c == Command::button_hints || c == Command::button_icons || c == Command::volume || c == Command::renderer ||
                            c == Command::menu_size || c == Command::anti_blur || c == Command::antialias || c == Command::fsr ||
                            c == Command::texture_filter || c == Command::hd_textures || c == Command::smooth_motion || c == Command::ambient_occlusion || c == Command::camera_mode || c == Command::native_loading ||
                            c == Command::depth_of_field || c == Command::real_time_lighting || c == Command::random_encounters || c == Command::always_escape || c == Command::skip_arts || c == Command::battle_speed || c == Command::party_switch || c == Command::lang_party || c == Command::rainbow_lang || c == Command::voices ||
                            c == Command::exp_multiplier || c == Command::party_size || c == Command::solo_battles || c == Command::duo_battles)) {
        player_command(c, step);
        menu_paint();
        return;
    }
    switch (c) {
    case Command::update_channel:
#ifndef __ANDROID__
        pcsettings::current().dev_updates = !pcsettings::current().dev_updates;
        pcsettings::save();
        check_for_updates();
#endif
        break;
    case Command::check_update:
#ifndef __ANDROID__
        check_for_updates();
#endif
        break;
    case Command::debug_settings: g_debug_note.clear(); break;
    case Command::debug_row: {
        if (!g_debug_number.empty()) {
            g_debug_note = cheats::set_number(cheat_row(), static_cast<unsigned>(std::stoul(g_debug_number)));
            if (g_debug_note.empty()) g_debug_number.clear();
            break;
        }
        bool close = false;
        g_debug_note = cheats::choose(cheat_row(), close);
        if (close) {
            close_menu(g_debug_note.c_str());
            close_game_menu(g_debug_note.c_str());
            return;
        }
        break;
    }
    case Command::debug_side: g_debug_note = cheats::side(cheat_row(), step); break;
    case Command::open_update_source:
#ifndef __ANDROID__
        if (SDL_OpenURL(updates::source_page(pcsettings::current().dev_updates)) != 0)
            g_update_status = "Could not open browser";
#endif
        break;
    case Command::display_settings: case Command::graphics_settings: case Command::gameplay_settings:
    case Command::update_settings: case Command::back:
    case Command::none: menu_paint(); return;
    case Command::resume:
        close_menu("Resume");
        close_game_menu("Return to the game");
        return;
    case Command::save:
        close_menu("Quick save");
        g_note_wanted = true;  // the answer ("Saved") is shown over the picture
        ps2::quick_request(ps2::QuickKey::save);
        return;
    case Command::load:
        close_menu("Quick load");
        g_note_wanted = true;
        ps2::quick_request(ps2::QuickKey::load);
        return;
    case Command::renderer:  // two of them: left, right and Enter all mean the other one
        close_menu("Renderer");
        g_note_wanted = true;
        ps2::quick_request(ps2::QuickKey::renderer);
        return;
    case Command::look: cycle_look(step); break;
    case Command::scale:
        g_scale_now = g_scale_next = (static_cast<int>(ps2::video_scale()) - 1 + step + max_scale()) % max_scale() + 1;
        ps2::set_video_scale(static_cast<std::uint32_t>(g_scale_next));
        keep_scale(g_scale_next);
        set_notice("Resolution " + std::to_string(g_scale_next) + "x" +
                   (g_scale_locked ? " (PS2_SCALE still sets the next start)" : ""));
        std::fprintf(stderr, "[menu] resolution switched live to %dx\n", g_scale_next);
        break;
    case Command::sharp_2d:
        if (g_sharp_locked) {
            set_notice("Text and menus are set by PS2_SHARP_2D; remove it to choose here");
            break;
        }
        g_sharp_next = (g_sharp_next + step + 3) % 3;
        g_keys.sharp_2d = g_sharp_next;
        rewrite_keys_file([](const std::string &t) { return keymap::with_sharp_2d(t, g_sharp_next); }, "2D art filter");
        set_notice(std::string("Text and menus: ") + keymap::sharp_2d_word(g_sharp_next) + (g_sharp_next == g_sharp_now ? "" : ", used when the game starts the next time"));
        std::fprintf(stderr, "[menu] 2D art %s for the next start (this run: %s)\n", keymap::sharp_2d_word(g_sharp_next), keymap::sharp_2d_word(g_sharp_now));
        break;
    case Command::overscan: {
        static const char *const kCrop[] = {"off", "3%", "5%", "7%", "10%"};
        g_overscan = (g_overscan + step + kOverscanCount) % kOverscanCount;
        apply_video_options();
        set_notice(std::string("Overscan crop: ") + kCrop[g_overscan]);
        std::fprintf(stderr, "[menu] overscan crop: %s\n", kCrop[g_overscan]);
        break;
    }
    case Command::widescreen: {
        // takes effect at the game's next frame (the 16:9 stretch and the game's widescreen words together; ps2::set_widescreen)
        if (ps2::g_options.widescreen_built) {
            set_notice("Widescreen: 16:9 is built into this game");
            std::fprintf(stderr, "[menu] widescreen: 16:9 is built into this game, not switched\n");
            break;
        }
        const bool on = !ps2::widescreen_wanted();
        ps2::set_widescreen(on);
        g_keys.widescreen = on ? 1 : 0;
        set_notice(std::string("Widescreen: ") + (on ? "16:9" : "4:3"));
        std::fprintf(stderr, "[menu] widescreen %s\n", on ? "on" : "off");
        rewrite_keys_file([on](const std::string &t) { return keymap::with_widescreen(t, on); }, "widescreen setting");
        break;
    }
    case Command::fullscreen: toggle_fullscreen(); break;
    case Command::change_keys: g_key_note.clear(); break;  // (the menu has switched to its keys page)
    case Command::key_edit: g_key_note.clear(); break;     // (the highlighted line waits for a key now)
    case Command::rename: g_name_edit.clear(); break;       // (the menu has switched to its names page)
    case Command::name_edit: {
        // the highlighted line takes the typed letters now (name_event)
        const std::vector<std::string> names = party_names();
        const int row = g_menu.name_row();
        g_name_edit = row < static_cast<int>(names.size()) ? names[static_cast<std::size_t>(row)] : "";
        SDL_StartTextInput();
        break;
    }
    case Command::key_defaults: {
        std::vector<int> changed;
        keymap::restore_default_inputs(g_keys, changed);
        write_key_lines(changed);
        g_key_note = changed.empty() ? "These are the default keys already." : "The default keys are back.";
        std::fprintf(stderr, "[menu] the default keys are back (%zu button%s changed)\n", changed.size(), changed.size() == 1 ? "" : "s");
        break;
    }
    case Command::keys:
        // the menu stays open behind the card (the game keeps holding); the card's own buttons close it when they save or load
        show_key_card("Keys in the quick menu");
        break;
    case Command::resolution: case Command::aspect: case Command::display_mode: case Command::vsync: case Command::button_hints: case Command::button_icons: case Command::volume:
    case Command::menu_size: case Command::anti_blur: case Command::antialias: case Command::fsr: case Command::texture_filter: case Command::hd_textures: case Command::smooth_motion: case Command::ambient_occlusion: case Command::depth_of_field: case Command::camera_mode: case Command::native_loading:
    case Command::real_time_lighting:
    case Command::random_encounters: case Command::always_escape: case Command::skip_arts: case Command::battle_speed: case Command::party_switch: case Command::exp_multiplier: case Command::party_size: case Command::solo_battles: case Command::duo_battles: case Command::lang_party: case Command::rainbow_lang: case Command::voices:
        break;  // the settings menu's (player_command)
    case Command::to_title:
        std::fprintf(stderr, "[menu] Return to title screen: the memory card is written, the game starts again\n");
        restart::g_asked.store(true);
        ps2::flush_memory_card();
        ps2::halt("return to the title screen from the quick menu");
        close_menu("Return to title screen");
        drop_game_menu("Return to title screen");  // the game must not stay held behind the settings it came from
        return;
    case Command::quit:
        std::fprintf(stderr, "[menu] Quit the game: the memory card is written, the game ends\n");
        ps2::flush_memory_card();  // right away, as when the window is closed
        ps2::halt("quit from the quick menu");
        close_menu("Quit the game");
        drop_game_menu("Quit the game");  // a game that waits for the menu must go on to see the halt
        return;
    }
    menu_paint();
}

bool is_help_key(SDL_Scancode k) {
    const std::vector<int> &keys = g_keys.inputs[keymap::Help];
    return std::find(keys.begin(), keys.end(), static_cast<int>(k)) != keys.end();
}

bool is_menu_key(SDL_Scancode k) {
    const std::vector<int> &keys = g_keys.inputs[keymap::Menu];
    return k == SDL_SCANCODE_F1 || std::find(keys.begin(), keys.end(), static_cast<int>(k)) != keys.end();
}

// the pointer in window pixels (events can be in the SDL renderer's logical units; the mouse state is not)
void pointer_pixels(int &px, int &py) {
    int x = 0, y = 0, ww = 1, wh = 1, pw = 0, ph = 0;
    SDL_GetMouseState(&x, &y);
    SDL_GetWindowSize(g_window, &ww, &wh);
    window_pixels(pw, ph);
    px = x * pw / std::max(ww, 1);
    py = y * ph / std::max(wh, 1);
}

#ifndef __ANDROID__
// the pointer is on the title's Update button (title_extras_draw)
bool update_button_hit() {
    int x = 0, y = 0;
    pointer_pixels(x, y);
    const SDL_Point at{x, y};
    return g_update_button.w > 0 && SDL_PointInRect(&at, &g_update_button);
}
#endif

bool menu_pointer_select() {
    int x = 0, y = 0;
    pointer_pixels(x, y);
    return g_menu.select_at(x, y);
}

bool debug_number_event(const SDL_Event &e) {
    if (e.type == SDL_KEYDOWN) {
        const SDL_Scancode key = e.key.keysym.scancode;
        char digit = '\0';
        if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_9) digit = '1' + (key - SDL_SCANCODE_1);
        else if (key >= SDL_SCANCODE_KP_1 && key <= SDL_SCANCODE_KP_9) digit = '1' + (key - SDL_SCANCODE_KP_1);
        else if (key == SDL_SCANCODE_0 || key == SDL_SCANCODE_KP_0) digit = '0';
        if (digit && cheats::number_limit(cheat_row())) {
            if (!e.key.repeat && g_debug_number.size() < 8) {
                g_debug_note.clear();
                if (g_debug_number == "0") g_debug_number.clear();
                g_debug_number += digit;
                g_game_content = true;
                menu_paint();
            }
            return true;
        }
        if (g_debug_number.empty()) return false;
        if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER) {
            if (!e.key.repeat) menu_command(quickmenu::Command::debug_row, 1);
            return true;
        }
        if (key == SDL_SCANCODE_ESCAPE) g_debug_number.clear();
        else if (key == SDL_SCANCODE_BACKSPACE) g_debug_number.pop_back();
        else return true;
        g_debug_note.clear();
        g_game_content = true;
        menu_paint();
        return true;
    }
    if (g_debug_number.empty()) return false;
    switch (e.type) {
    case SDL_CONTROLLERBUTTONDOWN:
        if (e.cbutton.button == SDL_CONTROLLER_BUTTON_A) menu_command(quickmenu::Command::debug_row, 1);
        else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_B) {
            g_debug_number.clear();
            g_debug_note.clear();
            g_game_content = true;
            menu_paint();
        }
        return true;
    case SDL_CONTROLLERAXISMOTION: case SDL_MOUSEMOTION: case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEWHEEL:
        return true;
    default: return false;
    }
}

// Ctrl + the mouse wheel, Ctrl + plus / minus: the menu one size bigger or smaller (from the size it has now, so the first step out of
// Auto is the next size up or down); Ctrl + 0 back to Auto. Kept in settings.ini as Display > Menu size.
void resize_menu(int step) {
    pcsettings::Settings &s = pcsettings::current();
    // a quarter step from the size shown (not the one asked, which can be past what fits and would change nothing), at most what fits
    const double now = std::round(quickmenu::shown_menu_scale() * 4) / 4;
    s.menu_size = step == 0 ? 0.0 : std::clamp(now + 0.25 * step, 1.0, std::max(1.0, std::floor(quickmenu::largest_menu_scale() * 4) / 4));
    quickmenu::set_menu_size(s.menu_size);
    pcsettings::save();
    menu_paint();
}

// The grip in the menu's bottom right corner, dragged: the menu's size follows the pointer's distance from its top left corner
double g_resize_from = 1.0;  // the size shown when the drag began
int g_resize_d0 = 1;         // the pointer's distance (x + y) from the menu's corner then

void menu_cursor(int x, int y) {
    static SDL_Cursor *sizer = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZENWSE);
    const bool want = g_menu_resizing || (g_menu.is_open() && g_menu.on_grip(x, y));
    if (want != g_sizer_cursor && sizer) {
        SDL_SetCursor(want ? sizer : SDL_GetDefaultCursor());
        g_sizer_cursor = want;
    }
}

// --- the settings menu in the game's own look (host/gamemenu.hpp) ---
bool g_capture_buttons = false;  // the line that waits is a controller one (else a keyboard one)
int g_capture_index = 0;         // its button (pcsettings pad_map slot) or key action
gamemenu::Device g_device = gamemenu::Device::pad;  // what the player used last: the prompts show its buttons
int g_game_stick[2] = {};                           // the left stick's last step (up / down, left / right): one move per push

// a setting's text from player_values, "1920x1080 (4x render)", as its value and the note after it
std::pair<std::string, std::string> value_and_note(const std::string &text) {
    const std::size_t open = text.find(" (");
    if (open == std::string::npos || text.back() != ')') return {text, ""};
    return {text.substr(0, open), text.substr(open + 1)};
}

// the controller button's name as the pad in use calls it (style 0 PlayStation, 1 Xbox, 2 Nintendo)
std::string pad_button_label(int button, int style) {
    if (button == pcsettings::kLeftTrigger) return style == 0 ? "L2" : style == 1 ? "LT" : "ZL";
    if (button == pcsettings::kRightTrigger) return style == 0 ? "R2" : style == 1 ? "RT" : "ZR";
    static const char *const kNames[3][11] = {
        {"Cross", "Circle", "Square", "Triangle", "Select", "PS", "Start", "L3", "R3", "L1", "R1"},
        {"A", "B", "X", "Y", "View", "Guide", "Menu", "LS", "RS", "LB", "RB"},
        {"B", "A", "Y", "X", "-", "Home", "+", "LS", "RS", "L", "R"},
    };
    if (button >= 0 && button < 11) return kNames[std::clamp(style, 0, 2)][button];
    const char *name = SDL_GameControllerGetStringForButton(static_cast<SDL_GameControllerButton>(button));
    return name ? name : "?";
}

int pad_style_now() {
    for (SDL_GameController *pad : g_pads)
        if (pad) {
            const SDL_GameControllerType type = SDL_GameControllerGetType(pad);
            return type == SDL_CONTROLLER_TYPE_XBOX360 || type == SDL_CONTROLLER_TYPE_XBOXONE ? 1 : type == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO ? 2 : 0;
        }
    return pcsettings::current().xbox_icons ? 1 : 0;
}

// runs `work` while the game waits at the end of its frame (as menu_command does for a setting)
template <typename Work>
void with_game_parked(Work work) {
    if (!g_threads) return work();
    g_menu_hold.store(true, std::memory_order_release);
    const Uint32 start = SDL_GetTicks();
    while (!g_menu_parked.load(std::memory_order_acquire) && SDL_GetTicks() - start < 300) SDL_Delay(1);
    work();
    g_menu_hold.store(false, std::memory_order_release);
}

// The pages' rows, with the settings as they are now
// a mod's On / Off on the Mods pages (host/mods.hpp): its note says whether the game uses it now or from the next start, and why not
gamemenu::Row mod_toggle_row(const mods::Mod &m, int index) {
    gamemenu::Row r;
    r.kind = gamemenu::Row::toggle;
    r.command = quickmenu::Command::mod_toggle;
    r.index = index;
    r.options = {"On", "Off"};
    r.chosen = m.enabled ? 0 : 1;
    // an incompatible or broken mod cannot be turned on, but one that is on can always be turned off
    r.enabled = m.status == mods::Mod::ok || m.enabled;
    switch (m.status) {
    case mods::Mod::ok: r.note = m.active == m.enabled ? (m.active ? "active" : "inactive") : "next start"; break;
    case mods::Mod::invalid: r.note = "broken"; break;
    case mods::Mod::incompatible: r.note = "incompatible"; break;
    case mods::Mod::missing_dependency: r.note = "needs a mod"; break;
    case mods::Mod::conflict: r.note = "conflict"; break;
    case mods::Mod::failed: r.note = "failed"; break;
    }
    return r;
}

std::vector<gamemenu::Row> game_rows(gamemenu::Page page) {
    using gamemenu::Row;
    using quickmenu::Command;
    using P = gamemenu::Page;
    quickmenu::Values v;
    player_values(v);
    const pcsettings::Settings &s = pcsettings::current();
    const pcsettings::Standalone &st = pcsettings::standalone();
    std::vector<Row> rows;
    const auto heading = [&](const char *label) {
        Row r;
        r.kind = Row::header;
        r.label = label;
        rows.push_back(r);
    };
    const auto open = [&](const char *label, P target, const char *help) {
        Row r;
        r.kind = Row::page;
        r.label = label, r.target = target, r.help = help;
        rows.push_back(r);
    };
    const auto toggle = [&](const char *label, Command c, bool on, const char *help, std::string note = "", bool enabled = true) {
        Row r;
        r.kind = Row::toggle;
        r.label = label, r.command = c, r.help = help, r.note = std::move(note), r.enabled = enabled;
        r.options = {"On", "Off"};
        r.chosen = on ? 0 : 1;
        rows.push_back(r);
    };
    const auto options = [&](const char *label, Command c, std::vector<std::string> o, int chosen, const char *help, std::string note = "", bool enabled = true) {
        Row r;
        r.kind = Row::choice;
        r.label = label, r.command = c, r.help = help, r.note = std::move(note), r.enabled = enabled;
        r.options = std::move(o);
        r.chosen = chosen;
        rows.push_back(r);
    };
    const auto choice = [&](const char *label, Command c, const std::string &text, const char *help, bool enabled = true) {
        Row r;
        r.kind = Row::choice;
        r.label = label, r.command = c, r.help = help, r.enabled = enabled;
        std::tie(r.value, r.note) = value_and_note(text);
        rows.push_back(r);
    };
    const auto action = [&](const char *label, Command c, const char *help, bool confirm, std::string value = "") {
        Row r;
        r.kind = Row::action;
        r.label = label, r.command = c, r.help = help, r.confirm = confirm, r.value = std::move(value);
        rows.push_back(r);
    };
    const auto ending = [&](bool reset) {
        if (reset) action("Reset to default", Command::none, "Put this page's settings back as they were.", true);
        action("Return", Command::back, "Back to the list of settings.", false);
    };
    switch (page) {
    case P::categories:
        open("Display", P::display, "Resolution, window, picture shape, VSync.");
        open("Graphics", P::graphics, "Filtering, anti-aliasing, textures, effects.");
        open("Performance", P::performance, "Renderer, smooth motion, frame blend.");
        open("Audio", P::audio, "Volume and voices.");
        open("Controls", P::controls, "Button icons and button hints.");
        open("Buttons and keys", P::keys, "Change the controller buttons and the keys.");
        open("System", P::system, "Gameplay, updates, title screen, quit.");
        open("Mods", P::mods, "Turn mods on or off, see what each changes.");
        action("Return to the game", Command::resume, "Close the settings.", false);
        break;
    case P::display: {
        choice("Resolution", Command::resolution, v.resolution, "The picture's size; the game is drawn sharper.");
        options("Display mode", Command::display_mode, {"Window", "Borderless", "Full screen"}, s.display, "A window, the whole screen, or full screen.");
        const int shape = !s.widescreen ? 0 : s.fill ? 3 : s.ultrawide ? 2 : 1;
        options("Picture shape", Command::aspect, {"4:3", "16:9", "21:9", "Fill"}, shape, "4:3 as on the PS2, or wide (Fill: the window's).");
        toggle("VSync", Command::vsync, s.vsync, "Wait for the screen: no tearing.");
        ending(true);
        break;
    }
    case P::graphics: {
        const bool fsr = pcsettings::fsr_possible() && (!ps2::gs::backend_on() || ps2::gs::backend_effects());
        options("Filtering", Command::look, {"Crisp", "Soft", "Sharp"}, std::clamp(s.look / 2, 0, 2), ps2::gs::backend_on() ? "Not with the Fast renderer." : s.fsr ? "FSR is on: it does the filtering now." : "How the picture is scaled to the screen.", "",
                !s.fsr && !ps2::gs::backend_on());
        toggle("FSR 1", Command::fsr, s.fsr, fsr ? "AMD FSR 1 upscaling and sharpening." : "Not with the Fast renderer.", "", fsr);
        choice("Anti-aliasing", Command::antialias, v.antialias, "FXAA smooths, TAA steadies, SSAA draws bigger.");
        choice("Texture filter", Command::texture_filter, v.texture_filter, "Smoother textures far away (GPU).", s.renderer != pcsettings::kRendererSoftware);
        {
            static const char *const kTwoD[4] = {"Soft", "Sharp", "Sharpest", "Bilinear"};
            options("Text and menus", Command::sharp_2d, {kTwoD[0], kTwoD[1], kTwoD[2], kTwoD[3]}, std::clamp(g_sharp_next, 0, 3),
                    "How the game's 2D art is enlarged.", g_sharp_next != g_sharp_now ? "(next start)" : "");
        }
        toggle("HD textures", Command::hd_textures, s.hd_textures, "Replacement textures from userdata/textures/.", value_and_note(v.hd_textures).second);
        // the Fast renderer has the effects with Vulkan
        const bool effects = g_gpu_present && (!ps2::gs::backend_on() || ps2::gs::backend_effects());
        const char *const no_effects = ps2::gs::backend_on() ? "Not with the Fast renderer." : "Needs the GPU renderer.";
        heading("Effects (GPU renderer)");
        toggle("Ambient occlusion", Command::ambient_occlusion, s.ambient_occlusion, effects ? "Soft shadows where surfaces meet." : no_effects, "", effects);
        toggle("Depth of field", Command::depth_of_field, s.depth_of_field, effects ? "Far things slightly blurred." : no_effects, "", effects);
        toggle("Real-time lighting", Command::real_time_lighting, s.real_time_lighting, effects ? "Light that follows the scene." : no_effects, "", effects);
        ending(true);
        break;
    }
    case P::performance: {
        choice("Renderer", Command::renderer, v.renderer, s.renderer == pcsettings::kRendererFast ? "The quickest; fewer Mystics effects." : "How the pictures are drawn. Next start.");
        const bool smooth_fast = !ps2::gs::backend_on() || ps2::gs::backend_effects();  // the Fast renderer has it with Vulkan
        const bool smooth_ok = g_gpu_present && s.vsync && smooth_fast;
        toggle("Smooth motion", Command::smooth_motion, s.smooth_motion,
               !smooth_fast ? "Not with the Fast renderer." : !g_gpu_present ? "Needs the GPU renderer." : !s.vsync ? "Needs VSync (Display)." : "In-between pictures on 120 Hz screens.",
               s.smooth_motion ? value_and_note(v.smooth_motion).second : "", smooth_ok);
        toggle("Anti-blur", Command::anti_blur, s.anti_blur, "Leave out the game's own frame blur.");
        ending(true);
        break;
    }
    case P::audio: {
        Row r;
        r.kind = Row::slider;
        r.label = "Volume", r.command = Command::volume, r.help = "The game's sound and music.";
        r.index = s.volume, r.most = 10, r.value = std::to_string(s.volume * 10) + "%";
        rows.push_back(r);
        const bool undub = !st.undub_serial.empty();
        options("Voices", Command::voices, {"English", "Japanese"}, s.japanese_voices ? 1 : 0,
                !undub ? "This game has no other voices." : v.voices_need_disc ? "Put the Japanese disc image in disc/." : "Battle voices. Next start.",
                value_and_note(v.voices).second, undub);
        ending(true);
        break;
    }
    case P::controls:
        options("Button icons", Command::button_icons, {"PlayStation", "Xbox"}, s.xbox_icons ? 1 : 0, "The game's button pictures. Next start.",
                s.xbox_icons != s.xbox_icons_now ? "(next start)" : "");
        toggle("Button hints", Command::button_hints, s.hints, "A bar with the pad's OK and back buttons.");
        ending(true);
        break;
    case P::keys: {
        const int style = pad_style_now();
        heading("Controller");
        for (int i = 0; i < pcsettings::kPadButtons; ++i) {
            Row r;
            r.kind = Row::button;
            r.index = i;
            r.label = pcsettings::pad_button_name(i);
            r.value = pad_button_label(s.pad_map[static_cast<std::size_t>(i)], style);
            r.help = "Press Enter, then the button to use.";
            rows.push_back(r);
        }
        action("Controller defaults", Command::none, "Every button back where it was.", true);
        heading("Keyboard and mouse");
        for (int a = 0; a < keymap::kChangeableCount; ++a) {
            Row r;
            r.kind = Row::key;
            r.index = a;
            r.label = keymap::action_label(a);
            std::string keys = gamemenu::font_safe(keymap::keys_text(g_keys, a));
            if (keys.size() > 30) keys = keys.substr(0, 27) + "...";
            r.value = keys;
            r.help = "Press Enter, then the key to use.";
            rows.push_back(r);
        }
        action("Keyboard defaults", Command::key_defaults, "Every key back where it was.", true);
        ending(false);
        break;
    }
    case P::system: {
        heading("Gameplay");
        options("Camera", Command::camera_mode, {"Game", "Third person"}, s.third_person ? 1 : 0, "Third person: right stick or mouse. F7.");
        toggle("Native loading", Command::native_loading, s.native_loading, "Load at this computer's speed.");
        toggle("Random battles", Command::random_encounters, !s.no_random_encounters, "Monsters attack as you walk.");
        toggle("Always escape", Command::always_escape, s.always_escape, "Running away from a battle always works.");
        options("Battle Speed", Command::battle_speed, {"1x", "2x", "3x"}, s.battle_speed - 1, "Faster battles. Commands stay at 1x.");
        toggle("Skip Arts", Command::skip_arts, s.skip_arts, "Press L3 (X key) to skip an Art or a story scene.");
        toggle("Party switching", Command::party_switch, s.party_switch, "A Switch Party button in battle (L2). From the next battle.");
        choice("EXP multiplier", Command::exp_multiplier, v.exp_multiplier, "Experience from each battle.");
        options("Party size", Command::party_size, {"3", "2", "1"}, s.party_size >= 3 ? 0 : s.party_size == 2 ? 1 : 2, "How many fight. From the next battle.");
        if (st.party_order_address)
            choice("Lang", Command::lang_party, v.lang_party.empty() ? "No party yet" : v.lang_party, "Lang in the party or the reserve.", !v.lang_party.empty());
        if (!st.rainbow_palettes.empty()) toggle("Rainbow Lang", Command::rainbow_lang, s.rainbow_lang, "Lang shimmers through the rainbow.");
        action("Reset gameplay", Command::none, "Gameplay settings back as they were.", true);
#ifndef __ANDROID__
        heading("Updates");
        options("Update channel", Command::update_channel, {"Stable", "Preview"}, s.dev_updates ? 1 : 0, "Which builds the update check offers.");
        action("Check for updates", Command::check_update, "Look for a newer version now.", false, gamemenu::font_safe(g_update_status));
#endif
        heading("Game");
#ifndef __ANDROID__
        action("Return to title screen", Command::to_title, "Start again at the title. Save first!", true);
#endif
        action("Quit the game", Command::quit, "Close the game. Save first!", true);
        action("Return", Command::back, "Back to the list of settings.", false);
        break;
    }
    case P::debug: {
        // Legaia 2's own debug features (host/cheats.hpp), read from the game's memory while it waits
        std::vector<cheats::Row> lines;
        if (cheats::available(st.serial)) with_game_parked([&] { lines = cheats::rows(); });
        const int typing = g_debug_number.empty() ? -1 : cheat_row();
        for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
            const cheats::Row &l = lines[static_cast<std::size_t>(i)];
            if (!l.section.empty()) heading(gamemenu::font_safe(l.section).c_str());
            Row r;
            r.kind = Row::cheat;
            r.index = i;
            r.label = l.name;
            r.value = i == typing ? g_debug_number + "_" : l.value;
            // its help in the game's letters: "< >" (Left / Right) as the font's own arrows, quotes as the game's apostrophes
            r.help.clear();
            for (const char ch : cheats::help(i)) r.help += ch == '<' ? '\x10' : ch == '>' ? '\x11' : ch == '"' ? '\'' : ch;
            if (i == typing) r.help = "Enter: set. Backspace: erase. Esc: cancel";
            else if (cheats::number_limit(i) && r.help.find("Type") == std::string::npos) r.help += ". Type a number to set it";
            rows.push_back(r);
        }
        if (lines.empty()) {
            Row r;
            r.kind = Row::action;
            r.label = "Nothing here for this game";
            r.enabled = false;
            rows.push_back(r);
        }
        heading("More");
        open("Settings", P::categories, "Display, graphics, sound, buttons, system.");
        action("Return to the game", Command::resume, "Close this menu.", false);
        break;
    }
    case P::party: {
        // The battle's Switch Party menu: who comes in (the reserves setup preloaded; with two, Enter picks one) and the three places, with
        // HP, MP and whether KO'd
        const ps2::PartySwitchView pv = ps2::party_switch_view();
        const auto stats = [](const ps2::PartySwitchView::Member &m) {
            return "HP " + std::to_string(m.hp) + "/" + std::to_string(m.hp_max) + "  MP " + std::to_string(m.mp) + "/" + std::to_string(m.mp_max) + (m.ko ? "  KO" : "");
        };
        const auto ready = [&](int k) { return pv.loaded[k] && !pv.members[3 + k].ko; };
        if (!ready(g_party_in) && ready(1 - g_party_in)) g_party_in = 1 - g_party_in;
        const ps2::PartySwitchView::Member &reserve = pv.members[3 + g_party_in];
        std::string why;
        if (!pv.on) why = "Party switching is off, or on since this battle began.";
        else if (!pv.battle) why = "Only in battle.";
        else if (!pv.loaded[0] && !pv.loaded[1]) why = "No reserve was loaded for this battle.";
        else if (reserve.ko) why = "The reserve is KO'd.";
        heading("Reserve");
        const bool choose = ready(0) && ready(1);
        for (int k = 0; k < 2; ++k) {
            const ps2::PartySwitchView::Member &m = pv.members[3 + k];
            if (k == 1 && !pv.loaded[1]) continue;
            Row r;
            r.kind = Row::action;
            r.command = k == 0 ? Command::party_in_0 : Command::party_in_1;
            r.label = gamemenu::font_safe(m.character >= 0 ? m.name : std::string("None"));
            r.value = m.character >= 0 && pv.loaded[k] ? stats(m) : "";
            r.note = choose && k == g_party_in ? "comes in" : "";
            r.help = !why.empty() ? why : m.ko ? "The reserve is KO'd." : k == g_party_in ? "Comes in for the member you pick below." : "Bring in this member instead.";
            r.enabled = choose;
            rows.push_back(r);
        }
        heading("Switch out");
        const int waiting = ps2::party_switch_requested();
        for (int i = 0; i < 3; ++i) {
            const ps2::PartySwitchView::Member &m = pv.members[i];
            if (m.character < 0) continue;
            Row r;
            r.kind = Row::action;
            r.command = i == 0 ? Command::party_swap_0 : i == 1 ? Command::party_swap_1 : Command::party_swap_2;
            r.label = gamemenu::font_safe(m.name);
            r.value = stats(m);
            r.note = waiting == i ? "next turn" : "";
            const bool lang = m.character == 0;  // the story's battles expect Lang on stage
            r.enabled = why.empty() && !lang;
            r.help = lang && why.empty() ? "Lang stays in the battle." : why.empty() ? (pv.input ? "Switch now. It uses no turn." : "Switched at the start of the next turn. It uses no turn.") : why;
            rows.push_back(r);
        }
        action("Return to the battle", Command::resume, "Close this menu.", false);
        break;
    }
    case P::mods: {
        // host/mods.hpp: the mods in <user dir>/mods, enabled ones first in their order (enabled.txt). Left / Right turn one on or off for
        // the next start; Enter shows all of it (P::mod_info)
        const std::vector<mods::Mod> &list = mods::loaded();
        heading("Installed mods");
        for (std::size_t i = 0; i < list.size(); ++i) {
            const mods::Mod &m = list[i];
            Row r = mod_toggle_row(m, static_cast<int>(i));
            std::string label = m.name + (m.version.empty() ? "" : " " + m.version);
            if (label.size() > 19) label = label.substr(0, 17) + "..";  // the value column starts 20 letters in
            r.label = gamemenu::font_safe(label);
            r.opens = true, r.target = P::mod_info;
            if (m.status != mods::Mod::ok) r.help = "Not loaded: " + m.problem + ".";
            else r.help = !m.description.empty() ? m.description : !m.author.empty() ? "By " + m.author + "." : "Enter: about this mod.";
            r.help = gamemenu::font_safe(r.help);
            rows.push_back(r);
        }
        if (list.empty()) {
            Row r;
            r.kind = Row::action;
            r.label = "No mods installed";
            r.enabled = false;
            r.help = "Put mods in the mods folder, then choose Refresh.";
            rows.push_back(r);
        }
        heading("More");
        action("Refresh", Command::mods_refresh, "Look for mods added or removed since the game started.", false);
        action("Open the mods folder", Command::mods_folder, "Show the folder where mods go.", false);
        action("Return", Command::back, "Back to the list of settings.", false);
        break;
    }
    case P::mod_info: {
        // one mod: all the manifest says, and its On / Off
        const std::vector<mods::Mod> &list = mods::loaded();
        const int at = g_game.detail();
        if (at < 0 || static_cast<std::size_t>(at) >= list.size()) {
            action("Return", Command::back, "Back to the list of mods.", false);
            break;
        }
        const mods::Mod &m = list[static_cast<std::size_t>(at)];
        heading(gamemenu::font_safe(m.name).c_str());
        const auto info = [&](const char *label, const std::string &value, const char *help) {
            Row r;
            r.kind = Row::choice;
            r.command = Command::none_mod_info;
            r.label = label;
            r.options = {gamemenu::font_safe(value.empty() ? "-" : value)};
            r.chosen = 0;
            r.help = help;
            rows.push_back(r);
        };
        Row t = mod_toggle_row(m, at);
        t.label = "Use this mod";
        t.help = m.status == mods::Mod::ok ? "On or off from the next start." : gamemenu::font_safe("Not loaded: " + m.problem + ".");
        rows.push_back(t);
        info("Author", m.author, "Who made it.");
        info("Version", m.version, "Its version: other mods may need a version of it or newer.");
        const char *state = m.status != mods::Mod::ok ? "not loaded"
                            : m.active                 ? (m.enabled ? "active" : "active until the next start")
                            : m.enabled                ? "on from the next start"
                                                       : "inactive";
        info("Status", state, "Whether the game is using it now.");
        info("Changes", m.what(), "What kinds of files it has.");
        if (m.status != mods::Mod::ok) {
            heading("Problem");
            for (const std::string &l : gamemenu::wrap(gamemenu::font_safe(m.problem), 54)) {
                Row r;
                r.kind = Row::line, r.label = l;
                rows.push_back(r);
            }
        }
        if (!m.description.empty()) {
            heading("About");
            for (const std::string &l : gamemenu::wrap(gamemenu::font_safe(m.description), 54)) {
                Row r;
                r.kind = Row::line, r.label = l;
                rows.push_back(r);
            }
        }
        heading("More");
        action("Return", Command::back, "Back to the list of mods.", false);
        break;
    }
    }
    return rows;
}

void game_sound(int effect) {
    // A held game (the menu from the field) runs no EE code: queued sounds would all fire at once when the field comes back and
    // jam the game's sound requests (every sound stopped after Settings from the field). Nothing could play them meanwhile anyway.
    if (g_field_hold.load(std::memory_order_acquire) || g_menu_hold.load(std::memory_order_acquire)) return;
    if (effect < 0) return;
    // The pointer crosses rows far faster than a cursor moves: one move sound at a time, or they cut each other off
    static Uint32 last_move = 0;
    if (effect == 0) {
        const Uint32 now = SDL_GetTicks();
        if (last_move && now - last_move < 90) return;
        last_move = now;
    }
    ps2::play_menu_sound(effect);
}

// the page's settings back to their defaults (Settings' own initial values), used at once and written to settings.ini
void reset_game_page(gamemenu::Page page) {
    using P = gamemenu::Page;
    pcsettings::Settings &s = pcsettings::current();
    const pcsettings::Settings d{};
    switch (page) {
    case P::display:
        s.resolution = d.resolution, s.display = d.display, s.widescreen = d.widescreen, s.fill = d.fill, s.ultrawide = d.ultrawide, s.vsync = d.vsync;
        ps2::g_options.widescreen = s.widescreen;
        apply_inner_scale(s);
        apply_display_settings();
        update_display_aspect();
        apply_vsync();
        break;
    case P::graphics:
        s.look = d.look, s.fsr = d.fsr, s.ssaa = d.ssaa, s.texture_filter = d.texture_filter, s.hd_textures = d.hd_textures;
        s.sharp_2d = g_sharp_next = d.sharp_2d;
        s.taa = d.taa;
        s.ambient_occlusion = d.ambient_occlusion, s.depth_of_field = d.depth_of_field, s.real_time_lighting = d.real_time_lighting;
        g_look = pcsettings::effective_look(s);
        ps2::set_video_options(static_cast<std::uint32_t>(g_look));
        apply_inner_scale(s);
        apply_interpolation();
        break;
    case P::performance:
        s.renderer = d.renderer, s.smooth_motion = d.smooth_motion, s.anti_blur = d.anti_blur;
        ps2::set_anti_blur(s.anti_blur);
        apply_interpolation();
        break;
    case P::audio: s.volume = d.volume, s.japanese_voices = d.japanese_voices; break;
    case P::controls:
        s.xbox_icons = d.xbox_icons, s.hints = d.hints;
        g_touch_picture.width = 0;
        break;
    case P::keys: s.pad_map = pcsettings::default_pad_map(); break;
    case P::system:
        s.no_random_encounters = d.no_random_encounters, s.always_escape = d.always_escape, s.skip_arts = d.skip_arts, s.party_switch = d.party_switch, s.battle_speed = d.battle_speed, s.exp_multiplier_tenths = d.exp_multiplier_tenths;
        s.third_person = d.third_person, s.native_loading = d.native_loading;
        ps2::disc::set_native_loading(s.native_loading);
        s.party_size = d.party_size, s.rainbow_lang = d.rainbow_lang;
        ps2::set_gameplay_assists(pcsettings::standalone().gameplay_flags, s.no_random_encounters, s.always_escape, s.exp_multiplier_tenths);
        ps2::set_party_size(static_cast<unsigned>(s.party_size));
        ps2::set_party_switch(s.party_switch);
        ps2::set_rainbow(s.rainbow_lang && !pcsettings::standalone().rainbow_palettes.empty());
        break;
    case P::categories: case P::party: return;
    }
    pcsettings::save();
    std::fprintf(stderr, "[gamemenu] page %d back to its defaults\n", static_cast<int>(page));
}

// the game's menu art from the disc, read while the game waits (once read it stays)
bool load_menu_art(std::string &reason) {
    if (gamemenu::assets_ready()) return true;
    std::vector<std::string> names;
    std::string word;
    std::string list = pcsettings::standalone().menu_assets;
    if (list.empty()) list = ps2::os::env("PS2_MENU_ASSETS");  // tests: a developer's start (--disc) has no standalone.ini
    for (char ch : list + ",") {
        if (ch == ',') {
            if (!word.empty()) names.push_back(word);
            word.clear();
        } else if (ch != ' ') word += ch;
    }
    bool ok = false;
    with_game_parked([&] { ok = gamemenu::load_assets(names, reason); });  // the disc is the game's: read while it waits
    return ok;
}

bool open_game_menu(const char *why, gamemenu::Page first = gamemenu::Page::categories) {
    if (any_menu_open()) return false;
    if (!gamemenu::assets_ready()) {
        std::vector<std::string> names;
        std::string word;
        for (char ch : pcsettings::standalone().menu_assets + ",") {
            if (ch == ',') {
                if (!word.empty()) names.push_back(word);
                word.clear();
            } else if (ch != ' ') word += ch;
        }
        std::string reason;
        bool ok = false;
        with_game_parked([&] { ok = gamemenu::load_assets(names, reason); });  // the disc is the game's: read while it waits
        if (!ok) {
            std::fprintf(stderr, "[gamemenu] the game's menu art cannot be used (%s): the menu cannot open\n", reason.c_str());
            g_note_text = "The menu needs the game's disc: " + reason;
            g_save_note = false;
            g_note_until = SDL_GetTicks() + 8000;
            g_start_note = false;
            return false;
        }
    }
    reload_keys_if_changed();
    touch::release_all();
    g_key_note.clear();
    g_menu.set_player(pcsettings::player_mode());  // its settings go through player_command (menu_command_now)
    g_game.set_rows(game_rows);
    g_game.open(first);
    g_debug_number.clear();
    g_debug_note.clear();
    g_game_content = true;
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SDL_ShowCursor(SDL_ENABLE);
    if (const std::string font_check = ps2::os::env("PS2_MENU_FONT_CHECK"); !font_check.empty()) {
        // every text the pages can show, through the game's font: what has no letter there is listed (font_safe writes it out)
        int missing_rows = 0;
        for (int p = 0; p <= static_cast<int>(gamemenu::Page::debug); ++p)
            for (const gamemenu::Row &r : game_rows(static_cast<gamemenu::Page>(p))) {
                std::string missing;
                for (const std::string *t : {&r.label, &r.help, &r.note})
                    gamemenu::font_has(*t, &missing);
                for (const std::string &o : r.options) gamemenu::font_has(o, &missing);
                gamemenu::font_has(r.value, &missing);
                if (!missing.empty()) ++missing_rows, std::fprintf(stderr, "[gamemenu] font: '%s' on page %d row '%s' has no letter in the game's font\n", missing.c_str(), p, r.label.c_str());
            }
        std::fprintf(stderr, "[gamemenu] font check: %d row%s with letters the game's font lacks\n", missing_rows, missing_rows == 1 ? "" : "s");
    }
    std::fprintf(stderr, "[gamemenu] the settings open (%s) at frame %llu\n", why, static_cast<unsigned long long>(ps2::frames_run()));
    menu_paint();
    return true;
}

// Quitting or going back to the title: the settings go at once, with no fade, and the game is let go whatever opened them. The fade of
// close_game_menu waits for poll() to finish it, and that never comes once the game ends: the emulation thread would stay in
// hold_for_menu and the window would wait for it (the freeze on Quit from Settings).
void drop_game_menu(const char *why) {
    const bool was_open = g_game.is_open();
    g_game_from_field = g_game_from_title = false;
    g_field_close_at = g_field_open_at = 0;
    g_field_hold.store(false, std::memory_order_release);
    if (!was_open) return;
    g_game.close();
    menu_paint();
    std::fprintf(stderr, "[gamemenu] the settings close at once (%s)\n", why);
}

void close_game_menu(const char *why) {
    if (!g_game.is_open()) return;
    if ((g_game_from_field || g_game_from_title) && !g_field_close_at) {  // the menu fades out first; poll() closes it once the field is back
        g_field_close_at = SDL_GetTicks() | 1u;
        std::fprintf(stderr, "[gamemenu] the debug menu fades out (%s)\n", why);
        menu_paint();
        return;
    }
    g_game_from_field = false;
    g_field_close_at = g_field_open_at = 0;
    g_field_hold.store(false, std::memory_order_release);
    g_game.close();
    g_block_input[0] = g_block_input[1] = true;  // the button that closed it must not reach the game
    if (g_game_from_title) {  // back to the title, out of black; the game takes buttons again
        g_game_from_title = false;
        g_title_back_at = SDL_GetTicks() | 1u;
        ps2::title_extra_back();
    }
    menu_paint();
    SDL_ShowCursor(SDL_DISABLE);
    apply_mouse_mode();
    std::fprintf(stderr, "[gamemenu] the settings close (%s)\n", why);
}

void game_menu_draw(int w, int h) {
    gamemenu::Prompts prompts;
    prompts.device = g_device;
    prompts.pad_style = pad_style_now();
    prompts.filter = g_sharp_next;
    {  // the game's picture in the window: the largest of its shape that fits (as the presenting does), the page's height
        const double shape = ps2::g_options.widescreen ? ps2::display_aspect() : 4.0 / 3.0;
        prompts.picture_height = static_cast<int>(std::lround(std::min<double>(w, h * shape) / shape));
    }  // Text and menus: the menu shows the choice at once (the game's own art from the next start)
    const std::uint64_t frame = static_cast<std::uint64_t>(SDL_GetTicks()) * 60 / 1000;
    const bool content = g_game_content;
    g_game_content = false;
    // from the field: how far the fades are (black over the frozen field, then the menu's brightness)
    double black = 1.0, shown = 1.0;
    if (g_game_from_field || g_game_from_title) {  // (from the title the picture is black already: only the menu fades)
        const int before = g_game_from_title ? 0 : kFieldOut + kFieldHold;
        if (g_field_close_at) {
            const double t = field_frames(g_field_close_at);
            shown = std::clamp(1.0 - t / kMenuOut, 0.0, 1.0);
            if (g_game_from_field) black = std::clamp(1.0 - (t - kMenuOut - kFieldHold) / kFieldOut, 0.0, 1.0);
        } else {
            const double t = field_frames(g_field_open_at);
            if (g_game_from_field) black = std::clamp(t / kFieldOut, 0.0, 1.0);
            const double x = std::clamp((t - before) / kFieldIn, 0.0, 1.0);
            shown = 1.0 - (1.0 - x) * (1.0 - x);
        }
    }
    if (!g_game_from_title && !g_game_from_field) {
        g_game.draw(w, h, prompts, frame, g_menu_picture, content);
    } else {  // over black, the whole window (the title went dark as for CONTINUE; the field as for its menu)
        static quickmenu::Picture menu;
        g_game.draw(w, h, prompts, frame, menu, content);
        quickmenu::Picture &out = g_menu_picture;
        out.width = w, out.height = h, out.x = out.y = 0;
        out.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h),
                        static_cast<std::uint32_t>(std::lround(black * 255.0)) << 24);
        if (shown <= 0.0) menu.height = 0;
        static const bool log_fade = !ps2::os::env("PS2_FADE_LOG").empty();  // tests: each drawing's fade
        if (log_fade)
            std::fprintf(stderr, "[fade] %u ms black %.2f menu %.2f%s\n", SDL_GetTicks(), black, shown,
                         g_field_close_at ? " (closing)" : "");
        const unsigned bright = static_cast<unsigned>(std::lround(shown * 255.0));
        for (int y = 0; y < menu.height; ++y) {
            const int oy = menu.y + y;
            if (oy < 0 || oy >= h) continue;
            for (int x = 0; x < menu.width; ++x) {
                const int ox = menu.x + x;
                if (ox < 0 || ox >= w) continue;
                const std::uint32_t px = menu.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(menu.width) + static_cast<std::size_t>(x)];
                const unsigned a = (px >> 24) * bright / 255;
                const auto mul = [a](unsigned c) { return c * a / 255; };
                out.rgba[static_cast<std::size_t>(oy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(ox)] =
                    mul(px & 0xFF) | mul(px >> 8 & 0xFF) << 8 | mul(px >> 16 & 0xFF) << 16 | 0xFF000000u;
            }
        }
    }
    // PS2_MENU_PPM=<folder>: each new page drawing as menu_NNN.ppm there (with the hand and bar of that moment)
    if (const std::string folder = ps2::os::env("PS2_MENU_PPM"); content && !folder.empty()) {
        static int number = 0;
        char name[32];
        std::snprintf(name, sizeof name, "/menu_%03d.ppm", number++);
        if (std::FILE *f = ps2::os::open(folder + name, "wb")) {
            const quickmenu::Picture &p = g_menu_picture;
            std::fprintf(f, "P6\n%d %d\n255\n", p.width, p.height);
            for (const std::uint32_t px : p.rgba) {
                const unsigned a = px >> 24;
                const unsigned char rgb[3] = {static_cast<unsigned char>((px & 0xFF) * a / 255), static_cast<unsigned char>((px >> 8 & 0xFF) * a / 255),
                                              static_cast<unsigned char>((px >> 16 & 0xFF) * a / 255)};
                std::fwrite(rgb, 1, 3, f);
            }
            std::fclose(f);
            std::fprintf(stderr, "[gamemenu] drawing %s: page %d\n", name + 1, static_cast<int>(g_game.page()));
        }
    }
}

// the Mods page's rows (host/mods.hpp): a mod on or off for the next start, the folders read again, the folder shown
void mods_command(quickmenu::Command c, int index) {
    using quickmenu::Command;
    if (c == Command::none_mod_info) return;  // a line of the mod's page: nothing to change
    if (c == Command::mods_refresh) {
        mods::refresh();
        g_game.set_key_note("Mods folder read again.");
        return;
    }
    if (c == Command::mods_folder) {
        std::error_code ec;
        std::filesystem::create_directories(mods::root(), ec);
        std::string where = ps2::os::utf8(std::filesystem::absolute(mods::root(), ec));
        std::replace(where.begin(), where.end(), '\\', '/');
        const std::string url = (where.rfind("/", 0) == 0 ? "file://" : "file:///") + where;  // file:///C:/... on Windows
        const bool opened = SDL_OpenURL(url.c_str()) == 0;
        std::fprintf(stderr, "[mods] %s the mods folder %s\n", opened ? "opened" : "could not open", url.c_str());
        return;
    }
    const std::vector<mods::Mod> &list = mods::loaded();
    if (index < 0 || static_cast<std::size_t>(index) >= list.size()) return;
    const mods::Mod &m = list[static_cast<std::size_t>(index)];
    std::string error;
    if (!mods::set_enabled(m.id, !m.enabled, error)) std::fprintf(stderr, "[mods] %s: %s\n", m.id.c_str(), error.c_str());
    mods::refresh();  // dependencies and conflicts again, with the new list
}

// what a request asks: the game's sound, then the change
void game_request(const gamemenu::Request &r) {
    using quickmenu::Command;
    game_sound(r.sound);
    switch (r.kind) {
    case gamemenu::Request::none: return;
    case gamemenu::Request::close: close_game_menu("Back on the list of settings"); return;
    case gamemenu::Request::redraw: break;
    case gamemenu::Request::capture_key:
    case gamemenu::Request::capture_button: g_key_note.clear(); break;
    case gamemenu::Request::reset_page:
        with_game_parked([&] { reset_game_page(g_game.page()); });
        if (g_game.page() == gamemenu::Page::keys) g_key_note = "The controller buttons are back.";
        break;
    case gamemenu::Request::run:
        if (r.command == Command::resume) {
            close_game_menu("Return to the game");
            return;
        }
        if (r.command == Command::back) {
            game_request(g_game.back());
            return;
        }
        if (r.command == Command::mod_toggle || r.command == Command::mods_refresh || r.command == Command::mods_folder || r.command == Command::none_mod_info) {
            mods_command(r.command, r.index);
            g_game_content = true;
            menu_paint();
            return;
        }
        if (r.command == Command::party_in_0 || r.command == Command::party_in_1) {
            g_party_in = r.command == Command::party_in_1 ? 1 : 0;
            g_game_content = true;
            menu_paint();
            return;
        }
        if (r.command == Command::party_swap_0 || r.command == Command::party_swap_1 || r.command == Command::party_swap_2) {
            const int place = r.command == Command::party_swap_0 ? 0 : r.command == Command::party_swap_1 ? 1 : 2;
            ps2::request_party_switch(place, g_party_in);  // made by the EE thread at the round's party menu (now, or after the action)
            std::fprintf(stderr, "[party] switch asked for place %d at frame %llu (%s)\n", place, static_cast<unsigned long long>(ps2::frames_run()),
                         ps2::party_switch_view().input ? "at the party menu: now" : "later in the round: waits for the next party menu");
            close_game_menu("Switch Party");
            return;
        }
        if (r.command == Command::to_title || r.command == Command::quit) drop_game_menu(r.command == Command::quit ? "Quit the game" : "Return to title screen");
        menu_command(r.command, r.step);  // (it draws the menu again)
        if (r.command == Command::debug_row || r.command == Command::debug_side) g_game.set_key_note(gamemenu::font_safe(g_debug_note));
        if (r.command == Command::key_defaults) g_game.set_key_note(g_key_note);
        break;
    }
    g_game_content = true;
    menu_paint();
}

// a line of Buttons and keys waits: the next key or mouse button (keyboard lines) or controller button (controller lines) is its new
// one. The press is the line's alone (the menu does not move or close), and so is its letting go (the menu acts on presses only).
bool game_capture_event(const SDL_Event &e) {
    const bool button_line = g_capture_buttons;
    const auto cancel = [] {
        g_game.stop_capture();
        g_game.set_key_note("Nothing changed.");
        g_game_content = true;
        menu_paint();
        return true;
    };
    int input = 0;
    switch (e.type) {
    case SDL_KEYDOWN:
        if (e.key.repeat) return true;
        g_device = gamemenu::Device::keyboard;
        if (e.key.keysym.scancode == SDL_SCANCODE_ESCAPE) return cancel();
        if (button_line) return true;
        input = e.key.keysym.scancode;
        break;
    case SDL_MOUSEBUTTONDOWN:
        g_device = gamemenu::Device::mouse;
        if (button_line) return e.button.button == SDL_BUTTON_RIGHT ? cancel() : true;
        input = mouse_input(e.button.button);
        break;
    case SDL_MOUSEWHEEL:
        if (button_line) return true;
        input = e.wheel.y > 0 ? keymap::kWheelUp : e.wheel.y < 0 ? keymap::kWheelDown : 0;
        break;
    case SDL_CONTROLLERBUTTONDOWN: {
        g_device = gamemenu::Device::pad;
        const int b = e.cbutton.button;
        if (!button_line) return cancel();  // a keyboard line: a controller button takes nothing back
        if (b == SDL_CONTROLLER_BUTTON_START || b == SDL_CONTROLLER_BUTTON_BACK || b == SDL_CONTROLLER_BUTTON_GUIDE) return cancel();
        if (b >= SDL_CONTROLLER_BUTTON_DPAD_UP && b <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT) return true;  // the d-pad stays the d-pad
        if (b == SDL_CONTROLLER_BUTTON_RIGHTSTICK && pcsettings::player_mode()) return true;            // (speed-up)
        input = b;
        break;
    }
    case SDL_CONTROLLERAXISMOTION:
        if (button_line && e.caxis.value > 16000 && (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
            g_device = gamemenu::Device::pad;
            input = e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? pcsettings::kLeftTrigger : pcsettings::kRightTrigger;
            break;
        }
        return true;
    case SDL_KEYUP: case SDL_MOUSEBUTTONUP: case SDL_MOUSEMOTION: case SDL_CONTROLLERBUTTONUP: case SDL_TEXTINPUT: return true;
    default: return false;
    }
    if (input == 0) return true;
    if (button_line) {
        pcsettings::Settings &s = pcsettings::current();
        const int slot = g_capture_index;
        // the button the line had goes to the line that had the new one (two lines never share a button)
        for (int i = 0; i < pcsettings::kPadButtons; ++i)
            if (i != slot && s.pad_map[static_cast<std::size_t>(i)] == input) s.pad_map[static_cast<std::size_t>(i)] = s.pad_map[static_cast<std::size_t>(slot)];
        s.pad_map[static_cast<std::size_t>(slot)] = input;
        pcsettings::save();
        g_game.stop_capture();
        g_game.set_key_note(std::string(pcsettings::pad_button_name(slot)) + " is now " + pad_button_label(input, pad_style_now()) + ".");
        std::fprintf(stderr, "[gamemenu] controller: %s from button %d\n", pcsettings::pad_button_name(slot), input);
        game_sound(1);
    } else {
        std::vector<int> changed;
        std::string message;
        if (!keymap::assign_input(g_keys, g_capture_index, input, changed, message)) {
            g_game.set_key_note(gamemenu::font_safe(message));  // (it stays waiting)
            game_sound(3);
        } else {
            g_game.stop_capture();
            write_key_lines(changed);
            g_game.set_key_note(gamemenu::font_safe(message));
            std::fprintf(stderr, "[gamemenu] keys: %s\n", message.c_str());
            game_sound(1);
        }
    }
    g_game_content = true;
    menu_paint();
    return true;
}

// Keys, buttons and the mouse while the game-look settings are open: all of them are the menu's
bool game_menu_event(const SDL_Event &e) {
    if ((g_game_from_field || g_game_from_title) && (g_field_close_at || field_frames(g_field_open_at) < kFieldOut + kFieldHold)) {  // fading: nothing moves
        return e.type != SDL_QUIT && e.type != SDL_WINDOWEVENT;
    }
    if (g_game.capturing()) return game_capture_event(e);
    if (g_game.page() == gamemenu::Page::debug && cheat_row() >= 0 && debug_number_event(e)) {  // a number typed into a debug line
        g_game.set_key_note(gamemenu::font_safe(g_debug_note));
        g_game_content = true;
        menu_paint();
        return true;
    }
    const auto device = [](gamemenu::Device d) {
        if (g_device != d) g_device = d, g_game_content = true;  // the prompts change
    };
    const auto request = [](const gamemenu::Request &r) {
        if (r.kind == gamemenu::Request::capture_key || r.kind == gamemenu::Request::capture_button) {
            g_capture_buttons = r.kind == gamemenu::Request::capture_button;
            g_capture_index = r.index;
        }
        game_request(r);
    };
    switch (e.type) {
    case SDL_KEYDOWN: {
        device(gamemenu::Device::keyboard);
        const SDL_Scancode k = e.key.keysym.scancode;
        switch (k) {
        case SDL_SCANCODE_UP: case SDL_SCANCODE_W: request(g_game.up()); break;
        case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: request(g_game.down()); break;
        case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: request(g_game.side(-1)); break;
        case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: request(g_game.side(1)); break;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
            if (!e.key.repeat) request(g_game.confirm());
            break;
        case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE:
            if (!e.key.repeat) request(g_game.back());
            break;
        case SDL_SCANCODE_F1:
            if (!e.key.repeat) close_game_menu("F1");
            break;
        case SDL_SCANCODE_F11:
            if (!e.key.repeat) menu_command(quickmenu::Command::fullscreen, 1);
            break;
        default: break;
        }
        if (g_game.is_open() && g_game_content) menu_paint();
        return true;
    }
    case SDL_KEYUP: case SDL_TEXTINPUT: return true;
    case SDL_CONTROLLERBUTTONDOWN:
        device(gamemenu::Device::pad);
        switch (e.cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: request(g_game.up()); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: request(g_game.down()); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: request(g_game.side(-1)); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: request(g_game.side(1)); break;
        case SDL_CONTROLLER_BUTTON_A: request(g_game.confirm()); break;  // the bottom button (Cross)
        case SDL_CONTROLLER_BUTTON_B: request(g_game.back()); break;     // the right one (Circle)
        case SDL_CONTROLLER_BUTTON_START: case SDL_CONTROLLER_BUTTON_GUIDE: close_game_menu("Start"); break;
        default: break;
        }
        if (g_game.is_open() && g_game_content) menu_paint();
        return true;
    case SDL_CONTROLLERBUTTONUP: return true;
    case SDL_CONTROLLERAXISMOTION: {
        if (e.caxis.axis != SDL_CONTROLLER_AXIS_LEFTY && e.caxis.axis != SDL_CONTROLLER_AXIS_LEFTX) return true;
        int &was = g_game_stick[e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX ? 1 : 0];
        const int now = e.caxis.value < -20000 ? -1 : e.caxis.value > 20000 ? 1 : (std::abs(e.caxis.value) < 8000 ? 0 : was);
        if (now && now != was) {
            device(gamemenu::Device::pad);
            request(e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY ? (now < 0 ? g_game.up() : g_game.down()) : g_game.side(now));
        }
        was = now;
        return true;
    }
    case SDL_MOUSEMOTION: {
        if (!e.motion.xrel && !e.motion.yrel) return true;  // the window moved under the pointer
        device(gamemenu::Device::mouse);
        int x = 0, y = 0;
        pointer_pixels(x, y);
        request(g_game.pointer(x, y));
        if (g_game.is_open() && g_game_content) menu_paint();
        return true;
    }
    case SDL_MOUSEBUTTONDOWN: {
        device(gamemenu::Device::mouse);
        int x = 0, y = 0;
        pointer_pixels(x, y);
        if (std::getenv("PS2_MENU_PPM"))
            std::fprintf(stderr, "[gamemenu] click %d at %d,%d (picture %d x %d at %d,%d)\n", e.button.button, x, y, g_menu_picture.width, g_menu_picture.height,
                         g_menu_picture.x, g_menu_picture.y);
        if (e.button.button == SDL_BUTTON_LEFT) request(g_game.click(x, y));
        else if (e.button.button == SDL_BUTTON_RIGHT) request(g_game.back());
        if (g_game.is_open() && g_game_content) menu_paint();
        return true;
    }
    case SDL_MOUSEBUTTONUP: return true;
    case SDL_MOUSEWHEEL:
        device(gamemenu::Device::mouse);
        if (e.wheel.y) request(g_game.wheel(e.wheel.y > 0 ? -1 : 1));
        return true;
    default: return false;
    }
}

    // only while walking about on the field, and it opens as the game's own field menu does (the fades above)
bool open_faded(const std::string &why, gamemenu::Page first);
// Debug & cheats: only while walking about on the field, and it opens as the game's own field menu does (the fades above)
bool open_quick(const std::string &why) {
    if (!cheats::on_field()) {
        std::fprintf(stderr, "[gamemenu] %s: Debug & cheats opens on the field only\n", why.c_str());
        return false;
    }
    return open_faded(why, gamemenu::Page::debug);
}

// The game-look menu with the field menu's fades (to black, then the menu in; closing the other way); the game waits throughout
bool open_faded(const std::string &why, gamemenu::Page first) {
    if (any_menu_open()) return false;
    g_game_from_field = true;  // (before it opens: its first drawing is the start of the fade)
    // The game keeps running under the menu (its pad is blocked while a menu is open, so nobody walks): holding it silenced the
    // field's music and the menu's own sounds, which the game's sound routine plays.
    g_field_open_at = SDL_GetTicks() | 1u;
    g_field_close_at = 0;
    if (open_game_menu(why.c_str(), first)) {
        g_field_open_at = SDL_GetTicks() | 1u;  // (again: the first opening reads the menu's art from the disc first)
        menu_paint();
        return true;
    }
    g_game_from_field = false;
    g_field_open_at = 0;
    g_field_hold.store(false, std::memory_order_release);
    return false;
}

// Keys, buttons and the mouse for the menu. True when the event was the menu's (while it is open every key and button is).
bool menu_event(const SDL_Event &e) {
    using quickmenu::Command;
    if (g_game.is_open()) return game_menu_event(e);
    if (!g_menu.is_open()) {
        // F1 and Select + Start open Debug & cheats in the game's own look (Settings is on it too); the old quick menu is gone
        if (e.type == SDL_KEYDOWN && !e.key.repeat && is_menu_key(e.key.keysym.scancode)) {
            open_quick(std::string("key ") + SDL_GetScancodeName(e.key.keysym.scancode));
            return true;
        }
        if (e.type == SDL_CONTROLLERBUTTONDOWN) {
            SDL_GameController *pad = SDL_GameControllerFromInstanceID(e.cbutton.which);
            const int b = e.cbutton.button;
            const bool both = pad && ((b == SDL_CONTROLLER_BUTTON_START && SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_BACK)) ||
                                      (b == SDL_CONTROLLER_BUTTON_BACK && SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_START)));
            if (b == SDL_CONTROLLER_BUTTON_GUIDE || both) {
                return open_quick(b == SDL_CONTROLLER_BUTTON_GUIDE ? "the controller's Guide button" : "Select + Start on the controller");
            }
        }
        return false;
    }
    const auto side = [](int step) { menu_command(g_menu.side(), step); };
    const auto move = [](int step) {
        g_menu.move(step);
        menu_paint();
    };
    // Esc, Circle, the right mouse button: one page back on the keys page, else the menu closes
    const auto back = [](const char *why) {
        if (g_menu.back()) menu_paint();
        else close_menu(why);
    };
    if (g_menu.capturing()) return capture_event(e);
    if (g_menu.editing()) return name_event(e);
    if (g_menu.on_debug_page() && debug_number_event(e)) return true;
    switch (e.type) {
    case SDL_KEYDOWN: {
        const SDL_Scancode k = e.key.keysym.scancode;
        if (!e.key.repeat && is_menu_key(k)) {
            close_menu("its key");
            return true;
        }
        if (SDL_GetModState() & KMOD_CTRL) {
            if (k == SDL_SCANCODE_EQUALS || k == SDL_SCANCODE_KP_PLUS) { resize_menu(1); return true; }
            if (k == SDL_SCANCODE_MINUS || k == SDL_SCANCODE_KP_MINUS) { resize_menu(-1); return true; }
            if (k == SDL_SCANCODE_0 || k == SDL_SCANCODE_KP_0) { resize_menu(0); return true; }
        }
        switch (k) {
        case SDL_SCANCODE_UP: case SDL_SCANCODE_W: move(-1); break;
        case SDL_SCANCODE_DOWN: case SDL_SCANCODE_S: move(1); break;
        case SDL_SCANCODE_LEFT: case SDL_SCANCODE_A: side(-1); break;
        case SDL_SCANCODE_RIGHT: case SDL_SCANCODE_D: side(1); break;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
            if (!e.key.repeat) menu_command(g_menu.choose(), 1);
            break;
        case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE:
            if (!e.key.repeat) back(k == SDL_SCANCODE_ESCAPE ? "Esc" : "Backspace");
            break;
        // the program's keys keep working; those that need the game running close the menu first
        case SDL_SCANCODE_F2: if (!e.key.repeat && !g_menu.player()) menu_command(Command::look, 1); break;
        case SDL_SCANCODE_F5: if (!e.key.repeat && !g_menu.player()) menu_command(Command::save, 1); break;
        case SDL_SCANCODE_F8: if (!e.key.repeat && !g_menu.player()) menu_command(Command::load, 1); break;
        case SDL_SCANCODE_F9:
            if (!e.key.repeat && !g_menu.player()) {
                close_menu("F9");
                ps2::quick_request(ps2::QuickKey::report);
            }
            break;
        case SDL_SCANCODE_F11: if (!e.key.repeat) menu_command(Command::fullscreen, 1); break;
        default:
            if (!e.key.repeat && !g_menu.player() && is_help_key(k)) menu_command(Command::keys, 1);
            break;
        }
        return true;
    }
    case SDL_KEYUP: return true;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (e.cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: move(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: move(1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: side(-1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: side(1); break;
        case SDL_CONTROLLER_BUTTON_A: menu_command(g_menu.choose(), 1); break;  // Cross (the bottom button)
        case SDL_CONTROLLER_BUTTON_B: back("Circle"); break;              // Circle (the right one)
        case SDL_CONTROLLER_BUTTON_GUIDE: close_menu("the Guide button"); break;
        case SDL_CONTROLLER_BUTTON_START: close_menu("Start"); break;
        default: break;
        }
        return true;
    case SDL_CONTROLLERBUTTONUP: return true;
    case SDL_CONTROLLERAXISMOTION:
        if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            // the left stick moves the highlight once per push
            int port = 0;
            for (int p = 0; p < 4; ++p)
                if (g_pads[p] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[p])) == e.caxis.which) port = p;
            int &was = g_stick_step[port];
            const int now = e.caxis.value < -20000 ? -1 : e.caxis.value > 20000 ? 1 : (std::abs(e.caxis.value) < 8000 ? 0 : was);
            if (now && now != was) move(now);
            was = now;
        }
        return true;
    case SDL_MOUSEMOTION:
        if (g_menu_resizing) {
            int x = 0, y = 0;
            pointer_pixels(x, y);
            const int d = std::max(1, (x - g_menu.left()) + (y - g_menu.top()));
            const double size = std::clamp(std::round(g_resize_from * d / g_resize_d0 * 20) / 20, 1.0, static_cast<double>(quickmenu::kMaxMenuSize));
            if (std::fabs(size - quickmenu::menu_size()) > 0.001) {
                pcsettings::current().menu_size = size;
                quickmenu::set_menu_size(size);
                menu_paint();
            }
            return true;
        }
        {
            int x = 0, y = 0;
            pointer_pixels(x, y);
            menu_cursor(x, y);
        }
        if (g_menu_dragging) {  // the title is held: the menu follows the pointer
            int x = 0, y = 0;
            pointer_pixels(x, y);
            g_menu.drag_by(x - g_drag_x, y - g_drag_y);
            g_drag_x = x;
            g_drag_y = y;
            menu_paint();
            return true;
        }
        if ((e.motion.xrel || e.motion.yrel) && menu_pointer_select()) menu_paint();  // only a pointer that moved (not one that the window moved under)
        return true;
    case SDL_MOUSEBUTTONDOWN:
        if (e.button.button == SDL_BUTTON_LEFT) {
            int x = 0, y = 0;
            pointer_pixels(x, y);
            if (g_menu.on_grip(x, y)) {
                g_menu_resizing = true;
                g_resize_from = quickmenu::shown_menu_scale();
                g_resize_d0 = std::max(1, (x - g_menu.left()) + (y - g_menu.top()));
            } else if (g_menu.on_title(x, y)) {
                g_menu_dragging = true;
                g_drag_x = x;
                g_drag_y = y;
            } else if (menu_pointer_select()) menu_command(g_menu.choose(), 1);
        } else if (e.button.button == SDL_BUTTON_RIGHT) back("the right mouse button");
        return true;
    case SDL_MOUSEBUTTONUP:
        if (e.button.button == SDL_BUTTON_LEFT) {
            g_menu_dragging = false;
            if (g_menu_resizing) {
                g_menu_resizing = false;
                // kept at what was shown (a drag past what fits stops there)
                pcsettings::current().menu_size = std::round(quickmenu::shown_menu_scale() * 20) / 20;
                quickmenu::set_menu_size(pcsettings::current().menu_size);
                pcsettings::save();
                menu_paint();
            }
        }
        return true;
    case SDL_MOUSEWHEEL:
        if (e.wheel.y && (SDL_GetModState() & KMOD_CTRL)) resize_menu(e.wheel.y > 0 ? 1 : -1);
        else if (e.wheel.y) move(e.wheel.y > 0 ? -1 : 1);
        return true;
    default: return false;
    }
}

void show_notice() {
    // Cross on the SETTINGS row under the game's title menu (the runtime draws it in the game's letters) opens the settings
    if (pcsettings::player_mode() && ps2::take_title_extra_open()) {
        if (any_menu_open()) ps2::title_extra_back();
        else g_title_leave_at = SDL_GetTicks() | 1u;  // poll() opens the settings once the title has gone dark
    }
    // Settings in the game's own CONFIG page (ps2/video.hpp config_row)
    if (pcsettings::player_mode() && ps2::take_config_row_open() && !any_menu_open()) open_faded("Settings in the game's CONFIG page", gamemenu::Page::categories);
    // PS2_OPEN_GAME_MENU=seconds: the game-look settings open once that long after the start (tests)
    static const Uint32 game_open_at = [] {
        const std::string v = ps2::os::env("PS2_OPEN_GAME_MENU");
        return v.empty() ? 0u : static_cast<Uint32>(std::atof(v.c_str()) * 1000.0) + 1u;
    }();
    static bool game_opened = false;
    if (game_open_at && !game_opened && SDL_GetTicks() >= game_open_at) {
        game_opened = true;
        // PS2_OPEN_GAME_MENU=seconds:mods opens the Mods page instead
        const bool mods_page = ps2::os::env("PS2_OPEN_GAME_MENU").find(":mods") != std::string::npos;
        open_game_menu("PS2_OPEN_GAME_MENU", mods_page ? gamemenu::Page::mods : gamemenu::Page::categories);
    }
    // PS2_OPEN_MENU=seconds: the menu opens once that long after the start (screenshots of it in tests, where no key can be sent)
    static const Uint32 open_at = [] {
        const std::string v = ps2::os::env("PS2_OPEN_MENU");
        return v.empty() ? 0u : static_cast<Uint32>(std::atof(v.c_str()) * 1000.0) + 1u;
    }();
    static bool opened = false;
    if (open_at && !opened && SDL_GetTicks() >= open_at) {
        opened = true;
        open_game_menu("PS2_OPEN_MENU", gamemenu::Page::debug);
    }
    ps2::QuickNotice n;
    if (ps2::quick_notice(n)) {
        if (n.kind == 5) {  // the choice stays for the next start
            const int renderer = ps2::gs::backend_on();
            g_keys.renderer = renderer;
            rewrite_keys_file([renderer](const std::string &t) { return keymap::with_renderer(t, renderer); }, "renderer");
            if (g_renderer_locked) n.text += " (PS2_GS still sets the next start)";
        }
        g_notice_text = n.text;
        g_notice_until = SDL_GetTicks() + (n.kind == 0 ? 5000u : 6000u);
        if (g_note_wanted && n.kind > 0) {  // the answer to a save or load that the menu asked for: shown over the picture for a moment
            g_note_wanted = false;
            if (!g_menu.is_open()) {
                g_note_text = n.text;
                g_save_note = false;
                g_note_until = SDL_GetTicks() + 2500;
                menu_paint(false);
            }
        }
        if (n.kind == 2 && g_pipe) g_pipe->flush();  // the sound from before the load (the tone comes on top of the game's sound, so it stays)
        if (g_beep_on && n.kind > 0 && n.kind < 5) g_beep_request = n.kind;
        refresh_title();
    } else if (!g_notice_text.empty() && static_cast<Sint32>(SDL_GetTicks() - g_notice_until) >= 0) {
        g_notice_text.clear();
        refresh_title();
    }
    if (!g_note_text.empty() && static_cast<Sint32>(SDL_GetTicks() - g_note_until) >= 0) {
        g_note_text.clear();
        g_save_note = false;
        g_start_note = false;
        if (!g_menu.is_open()) menu_paint(false);
    }
    if (g_start_note && (g_gpu_present || g_renderer) && !any_menu_open()) {
        g_start_note = false;
        menu_paint(false);
    }
}

// PS2_HITCH_LOG=<ms>: SDL_PollEvent also pumps the system's messages and looks for controllers; say when it, or the handling of
// one event, took long (docs/hitches.md).
bool timed_poll_event(SDL_Event &e) {
    window_stage("asking the system for window events (SDL_PollEvent)");
    if (!ps2::hitch::on()) return SDL_PollEvent(&e) != 0;
    const auto t0 = ps2::hitch::Clock::now();
    const bool got = SDL_PollEvent(&e) != 0;
    const double ms = ps2::hitch::ms_since(t0);
    if (ms > ps2::hitch::threshold_ms() / 3)
        std::fprintf(stderr, "[hitch] SDL_PollEvent took %.1f ms (it returned %s, event type 0x%x)%s", ms, got ? "an event" : "nothing", got ? e.type : 0u, "\n");
    return got;
}

struct EventTimer {
    Uint32 type;
    ps2::hitch::Clock::time_point t0 = ps2::hitch::on() ? ps2::hitch::Clock::now() : ps2::hitch::Clock::time_point{};
    ~EventTimer() {
        if (!ps2::hitch::on()) return;
        const double ms = ps2::hitch::ms_since(t0);
        if (ms > ps2::hitch::threshold_ms() / 3) std::fprintf(stderr, "[hitch] handling the event of type 0x%x took %.1f ms%s", type, ms, "\n");
    }
};

// Skip Arts: whether L3 was pressed, and the speed it gives (window thread, every pass of poll())
void update_skip() {
    bool held = false;
    if (pcsettings::player_mode() && pcsettings::current().skip_arts && !any_menu_open() && SDL_GetKeyboardFocus() == g_window) {
        const Uint8 *keys = SDL_GetKeyboardState(nullptr);
        for (int i : g_keys.inputs[keymap::L3])
            if (i >= 0 && i < SDL_NUM_SCANCODES && keys[i]) held = true;
        for (SDL_GameController *pad : g_pads)
            if (pad && SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_LEFTSTICK) &&
                !(SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) && SDL_GameControllerGetButton(pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)))
                held = true;  // (L1 + R1 + L3 is the free camera)
    }
    static const bool forced = !ps2::os::env("PS2_SKIP_HELD").empty();  // tests: L3 held all the time
    if (forced && pcsettings::current().skip_arts && !any_menu_open()) held = true;
    static const std::uint64_t press_at = std::strtoull(ps2::os::env("PS2_SKIP_PRESS").c_str(), nullptr, 10);  // tests: L3 pressed once, at this frame
    static bool press_done = false;
    if (press_at && !press_done && ps2::frames_run() >= press_at) press_done = held = true;
    static const bool log = !ps2::os::env("PS2_SKIP_LOG").empty();
    // the prompt: once each time a battle or a story scene begins, while the setting is on
    static bool in_scene = false;
    const bool scene = pcsettings::player_mode() && pcsettings::current().skip_arts && cheats::scene_playing();
    if (scene && !in_scene && g_note_text.empty()) {
        g_note_text = "L3: Skip";
        g_save_note = false;
        g_note_until = SDL_GetTicks() + 2500;
    }
    in_scene = scene;
    // One press skips the part being played (cheats::skip_part: a fighter's turn, a story scene) to its end
    static bool was_held = false, stopped = false;  // stopped: the press that ended a skip, until L3 is let go
    static int skipped_part = 0;
    const int part = scene && !any_menu_open() ? cheats::skip_part() : 0;
    const bool pressed = held && !was_held;
    was_held = held;
    if (pressed) {
        stopped = skipped_part != 0;
        skipped_part = stopped ? 0 : part;
    } else if (!held)
        stopped = false;
    if (skipped_part && skipped_part != part) skipped_part = 0;
    if (held && !stopped && !skipped_part) skipped_part = part;  // still held: on with the next one
    const bool skipping = skipped_part != 0;
    static const char *forced_battle = std::getenv("PS2_BATTLE_SPEED");  // tests
    const int wanted = forced_battle ? std::clamp(std::atoi(forced_battle), 1, 3) : pcsettings::current().battle_speed;
    const int battle = pcsettings::player_mode() && wanted > 1 && !any_menu_open() && cheats::battle_action() ? wanted : 1;
    if (skipping == g_skipping.load(std::memory_order_relaxed) && battle == g_battle_speed.load(std::memory_order_relaxed)) return;
    const int before = current_speed();
    if (log && skipping != g_skipping.load(std::memory_order_relaxed))
        std::fprintf(stderr, "[skip] %s at frame %llu\n", skipping ? "on" : "off", static_cast<unsigned long long>(ps2::frames_run()));
    g_skipping.store(skipping, std::memory_order_relaxed);
    g_battle_speed.store(battle, std::memory_order_relaxed);
    const int after = current_speed();
    if (log) std::fprintf(stderr, "[speed] %dx at frame %llu\n", after, static_cast<unsigned long long>(ps2::frames_run()));
    if (before == after) return;
    if (after > 1) note_speedup_gap();
    apply_vsync();  // also the interpolation
    if (g_pipe && current_speed() <= 1) g_pipe->flush();
}

bool open_game_menu(const char *why, gamemenu::Page first);
bool load_menu_art(std::string &reason);
// Party switching: the battle's button shown or not (window thread, every pass of poll()), and the test hook
// PS2_PARTY_MENU=frame:place (opens the Switch Party menu at that frame and picks the place's row 90 frames later, as the keys would)
void update_party_button() {
    const ps2::PartySwitchView pv = ps2::party_switch_view();
    const bool want = pv.on && pv.input && (pv.loaded[0] || pv.loaded[1]) && !any_menu_open();
    const std::string text = "L2 SWITCH PARTY";
    static std::string drawn;
    const std::string now = want ? text : "";
    g_party_button_on = want;
    g_party_button_text = text;
    ps2::gs::set_battle_button(want, text);
    party_button_place();
    if (now != drawn) {
        if (!drawn.empty() != !now.empty()) std::fprintf(stderr, "[party] the Switch Party button %s at frame %llu\n", want ? "shows" : "goes", static_cast<unsigned long long>(ps2::frames_run()));
        drawn = now;
    }
    // PS2_BOSS_FIGHT=frame:monster: tests: the Debug & cheats boss fight starts at that frame (as its row does, from the field)
    if (static const std::string boss = ps2::os::env("PS2_BOSS_FIGHT"); !boss.empty()) {
        static bool fought = false;
        static const unsigned long long at = std::strtoull(boss.c_str(), nullptr, 10);
        if (!fought && ps2::frames_run() >= at) {
            fought = true;
            std::string why;
            with_game_parked([&] { why = cheats::fight_monster(std::atoi(boss.c_str() + boss.find(':') + 1)); });
            std::fprintf(stderr, "[cheats] PS2_BOSS_FIGHT at frame %llu: %s\n", static_cast<unsigned long long>(ps2::frames_run()), why.empty() ? "started" : why.c_str());
        }
    }
    static const std::string spec = ps2::os::env("PS2_PARTY_MENU");  // frame:place[:reserve 0/1]
    if (!spec.empty()) {
        static const unsigned long long at = std::strtoull(spec.c_str(), nullptr, 10);
        static const int place = spec.find(':') != std::string::npos ? std::atoi(spec.c_str() + spec.find(':') + 1) : 0;
        static int step = 0;
        const unsigned long long f = ps2::frames_run();
        if (step == 0 && f >= at && g_party_button_on) {
            step = open_game_menu("PS2_PARTY_MENU", gamemenu::Page::party) ? 1 : 0;
        } else if (step == 1 && f >= at + 90 && g_game.is_open()) {
            step = 2;
            if (const auto second = spec.find(':', spec.find(':') + 1); second != std::string::npos) {  // up to the reserve's row, Enter
                const quickmenu::Command in = spec[second + 1] == '1' ? quickmenu::Command::party_in_1 : quickmenu::Command::party_in_0;
                for (int i = 0; i < 8; ++i) {
                    if (const gamemenu::Row *r = g_game.chosen(); r && r->command == in) { game_request(g_game.confirm()); break; }
                    game_request(g_game.down());
                }
            }
            for (int i = 0; i < 8; ++i) {  // to the place's row, as Down would
                const gamemenu::Row *r = g_game.chosen();
                const quickmenu::Command want_c = place == 0 ? quickmenu::Command::party_swap_0 : place == 1 ? quickmenu::Command::party_swap_1 : quickmenu::Command::party_swap_2;
                if (r && r->command == want_c) break;
                game_request(g_game.down());
            }
            game_request(g_game.confirm());
        }
    }
}
// L2, keys.ini's L2 keys or a click on the button: the Switch Party menu
bool party_button_event(const SDL_Event &e) {
    if (!g_party_button_on || any_menu_open()) return false;
    bool hit = false;
    if (e.type == SDL_CONTROLLERAXISMOTION && e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) {
        static bool down = false;
        const bool now = e.caxis.value > 16000;
        hit = now && !down;
        down = now;
    } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {
        for (int i : g_keys.inputs[keymap::L2])
            if (i == e.key.keysym.scancode) hit = true;
    } else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
        const SDL_Point at{e.button.x, e.button.y};
        hit = g_party_button.w > 0 && SDL_PointInRect(&at, &g_party_button);
    }
    return hit && open_game_menu("the Switch Party button", gamemenu::Page::party);
}

void poll() {
    window_stage("window thread: starting a pass of poll()");
    update_skip();
    update_party_button();
    if (!g_script.empty()) play_pad_script();
    ps2::quick_watchdog();
    take_key_card_answer();
#ifndef __ANDROID__
    poll_updates();
#endif
    poll_save_note();
    poll_achievements();
    SDL_Event e;
    while (timed_poll_event(e)) {
        window_stage("handling a window event");
        const EventTimer event_timer{e.type};
        if (e.type == SDL_QUIT) {
            ps2::flush_memory_card();  // right away: a save made a moment ago must not wait for the emulation to wind down
            ps2::halt("window closed");
            close_menu("the window was closed");  // a game that waits for the menu must go on to see the halt
            drop_game_menu("the window was closed");
        }
#ifdef __ANDROID__
        // Android takes the window's surface away when the app leaves the screen and may end the app there without a word: the game
        // waits behind the menu, the memory card is written now, and the surface is let go before Android destroys it. Back on the
        // screen the new surface is taken; the menu stays open until the player resumes.
        if (e.type == SDL_APP_WILLENTERBACKGROUND || e.type == SDL_APP_TERMINATING) {
            open_game_menu("the app left the screen", gamemenu::Page::debug);
            ps2::flush_memory_card();
            if (g_gpu_present) ps2::detach_window();
            continue;
        }
        if (e.type == SDL_APP_DIDENTERFOREGROUND) {
            if (g_gpu_present) {
                g_gpu_present = attach_gpu();
                int w = 0, h = 0;
                SDL_GetWindowSizeInPixels(g_window, &w, &h);
                if (g_gpu_present) ps2::resize_window(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
            }
            menu_paint();
            continue;
        }
#endif
        if (!any_menu_open() && g_note_text.empty()) {
            int w = 0, h = 0;
            window_pixels(w, h);
            if (touch::event(e, w, h)) continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE && !any_menu_open() &&
            pcsettings::player_mode()) {  // Esc quits the game at once (in a menu it goes back)
            std::fprintf(stderr, "[window] Esc: the game closes\n");
            SDL_Event quit{};
            quit.type = SDL_QUIT;
            SDL_PushEvent(&quit);
            continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_F6 && !any_menu_open()) {
            freecam_set((g_free.mode + 1) % 2);  // off, look around
            continue;
        }
        if (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_F7 && !any_menu_open() && pcsettings::standalone().on) {
            switch_camera();
            continue;
        }
        if (e.type == SDL_CONTROLLERBUTTONDOWN && e.cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSTICK && g_pads[0] && !any_menu_open() && pcsettings::standalone().on &&
            SDL_GameControllerGetButton(g_pads[0], SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) {
            switch_camera();  // L1 + R3 (R3 alone is the speed-up)
            continue;
        }
        if (e.type == SDL_CONTROLLERBUTTONDOWN && e.cbutton.button == SDL_CONTROLLER_BUTTON_LEFTSTICK && g_pads[0] && !any_menu_open() &&
            SDL_GameControllerGetButton(g_pads[0], SDL_CONTROLLER_BUTTON_LEFTSHOULDER) && SDL_GameControllerGetButton(g_pads[0], SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) {
            freecam_set((g_free.mode + 1) % 2);  // L1 + R1 + L3
            continue;
        }
#ifndef __ANDROID__
        // the title's Update button (title_extras_draw): Triangle (the controller's, or whatever keys.ini gives it), a click on it,
        // or U while it is shown
        const auto triangle = [&] {
            const auto bound = [&](int input) {
                for (int i : g_keys.inputs[keymap::Triangle])
                    if (i == input) return true;
                return false;
            };
            if (e.type == SDL_CONTROLLERBUTTONDOWN) return e.cbutton.button == SDL_CONTROLLER_BUTTON_Y;
            if (e.type == SDL_KEYDOWN) return !e.key.repeat && bound(e.key.keysym.scancode);
            if (e.type == SDL_MOUSEBUTTONDOWN) return e.button.button == SDL_BUTTON_RIGHT && bound(keymap::kMouseRight);
            return false;
        };
        if (g_update_button.w > 0 && !any_menu_open() && g_note_text.empty() &&
            (triangle() || (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT && update_button_hit()) ||
             (e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_U))) {
            open_update_page(triangle() ? "Triangle on the title" : e.type == SDL_MOUSEBUTTONDOWN ? "the title's Update button" : "U on the title");
            continue;
        }
#endif
        if (party_button_event(e)) continue;
        if (menu_event(e)) continue;
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F11 && !e.key.repeat) toggle_fullscreen();
        // F1 the quick menu (menu_event), F5 quick save, F8 quick load, F9 "something is wrong here" (the game's own buttons: keys.ini,
        // host/keymap.cpp); a help key of the player's own shows the key card at once
        if (pcsettings::player_mode() && !any_menu_open() &&
            ((e.type == SDL_KEYDOWN && !e.key.repeat && e.key.keysym.scancode == SDL_SCANCODE_F3) ||
             (e.type == SDL_CONTROLLERBUTTONDOWN && e.cbutton.button == SDL_CONTROLLER_BUTTON_RIGHTSTICK)))
            toggle_speedup();
        // a standalone game's player has the settings menu (F1) and F11; the developer's keys need --dev
        if (e.type == SDL_KEYDOWN && !e.key.repeat && !pcsettings::player_mode()) {
            if (is_help_key(e.key.keysym.scancode))
                show_key_card((std::string("key ") + SDL_GetScancodeName(e.key.keysym.scancode) + " went down").c_str());
            if (e.key.keysym.scancode == SDL_SCANCODE_F2) cycle_look();
            if (e.key.keysym.scancode == SDL_SCANCODE_F5) ps2::quick_request(ps2::QuickKey::save);
            else if (e.key.keysym.scancode == SDL_SCANCODE_F8) ps2::quick_request(ps2::QuickKey::load);
            else if (e.key.keysym.scancode == SDL_SCANCODE_F9) ps2::quick_request(ps2::QuickKey::report);
        }
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) update_display_aspect();
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) {
            note_speedup_gap();
            apply_interpolation();
        }
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED && g_gpu_present) {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(g_window, &w, &h);
            ps2::resize_window(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
        }
        if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED || e.window.event == SDL_WINDOWEVENT_EXPOSED) && g_overlay_on)
            menu_paint();  // the panel for the new size
        if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED || e.window.event == SDL_WINDOWEVENT_FOCUS_LOST)) {
            if (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                g_focus_gained_ticks = SDL_GetTicks();
                reload_keys_if_changed();
            }
            apply_mouse_mode();
        }
        if (e.type == SDL_MOUSEMOTION && (g_keys.mouse_stick || third_person::active())) {
            g_mouse_sum_x += e.motion.xrel;
            g_mouse_sum_y += e.motion.yrel;
        }
        if (e.type == SDL_MOUSEWHEEL) {
            // a turn of the wheel is a press of about a tenth of a second, which the game sees for a few frames
            (e.wheel.y > 0 ? g_wheel_up_until : g_wheel_down_until) = SDL_GetTicks() + 100;
        }
        if (e.type == SDL_CONTROLLERDEVICEADDED) open_pad(e.cdevice.which);
        if (e.type == SDL_CONTROLLERDEVICEREMOVED) close_pad(e.cdevice.which);
        if (e.type == SDL_JOYDEVICEADDED && !SDL_IsGameController(e.jdevice.which))
            std::fprintf(stderr, "[pad] %s is not used: SDL knows no button layout for it (docs/sound-pad.md: gamecontrollerdb.txt)\n",
                         or_unknown(SDL_JoystickNameForIndex(e.jdevice.which)));
    }
    window_stage("reading the controllers");
    const auto after_events = ps2::hitch::on() ? ps2::hitch::Clock::now() : ps2::hitch::Clock::time_point{};
    freecam_update();
    third_person_update();
    for (int port = 0; port < ps2::pad_count(); ++port) poll_port(port);
    if (touch::take_menu_tap() && !any_menu_open()) open_quick("the Menu button of the touch controls was tapped");
    touch_paint();
    show_notice();
    if (g_menu.is_open() && g_menu.on_debug_page()) {  // its values (HP, money) change as the game runs
        static Uint32 painted = 0;
        if (SDL_GetTicks() - painted >= 250) {
            painted = SDL_GetTicks();
            menu_paint(false);
        }
    }
    if (g_title_leave_at && (SDL_GetTicks() - g_title_leave_at) * 60 / 1000 >= static_cast<Uint32>(kTitleHold + kTitleFade)) {
        g_title_leave_at = 0;
        g_game_from_title = true;  // (before it opens: its first drawing is over black already)
        g_field_open_at = SDL_GetTicks() | 1u;
        g_field_close_at = 0;
        if (open_game_menu("SETTINGS on the title screen")) {
            g_field_open_at = SDL_GetTicks() | 1u;  // (the first opening reads the menu's art from the disc first)
        } else {
            g_field_open_at = 0;
            g_game_from_title = false;
            ps2::title_extra_back();
        }
    }
    {  // the title screen's SETTINGS word (title_word_draw): shown while the game's menu is up, drawn again when it moves or fades
        const ps2::TitleExtraPlace place = ps2::title_extra_place();
        const bool want = pcsettings::player_mode() && place.shown && !any_menu_open();  // (a note is drawn over it)
        static bool tried = false;
        if (want && !gamemenu::assets_ready() && !tried) {  // (the program's name under the logo is in it too, whatever SETTINGS is drawn with)
            tried = true;
            std::string reason;
            if (!load_menu_art(reason)) std::fprintf(stderr, "[title] the game's menu font cannot be read (%s): no title words of ours\n", reason.c_str());
        }
        static std::vector<std::uint32_t> probe;
        int pw = 0, ph = 0;
        const bool own = ps2::title_extra_word(probe, pw, ph);  // the game's own letters (title_extra_text), else its menu font
        const bool on = want && (own || gamemenu::assets_ready());
        int w = 0, h = 0;
        window_pixels(w, h);
        static std::string drawn;
        const std::string now = on ? std::to_string(place.x) + "," + std::to_string(place.y) + "," + std::to_string(place.height) + "," +
                                         std::to_string(std::lround(place.alpha * 255)) + "," + std::to_string(std::lround(place.grey * 255)) + "," +
                                         std::to_string(w) + "x" + std::to_string(h) + "," + std::to_string(ps2::display_aspect()) + "," + std::to_string(g_sharp_next) + (own ? ",own" : "")
#ifndef __ANDROID__
                                         + (g_update_available ? ",update" : "")
#endif
                                   : "";
        g_title_word_on = on;
        if (!on) g_update_button = {};  // (the title gone: its button is no more, whether or not the overlay is drawn again)
        if (now != drawn) {
            drawn = now;
            menu_paint(false);
#ifndef __ANDROID__
            // the pointer over the title while its Update button is there (a click opens the page), hidden again after it
            static bool pointer = false;
            const bool want_pointer = on && g_update_available && !SDL_GetRelativeMouseMode();
            if (want_pointer != pointer && !any_menu_open()) SDL_ShowCursor(want_pointer ? SDL_ENABLE : SDL_DISABLE);
            pointer = want_pointer;
#endif
        }
    }
    if (g_title_back_at && screen_dark() <= 0) {
        g_title_back_at = 0;
        menu_paint(false);  // the overlay off
    }
    if ((g_title_leave_at || g_title_back_at) && !any_menu_open()) {  // the fade, a step every picture of the screen
        static Uint32 faded = 0;
        if (SDL_GetTicks() - faded >= 16) faded = SDL_GetTicks(), menu_paint();  // shown again: a held game sends no pictures
    }
    if ((g_game_from_field || g_game_from_title) && g_game.is_open()) {
        if (g_field_close_at && field_frames(g_field_close_at) >= kMenuOut + kFieldHold + (g_game_from_field ? kFieldOut : 0))
            close_game_menu("the fade ended");
        else if (g_field_close_at || field_frames(g_field_open_at) < kFieldOut + kFieldHold + kFieldIn) {  // a step every picture
            static Uint32 faded = 0;
            if (SDL_GetTicks() - faded >= 16) faded = SDL_GetTicks(), menu_paint();  // shown again: a held game sends no pictures
        }
    }
    if (g_game.is_open()) {  // its hand and bar move as the game's do (about 30 drawings a second)
        static Uint32 painted = 0;
        if (SDL_GetTicks() - painted >= 33) {
            painted = SDL_GetTicks();
            if (SDL_GetTicks() % 1000 < 34) g_game_content = true;  // and its values (the update check, the screen's rate) once a second
            menu_paint(false);
        }
    }
    if (g_menu_redraw) menu_show_again();
    if (ps2::hitch::on() && ps2::hitch::ms_since(after_events) > ps2::hitch::threshold_ms() / 3)
        std::fprintf(stderr, "[hitch] reading the controllers and the notice took %.1f ms%s", ps2::hitch::ms_since(after_events), "\n");
}

void show_pixels(const std::uint32_t *rgba, std::uint32_t w, std::uint32_t h) {
    static bool tex_wide = false;
    if (w != g_tex_w || h != g_tex_h || tex_wide != ps2::g_options.widescreen) {
        if (w != g_tex_w || h != g_tex_h) {
            if (g_texture) SDL_DestroyTexture(g_texture);
            g_texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, static_cast<int>(w), static_cast<int>(h));
        }
        tex_wide = ps2::g_options.widescreen;  // the quick menu can switch it while the game runs
        SDL_RenderSetLogicalSize(g_renderer, static_cast<int>(w), static_cast<int>(static_cast<float>(w) / (tex_wide ? ps2::display_aspect() : 4.0f / 3.0f)));
        g_tex_w = w;
        g_tex_h = h;
    }
    SDL_UpdateTexture(g_texture, nullptr, rgba, static_cast<int>(w * 4));
    SDL_RenderClear(g_renderer);
    SDL_RenderCopy(g_renderer, g_texture, nullptr, nullptr);
    draw_menu_sdl();
    SDL_RenderPresent(g_renderer);
}

// Emulation thread, once or twice per frame (the same answer for one frame).
// Skip Arts draws only what it shows (emulation thread, once a frame): drawing every frame at 4x kept a skipped Mystic at 1.5 times the
// normal speed. Of every kSkipCycle frames the last kSkipDrawn are drawn, so both of the game's picture buffers are whole, and the last
// one is shown. True when this frame is that one.
constexpr int kSkipCycle = 16, kSkipDrawn = 4;
bool g_leaving_out = false;
int g_skip_place = 0;
bool skip_frame_shown(bool skipping) {
    int &place = g_skip_place;
    place = skipping ? (place + 1) % kSkipCycle : 0;
    const bool leave_out = skipping && place < kSkipCycle - kSkipDrawn;
    if (leave_out != g_leaving_out) ps2::post_leave_out(g_leaving_out = leave_out);
    return place == kSkipCycle - 1;
}

// Speed-up and Battle Speed on a graphics chip that cannot draw every frame that fast: at 4x a battle is 240 pictures a second for a screen
// that shows 60, and with the chip full the game fell to 1x whenever a scene got heavy (54 to 130 frames a second in an attack at 1080p on
// an RX 5600 XT). Then only the frames before each picture shown are drawn: of `cycle` frames the last kThinDrawn (both of the game's picture
// buffers), the last one shown. The game's own code runs every frame. A level that does not make it faster is given back (the processor is
// the limit); a higher one is tried less and less often for being needed still. The first stays once it was needed: at 4x it shows as many
// pictures as a 60 Hz screen does. Emulation thread, once a frame.
constexpr int kThinCycle[] = {1, 4, 6, 8}, kThinDrawn = 2;
class Thinner {
public:
    // whether this frame's picture is shown; `every` answers for a chip that keeps up (shown_this_frame)
    template <typename Every> bool shown(int speed, const Every &every) {
        static const bool off = ps2::os::env("PS2_SPEEDUP_THIN") == "0";  // (tests)
        if (speed <= 1 || !g_gpu_present || off) {
            if (level_) set_level(0, "normal speed");
            speed_ = 0;
        } else {
            if (speed != speed_) start(speed);
            measure();
        }
        if (!level_) {
            leave_out(false);
            if (settle_ > 0) { --settle_; return false; }  // the buffers hold frames that were left out: whole again two frames on
            return every();
        }
        const int cycle = kThinCycle[level_];
        place_ = (place_ + 1) % cycle;
        leave_out(place_ == cycle - 1 || place_ < cycle - 1 - kThinDrawn);  // from this frame's end to the next one's
        return place_ == cycle - 1;
    }

private:
    int level_ = 0, speed_ = 0, place_ = 0, settle_ = 0, frames_ = 0, from_level_ = 0;
    double since_ = 0, good_since_ = 0, hold_ = 3, raise_after_ = 0, lowered_at_ = -100, rate_before_ = 0;
    bool judging_ = false;

    static double seconds() { return static_cast<double>(SDL_GetPerformanceCounter()) / static_cast<double>(SDL_GetPerformanceFrequency()); }
    static void leave_out(bool on) {
        if (on != g_leaving_out) ps2::post_leave_out(g_leaving_out = on);
    }
    void start(int speed) {
        speed_ = speed;
        since_ = good_since_ = seconds();
        frames_ = 0, hold_ = 3, raise_after_ = 0, judging_ = false;
    }
    void set_level(int level, const char *why) {
        static const bool log = !ps2::os::env("PS2_SPEED_LOG").empty();
        if (log) std::fprintf(stderr, "[speed] frame %llu: draws %d of %d frames (%s)\n", static_cast<unsigned long long>(ps2::frames_run()), level ? kThinDrawn : 1, kThinCycle[level], why);
        if (!level) settle_ = kThinDrawn;
        level_ = level;
        place_ = 0;
        good_since_ = seconds();
    }
    void measure() {
        ++frames_;
        const double now = seconds(), took = now - since_;
        if (took < 0.2) return;
        const double rate = frames_ / took, wanted = (ps2::g_options.pal ? 50.0 : 60.0) * speed_;
        since_ = now, frames_ = 0;
        if (took > 1.0) { judging_ = false; good_since_ = now; return; }  // a load or an open menu, not a slow scene
        if (judging_) {  // the level went up one measure ago
            judging_ = false;
            if (rate < rate_before_ * 1.05 && rate < 0.92 * wanted) {
                set_level(from_level_, "no faster: the processor is the limit");
                raise_after_ = now + 5;
                return;
            }
        }
        if (rate < 0.92 * wanted) {
            good_since_ = now;
            if (level_ + 1 < static_cast<int>(std::size(kThinCycle)) && now >= raise_after_) {
                if (now - lowered_at_ < 1.5) hold_ = std::min(hold_ * 2, 24.0);
                from_level_ = level_, rate_before_ = rate, judging_ = true;
                set_level(level_ + 1, "behind");
            }
        } else if (level_ > 1 && now - good_since_ > hold_) {
            lowered_at_ = now;
            set_level(level_ - 1, "keeps up");
        }
    }
};

bool shown_this_frame() {
    static std::uint64_t asked = ~0ull, next = 0;
    static bool answer = true;
    if (current_speed() <= 1) {
        asked = ~0ull;
        next = 0;
        return true;
    }
    const std::uint64_t frame = ps2::frames_run();
    if (frame == asked) return answer;
    asked = frame;
    const std::uint64_t now = SDL_GetPerformanceCounter();
    const std::uint64_t period = g_speedup_gap.load(std::memory_order_relaxed);
    answer = now >= next;
    // Keep the cadence when a frame is a little late. Skip past missed slots after a stall.
    if (answer) {
        if (now - next >= period) next = now;
        next += period;
    }
    return answer;
}

// About 2 s of pictures: the renderer works, so a later crash does not send the next start back to Vulkan (settings.cpp
// check_renderer_start). Called for each picture shown, from present() or the threaded vblank, whichever this run uses.
void note_picture_shown() {
    static int shown = 0;
    if (shown < 120 && ++shown == 120) pcsettings::renderer_started();
}

void present() {
    if (!shown_this_frame()) {
        if (g_gpu_present) ps2::keep_frame_depth();  // the effects of the next picture shown need this frame's depth
        return;
    }
    g_game_shown_ticks.store(SDL_GetTicks(), std::memory_order_relaxed);
    note_picture_shown();
    if (g_gpu_present) {
        ps2::present_frame();
        return;
    }
    std::uint32_t w = 0, h = 0;
    if (ps2::display_frame(g_pixels, w, h)) show_pixels(g_pixels.data(), w, h);
}

double audio_seconds() { return static_cast<double>(SDL_GetPerformanceCounter()) / static_cast<double>(SDL_GetPerformanceFrequency()); }

double queued_ms() { return g_pipe ? g_pipe->queued_ms() : 0.0; }  // the game's sound waiting for the device, in milliseconds of game time

void write_audio_dumps();
void note_audio();

// PS2_NO_LIMIT=1 (docs/speed.md): a window run goes as fast as it can, with no wait for the sound device and no wait for the clock, to
// measure what the processor threads and the graphics chip can do. The sound plays out of step (it is dropped when it runs too far
// behind). Off unless set; "0" counts as off.
bool no_limit() {
    static const bool on = [] {
        const std::string value = ps2::os::env("PS2_NO_LIMIT");
        const bool set = !value.empty() && value != "0";
        if (set) std::fprintf(stderr, "[pace] PS2_NO_LIMIT is set: the game runs with no speed limit; the sound plays out of step\n");
        return set;
    }();
    return on;
}

// PS2_PACE=audio: the sound device paces the game (the game waits while more than ~80 ms of sound is waiting), as before. A device
// that takes its sound in large blocks (wireless headsets over WASAPI) then makes the frames uneven: seven of 20 ms, one of 30 ms, one
// of 3 ms, about six times a second (measured with Urban Reign and a Corsair HS80), which shows as judder in every camera pan even
// at a steady 50 fps. By default the clock paces the game instead, one frame every 1/50 or 1/60 s, and the sound only steers that
// clock: frames up to 1% longer while more sound than kSteerMs is waiting, up to 1% shorter while less. The sound stretcher still
// covers a game that runs slow.
bool audio_paced() {
    static const bool on = ps2::os::env("PS2_PACE") == "audio";
    return on;
}

constexpr double kSteerMs = 90.0;  // the sound the clock-paced game keeps waiting for the device: enough that a device taking large blocks does not dip it under the stretcher's gap guard (~45 ms with a 20 ms frame), which would stretch the sound for no reason

// Waits until the performance counter reaches `target`: sleeps, then spins the last stretch, for a frame edge within a few
// microseconds (a sleep alone wakes late, which is the unevenness this is meant to remove). The stretch spun is how late a sleep
// has woken here lately, never more than the 2 ms it always was: Linux wakes within about 0.1 ms, so a whole sleep took the place
// of up to 2 ms of sched_yield a frame (that spin was 14 % of the window run's processor time in the field, 2026-12-16).
void wait_until(std::uint64_t target) {
    static double late_ms = 2.0;  // how late a sleep wakes on this machine: the largest seen lately, then slowly less
    const double frequency = static_cast<double>(SDL_GetPerformanceFrequency());
    for (;;) {
        const std::uint64_t now = SDL_GetPerformanceCounter();
        if (now >= target) return;
        const double left_ms = static_cast<double>(target - now) * 1000.0 / frequency;
        const double margin_ms = std::clamp(late_ms + 0.1, 0.25, 2.0);
        if (left_ms <= margin_ms) {
            std::this_thread::yield();
            continue;
        }
        const double ask_ms = left_ms - margin_ms;
        std::this_thread::sleep_for(std::chrono::microseconds(static_cast<std::int64_t>(ask_ms * 1000.0)));
        const double slept_ms = static_cast<double>(SDL_GetPerformanceCounter() - now) * 1000.0 / frequency;
        const double late = std::max(slept_ms - ask_ms, 0.0);
        late_ms = late > late_ms ? late : late_ms * 0.98 + late * 0.02;
    }
}

// The speed-up clock targets 4x and drops missed frame deadlines after a stall.
std::uint64_t g_fast_next = 0;

void pace() {
    if (no_limit()) return;
    if (const int speed = current_speed(); speed > 1) {
        const double frequency = static_cast<double>(SDL_GetPerformanceFrequency());
        const auto period = static_cast<std::uint64_t>(frequency / ((ps2::g_options.pal ? 50.0 : 60.0) * speed));
        const std::uint64_t now = SDL_GetPerformanceCounter();
        g_fast_next += period;
        if (now >= g_fast_next + period) g_fast_next = now;
        wait_until(g_fast_next);
        g_last = SDL_GetPerformanceCounter();
        if (g_audio) {
            if (g_skipping.load(std::memory_order_relaxed)) { g_pipe->flush(); return; }  // Skip Arts: no sound while it rushes
            g_pipe->set_fast(true);  // the sound plays as fast as the game makes it, without a change of pitch
            g_pipe->frame(audio_seconds());  // how fast the game makes sound sets how fast it is played
            if (g_pipe->queued_ms() > 6.0 * kSteerMs) g_pipe->flush();  // the sound cannot keep up even played faster
        }
        return;
    }
    g_fast_next = 0;
    if (g_audio) g_pipe->set_fast(false);
    static bool stuck = false;  // the device took no sound for a second; the clock paces the game until it takes some again
    if (g_audio && !audio_paced() && !stuck) {
        g_pipe->frame(audio_seconds());
        const double started = audio_seconds();
        const double frequency = static_cast<double>(SDL_GetPerformanceFrequency());
        const double steer = std::clamp((g_pipe->queued_ms() - kSteerMs) / kSteerMs * 0.02, -0.01, 0.01);
        const auto period = static_cast<std::uint64_t>(frequency / (ps2::g_options.pal ? 50.0 : 60000.0 / 1001.0) * (1.0 + steer));
        const std::uint64_t now = SDL_GetPerformanceCounter();
        // more than two frames behind (a load, a hold): start counting again from now rather than rushing to catch up
        if (g_last && now < g_last + 2 * period) {
            g_last += period;
            wait_until(g_last);
        } else {
            g_last = now;
        }
        // a device that takes far less than the game makes (or none at all) must still hold the game: the old wait, as a ceiling
        const double hold = audio_seconds();
        while (g_pipe->queued_ms() > 3.0 * kSteerMs && audio_seconds() - hold < 1.0) SDL_Delay(1);
        const double waited = audio_seconds() - started;
        g_pipe->note_wait(waited);
        note_audio();
        if (audio_seconds() - hold >= 1.0) {
            std::fprintf(stderr, "[audio] the sound device took no sound for a second (unplugged?); the clock paces the game until it does\n");
            stuck = true;
        }
        return;
    }
    if (g_audio && !(stuck && g_pipe->full())) {
        // The audio device clock paces emulation: wait while more than ~80 ms of sound is waiting. The pipe times the game between
        // the frames (how much it slows down decides how much the sound is stretched) and does not count this wait as slowness.
        g_pipe->frame(audio_seconds());
        const double started = audio_seconds();
        while (g_pipe->full() && audio_seconds() - started < 1.0) SDL_Delay(1);  // at most a second: a stopped device must not hold the game
        const double waited = audio_seconds() - started;
        g_pipe->note_wait(waited);
        note_audio();
        if (!stuck && waited >= 1.0) std::fprintf(stderr, "[audio] the sound device took no sound for a second (unplugged?); the clock paces the game until it does\n");
        stuck = waited >= 1.0;
        return;
    }
    const std::uint64_t frequency = SDL_GetPerformanceFrequency();
    const std::uint64_t period = ps2::g_options.pal ? frequency / 50 : frequency * 1001 / 60000;  // NTSC fields are 59.94 a second (system.cpp, frame_cycles)
    const std::uint64_t now = SDL_GetPerformanceCounter();
    if (g_last && now - g_last < period) {
        SDL_Delay(static_cast<Uint32>((period - (now - g_last)) * 1000 / frequency));
        g_last += period;
    } else {
        g_last = now;
    }
}

double process_cpu_seconds() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const auto ticks = [](const FILETIME &t) { return static_cast<double>((static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime); };
    return (ticks(kernel) + ticks(user)) / 1e7;
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) + static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
#endif
}

double resident_mb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
    return static_cast<double>(counters.WorkingSetSize) / (1024.0 * 1024.0);
#elif defined(__APPLE__)
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return 0.0;
    return static_cast<double>(info.resident_size) / (1024.0 * 1024.0);
#else
    long pages = 0, resident = 0;
    if (std::FILE *f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return static_cast<double>(resident) * static_cast<double>(sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
#endif
}

void show_speed() {
    static std::uint64_t start = 0, frames = 0;
    static double cpu_start = 0.0, gpu_start = 0.0;
    const std::uint64_t now = SDL_GetPerformanceCounter();
    const int cur_scale = static_cast<int>(ps2::video_scale());
    const bool other = ps2::gs::backend_on();
    if (cur_scale != g_scale_now) {
        g_scale_now = g_scale_next = cur_scale;
        if (other == g_other_renderer) keep_scale(cur_scale);  // else the painter cut it to its 4x for this run, or the other one has its own back
    }
    g_other_renderer = other;
    if (!start) {
        start = now;
        cpu_start = process_cpu_seconds();
        gpu_start = ps2::gpu_busy_ms();
    }
    ++frames;
    const double seconds = static_cast<double>(now - start) / static_cast<double>(SDL_GetPerformanceFrequency());
    if (seconds < 1.0) return;
    const double cpu = process_cpu_seconds(), gpu = ps2::gpu_busy_ms();
    char title[192];
    const double queued = queued_ms();
    char stretched[40] = "";  // "audio 62 ms" is the game's sound waiting; when it is played slower, by how much
    if (g_pipe && g_pipe->tempo() < 0.995) std::snprintf(stretched, sizeof stretched, ", stretched x%.1f", 1.0 / g_pipe->tempo());
    std::snprintf(title, sizeof title, "ps2-native-recomp  %.1f fps  CPU %.0f%%  GPU %.0f%%  RAM %.0f MB  audio %.0f ms%s", static_cast<double>(frames) / seconds,
                  (cpu - cpu_start) / seconds * 100.0, (gpu - gpu_start) / (seconds * 10.0), resident_mb(), queued, stretched);
    g_speed_title = title;
    refresh_title();
    // PS2_SPEED_LOG=<seconds>: the same line in the log every so many seconds (a phone has no title bar to read it from)
    static const int log_every = std::atoi(ps2::os::env("PS2_SPEED_LOG").c_str());
    static int logged = 0;
    if (log_every > 0 && ++logged % log_every == 0)
        std::fprintf(stderr, "[speed] frame %llu: %s\n", static_cast<unsigned long long>(ps2::frames_run()), title + std::strlen("ps2-native-recomp  "));
    start = now;
    frames = 0;
    cpu_start = cpu;
    gpu_start = gpu;
}

// PS2_PRESENT_LOG=1: once a second, how long the emulation thread waited per frame for the window thread (post_present: the
// window thread is two pictures behind) and for the sound (pace), and how the window thread's time was spent (docs/speed.md).
struct WaitLog {
    using Clock = std::chrono::steady_clock;
    bool on = std::getenv("PS2_PRESENT_LOG") != nullptr;
    Clock::time_point since = Clock::now();
    double post = 0, sound = 0, seen_working = 0, seen_idle = 0;
    std::atomic<double> working{0}, idle{0};  // written by the window thread, read by the emulation thread
    std::uint32_t frames = 0;
    static double ms(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }
    void emulation_frame() {
        if (++frames < 60) return;
        const double seconds = std::chrono::duration<double>(Clock::now() - since).count();
        std::fprintf(stderr, "[waits] %.1f frames/s; emulation thread per frame: waiting for the window thread %.2f ms, for the sound %.2f ms; window thread per second: rendering %.0f ms, no work %.0f ms\n",
                     frames / seconds, post / frames, sound / frames, (working.load() - seen_working) / seconds, (idle.load() - seen_idle) / seconds);
        since = Clock::now();
        post = sound = 0;
        seen_working = working.load();
        seen_idle = idle.load();
        frames = 0;
    }
};
WaitLog &waits() {  // made on first use, not when the program loads, so switches.txt can set PS2_PRESENT_LOG
    static WaitLog log;
    return log;
}

// PS2_FRAME_LOG=<file>: one line per emulated frame, to find what happens when a scene suddenly gets slow (docs/speed.md, the arena).
// Columns: frame number, milliseconds since the previous frame, CPU milliseconds all the threads used meanwhile, milliseconds the emulation
// thread waited for the window thread and for the sound, shapes drawn, vector programs run by the slow interpreter, sound queued (ms).
struct FrameLog {
    std::FILE *file = nullptr;
    std::uint64_t last_counter = 0, last_prims = 0, last_interpreted = 0;
    double last_cpu = 0;
    FrameLog() {
        const std::string path = ps2::os::env("PS2_FRAME_LOG");
        if (!path.empty()) {
            file = ps2::os::open(path, "w");
            if (file) std::fprintf(file, "frame wall_ms cpu_ms wait_window_ms wait_sound_ms shapes interpreted audio_ms\n");
        }
    }
    void frame(double wait_window_ms, double wait_sound_ms, double queued_ms) {
        const std::uint64_t now = SDL_GetPerformanceCounter();
        const double cpu = process_cpu_seconds();
        const std::uint64_t prims = ps2::primitives_drawn(), interpreted = ps2::vu1_interpreted_calls();
        if (last_counter)
            std::fprintf(file, "%llu %.2f %.2f %.2f %.2f %llu %llu %.0f\n", static_cast<unsigned long long>(ps2::frames_run()),
                         static_cast<double>(now - last_counter) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency()), (cpu - last_cpu) * 1000.0,
                         wait_window_ms, wait_sound_ms, static_cast<unsigned long long>(prims - last_prims), static_cast<unsigned long long>(interpreted - last_interpreted), queued_ms);
        last_counter = now;
        last_cpu = cpu;
        last_prims = prims;
        last_interpreted = interpreted;
        if (ps2::frames_run() % 60 == 0) std::fflush(file);
    }
};
FrameLog &frame_log() {  // made on first use, so switches.txt can set PS2_FRAME_LOG
    static FrameLog log;
    return log;
}

void on_vblank() {
    show_speed();
    poll();
    present();
#ifdef PS2_RETROACHIEVEMENTS
    achievements::frame();
#endif
    pace();
    if (frame_log().file) frame_log().frame(0.0, 0.0, queued_ms());
}

// The quick menu with threads: the emulation thread waits here, at the end of its frame, until the menu closes.
void hold_for_menu() {
    const auto held = [] { return g_menu_hold.load(std::memory_order_acquire) || g_field_hold.load(std::memory_order_acquire); };
    if (!held()) return;
    const double since = audio_seconds();
    g_menu_parked.store(true, std::memory_order_release);
    // (a halted game goes on whatever holds it, to see the halt and end: nothing must keep the window waiting for it)
    while (held() && !ps2::halted()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    g_menu_parked.store(false, std::memory_order_release);
    if (g_pipe) g_pipe->note_wait(audio_seconds() - since);  // the wait is no slowness of the game: no stretched sound after it
    g_last = 0;
}

// PS2_AUDIO_DUMP=<file.wav>: the sound exactly as the stretcher hands it to the sound device (no silence where it ran short),
// PS2_AUDIO_HEARD=<file.wav>: what the speaker got, silence included. 48000 Hz 16-bit stereo. The header is brought up to date
// about once a second, so a run that is killed keeps a file that plays up to there.
class WavOut {
public:
    ~WavOut() { close(); }
    bool open(const std::string &path) {
        file_ = ps2::os::open(path, "wb");
        if (!file_) std::fprintf(stderr, "[audio] cannot write %s\n", path.c_str());
        path_ = path;
        if (file_) header();
        return file_ != nullptr;
    }
    void write(const std::int16_t *samples, std::size_t frames) {
        if (!file_ || frames_ + frames > (0xFFFFFFFFull - 36) / 4) return;
        std::fwrite(samples, 4, frames, file_);
        frames_ += frames;
        if (frames_ - synced_ >= 48000) header();
    }
    void close() {
        if (!file_) return;
        header();
        std::fclose(file_);
        file_ = nullptr;
        std::fprintf(stderr, "[audio] wrote %llu samples (%.2f s) to %s\n", static_cast<unsigned long long>(frames_), static_cast<double>(frames_) / 48000.0, path_.c_str());
    }

private:
    void header() {
        const std::uint32_t bytes = static_cast<std::uint32_t>(frames_ * 4);
        const std::uint32_t words[] = {0x46464952u, 36 + bytes, 0x45564157u, 0x20746D66u, 16, 0x00020001u, 48000, 48000 * 4, 0x00100004u, 0x61746164u, bytes};
        std::fseek(file_, 0, SEEK_SET);
        std::fwrite(words, 4, sizeof words / 4, file_);
        std::fseek(file_, 0, SEEK_END);
        std::fflush(file_);
        synced_ = frames_;
    }
    std::FILE *file_ = nullptr;
    std::string path_;
    std::uint64_t frames_ = 0, synced_ = 0;
};

WavOut g_dump, g_heard;

// PS2_AUDIO_PUSHLOG=<file>: when the sound chip pushed its sound and when each video frame ended (time in seconds, kind and size, waiting
// ms, frame), written at the end. tests/stretch_test.cpp replay <file> runs the sound pipe on the real timing (docs/sound.md).
struct PushLog {
    struct Row {
        double time;
        int kind, frames;
        float waiting;
        unsigned frame;
    };
    std::vector<Row> rows;
    std::string path = ps2::os::env("PS2_AUDIO_PUSHLOG");
    void add(int kind, int frames, double now) {
        if (!path.empty()) rows.push_back({now, kind, frames, static_cast<float>(queued_ms()), static_cast<unsigned>(ps2::frames_run())});
    }
    void write() {
        if (path.empty()) return;
        if (std::FILE *f = ps2::os::open(path, "w")) {
            for (const Row &r : rows) std::fprintf(f, "%.6f %d %.1f %u\n", r.time, r.kind * 100000 + r.frames, static_cast<double>(r.waiting), r.frame);
            std::fclose(f);
        }
        path.clear();
    }
};
PushLog &pushlog() {  // made on first use, so switches.txt can set PS2_AUDIO_PUSHLOG
    static PushLog log;
    return log;
}

struct Tone {
    int hz, ms;
};
constexpr Tone kBeepSaved[] = {{1047, 90}};
constexpr Tone kBeepLoaded[] = {{784, 80}, {0, 40}, {1047, 80}};
constexpr Tone kBeepReport[] = {{1047, 70}, {0, 40}, {784, 70}, {0, 40}, {523, 110}};
constexpr Tone kBeepTrouble[] = {{196, 300}};
bool g_beep_running = false;

// Adds the tone that was asked for to the game's sound (48000 Hz stereo), in place. Runs on the sound device's thread.
void mix_beep(std::int16_t *samples, std::size_t frames) {
    static const Tone *seq = nullptr;
    static std::size_t count = 0, index = 0;
    static int left = 0, total = 0;
    static double phase = 0.0;
    if (const int kind = g_beep_request.exchange(0)) {
        seq = kind == 1 ? kBeepSaved : kind == 2 ? kBeepLoaded : kind == 3 ? kBeepReport : kBeepTrouble;
        count = kind == 1 ? std::size(kBeepSaved) : kind == 2 ? std::size(kBeepLoaded) : kind == 3 ? std::size(kBeepReport) : std::size(kBeepTrouble);
        index = 0;
        total = left = seq[0].ms * 48;
        phase = 0.0;
    }
    g_beep_running = seq != nullptr;
    for (std::size_t i = 0; seq && i < frames; ++i) {
        while (left == 0) {
            if (++index >= count) {
                seq = nullptr;
                g_beep_running = false;
                return;
            }
            total = left = seq[index].ms * 48;
            phase = 0.0;
        }
        const int position = total - left--;
        if (!seq[index].hz) continue;
        const double ramp = std::min({1.0, position / 240.0, left / 240.0});  // 5 ms in and out, so the tone does not click
        const int v = static_cast<int>(std::sin(phase) * ramp * 3500.0);
        phase += 2.0 * 3.14159265358979 * seq[index].hz / 48000.0;
        for (int ch = 0; ch < 2; ++ch) samples[i * 2 + ch] = static_cast<std::int16_t>(std::clamp(samples[i * 2 + ch] + v, -32768, 32767));
    }
}

// The sound chip's batches of 32 frames arrive here on the emulation thread.
void queue_audio(const std::int16_t *samples, std::size_t frames) {
    const double now = audio_seconds();
    pushlog().add(0, static_cast<int>(frames), now);
    g_pipe->push(samples, frames, now);
}

// The sound device asks for its next block (its own thread): the pipe hands over the game's sound, stretched when the game is slow,
// and the tone for F5, F8 and F9 is mixed on top.
void audio_callback(void *, Uint8 *stream, int length) {
    static thread_local bool named = false;  // the sound device's own thread
    if (!named) {
        named = true;
        ps2::crash::enter_thread(ps2::crash::Thread::Sound);
    }
    ps2::crash::test_poll(ps2::crash::Thread::Sound);
    g_pipe->render(reinterpret_cast<std::int16_t *>(stream), static_cast<std::size_t>(length) / 4, audio_seconds(), mix_beep);
    // a standalone game's volume (settings menu, 0 to 10): a square curve, which the ear hears as even steps
    if (pcsettings::standalone().on) {
        const int volume = pcsettings::current().volume;
        if (volume < 10) {
            const std::int32_t gain = volume * volume * 65536 / 100;
            std::int16_t *samples = reinterpret_cast<std::int16_t *>(stream);
            for (int i = 0; i < length / 2; ++i) samples[i] = static_cast<std::int16_t>(samples[i] * gain >> 16);
        }
    }
}

void write_audio_dumps() {
    static std::vector<std::int16_t> chunk;
    if (g_pipe->device_tap.on) {
        chunk.clear();
        g_pipe->device_tap.take(chunk);
        g_dump.write(chunk.data(), chunk.size() / 2);
    }
    if (g_pipe->heard_tap.on) {
        chunk.clear();
        g_pipe->heard_tap.take(chunk);
        g_heard.write(chunk.data(), chunk.size() / 2);
    }
}

// once per video frame (from pace): the dump files, and a line when the sound had to stop for lack of sound
void note_audio() {
    static std::uint64_t seen = 0, last_report = 0;
    write_audio_dumps();
    pushlog().add(1, 0, audio_seconds());
    const std::uint64_t dry = g_pipe->stats().dry;
    const std::uint64_t now = SDL_GetPerformanceCounter();
    if (dry > seen && (!last_report || now - last_report > 5 * SDL_GetPerformanceFrequency())) {
        std::fprintf(stderr, "[audio] the sound ran dry at frame %llu (%llu times so far): the game runs slower than real time%s\n", static_cast<unsigned long long>(ps2::frames_run()),
                     static_cast<unsigned long long>(dry), g_pipe->config().stretch ? " than the sound can be stretched to" : "");
        last_report = now;
    }
    seen = dry;
}

// at the end of a window run: how much sound the game made, how it was played, and how much silence there was
void finish_audio() {
    if (g_audio && g_pipe) {
        SDL_CloseAudioDevice(g_audio);  // the device thread stops here
        g_audio = 0;
        write_audio_dumps();
        const ps2sound::PipeStats s = g_pipe->stats();
        const double wall = s.first >= 0.0 ? s.last - s.first : 0.0;
        std::fprintf(stderr, "[audio] the device got %.2f s of sound in %.2f s; the queue ran dry %llu times (about %.2f s of silence in between), %llu samples dropped\n",
                     static_cast<double>(s.pushed) / 48000.0, wall, static_cast<unsigned long long>(s.dry), static_cast<double>(s.silence) / 48000.0,
                     static_cast<unsigned long long>(s.dropped));
        if (g_pipe->config().stretch)
            std::fprintf(stderr, "[audio] stretching: %.2f s of game sound played as %.2f s, %.2f s of that stretched (slowest tempo x%.2f; %.2f s at the limit of x%.1f, where it runs dry like without stretching)\n",
                         s.consumed / 48000.0, static_cast<double>(s.played) / 48000.0, static_cast<double>(s.stretched) / 48000.0, 1.0 / s.slowest,
                         static_cast<double>(s.at_cap) / 48000.0, g_pipe->config().max_ratio);
        else
            std::fprintf(stderr, "[audio] stretching is off (PS2_AUDIO_STRETCH=0)\n");
        pushlog().write();
        g_dump.close();
        g_heard.close();
    }
}

}

void poll_input() { poll(); }

// Between open_window and run_window the runner loads what earlier runs compiled (the live vector programs and translated code windows,
// main.cpp). That can take long: on one player's PC a single library of the cache took 11 s to load (a virus scanner most likely) and the
// window took no message for about a minute. Windows marks such a window "not responding" after 5 s and ends the program when it is clicked
// (exit code CFFFFFFF, no crash line in the log). So the work runs on a helper thread (with the emulation's big stack)
// while this thread lets SDL take the window's messages. SDL_PumpEvents only queues the events: a close request waits in the queue for
// run_window, which handles it as usual.
void while_window_answers(const std::function<void()> &work) {
    std::atomic<bool> finished{false};
    ps2::host::BigStackThread helper([&] {
        work();
        finished.store(true);
    });
    while (!finished.load()) {
        SDL_PumpEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    helper.join();
}

bool open_window(bool fullscreen) {
    const std::string script = ps2::os::env("PS2_PAD_SCRIPT"), pad_log = ps2::os::env("PS2_PAD_LOG"), no_beep = ps2::os::env("PS2_NO_BEEP");
    g_beep_on = no_beep.empty() || no_beep == "0";
    g_pad_log = !pad_log.empty() && pad_log != "0";
    if (!script.empty()) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    // button layouts for pads SDL does not know by itself: a gamecontrollerdb.txt next to ps2run (SDL_GAMECONTROLLERCONFIG_FILE
    // and SDL_GAMECONTROLLERCONFIG work too)
    if (char *base = SDL_GetBasePath()) {
        const std::string db = std::string(base) + "gamecontrollerdb.txt";
        SDL_free(base);
        if (SDL_RWops *file = SDL_RWFromFile(db.c_str(), "rb")) std::fprintf(stderr, "[pad] %d button layouts from %s\n", SDL_GameControllerAddMappingsFromRW(file, 1), db.c_str());
    }
    if (!script.empty()) load_pad_script(script);
    g_keys_path = ps2::os::env("PS2_KEYS");
    if (g_keys_path.empty()) g_keys_path = ps2::quick_folder("keys.ini");  // next to the memory card, like the quick saves
    if (const std::string word = ps2::os::env("PS2_LOOK"); !word.empty()) {
        for (int i = 0; i < keymap::kLookCount; ++i)
            if (word == keymap::look_word(i) || word == std::to_string(i)) g_look = i, g_look_forced = true;
        if (!g_look_forced) std::fprintf(stderr, "[video] PS2_LOOK=%s is not crisp, crisp_edges, soft, soft_edges, sharp, sharp_edges, fsr, fsr_edges or 0 to 7, ignored\n", word.c_str());
    }
    load_keys();
    // Widescreen: the 'widescreen' line of keys.ini (the quick menu writes it) wins over --widescreen, so the player's last choice stays.
    if (g_keys.widescreen >= 0 && ps2::g_options.widescreen_built) {
        std::fprintf(stderr, "[video] widescreen = %s in %s is ignored: this game's 16:9 patch is built in\n", g_keys.widescreen ? "on" : "off", g_keys_path.c_str());
    } else if (g_keys.widescreen >= 0) {
        ps2::g_options.widescreen = g_keys.widescreen != 0;
        std::fprintf(stderr, "[video] widescreen %s from %s\n", g_keys.widescreen ? "on" : "off", g_keys_path.c_str());
    }
    // The inner resolution: PS2_SCALE when it is set, else the 'scale' line of keys.ini (the quick menu writes it), else 1. It is read
    // when the graphics start (run_window, after this), so setting it here is in time.
    g_scale_locked = !ps2::os::env("PS2_SCALE").empty();
    if (!g_scale_locked && g_keys.scale >= 1) {
        ps2::os::set_env("PS2_SCALE", std::to_string(g_keys.scale));
        std::fprintf(stderr, "[video] resolution %dx from %s (scale = %d)\n", g_keys.scale, g_keys_path.c_str(), g_keys.scale);
    }
    // Who draws, the same way: PS2_GS when it is set, else the 'renderer' line of keys.ini, else the painter.
    g_renderer_locked = !ps2::os::env("PS2_GS").empty();
    if (!g_renderer_locked && g_keys.renderer == 1) {
        if (const char *name = ps2::gs::offered_backend()) {
            ps2::os::set_env("PS2_GS", name);
            std::fprintf(stderr, "[video] renderer %s from %s\n", name, g_keys_path.c_str());
        } else {
            std::fprintf(stderr, "[video] %s asks for the pcsx2 renderer, which is not in this program: the classic one draws\n", g_keys_path.c_str());
        }
    }
    // The picture pace (ps2/pace.hpp): the 'pace' line of keys.ini, unless PS2_PACE is set. The runtime reads it at boot, after this.
    if (!g_keys.pace.empty() && ps2::os::env("PS2_PACE").empty()) {
        ps2::os::set_env("PS2_PACE", g_keys.pace);
        ps2::os::set_env("PS2_PACE_FROM", g_keys_path);
    }
    g_scale_now = std::clamp(std::atoi(ps2::os::env("PS2_SCALE").c_str()), 1, 4);
    g_scale_next = g_scale_now;
    ps2::set_video_scale(static_cast<std::uint32_t>(g_scale_now));
    // the 2D art filter the same way: PS2_SHARP_2D, else the 'sharp_2d' line of keys.ini, else sharp (gpu.cpp reads it at its start)
    g_sharp_locked = !ps2::os::env("PS2_SHARP_2D").empty();
    if (!g_sharp_locked && g_keys.sharp_2d >= 0) ps2::os::set_env("PS2_SHARP_2D", std::to_string(g_keys.sharp_2d));
    g_sharp_now = ps2::os::env("PS2_SHARP_2D").empty() ? 1 : std::clamp(std::atoi(ps2::os::env("PS2_SHARP_2D").c_str()), 0, 3);
    g_sharp_next = g_sharp_locked ? g_sharp_now : (g_keys.sharp_2d >= 0 ? g_keys.sharp_2d : g_sharp_now);
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
#ifdef __APPLE__
    if (!std::getenv("PS2_SDL_RENDERER")) flags |= SDL_WINDOW_METAL;
#endif
#ifdef __ANDROID__
    // SDL gives an Android window an OpenGL ES surface unless it is a Vulkan window, and a surface that EGL holds cannot be taken by
    // wgpu's Vulkan ("native_window_api_connect() failed"). And SDL's own orientation choice (a resizable window: any) would undo the
    // manifest's landscape.
    if (!std::getenv("PS2_SDL_RENDERER")) flags |= SDL_WINDOW_VULKAN;
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
    const bool hidden = ps2::os::env("PS2_WINDOW_HIDDEN") == "1";  // for tests while somebody works on the PC: the window is never shown
    if (hidden) flags |= SDL_WINDOW_HIDDEN;
    g_game_title = ps2::os::env("PS2_WINDOW_TITLE");
    const std::string initial_title = g_game_title.empty() ? g_speed_title : g_game_title + "   |   " + g_speed_title;
    g_window = SDL_CreateWindow(initial_title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, ps2::g_options.widescreen ? 1280 : 960, 720, flags);
    if (!g_window) {
        std::fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return false;
    }
    set_window_icon(g_window);
    if (!hidden) {
        SDL_ShowWindow(g_window);
        SDL_RaiseWindow(g_window);
    }
    if (pcsettings::standalone().on) {
        apply_display_settings();  // the window size or full screen mode of the player's settings
        update_display_aspect();
    }
    // PS2_SPEEDUP=1: start with the speed-up on (for measuring it; the player uses F3 / R3)
    if (const std::string speedup = ps2::os::env("PS2_SPEEDUP"); !speedup.empty() && speedup != "0") {
        note_speedup_gap();
        g_speedup.store(kSpeedup, std::memory_order_relaxed);
    }
#ifdef _WIN32
    SDL_SysWMinfo wm_info;
    SDL_VERSION(&wm_info.version);
    if (!hidden && SDL_GetWindowWMInfo(g_window, &wm_info) && wm_info.subsystem == SDL_SYSWM_WINDOWS) {
        ShowWindow(static_cast<HWND>(wm_info.info.win.window), SW_SHOWNORMAL);
        SetForegroundWindow(static_cast<HWND>(wm_info.info.win.window));
    }
#endif
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_AudioSpec want{}, have{};
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    // PS2_AUDIO_STRETCH=0 plays the sound as it comes (silence where it runs short); PS2_AUDIO_STRETCH_MAX=<ratio> changes the limit
    static ps2sound::PipeConfig config;
    const std::string stretch = ps2::os::env("PS2_AUDIO_STRETCH"), stretch_max = ps2::os::env("PS2_AUDIO_STRETCH_MAX");
    config.stretch = stretch != "0";
    if (const double limit = std::atof(stretch_max.c_str()); limit >= 1.5 && limit <= 20.0) config.max_ratio = limit;
    static ps2sound::SoundPipe pipe(config);
    g_pipe = &pipe;
    want.callback = audio_callback;
    g_audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (g_audio) {
        // SDL converts the 48000 Hz stereo queue to whatever the device itself runs at
        SDL_AudioSpec device{};
        char *name = nullptr;
        if (SDL_GetDefaultAudioInfo(&name, &device, 0) == 0)
            std::fprintf(stderr, "[audio] sound device %s (%s): %d Hz, %d channels; the game's sound is 48000 Hz stereo\n", name ? name : "?",
                         SDL_GetCurrentAudioDriver(), device.freq, device.channels);
        SDL_free(name);
        const std::string dump = ps2::os::env("PS2_AUDIO_DUMP");
        if (!dump.empty() && g_dump.open(dump)) {
            g_pipe->device_tap.on = true;
            std::fprintf(stderr, "[audio] writing the sound that goes to the device to %s\n", dump.c_str());
        }
        const std::string heard = ps2::os::env("PS2_AUDIO_HEARD");
        if (!heard.empty() && g_heard.open(heard)) {
            g_pipe->heard_tap.on = true;
            std::fprintf(stderr, "[audio] writing what the speaker plays (silence included) to %s\n", heard.c_str());
        }
        std::fprintf(stderr, "[audio] %s\n", config.stretch ? "when the game runs slower than real time its sound is played slower, with the same pitch (PS2_AUDIO_STRETCH=0 switches that off)"
                                                          : "stretching is off: the sound is played as it comes, with silence where the game was too slow");
        SDL_PauseAudioDevice(g_audio, 0);
        ps2::set_audio_sink(queue_audio);
    } else {
        std::fprintf(stderr, "[audio] no sound device: %s\n", SDL_GetError());
    }
    for (int i = 0; i < SDL_NumJoysticks(); ++i)
        if (SDL_IsGameController(i)) open_pad(i);
    SDL_ShowCursor(SDL_DISABLE);  // no pointer over the game (the title bar and the window's edge still show it)
    g_notice_text = kStartNotice;
#ifndef __ANDROID__
    if (pcsettings::player_mode()) check_for_updates();
#ifdef PS2_RETROACHIEVEMENTS
    if (pcsettings::player_mode()) achievements::start(pcsettings::standalone().user_dir, ps2::g_options.disc_path);
#endif
#endif
    if (pcsettings::current().renderer_fell_back) {  // settings.cpp check_renderer_start
        g_note_text = "The last start crashed with the chosen renderer: now Vulkan | F1, Settings: Performance";
        g_save_note = false;
        g_note_until = SDL_GetTicks() + 10000;
        g_notice_text = g_note_text;
    }
    std::fprintf(stderr, "[menu] Debug & cheats: F1%s on the keyboard, hold Select then press Start (or Guide) on a controller\n",
                 g_keys.inputs[keymap::Menu].empty() ? "" : (" or " + keymap::input_name(g_keys.inputs[keymap::Menu][0])).c_str());
    g_notice_until = SDL_GetTicks() + 30000;
    refresh_title();
    apply_mouse_mode();
    return true;
}

#ifdef __linux__
// A window run whose game stops (no new frame) used to stay silent: the owner closed the window, nothing answered, the compositor's
// "not responding" window killed the process, and the log ended without a word about where the threads were. This watches the frame
// counter; after kWatchdogSeconds without a new frame it writes one line and the stack of every thread (each thread is sent SIGUSR2 and
// writes its own, which is what the unwinder needs), once per stall. Nothing here touches the game.
namespace {
constexpr int kWatchdogSeconds = 10;
std::atomic<int> g_stack_done{0};

void write_number(long long value) {
    char digits[24];
    int n = 0;
    unsigned long long v = value < 0 ? 0ull : static_cast<unsigned long long>(value);
    do digits[n++] = static_cast<char>('0' + v % 10);
    while ((v /= 10) && n < 23);
    char text[24];
    for (int i = 0; i < n; ++i) text[i] = digits[n - 1 - i];
    ssize_t ignored = write(2, text, static_cast<std::size_t>(n));
    (void)ignored;
}

void on_stack_request(int) {
    const int saved = errno;
    char name[32] = {};
    prctl(PR_GET_NAME, name, 0, 0, 0);
    ssize_t ignored = write(2, "[watchdog] thread ", 18);
    write_number(syscall(SYS_gettid));
    ignored = write(2, " (", 2);
    ignored = write(2, name, std::strlen(name));
    ignored = write(2, "):\n", 3);
    (void)ignored;
#ifdef __GLIBC__
    void *frames[48];
    const int count = backtrace(frames, 48);
    backtrace_symbols_fd(frames, count, 2);
#endif
    g_stack_done.fetch_add(1);
    errno = saved;
}

void report_threads(std::uint64_t frame, int stalled_seconds) {
    std::fprintf(stderr, "[watchdog] no new frame for %d s (stuck at frame %llu); the stack of every thread, as addresses in ps2run (addr2line -f -C -e ps2run <address>):\n", stalled_seconds,
                 static_cast<unsigned long long>(frame));
    {
        const ps2::hitch::PresentStage &stage = ps2::hitch::present_stage();
        const char *where = stage.name.load(std::memory_order_acquire);
        if (where)
            std::fprintf(stderr, "[watchdog] the window thread has been in \"%s\" for %.1f s\n", where,
                         static_cast<double>(ps2::hitch::now_ns() - stage.since_ns.load(std::memory_order_relaxed)) / 1e9);
        else
            std::fprintf(stderr, "[watchdog] the window thread is not in the hand-over of a picture to the screen\n");
        const char *loop = g_window_stage.load(std::memory_order_acquire);
        if (loop)
            std::fprintf(stderr, "[watchdog] the window thread's loop has been in \"%s\" for %.1f s\n", loop,
                         static_cast<double>(ps2::hitch::now_ns() - g_window_stage_since_ns.load(std::memory_order_relaxed)) / 1e9);
        if (g_card.state.load() == 1) std::fprintf(stderr, "[watchdog] the key card is open (its box runs on a thread of its own)\n");
    }
    std::fflush(stderr);
    const pid_t self = getpid();
    std::error_code error;
    for (const auto &entry : std::filesystem::directory_iterator("/proc/self/task", error)) {
        const long tid = std::strtol(entry.path().filename().string().c_str(), nullptr, 10);
        if (tid <= 0 || tid == syscall(SYS_gettid)) continue;
        const int before = g_stack_done.load();
        if (syscall(SYS_tgkill, self, tid, SIGUSR2) != 0) continue;
        for (int waited = 0; g_stack_done.load() == before && waited < 500; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (g_stack_done.load() == before) std::fprintf(stderr, "[watchdog] thread %ld did not answer in 1 s (blocked inside the kernel)\n", tid);
    }
}

void watchdog() {
    ps2::crash::enter_thread(ps2::crash::Thread::Watchdog);
    std::signal(SIGUSR2, on_stack_request);
#ifdef __GLIBC__
    void *warm[2];
    backtrace(warm, 2);  // loads the unwinder now, not inside the handler
#endif
    std::uint64_t seen = ps2::frames_run();
    auto since = std::chrono::steady_clock::now();
    bool reported = false;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const std::uint64_t frame = ps2::frames_run();
        const auto now = std::chrono::steady_clock::now();
        const int stalled = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - since).count());
        if (g_menu_hold.load() || g_field_hold.load()) since = now;  // the game waits for the quick menu: no stall
        if (frame != seen) {
            if (reported) std::fprintf(stderr, "[watchdog] the game runs again at frame %llu after %d s\n", static_cast<unsigned long long>(frame), stalled);
            seen = frame;
            since = now;
            reported = false;
        } else if (!reported && stalled >= kWatchdogSeconds) {
            reported = true;
            report_threads(frame, stalled);
        }
    }
}
}  // namespace
#endif

extern "C" int __llvm_profile_write_file() __attribute__((weak));  // there only with -fprofile-generate

int run_window(const std::function<int()> &emulate) {
#ifdef _WIN32
    // The graphics start compiles the shaders: about 4 s with DXC on the test laptop (7 s without an answer from the window), 37 s with FXC
    // on a weak PC (Tekken 5's log). Windows marks a window "not responding" after 5 s, so it runs as the cache loading does
    // (while_window_answers). The live resolution switch, the same kind of work, gets the same through while_busy (system.hpp). wgpu's
    // device, queue and pipelines may be made on any thread; the surface is made and set up below (attach_gpu), on this thread as before.
    // Only on Windows: the other systems keep their path as it was.
    while_window_answers([] { ps2::init_graphics(); });
    ps2::g_options.while_busy = while_window_answers;
#else
    give_display();
    ps2::init_graphics();
#endif
    g_gpu_present = attach_gpu();
    g_other_renderer = ps2::gs::backend_on();
    if (g_other_renderer) g_scale_now = g_scale_next = static_cast<int>(ps2::video_scale());  // PS2_SCALE can say more than the painter's 4
    std::fprintf(stderr, "[window] %s\n", !g_gpu_present ? "presenting through SDL" : ps2::gs::backend_on() ? "presented by PCSX2's renderer" : "presenting through WebGPU");
    apply_interpolation();
    if (pcsettings::standalone().on) {
        // reading ahead on its own thread keeps a slow drive from stopping the game's thread; both follow PS2_NATIVE_LOADING, PS2_DISC_STREAM
        ps2::disc::set_native_loading(pcsettings::current().native_loading);
        ps2::disc::set_streaming(true);
    }
    if (!g_gpu_present && !create_renderer()) return 1;
    if (pcsettings::standalone().on && g_speedup.load(std::memory_order_relaxed) > 1) apply_vsync();  // PS2_SPEEDUP=1
    const bool threads = !std::getenv("PS2_ONE_THREAD") && !std::getenv("PS2_TIME") && ps2::g_options.frames_dir.empty();
    g_threads = threads;
    if (!threads) {
        ps2::g_options.on_vblank = on_vblank;
        // The game runs on this thread, so while it waits for a live translation (15 to 35 s) it must still take the window's messages, or
        // Windows marks the window "not responding" and ends the program when it is clicked (ee_live.cpp, while_pumping).
        ps2::g_options.keep_alive = [] { poll(); };
        const int result = emulate();
        ps2::gs::close_backend();  // before its window and the libraries under it go, as in the branch with threads below
        pcsettings::renderer_started();  // a normal end
        finish_audio();
#ifdef __APPLE__
        destroy_metal_view();
#endif
        return result;
    }
    ps2::g_options.on_vblank = [] {
        const auto t0 = WaitLog::Clock::now();
        const bool skipping = g_skipping.load(std::memory_order_relaxed);
        static Thinner thinner;
        if (!skipping) g_skip_place = 0;
        if (skipping ? skip_frame_shown(true) : thinner.shown(current_speed(), shown_this_frame)) {
            ps2::post_present();
            g_game_shown_ticks.store(SDL_GetTicks(), std::memory_order_relaxed);
            note_picture_shown();
        } else if (g_gpu_present && !g_leaving_out) {
            ps2::post_keep_depth();  // the depth effects of the next picture shown need this frame's depth
        }
        const auto t1 = WaitLog::Clock::now();
#ifdef PS2_RETROACHIEVEMENTS
        achievements::frame();
#endif
        pace();
        hold_for_menu();
        if (ps2::hitch::on()) {  // PS2_HITCH_LOG=<ms>: a frame of the emulation thread that took long, and what it waited for (docs/hitches.md)
            static auto last = WaitLog::Clock::now();
            static double last_cpu = ps2::hitch::thread_cpu_ms();
            const auto now = WaitLog::Clock::now();
            const double frame_ms = std::chrono::duration<double, std::milli>(now - last).count(), cpu = ps2::hitch::thread_cpu_ms();
            if (frame_ms > ps2::hitch::threshold_ms())
                std::fprintf(stderr, "[hitch] frame %llu took %.1f ms: waited for the window thread %.1f ms, for the sound %.1f ms; the emulation thread itself used %.1f ms of CPU; sound queued %.0f ms\n",
                             static_cast<unsigned long long>(ps2::frames_run()), frame_ms, std::chrono::duration<double, std::milli>(t1 - t0).count(), WaitLog::ms(t1), cpu - last_cpu, queued_ms());
            last = now;
            last_cpu = cpu;
        }
        if (frame_log().file)
            frame_log().frame(std::chrono::duration<double, std::milli>(t1 - t0).count(), WaitLog::ms(t1), queued_ms());
        if (waits().on) {
            waits().post += std::chrono::duration<double, std::milli>(t1 - t0).count();
            waits().sound += WaitLog::ms(t1);
            waits().emulation_frame();
        }
    };
    ps2::start_render_thread();
    if (!std::getenv("PS2_NO_VU_THREAD")) {
        ps2::start_vu_thread();
        std::thread(ps2::run_vu_thread).detach();
    }
#ifdef __linux__
    if (!std::getenv("PS2_NO_WATCHDOG")) std::thread(watchdog).detach();
#endif
    std::atomic<bool> done{false};
    int result = 0;
    ps2::host::BigStackThread emulation([&] {
        result = emulate();
        done.store(true);
        ps2::wake_render_thread();
    });
    const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> copy = show_pixels, none;
    while (!done.load()) {
        if (ps2::hitch::on()) {  // PS2_HITCH_LOG=<ms>: the window's own event handling
            const auto p0 = WaitLog::Clock::now();
            poll();
            const double p_ms = WaitLog::ms(p0);
            if (p_ms > ps2::hitch::threshold_ms() / 3) std::fprintf(stderr, "[hitch] window event polling took %.1f ms (around frame %llu)\n", p_ms, static_cast<unsigned long long>(ps2::frames_run()));
        } else {
            poll();
        }
        window_stage("drawing the pictures of the emulation (render_pending)");
        if (!waits().on) {
            if (ps2::render_pending(g_gpu_present, g_gpu_present ? none : copy, show_speed, 8.0) == ps2::Rendered::idle) {
                window_stage("waiting for the emulation to post work (wait_render_work)");
                ps2::wait_render_work(4);
            }
            continue;
        }
        const auto t0 = WaitLog::Clock::now();
        const bool idle = ps2::render_pending(g_gpu_present, g_gpu_present ? none : copy, show_speed, 8.0) == ps2::Rendered::idle;
        const auto t1 = WaitLog::Clock::now();
        if (idle) {
            window_stage("waiting for the emulation to post work (wait_render_work)");
            ps2::wait_render_work(4);
        }
        waits().working.store(waits().working.load() + std::chrono::duration<double, std::milli>(t1 - t0).count());
        if (idle) waits().idle.store(waits().idle.load() + WaitLog::ms(t1));
    }
    emulation.join();
    ps2::gs::close_backend();
    ps2::flush_memory_card();
    finish_audio();
#ifdef __APPLE__
    destroy_metal_view();
#endif
    if (g_card.state.load() == 0) SDL_Quit();  // a key card still open is on a thread inside SDL: the program ends without taking SDL down under it
    pcsettings::renderer_started();  // a normal end (_Exit skips atexit)
    if (ps2::g_options.on_exit) ps2::g_options.on_exit();  // the host's log copy hands over the last lines before the process ends
    std::fflush(nullptr);
    restart::relaunch();  // Return to title screen: the program starts again (Linux: in place; Windows: a new process, then this one ends)
    if (__llvm_profile_write_file) __llvm_profile_write_file();  // a build that collects a profile (scripts/pgo.sh): _Exit skips its own writing
    std::_Exit(result);
}

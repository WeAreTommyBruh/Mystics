#pragma once

#include <array>
#include <atomic>
#include "cpu.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <span>
#include <vector>

namespace ps2 {

inline constexpr std::uint64_t kEeClock = 294912000ull;
inline constexpr std::uint32_t kHandlerReturn = 0x00001000u;
inline constexpr std::uint32_t kIdle = 0x00001010u;

extern Cpu g_cpu;

struct Press {
    std::uint64_t frame;
    std::uint32_t frames;
    std::uint16_t buttons;
    std::uint8_t stick = 0;
    std::uint8_t pad = 0;  // 0-3: the host pad the press is for (--press p2:...); pad 0 without the prefix
};

struct Patch {
    std::uint8_t place;
    std::uint8_t bytes;
    std::uint32_t address;
    std::uint64_t value;
};

struct AxisPress {
    std::uint64_t frame;
    std::uint32_t frames;
    int axis;
    std::uint8_t value;
};

struct Options {
    bool trace_syscalls = false;
    bool trace_io = false;
    bool trace_threads = false;
    bool pal = true;
    bool widescreen = false;
    // --aspect-flag ADDR: an EE RAM halfword the runtime sets to 1 (16:9) or 0 (4:3) at every vertical blank, for widescreen
    // code patches translated as toggles on it (eerecomp --toggles), so the picture shape can change while the game runs
    std::uint32_t aspect_flag = 0;
    // True when the 16:9 picture is part of the build and cannot be switched back to 4:3: --widescreen together with --patches and no
    // --widescreen-patches (what port.sh and the app pass for a game built with a 16:9 patch section: its code is compiled into the
    // game and its data words are in the patches file, so the runner has no 4:3 values for them and a 4:3 stretch would squeeze the
    // picture). set_widescreen() and the keys.ini line then leave widescreen as it is.
    bool widescreen_built = false;
    unsigned language = 0;  // --language: the console's language the game reads (1 English ... 7 Portuguese); 0 leaves PS2_LANGUAGE in charge
    bool rate_forced = false;
    // A PAL game that is to run at the NTSC rate (Legaia 2's PAL version with the US timing put back, GAME_PATCHES.md): its pictures come 59.94
    // times a second in place of 50. A picture of more than 480 lines is the exception: no NTSC screen shows one, so it is a film made for 50
    bool pal_at_60 = false;
    std::uint64_t max_frames = 0;
    std::string misses_path;
    std::string disc_path;
    bool trace_iop_modules = false;
    bool trace_iop_hle = false;
    std::string frames_dir;
    std::uint32_t frame_every = 60;
    std::vector<std::uint64_t> frame_capture_frames; // additional exact frames requested by --frame-at
    bool sync_pictures = false;  // render_pending reads each picture back at once instead of a picture or two later (headless runs with threads)
    std::vector<Press> presses;
    std::vector<AxisPress> axis_presses;
    std::vector<Patch> patches;
    std::vector<std::string> mod_texture_indexes;  // ordered highest priority first
    // --widescreen-patches <file>: the words a game's widescreen patch changes (same lines as --patches). While widescreen is on they
    // hold the patch's values, while it is off the values they had at boot (taken just before the first patches are written). Both are
    // written whenever patches are (every frame, after a state load), whatever the line's place, so a state saved in either mode loads
    // right in either mode. set_widescreen() switches the picture's 16:9 stretch and these words together, at a frame boundary.
    std::vector<Patch> wide_patches;
    std::function<void()> on_vblank;
    // Called about every 20 ms by the game's own thread while it waits for something long (a live translation, ee_live.cpp). Set by a window run
    // that has the game on the window thread (--frames-dir, PS2_ONE_THREAD): that thread must go on taking window messages, or Windows marks the
    // window "not responding" after 5 s and ends the program when the player closes it (no crash line: nothing crashed). Empty when the window has a thread of its own.
    std::function<void()> keep_alive;
    // Runs one long stop of the drawing thread, the live resolution switch (gpu.cpp, apply_pending_scale: it rebuilds the graphics programs,
    // 37 s on one player's PC), so the window goes on answering meanwhile. Set by a Windows window run (window.cpp, while_window_answers: the
    // work on a helper thread while the calling thread takes the window's messages); empty elsewhere, and then the work runs where it is.
    std::function<void(const std::function<void()> &work)> while_busy;
    std::function<void(const std::string &name, const std::uint8_t *code, std::size_t size)> on_vu_program;
    std::string memcard_path;
    std::function<void()> on_memcard_saved;
    std::string save_state_path;
    std::uint64_t save_state_frame = 0;
    // for the keys of a window run (F5, F8, F9; docs/play-keys.md)
    bool disc_program = false;                            // boots from SYSTEM.CNF in --disc; also written to input recordings
    std::string program_path;                                  // the game's program, set by the host
    std::string game_dir;                                      // --game-dir or the game folder found by the host; caches and build inputs
    std::string command_line;                                  // what the runner was started with, for reports
    std::string quick_dir;                                     // --quick-dir; default: memory card folder, game folder, then program folder
    std::function<std::string(std::size_t lines)> recent_log;  // the host's copy of the log: its last lines ...
    std::function<std::string(std::size_t lines)> first_log;   // ... and its first lines
    std::function<void()> on_exit;                             // the window run is about to end the process
    // recording and replaying of the controller ports (docs/replay.md)
    bool auto_record = false;                                  // a window run records by itself (the host sets it; PS2_RECORD=0 or --no-record turns it off)
    std::string record_path;                                   // --record <file>: record from the start of this run into that file
    std::string replay_path;                                   // --replay <file>: play a recording headless and check it
    bool replay_continue = false;                              // --replay-continue: after a checkpoint that differs, play on to the end of the recording
    std::string load_state_path;                               // the state this run was started from (--load-state), for the recording's header
    // The console's clock as the game reads it (sceCdReadClock). 0: the host's clock. Otherwise: this many seconds (UTC) at emulated
    // time 0, and the clock then runs with the emulated time, so a recording and its replay show the game the same time
    std::uint64_t rtc_epoch = 0;                               // --rtc <seconds>; a recording writes it into its header and a replay takes it from there
};

extern Options g_options;
extern std::atomic<bool> g_pal_runs_at_60;  // pal_at_60 and no film on: the emulation thread sets it at the vertical blank
// Are there 50 fields a second (true) or 59.94? Not the same as g_options.pal, which says what the picture looks like
inline bool fields_50() { return g_options.pal && !g_pal_runs_at_60.load(std::memory_order_relaxed); }

// Write the gameplay toggle halfwords at vertical blank, starting at a word-aligned EE RAM address: no random encounters, always
// escape, EXP multiplier on (anything other than 1x) and the multiplier in tenths.
void set_gameplay_assists(std::uint32_t address, bool no_random_encounters, bool always_escape, unsigned exp_multiplier_tenths = 10);
// Party switching in battle (docs/party-switch-re.md). The setting writes the switch halfword 0x10024 outside battles only, so it takes
// effect from the next battle (setup then preloads both reserves as hidden units). A request switches battle place 0..2
// with a reserve (0 the first, 1 the second) at the next round's party menu ("SELECT PARTY ACTION"): one made during an action waits for it.
void set_party_switch(bool on);
void request_party_switch(int place, int reserve = 0);
int party_switch_requested();  // the place waiting, -1 none
struct PartySwitchView {
    bool on = false;         // the setting is on and the switch is set in the game
    bool battle = false;     // field state 0xA / 0xB
    bool input = false;      // the round's party menu is up (SELECT PARTY ACTION): a switch asked for then is made at once
    bool loaded[2] = {};     // the first, the second reserve was loaded at setup and waits hidden (a battle whose script set the list has none)
    struct Member {
        int character = -1;  // the list word: places 0..2, then the reserves
        std::string name;
        int hp = 0, hp_max = 0, mp = 0, mp_max = 0;
        bool ko = false;
    } members[5];
};
PartySwitchView party_switch_view();  // (read from the window thread: numbers can be a frame old)
// How many party members a battle takes, 1 to 3 (written with the assists above: halfwords at +8 and +12, read by code toggles
// in the battle's setup; GAME_PATCHES G13). The others sit the battle out.
void set_party_size(unsigned size);
// Battles take only the first `size` members whatever fills the party list (system.cpp write_party_limit): the list (words), the party
// order (bytes) and the field's state word with its value while walking about (the list is filled again from the order there).
void set_party_limit(std::uint32_t list, std::uint32_t order, std::uint32_t field_state, std::uint32_t walking);
unsigned party_size();
// Copies EE RAM for the host (the settings menu reads the party's names while it holds the game). False outside main memory.
bool read_ee(std::uint32_t address, void *out, std::size_t size);
// Writes bytes into EE RAM at the next vertical blank: the host thread asks, the game's thread writes.
void write_ee_later(std::uint32_t address, std::vector<std::uint8_t> bytes);
// For host code that runs on the game's own thread. The frame hook is called once per frame at the vertical blank, before the requests above are
// written; write_ee_now is for it alone. The stick hook sees the first controller's buttons and axes (right x, right y, left x, left y) as the
// frame takes them and may change them; true when it did.
void set_frame_hook(void (*hook)());
void set_stick_hook(bool (*hook)(std::uint16_t &buttons, std::uint8_t *axes));
void write_ee_now(std::uint32_t address, const void *bytes, std::size_t size);
// Runs a routine of the game's (a0, a1, the game's gp) on the game's thread, at the next point where it could take an interrupt, nested
// as an interrupt handler is: the game's own code does a change for the host (the debug page gives an item with the game's routine).
void call_ee_later(std::uint32_t address, std::uint32_t gp, std::uint32_t a0, std::uint32_t a1 = 0);
// The same with all eight argument registers (a0-a3, t0-t3): a game routine that takes more than two (Legaia 2's sound effects).
// `newest_only` drops a call of the same routine still waiting (a menu sound the game had no time for yet).
void call_ee_later(std::uint32_t address, std::uint32_t gp, const std::array<std::uint32_t, 8> &args, bool newest_only = false);
// Writes bytes into EE RAM at every vertical blank from now on (a loaded state gets them back at once): text of the host's that a code
// toggle points the game at, and the toggle's switch.
void keep_ee(std::uint32_t address, std::vector<std::uint8_t> bytes);
// Keeps a copy of a three-word list of character ids (-1 none) at `to`, at every vertical blank, in which the first is 0 when none of them
// is: scenes that look for character 0 find a stand-in.
void keep_scene_party(std::uint32_t from, std::uint32_t to);

struct ThreadContext {
    Reg128 r[32];
    Reg128 hi, lo;
    std::uint32_t sa, pc;
    std::uint32_t f[32];
    std::uint32_t facc, fcr31;
};

void save_context(const Cpu &c, ThreadContext &t);
void load_context(Cpu &c, const ThreadContext &t);

std::uint64_t now();
// The running slice of the EE (hw.cpp, a waiting loop on a timer's count): the cycles it has used so far, a number that changes
// with every new slice, and the clock now() gives once the slice has used `used` cycles.
std::int64_t slice_used();
std::uint64_t slice_number();
std::uint64_t now_at(std::int64_t used);
bool frame_capture_requested(std::uint64_t frame);
std::uint64_t rtc_seconds();  // the clock the game reads, in seconds since 1970 (UTC), see Options::rtc_epoch
std::uint64_t hblank_cycles();
void set_budget(Cpu &c, std::int64_t cycles);
void schedule(int event, std::uint64_t at, std::function<void()> action);
std::uint64_t scheduled_at(int event);
bool preempt(Cpu &c);

bool has_code(std::uint32_t pc);
void filter_served_addrs(std::vector<std::uint32_t> &addrs, std::uint32_t base, std::uint32_t size, bool keep_served);
void raise_intc(unsigned cause);
void request_reschedule();
void request_iop_sync();
void sync_iop();
void sync_iop_for_read();  // the same, unless the IOP is only a few cycles behind: before an uncached read of main memory

bool load_elf(const std::string &path, std::uint32_t &entry);
bool load_elf(std::span<const std::uint8_t> data, std::uint32_t &entry);
// Reads the switches that hot paths test as plain flags (PS2_TRACE_INTC, PS2_INTERP_RANGE, PS2_GPU_HW_MEMLOG). A runner
// calls it once at the start of main(), after it has put the switches of switches.txt into the environment and before anything runs:
// a global filled when the program loads would miss the file's switches. Other switches are read on first use.
void read_switches();
void boot(std::uint32_t entry, const std::vector<std::string> &args);
int run();
void halt(const std::string &reason);
bool save_state(const std::string &path);
bool load_state(const std::string &path);
bool load_state(const std::uint8_t *data, std::size_t size);
// called after each state is loaded, from the thread that loads it (Legaia 2's host/undub.cpp puts its file index right in the loaded RAM)
void on_state_loaded(std::function<void()> hook);
bool halted();
const std::string &halt_reason();
std::uint64_t frame_count();

bool display_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);

struct WindowTarget {
    enum Kind { X11, Wayland, Canvas, Win32, Metal, Android } kind = X11;
    void *display = nullptr;
    std::uint64_t window = 0;
    void *surface = nullptr;
    const char *selector = nullptr;
    std::uint32_t width = 0, height = 0;
};

// Lets the WebGPU renderer present straight to a window or canvas instead of handing frames back.
bool attach_window(const WindowTarget &target);
// The connection to the desktop the window was made on (X11's Display or Wayland's wl_display), told before init_graphics: OpenGL must
// start on that same one, or it cannot draw to the window.
void set_window_display(WindowTarget::Kind kind, void *display);
// the window is going away (Android: the app goes to the background); attach_window again when there is a new one
void detach_window();
void resize_window(std::uint32_t width, std::uint32_t height);
bool present_frame();
void keep_frame_depth();  // speed-up, a frame not shown: keeps its depth so the depth effects match the next picture shown
void init_graphics();
void start_render_thread();
void start_vu_thread();
// The emulation thread is about to read or write the memory of VU1 itself: wait until the vector unit thread has done what was posted
// to it (VIF1 packets, programs), as the console would have by then. Nothing happens without that thread or when it has nothing to do.
void drain_vu_thread();
void run_vu_thread();
double vu_thread_idle_ms();
std::uint64_t vu1_interpreted_calls();
void post_present();
// Skip Arts: the frames from here on are not drawn (true), or are again. The game's code, uploads and state go on as always; only with the
// drawing thread (start_render_thread).
void post_leave_out(bool on);
void post_keep_depth();  // speed-up, a frame not shown: its depth is kept for the depth effects of the next picture shown
std::uint32_t picture_frame();  // the emulation frame of the picture render_pending is presenting now
enum class Rendered { idle, presented, busy };
Rendered render_pending(bool surface, const std::function<void(const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height)> &copy,
                        const std::function<void()> &before_present, double budget_ms);
void wait_render_work(int timeout_ms);
void wake_render_thread();
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool parse_press(const std::string &spec, Press &press);
bool parse_axis(const std::string &spec, AxisPress &press);
bool load_patches(const std::string &path);
bool load_widescreen_patches(const std::string &path);
// Widescreen on or off, from any thread: the emulation thread makes the switch at its next frame boundary (Options::wide_patches).
// widescreen_wanted() is the latest choice, which may not have reached the picture yet.
void set_widescreen(bool on);
bool widescreen_wanted();
double gpu_busy_ms();
void browser_yield();
std::uint64_t frames_run();
std::uint64_t primitives_drawn();
// pad 0 is the first controller port, pad 1 the second, which starts unplugged. With PS2_MULTITAP=1, pad_count() is 4 and the
// pads fill the first port's four multitap slots; pad 1 also answers the second port's first slot.
int pad_count();
void set_pad_buttons(std::uint16_t pressed, int pad = 0);
void set_pad_axis(int axis, std::uint8_t value, int pad = 0);
void set_pad_pressure(int button, std::uint8_t value, int pad = 0);
void set_pad_connected(int pad, bool connected);
std::uint16_t pad_rumble(int pad = 0);
// The pad state set above goes on to the controller ports at a frame boundary; a test with no frames calls this to take it over now.
void latch_pads_now();
void set_audio_sink(std::function<void(const std::int16_t *samples, std::size_t frames)> sink);
// Writes the memory card file if the game changed the card since the last write; call it wherever the game can end. hurry: do not wait
// long for the card (Ctrl+C, a crash).
void flush_memory_card(bool hurry = false);
// A copy of the memory card as the game sees it now (the file may be up to 50 frames behind). false when no card is in use. With
// wait false the card is given up after a moment if a card command holds it.
bool memory_card_image(std::vector<std::uint8_t> &out, bool wait);
// What the memory card is doing, for a "Saving to" note (any thread). file: the card file this run writes, the --memcard file or the
// fresh card beside it when that one could not be used (empty without a card). unsaved: the game changed the card and the file has
// not been written since (a save goes on; the file is written 50 frames after its last change). files_written: times the file was
// written on this run.
struct MemoryCardActivity {
    std::string file;
    bool unsaved = false;
    std::uint64_t files_written = 0;
};
MemoryCardActivity memory_card_activity();
// For a crash handler (runtime/src/iop/sio2.cpp): the newest card goes to "<card>.crash.ps2" beside the card file, never over it.
// Returns 0 when the card had not changed since it was last written, 1 when the copy was written (`where`, if not null, names it),
// 2 when the card was busy, 3 when the copy could not be written. It prints nothing.
int save_memory_card_after_crash(const char **where);

// --- Keys of a window run (docs/play-keys.md): F5 quick save, F8 quick load, F9 problem report ---
enum class QuickKey { save, load, report, renderer };  // renderer: the game goes on with the other renderer, where the program has two (gs/backend.hpp)
// Asks for it; any thread may call this. The emulation does the work at the next frame boundary.
void quick_request(QuickKey key);
// What the player should be told. kind: 0 working on it, 1 saved, 2 loaded, 3 report written, 4 trouble, 5 another renderer draws. Returns the newest message
// that was not taken yet.
struct QuickNotice {
    std::string text;
    int kind = 0;
};
bool quick_notice(QuickNotice &notice);
// The window thread calls this in its loop: a request the emulation does not answer (the game hangs inside the runner) is given up
// after a few seconds, and an F9 is then answered from the window thread, without a save state.
void quick_watchdog();
// The folder for "states", "reports" or "logs": next to the memory card file (else next to the program), or --quick-dir.
std::string quick_folder(const char *kind);
// The newest quick save, "" when there is none (--load-state newest).
std::string quick_newest_state();

// --- Recording and replaying of the controller ports (docs/replay.md) ---
// Pads: the host (window, web, tests) tells the pad state through the set_pad_* functions above; the emulation takes it over at the
// next frame boundary, the same for every run. The recording notes what was taken over, so a replay can give the game the same.
// replay_begin reads the file named by --replay (false and a message when it cannot); replay_active is true during such a run.
bool replay_begin();
bool replay_active();
// 0 = same to the end, 3 = the game went another way, 4 = the game ended before the recording did, 5 = the file could not be used
int replay_status();
// A recording of this run from its start (after --load-state, else from power-on); main calls it once before run().
void record_begin_run();

}

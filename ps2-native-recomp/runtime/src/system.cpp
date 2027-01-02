#include <array>
#include <sstream>
#include "dmac.hpp"
#include "dispatch_cache.hpp"
#include "gs/gif.hpp"
#include "vif.hpp"
#include "vu_micro.hpp"
#include "gs/backend.hpp"
#include "gs/gs.hpp"
#include "gs/queue.hpp"
#include "hw.hpp"
#include "gs/gpu/hwdraw.hpp"
#include "interp.hpp"
#include "iop/iop.hpp"
#include "iop/sif.hpp"
#include "iop/sio2.hpp"
#include "iop/spu2.hpp"
#include "ipu/ipu.hpp"
#include "ps2/crash.hpp"
#include "ps2/disc.hpp"
#include "ps2/ee_live.hpp"
#include "kernel.hpp"
#include "load_stats.hpp"
#include "ps2/generated.hpp"
#include "ps2/legaia.hpp"
#include "ps2/memory.hpp"
#include "ps2/hide_home.hpp"
#include "ps2/os.hpp"
#include "ps2/pace.hpp"
#include "ps2/state.hpp"
#include "ps2/state_request.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <algorithm>
#include <functional>
#include <tuple>
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#include <pthread.h>
#endif
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <stdexcept>
#ifndef __EMSCRIPTEN__
#include <condition_variable>
#include <ctime>
#include <deque>
#include <initializer_list>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#endif

namespace ps2 {

Cpu g_cpu;
Options g_options;
std::atomic<bool> g_pal_runs_at_60{false};

bool frame_capture_requested(std::uint64_t frame) {
    if (g_options.frame_every && frame % g_options.frame_every == 0) return true;
    return std::binary_search(g_options.frame_capture_frames.begin(), g_options.frame_capture_frames.end(), frame);
}

// What the game's controller port gets: the pad state of one port as the host tells it. The host (window thread) writes g_pad_in at any
// time; the emulation takes it over once per frame (latch_pads), so a run is the same however the host's timing falls. The recording
// (quick_keys.inc) notes what was taken over.
constexpr int kPads = 4;  // the host's controllers; the second pair fills a multitap's slots when PS2_MULTITAP=1

struct PadSample {
    std::uint16_t buttons = 0;
    std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};  // right x, right y, left x, left y (as set_pad_axis numbers them)
    std::uint8_t l2 = 0xFF, r2 = 0xFF;                // pressure of L2 and R2
    bool connected = false;
    bool operator==(const PadSample &o) const {
        return buttons == o.buttons && std::memcmp(axes, o.axes, 4) == 0 && l2 == o.l2 && r2 == o.r2 && connected == o.connected;
    }
};

// the quick keys F5, F8 and F9 (quick_keys.inc, further down in this file)
namespace quick {
// Called by vblank with the pad state the host asked for; a recording notes it, a replay replaces it by the recorded one. `apply` is the
// set of ports (bit 0 = port 1) that must be given to the game: the ones the host changed, and all of them at the first frame.
void pads_hook(PadSample (&pads)[kPads], unsigned &apply);
// every frame: the checkpoints of a recording or a replay
void frame_check();
bool vblank_tick();
void service();
void finish();
void on_present(const gs::DisplayRegs &regs);
std::string card_note(const std::filesystem::path &state_file);
}

namespace {

constexpr std::int64_t kMaxSlice = 20000;

struct Event {
    int id;
    std::uint64_t at;
    std::function<void()> action;
};

std::uint64_t g_base = 0;
std::int64_t g_given = 0;
std::uint64_t g_slices = 0;  // slices begun (slice_number)
// The EE's speed against the console's clock, in percent (PS2_EE_SPEED, 100 to 400; 100 = the console). The budget counts
// guest cycles; now() moves on by (cycles given - budget left) * 100 / speed, so at 200 the EE does twice the work per
// vblank (a game that drops frames because its frame takes longer than the console allows, e.g. a 60 fps patch, keeps up).
// Everything else (vblank, timers, DMA, IOP, sound) keeps the console's timing. 100 is the console exactly.
std::int64_t g_ee_speed = 100;
std::vector<Event> g_events;
std::atomic<bool> g_halted{false};  // set by the window thread when it is closed, read by the emulation thread (and the vector unit loops)
std::string g_halt_reason;
std::uint64_t g_frames = 0;
std::uint64_t g_iop_synced = 0;
bool g_state_request = false;
bool g_file_state_request = false;  // the request is for --save-state, not (only) for a key
bool g_resumed = false;
std::atomic<int> g_state_operation{0};
std::mutex g_state_mutex;
std::string g_state_path;
void (*g_state_complete)(bool, bool) = nullptr;

// The aligned EE address and both switch values travel together from the host thread; the EXP multiplier on its own.
std::atomic<std::uint32_t> g_gameplay_assists{0};
std::atomic<std::uint32_t> g_exp_multiplier_tenths{10};
std::atomic<std::uint32_t> g_party_size{3};
// set_party_limit's addresses: the battle's party list (words, -1 an empty place), the party order (bytes), the field's state word and
// its value while walking about. 0: not set.
std::atomic<std::uint32_t> g_party_list{0}, g_party_order{0}, g_field_state{0}, g_field_walking{0};
std::uint32_t g_party_limit_was = 3;

// The Party size in use: a new setting is taken only while walking about, so a change made during a battle or its results (Skill GET)
// waits for the next battle. Emptying the places of a battle already set up left its scene black.
std::uint32_t g_party_size_used = 3;

// True while the field's state word says walking about (or when its address is not known).
bool party_walking() {
    const std::uint32_t state = g_field_state.load(std::memory_order_relaxed);
    if (!state) return true;
    std::uint32_t now = 0;
    std::memcpy(&now, PS2_RAM + state, 4);
    return now == g_field_walking.load(std::memory_order_relaxed);
}

// Every vertical blank: the places of the battle's party list past the Party size are emptied, whatever filled it (the touch of a
// roaming enemy, a story or arena battle's script, the debug page). Battle setup reads the list member by member, with loading waits
// between them, so a list filled in the frame a battle starts is cut before the second member is read. Going back to a bigger size
// fills the list from the party order again, once, while walking about (never during a battle).
void write_party_limit(std::uint32_t wanted) {
    const std::uint32_t list = g_party_list.load(std::memory_order_relaxed);
    if (!list) return;
    std::uint8_t *ram = PS2_RAM;
    if (wanted != g_party_size_used && party_walking()) g_party_size_used = wanted;
    const std::uint32_t size = g_party_size_used;
    if (size < 3) {
        for (std::uint32_t i = std::max(size, 1u); i < 3; ++i) {
            const std::int32_t none = -1;
            std::memcpy(ram + list + 4 * i, &none, 4);
        }
        g_party_limit_was = size;
        return;
    }
    if (g_party_limit_was >= 3) return;
    if (!party_walking()) return;  // wait until walking about
    if (const std::uint32_t order = g_party_order.load(std::memory_order_relaxed)) {
        for (std::uint32_t i = 1; i < 3; ++i) {
            const std::int32_t member = static_cast<std::int8_t>(ram[order + i]);
            std::memcpy(ram + list + 4 * i, &member, 4);
        }
    }
    g_party_limit_was = 3;
}

void write_gameplay_assists() {
    const auto config = g_gameplay_assists.load(std::memory_order_relaxed);
    const auto address = config & ~3u;
    if (address == 0) return;
    const auto exp = g_exp_multiplier_tenths.load(std::memory_order_relaxed);
    st16(address, config & 1u);
    st16(address + 2, (config >> 1) & 1u);
    st16(address + 4, exp != 10 ? 1u : 0u);
    st16(address + 6, static_cast<std::uint16_t>(exp));
    // +14: battles take at most two members, +12: only the first (set_party_size). +8 is the freecam's switch (window.cpp, G7): a 1
    // there black the field (its view from 0x8000), so it is not written here. +10 is the ORDER help switch, kept by keep_ee.
    write_party_limit(g_party_size.load(std::memory_order_relaxed));
    const auto size = g_party_size_used;  // the size in use: changes only while walking about
    st16(address + 14, size <= 2 ? 1u : 0u);
    st16(address + 12, size <= 1 ? 1u : 0u);
}

// write_ee_later's bytes, written by the game's thread at the next vertical blank
std::mutex g_ee_writes_lock;
std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> g_ee_writes;

std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> g_ee_kept;  // keep_ee's, under the same lock

std::uint32_t g_scene_party_from = 0, g_scene_party_to = 0;  // keep_scene_party's, under the same lock

// The game's battle party list (three words: character ids, -1 none), with the first member as character 0 when 0 is not in it
void write_scene_party() {
    if (!g_scene_party_to) return;
    std::int32_t ids[3];
    std::memcpy(ids, PS2_RAM + g_scene_party_from, sizeof ids);
    if (ids[0] > 0 && ids[1] != 0 && ids[2] != 0) ids[0] = 0;
    std::memcpy(PS2_RAM + g_scene_party_to, ids, sizeof ids);
}

// PS2_POKE=frame:hexaddr:hexbytes[;...] (bytes in memory order, "s" before them for a text string written with its ending zero):
// writes main memory once at the vertical blank of that frame. For trying out a write the host would make (the debug page's).
void write_pokes() {
    static const std::vector<std::tuple<std::uint64_t, std::uint32_t, std::vector<std::uint8_t>>> pokes = [] {
        std::vector<std::tuple<std::uint64_t, std::uint32_t, std::vector<std::uint8_t>>> list;
        const char *spec = std::getenv("PS2_POKE");
        for (std::string rest = spec ? spec : ""; !rest.empty();) {
            const std::size_t semi = rest.find(';');
            const std::string one = rest.substr(0, semi);
            rest = semi == std::string::npos ? "" : rest.substr(semi + 1);
            const std::size_t a = one.find(':'), b = one.find(':', a + 1);
            if (a == std::string::npos || b == std::string::npos) continue;
            std::vector<std::uint8_t> bytes;
            const std::string data = one.substr(b + 1);
            if (!data.empty() && data[0] == 's') bytes.assign(data.begin() + 1, data.end()), bytes.push_back(0);
            else
                for (std::size_t i = 0; i + 1 < data.size(); i += 2) bytes.push_back(static_cast<std::uint8_t>(std::strtoul(data.substr(i, 2).c_str(), nullptr, 16)));
            list.emplace_back(std::strtoull(one.c_str(), nullptr, 10), static_cast<std::uint32_t>(std::strtoul(one.c_str() + a + 1, nullptr, 16)), bytes);
        }
        return list;
    }();
    for (const auto &[frame, address, bytes] : pokes)
        if (frame == g_frames && address < kRamSize && bytes.size() <= kRamSize - address) std::memcpy(PS2_RAM + address, bytes.data(), bytes.size());
}

// PS2_CALL=frame:hexaddr:hexgp[:hexarg,...][;...]: runs a routine of the game's once at that frame through call_ee_later (up to eight
// argument registers). For trying out a call the host would make.
void run_test_calls() {
    struct Call { std::uint64_t frame; std::uint32_t address, gp; std::array<std::uint32_t, 8> args; };
    static const std::vector<Call> calls = [] {
        std::vector<Call> list;
        const char *spec = std::getenv("PS2_CALL");
        for (std::string rest = spec ? spec : ""; !rest.empty();) {
            const std::size_t semi = rest.find(';');
            std::string one = rest.substr(0, semi);
            rest = semi == std::string::npos ? "" : rest.substr(semi + 1);
            Call c{};
            std::vector<std::string> parts;
            for (std::size_t p; (p = one.find(':')) != std::string::npos; one = one.substr(p + 1)) parts.push_back(one.substr(0, p));
            parts.push_back(one);
            if (parts.size() < 3) continue;
            c.frame = std::strtoull(parts[0].c_str(), nullptr, 10);
            c.address = static_cast<std::uint32_t>(std::strtoul(parts[1].c_str(), nullptr, 16));
            c.gp = static_cast<std::uint32_t>(std::strtoul(parts[2].c_str(), nullptr, 16));
            if (parts.size() > 3) {
                std::string a = parts[3];
                for (int i = 0; i < 8 && !a.empty(); ++i) {
                    const std::size_t comma = a.find(',');
                    c.args[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>(std::strtoul(a.substr(0, comma).c_str(), nullptr, 16));
                    a = comma == std::string::npos ? "" : a.substr(comma + 1);
                }
            }
            list.push_back(c);
        }
        return list;
    }();
    for (const Call &c : calls)
        if (c.frame == g_frames) call_ee_later(c.address, c.gp, c.args);
}

// Legaia 2 in-battle party switch (docs/party-switch-re.md). With the halfword 0x10024 at 1, battle setup loads the first reserve
// (the list's fourth word) into unit 3 (code toggles 0x117DC0 / 0x117DD4); keep_reserve_hidden puts the party count back to the party's own
// once setup is done so the HUD and turns use its places only. swap_battle_place exchanges place `place` with unit 3: the unit bytes, the
// actor pointer, the stat block (the results read block i and list[i]), the list words and where the two actors stand.
namespace party_switch {
using legaia::Address;  // by their USA addresses
constexpr Address kUnits{0x49F018}, kActors{0x325240}, kBlocks{0x417528}, kList{0x314808}, kListCopy{0x40CD48}, kOrder{0x3FDC9C}, kPartyCount{0x49F084}, kFieldState{0x49E8A4};
constexpr std::uint32_t kUnitSize = 0x1560, kBlockSize = 0xB0, kSwitch = 0x10024;
// The battle's current help line (gp-0xEB4, rewritten every frame): "SELECT PARTY ACTION" only while the round's party menu is up
constexpr Address kBanner{0x4A43BC}, kPartyMenuText{0x42D280};
constexpr std::uint32_t kUnitSlot = 0x1440, kUnitBlock = 0x1444, kUnitActor = 0x12C0, kUnitFlags = 0x12D0, kEmptyFlags = 0x0401E000, kActorPlace = 0xAE;
constexpr Address kMystics{0x419CF8};  // per place: the index of its Mystic among the loaded ones, -1 none (0x26B6C4)

std::uint32_t rd(std::uint32_t a) { std::uint32_t v; std::memcpy(&v, PS2_RAM + a, 4); return v; }
void wr(std::uint32_t a, std::uint32_t v) { std::memcpy(PS2_RAM + a, &v, 4); }
void swap_bytes(std::uint32_t a, std::uint32_t b, std::uint32_t n) {
    std::vector<std::uint8_t> t(PS2_RAM + a, PS2_RAM + a + n);
    std::memmove(PS2_RAM + a, PS2_RAM + b, n);
    std::memcpy(PS2_RAM + b, t.data(), n);
}

bool in_battle() { const std::uint32_t s = rd(kFieldState); return s == 0xA || s == 0xB; }
bool party_menu_up() { return rd(kBanner) == kPartyMenuText; }

// The two reserves (the list's fourth and fifth words, the party order's last two). Their units are loaded, and the count is 4, only between
// setup and the first party menu: then the count goes back to 3 and both are hidden (once per battle). The hidden unit's actor pointer
// and flags are kept in EE RAM next to the switch (kernel area the game does not use), so a save state taken mid-battle keeps them.
// The second waits as unit 9, the last enemy place, which setup never fills (port/legaia2.toggles 0x12553C).
struct Reserve { std::uint32_t place, unit, saved_actor, saved_flags; };
constexpr Reserve kReserves[2] = {{3, 3, 0x10028, 0x1002C}, {4, 9, 0x10030, 0x10034}};
std::uint32_t unit_at(std::uint32_t unit) { return (rd(kUnits) & 0x1FFFFFFu) + unit * kUnitSize; }
bool valid_actor(std::uint32_t a) { return a >= 0x100000u && a < 0x2000000u - 0x100u; }
// loaded, hidden and still there (an enemy called in as the sixth would take unit 9)
bool waits(const Reserve &r) {
    return rd(r.saved_actor) != 0 && static_cast<std::int32_t>(rd(kList + 4 * r.place)) >= 0 && rd(kActors + 4 * r.unit) == 0;
}
// An actor (0x325240 word, unit +0x12C0) stands at floats +0x20/+0x24/+0x28; +0x80.. holds its home spot. The model is drawn from
// another list whatever the flags say, so the waiting member is moved so far behind the stage that it is less than a pixel tall (at 120000
// it could be seen behind the enemies on an open field; a party member stands 15360 from the middle).
constexpr float kOffStage = 1.0e8f;
void put_off_stage(std::uint32_t actor) {
    std::memcpy(PS2_RAM + actor + 0x28, &kOffStage, 4);
    std::memcpy(PS2_RAM + actor + 0x88, &kOffStage, 4);
}
// The unit looks like an empty place to the battle (flags of a slot never loaded, no actor) while it waits in the reserve
void hide_reserve(const Reserve &r) {
    const std::uint32_t actor = rd(kActors + 4 * r.unit);
    wr(r.saved_actor, actor);
    wr(r.saved_flags, rd(unit_at(r.unit) + kUnitFlags));
    if (const std::uint32_t a = actor & 0x1FFFFFFu) put_off_stage(a);
    wr(kActors + 4 * r.unit, 0);
    wr(unit_at(r.unit) + kUnitFlags, kEmptyFlags);
}
void unhide_reserve(const Reserve &r) {
    wr(kActors + 4 * r.unit, rd(r.saved_actor));
    wr(unit_at(r.unit) + kUnitFlags, rd(r.saved_flags));
}
// The members the battle has without the reserves: the list's first three words that are not empty (Party size 1 and 2 leave some empty)
std::uint32_t party_places() {
    std::uint32_t n = 0;
    for (std::uint32_t i = 0; i < 3; ++i) n += static_cast<std::int32_t>(rd(kList + 4 * i)) >= 0;
    return n;
}
// The list's fifth word: the party order's fifth member, where the fourth is the order's too (a script's own list has -1 there). Written
// until the four before it are loaded.
void write_second_reserve() {
    if (rd(kSwitch) != 1 || (in_battle() && (rd(kPartyCount) >= 3 || rd(kReserves[0].saved_actor)))) return;
    const std::int32_t first = static_cast<std::int32_t>(rd(kList + 4 * 3));
    const std::int32_t second = static_cast<std::int8_t>(PS2_RAM[kOrder + 4]);
    const bool ours = first >= 0 && first == static_cast<std::int8_t>(PS2_RAM[kOrder + 3]) && second >= 0 && second <= 4 && second != first;
    wr(kList + 4 * 4, ours ? static_cast<std::uint32_t>(second) : ~0u);
}
void keep_reserve_hidden() {
    write_second_reserve();
    if (!in_battle()) {
        for (const Reserve &r : kReserves) if (rd(r.saved_actor)) wr(r.saved_actor, 0);
        return;
    }
    if (rd(kSwitch) != 1) return;
    // The fourth place's load leaves the count at 4 (port/legaia2.toggles). A party of three keeps that until the menu; a smaller one gets its
    // own count back at once, so the rest of setup (where they stand, the status boxes) is that of a party of one or two.
    const std::uint32_t places = party_places();
    if (places < 3) {
        if (rd(kPartyCount) == 4) wr(kPartyCount, places);
    } else if (rd(kPartyCount) != 4) {
        return;
    }
    // Until the first party menu a reserve is still a member to the battle (the count stays 4 through setup), and the opening camera
    // would show them at the formation's spots: they wait off-stage from the moment they have an actor
    const bool menu = party_menu_up();
    for (const Reserve &r : kReserves) {
        if (static_cast<std::int32_t>(rd(kList + 4 * r.place)) < 0) continue;
        const std::uint32_t a = rd(kActors + 4 * r.unit) & 0x1FFFFFFu;
        if (!valid_actor(a) || rd(r.saved_actor)) continue;  // not loaded yet, or hidden before (an enemy called in as the sixth has unit 9)
        if (menu) hide_reserve(r);
        else put_off_stage(a);
    }
    if (menu && places == 3) wr(kPartyCount, 3);
}

// While the party menu is up the game already reads the first attacker's motions (0x129858) and keeps the place they are for in gp-0xFCC.
// After a switch in that place they are still the member's who went out, and the one coming in was drawn with them: a scrambled model.
// Its own routine forgets them (the place back to -1, what was read or queued dropped), and it reads the right ones.
constexpr Address kGp{0x4A5270}, kReadAheadPlace{0x4A5270 - 0xFCC}, kForgetReadAhead{0x12AB60};

bool swap_battle_place(std::uint32_t place, int which) {
    if (place > 2 || which < 0 || which > 1 || !in_battle() || !party_menu_up()) return false;
    const Reserve &r = kReserves[which];
    const std::uint32_t units = rd(kUnits) & 0x1FFFFFFu;
    if (!units || !waits(r)) return false;
    unhide_reserve(r);
    const std::uint32_t ua = units + place * kUnitSize, ub = units + r.unit * kUnitSize;
    const std::uint32_t aa = rd(kActors + 4 * place) & 0x1FFFFFFu, ab = rd(kActors + 4 * r.unit) & 0x1FFFFFFu;
    swap_bytes(ua, ub, kUnitSize);
    for (const std::uint32_t u : {ua, ub}) {  // the stat block stays with the place (+0x1440, the index its data was loaded under, goes with the unit)
        const std::uint32_t slot = (u - units) / kUnitSize;
        wr(u + kUnitBlock, kBlocks + slot * kBlockSize);
    }
    swap_bytes(kBlocks + place * kBlockSize, kBlocks + r.unit * kBlockSize, kBlockSize);
    swap_bytes(kActors + 4 * place, kActors + 4 * r.unit, 4);
    // The actor's own place number (s16): its movement (0x11C6C8) reads the unit through it. Left as it was, the member who went out ran to the
    // enemy from off-stage while the one attacking ran on the spot and struck the air.
    swap_bytes(aa + kActorPlace, ab + kActorPlace, 2);
    swap_bytes(kMystics + 4 * place, kMystics + 4 * r.place, 4);  // which loaded Mystic (units 10 and up) the place calls: it goes with its owner
    swap_bytes(kList + 4 * place, kList + 4 * r.place, 4);
    if (which == 0) swap_bytes(kListCopy + 4 * place, kListCopy + 4 * r.place, 4);  // the battle's own copy of the list (four words)
    else wr(kListCopy + 4 * place, rd(kList + 4 * place));
    if (PS2_RAM[kOrder + place] == static_cast<std::uint8_t>(rd(kList + 4 * r.place)) && PS2_RAM[kOrder + r.place] == static_cast<std::uint8_t>(rd(kList + 4 * place)))
        std::swap(PS2_RAM[kOrder + place], PS2_RAM[kOrder + r.place]);  // the party order follows, so the field and the next battle keep the switch
    std::memcpy(PS2_RAM + ab + 0x20, PS2_RAM + aa + 0x20, 0x10);  // the member coming in stands where the one going out stood
    std::memcpy(PS2_RAM + ab + 0x80, PS2_RAM + aa + 0x80, 0x10);
    hide_reserve(r);
    if (rd(kReadAheadPlace) == place) call_ee_later(kForgetReadAhead, kGp, 0);
    std::fprintf(stderr, "[party] place %u: unit %u <-> reserve %d, list %d/%d at frame %llu\n", place, place, which + 1, static_cast<std::int32_t>(rd(kList + 4 * place)),
                 static_cast<std::int32_t>(rd(kList + 4 * r.place)), static_cast<unsigned long long>(g_frames));
    return true;
}

// PS2_PARTY_SWAP=frame:place[:reserve 0/1] (test hook): asked for at that frame, made at the next round's party menu
void test_swap() {
    static const char *spec = std::getenv("PS2_PARTY_SWAP");
    static bool done = false;
    if (!spec || done) return;
    static const std::uint64_t frame = std::strtoull(spec, nullptr, 10);
    static const char *colon = std::strchr(spec, ':');
    static const char *second = colon ? std::strchr(colon + 1, ':') : nullptr;
    if (g_frames >= frame && colon && swap_battle_place(static_cast<std::uint32_t>(std::atoi(colon + 1)), second ? std::atoi(second + 1) : 0)) done = true;
}
// The player's side (Settings > Gameplay > Party switching, the battle's Switch Party menu): the window thread asks, the EE thread does
std::atomic<bool> g_enabled{std::getenv("PS2_PARTY_SWITCH") && std::atoi(std::getenv("PS2_PARTY_SWITCH")) == 1};  // (tests: PS2_PARTY_SWITCH=1)
std::atomic<int> g_requested{-1};  // a place 0..2 to switch at the next party menu, +4 for the second reserve; -1 none
// The setting writes the switch only outside a battle, so it takes effect from the next one. Off and never turned on: nothing written.
void apply_setting() {
    if (in_battle()) return;
    g_requested.store(-1, std::memory_order_relaxed);
    const std::uint32_t want = g_enabled.load(std::memory_order_relaxed) ? 1u : 0u;
    const std::uint32_t now = PS2_RAM[kSwitch] | PS2_RAM[kSwitch + 1] << 8;
    if (now != want && (want || now == 1)) PS2_RAM[kSwitch] = static_cast<std::uint8_t>(want), PS2_RAM[kSwitch + 1] = 0;
}
// A request made during an action waits here for the next round's party menu (the swap uses no turn)
void apply_request() {
    const int asked = g_requested.load(std::memory_order_relaxed);
    if (asked < 0 || !party_menu_up()) return;
    const int which = asked >> 2;
    if (swap_battle_place(static_cast<std::uint32_t>(asked & 3), which) || !in_battle() || !waits(kReserves[which])) g_requested.store(-1, std::memory_order_relaxed);
}
}  // namespace party_switch

std::atomic<void (*)()> g_frame_hook{nullptr};
std::atomic<bool (*)(std::uint16_t &, std::uint8_t *)> g_stick_hook{nullptr};

void write_ee_requests() {
    write_pokes();
    if (const auto hook = g_frame_hook.load(std::memory_order_relaxed)) hook();
    run_test_calls();
    party_switch::keep_reserve_hidden();
    party_switch::test_swap();
    party_switch::apply_setting();
    party_switch::apply_request();
    std::lock_guard<std::mutex> hold(g_ee_writes_lock);
    write_scene_party();
    for (const auto *list : {&g_ee_writes, &g_ee_kept})
        for (const auto &[address, bytes] : *list)
            if (address < kRamSize && bytes.size() <= kRamSize - address) std::memcpy(PS2_RAM + address, bytes.data(), bytes.size());
    g_ee_writes.clear();
}

std::atomic<std::uint32_t> g_video_options{0};
std::atomic<std::uint32_t> g_video_scale{1};

std::uint64_t next_event_time() {
    std::uint64_t t = UINT64_MAX;
    for (const Event &e : g_events) t = std::min(t, e.at);
    return t;
}

void run_due_events() {
    sync_iop();
    for (;;) {
        const std::uint64_t t = now();
        auto it = std::min_element(g_events.begin(), g_events.end(), [](const Event &a, const Event &b) { return a.at < b.at; });
        if (it == g_events.end() || it->at > t) return;
        auto action = std::move(it->action);
        g_events.erase(it);
        action();
    }
}

void refill(Cpu &c) {
    const std::uint64_t t = now(), next = next_event_time();
    std::int64_t slice = kMaxSlice;
    if (next != UINT64_MAX) slice = std::clamp<std::int64_t>(static_cast<std::int64_t>(next - std::min(next, t)), 1, kMaxSlice);
    set_budget(c, slice);
}

// The EE cycles from the start of field `field` (the count of V-blanks before it) to the next V-blank. PAL is 50 fields a second;
// every other mode (NTSC, the progressive and HD ones) is 60000/1001, 59.94, as on the console: a field is kEeClock * 1001 / 60000 =
// 4,920,115.2 cycles, and the fifth left over is carried, so every fifth field is a cycle longer and five fields are exactly
// 24,600,576 cycles. At 60 the pictures ran 0.1 % ahead of the sound the SPU2 makes at 48000 Hz of IOP time, and a film whose
// pictures a game counts in fields drifted against its own sound stream by about a millisecond a second.
std::uint64_t frame_cycles(std::uint64_t field) {
    if (fields_50()) return kEeClock / 50u;
    constexpr std::uint64_t num = kEeClock * 1001u, den = 60000u;
    const std::uint64_t phase = field % 5u;  // num * 5 / den is whole, so the pattern repeats every five fields
    return (phase + 1u) * num / den - phase * num / den;
}

void dump_frame() {
    std::vector<std::uint32_t> rgba;
    std::uint32_t w = 0, h = 0;
    if (!gs::display(rgba, w, h)) return;
    char name[32];
    std::snprintf(name, sizeof name, "/frame_%05llu.ppm", static_cast<unsigned long long>(g_frames));
    std::FILE *f = os::open(g_options.frames_dir + name, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (std::uint32_t p : rgba) {
        const std::uint8_t px[3] = {static_cast<std::uint8_t>(p), static_cast<std::uint8_t>(p >> 8), static_cast<std::uint8_t>(p >> 16)};
        std::fwrite(px, 1, 3, f);
    }
    std::fclose(f);
}

void apply_presses() {
    // Once the last press is over the pad is left alone, so the web page's live input works after a scripted start.
    std::uint64_t last = 0;
    for (const Press &p : g_options.presses) last = std::max<std::uint64_t>(last, p.frame + p.frames);
    if (!g_options.presses.empty() && g_frames <= last) {
        std::uint16_t masks[kPads] = {};
        std::uint8_t sticks[kPads] = {};
        bool scripted[kPads] = {};
        for (const Press &p : g_options.presses) {
            if (p.pad < 0 || p.pad >= kPads) continue;
            scripted[p.pad] = true;  // the pad is released between its presses too, not left holding the last one
            if (g_frames < p.frame || g_frames >= p.frame + p.frames) continue;
            masks[p.pad] |= p.buttons;
            sticks[p.pad] |= p.stick;
        }
        for (int pad = 0; pad < kPads; ++pad) {
            if (!scripted[pad]) continue;
            set_pad_connected(pad, true);  // a pad a script presses is plugged in for the whole run
            set_pad_buttons(masks[pad], pad);
            set_pad_axis(2, (sticks[pad] & 4u) ? 0x00 : (sticks[pad] & 8u) ? 0xFF : 0x80, pad);
            set_pad_axis(3, (sticks[pad] & 1u) ? 0x00 : (sticks[pad] & 2u) ? 0xFF : 0x80, pad);
        }
    }
    if (!g_options.axis_presses.empty()) {
        // Outside a hold the stick rests; within one it takes the given tilt.
        std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};
        for (const AxisPress &p : g_options.axis_presses)
            if (g_frames >= p.frame && g_frames < p.frame + p.frames) axes[p.axis] = p.value;
        for (int a = 0; a < 4; ++a) set_pad_axis(a, axes[a], 0);
    }
}

std::mutex g_pad_lock;
PadSample g_pad_in[kPads];
unsigned g_pad_dirty = 0;  // ports whose state the host changed since the last frame

void pad_init() {
    static const bool once = [] {
        g_pad_in[0].connected = true;  // port 1 is plugged in from the start (g_plugged in sio2.cpp), the other pad slots are not
        return true;
    }();
    (void)once;
}

// The extra line under the game's title menu (ps2/video.hpp title_extra). Runs on the pad state of port 1 as the game is about to get it:
// while the line is selected the menu's buttons are kept from the game, each until it is let go (the game would take a button that shows
// up held as a new press).
namespace title {
struct Config {
    bool on = false;
    std::uint32_t addr = 0, value = 0;
};
const Config &config() {
    static const Config c = [] {
        Config c;
        int cu = 0, cv = 0, ru = 0;
        if (const char *spec = std::getenv("PS2_TITLE_EXTRA")) c.on = std::sscanf(spec, "%x,%u,%d,%d,%d", &c.addr, &c.value, &cu, &cv, &ru) == 5;
        return c;
    }();
    return c;
}
constexpr std::uint16_t kUp = 1u << 4, kDown = 1u << 6, kStart = 1u << 3, kCircle = 1u << 13, kCross = 1u << 14;
std::mutex g_lock;
TitleExtra g_extra;
bool g_open = false;
std::uint16_t g_last = 0, g_kept = 0;
// Pictures since the extra row was confirmed (0: it was not). As with CONTINUE, the game's other rows fade out over half a second and the
// cursor goes; the game sees no buttons until the host is done with its settings (ps2::title_extra_back).
int g_leave = 0;
constexpr int kRowsFade = 30;
void frame(PadSample &pad, unsigned &apply) {
    if (!config().on) return;
    // the left stick moves the game's cursor too: past half way up or down it counts as the d-pad
    std::uint16_t held = pad.buttons;
    if (pad.axes[3] < 0x40) held |= kUp;
    if (pad.axes[3] > 0xC0) held |= kDown;
    const std::uint16_t pressed = held & ~g_last;
    g_last = held;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        if (g_leave) {
            g_leave = std::min(g_leave + 1, 1000);
            gs::title_extra_fade(128 - (g_leave - 1) * 128 / kRowsFade, true);
            g_kept = held;  // what is held when the settings close stays away from the game until it is let go
            pad.buttons = 0;
            for (int i = 0; i < 4; ++i) pad.axes[i] = 0x80;
            apply |= 1u;
            return;
        }
    }
    const gs::TitleMenuSeen seen = gs::title_menu_seen();
    const bool up = ld32(config().addr) == config().value && seen.frame && seen.frame + 8 >= g_frames && seen.last_row_y >= 0;
    std::lock_guard<std::mutex> hold(g_lock);
    bool selected = up && g_extra.selected;
    // Down on the lowest row the game offers (NEW GAME when CONTINUE is greyed out for want of a save) chooses the extra row
    const int last = seen.last_lit_row_y >= 0 ? seen.last_lit_row_y : seen.last_row_y;
    if (up && !selected && (pressed & kDown) && seen.cursor_y >= last) selected = true, g_kept |= kDown;
    else if (selected) {
        g_kept |= pressed & (kUp | kDown | kStart | kCircle | kCross);
        if (pressed & (kUp | kCircle)) selected = false;
        else if (pressed & (kCross | kStart)) {
            g_open = true;
            g_leave = 1;
            play_menu_sound(1);  // the game's decide sound, as for its own rows
        }
    }
    g_kept &= held;
    if (g_kept || g_extra.selected != selected) apply |= 1u;
    pad.buttons &= static_cast<std::uint16_t>(~g_kept);
    if (g_kept & (kUp | kDown)) pad.axes[3] = 0x80;
    g_extra.shown = up;
    g_extra.selected = selected;
    gs::title_extra_state(up, selected);
}
}  // namespace title

// The extra row of the game's own options page (ps2/video.hpp config_row), on the pad state of port 1 as the game is about to get it, as
// the title's extra line above: the buttons it uses are kept from the game until they are let go.
namespace configrow {
struct Config {
    bool on = false;
    std::uint32_t pointer = 0, handler_offset = 0, handler = 0, open_offset = 0, cursor_offset = 0, after = 0;
};
const Config &config() {
    static const Config c = [] {
        Config c;
        if (const char *spec = std::getenv("PS2_CONFIG_ROW"))
            c.on = std::sscanf(spec, "%x,%x,%x,%x,%x,%x", &c.pointer, &c.handler_offset, &c.handler, &c.open_offset, &c.cursor_offset, &c.after) == 6;
        return c;
    }();
    return c;
}
constexpr std::uint16_t kSelect = 1u << 0, kStart = 1u << 3, kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7;
constexpr std::uint16_t kTriangle = 1u << 12, kCircle = 1u << 13, kCross = 1u << 14, kSquare = 1u << 15;
std::mutex g_lock;
ConfigRow g_row;
bool g_open = false;
std::uint16_t g_last = 0, g_kept = 0;
int g_grace = 0;  // pictures in which the game's cursor may still be on its way to the given row (Up from the next one selects the extra row)
// the options window's cursor, -1 when the window is not open
int cursor() {
    const Config &c = config();
    const std::uint32_t window = ld32(c.pointer);
    if (window < 0x100000u || window >= 0x2000000u - 0x100u) return -1;
    if (ld32(window + c.handler_offset) != c.handler || ld32(window + c.open_offset) != 1u) return -1;
    return static_cast<int>(ld32(window + c.cursor_offset));
}
void frame(PadSample &pad, unsigned &apply) {
    if (!config().on) return;
    std::uint16_t held = pad.buttons;
    if (pad.axes[3] < 0x40) held |= kUp;
    if (pad.axes[3] > 0xC0) held |= kDown;
    const std::uint16_t pressed = held & ~g_last;
    g_last = held;
    const int row = cursor(), after = static_cast<int>(config().after);
    const bool up = row >= 0 && gs::config_row_seen();
    static const bool log = std::getenv("PS2_CONFIG_ROW_LOG") != nullptr;  // each press while the window is open: what the row made of it
    if (log && pressed && row >= 0)
        std::fprintf(stderr, "[config-row] frame %llu: pressed %04X, cursor %d, page seen %d, chosen %d\n", static_cast<unsigned long long>(g_frames), pressed, row,
                     gs::config_row_seen() ? 1 : 0, g_row.selected ? 1 : 0);
    std::lock_guard<std::mutex> hold(g_lock);
    bool selected = up && g_row.selected;
    if (g_grace) --g_grace;
    if (selected) {
        if (row != after && !g_grace) selected = false;  // the game moved its cursor on its own
        else if (pressed & (kUp | kCircle)) {
            selected = false;
            if (pressed & kUp) {  // the game's cursor is on the row above already
                g_kept |= kUp;
                play_menu_sound(0);
            }
        } else if (pressed & kDown)
            selected = false;  // the game takes it: its cursor goes on to its next row
        else if (pressed & (kCross | kStart))
            g_open = true;
        // nothing else reaches the game's row under the extra one (Left and Right would change it)
        g_kept |= pressed & (kCross | kStart | kLeft | kRight | kTriangle | kSquare | kSelect);
    } else if (up && row == after && (pressed & kDown)) {
        selected = true;
        g_kept |= kDown;
        play_menu_sound(0);
    } else if (up && row == after + 1 && (pressed & kUp)) {
        selected = true;  // the game moves its cursor up to the given row (with its own sound), the extra row is shown chosen
        g_grace = 20;
    }
    g_kept &= held;
    if (g_kept || g_row.selected != selected) apply |= 1u;
    pad.buttons &= static_cast<std::uint16_t>(~g_kept);
    if (g_kept & (kUp | kDown)) pad.axes[3] = 0x80;
    g_row.shown = up;
    g_row.selected = selected;
    gs::config_row_state(row >= 0, selected);
}
}  // namespace configrow

void latch_pads() {
    PadSample pads[kPads];
    unsigned apply;
    {
        std::lock_guard<std::mutex> hold(g_pad_lock);
        pad_init();
        for (int p = 0; p < kPads; ++p) pads[p] = g_pad_in[p];
        apply = g_pad_dirty;
        g_pad_dirty = 0;
    }
    if (const auto hook = g_stick_hook.load(std::memory_order_relaxed)) {
        static bool changed = false;  // once more after the last change: the pad goes back to what the player holds
        const bool now = g_options.replay_path.empty() && hook(pads[0].buttons, pads[0].axes);
        if (now || changed) apply |= 1u;
        changed = now;
    }
    quick::pads_hook(pads, apply);
    title::frame(pads[0], apply);
    configrow::frame(pads[0], apply);
    for (int p = 0; p < pad_count(); ++p) {
        if (!(apply & (1u << p))) continue;
        iop::sio2::set_buttons(p, pads[p].buttons);
        for (int a = 0; a < 4; ++a) iop::sio2::set_axis(p, a, pads[p].axes[a]);
        iop::sio2::set_pressure(p, 8, pads[p].l2);
        iop::sio2::set_pressure(p, 9, pads[p].r2);
        iop::sio2::set_connected(p, pads[p].connected);
    }
}

// PS2_TIME=<from>[,<count>] (count 500 if not given): the wall time per frame of frames <from> to <from>+<count>, as one [time] line.
// The frame numbers are those of --press and PS2_TRACE_DRAWS, which go on after --load-state; a <from> below the run's first frame
// counts from that frame instead, so PS2_TIME=1 means "from the start of this run" with a state as without (issue #122).
void time_frames() {
    static const char *spec = std::getenv("PS2_TIME");  // read on the first frame, after switches.txt is applied
    if (!spec) return;
    static const std::uint64_t asked = std::strtoull(spec, nullptr, 10);
    static const std::uint64_t first = g_frames;  // the frame of the first call: 1 on a run from the start, the state's frame + 1 after --load-state
    static const std::uint64_t from = asked < first ? first + (asked ? asked - 1 : 0) : asked;  // 0 and 1 both: the first frame
    static const std::uint64_t count = std::strchr(spec, ',') ? std::strtoull(std::strchr(spec, ',') + 1, nullptr, 10) : 500;
    static const bool said = [] {
        std::fprintf(stderr, "[time] window frames %llu-%llu (PS2_TIME=%s, this run's first frame %llu)\n", static_cast<unsigned long long>(from),
                     static_cast<unsigned long long>(from + count), spec, static_cast<unsigned long long>(first));
        return true;
    }();
    (void)said;
    static std::chrono::steady_clock::time_point start;
    if (g_frames == from) {
        gs::flush_and_wait();
        start = std::chrono::steady_clock::now();
    } else if (g_frames == from + count) {
        gs::flush_and_wait();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::fprintf(stderr, "[time] frames %llu-%llu: %.2f ms per frame\n", static_cast<unsigned long long>(from), static_cast<unsigned long long>(from + count), ms / static_cast<double>(count));
    }
}


// Xbox button names (PS2_PAD_ICONS=xbox, Legaia 2's GAME_PATCHES.md G8): the game's text names its buttons in words ("press the SELECT
// and START buttons", "Lower hand (R1 button)"), in the executable and in story and minigame text it loads, some of it compressed on
// the disc. So the text is changed where it is read: at each vertical blank four megabytes of main memory are searched (all of it every 8
// frames, so new text is changed within about 0.13 s) for strings with a lowercase "button" in them (the battle's capital "BUTTON TO SELECT" banners are left alone), and in those
// SELECT, START, L1, R1, L2, R2 and "X button" become VIEW, MENU, LB, RB, LT, RT and "A button". A string keeps its length: what a shorter
// word leaves is taken up by spaces before the string's end.
void rename_buttons() {
    static const bool on = [] {
        const char *v = std::getenv("PS2_PAD_ICONS");
        return v && std::string(v) == "xbox";
    }();
    if (!on) return;
    static std::uint32_t next = 0;
    constexpr std::uint32_t kStep = 4u << 20, kReach = 400;
    const std::uint32_t from = next, to = std::min<std::uint32_t>(kRamSize, from + kStep + 8);
    next = from + kStep >= kRamSize ? 0 : from + kStep;
    static const char kButton[] = "button";
    static const struct { const char *word, *with; } kWords[] = {
        {"SELECT", "VIEW"}, {"START", "MENU"}, {"L1", "LB"}, {"R1", "RB"}, {"L2", "LT"}, {"R2", "RT"}};
    const auto letter = [](std::uint8_t c) { return std::isalnum(c) != 0; };
    std::uint8_t *ram = PS2_RAM;
    std::uint32_t done_to = 0;  // the last string changed ends here: a second "button" in it is not looked at again
    for (std::uint8_t *hit = ram + from; hit < ram + to;) {
        static const std::uint8_t *const pattern = reinterpret_cast<const std::uint8_t *>(kButton);
        static const std::boyer_moore_horspool_searcher find_button(pattern, pattern + 6);  // memmem is not in the Windows C library
        hit = std::search(hit, ram + to, find_button);
        if (hit == ram + to) break;
        const std::uint32_t at = static_cast<std::uint32_t>(hit - ram);
        hit += 6;
        if (at < done_to) continue;
        // the string around it: printable text (Shift-JIS symbols and newlines allowed) between two zero bytes
        std::uint32_t start = at, end = at;
        while (start > 0 && at - start < kReach && ram[start - 1] != 0) --start;
        while (end < kRamSize && end - at < kReach && ram[end] != 0) ++end;
        if (start == 0 || end >= kRamSize || ram[start - 1] != 0 || ram[end] != 0) continue;
        std::string text(reinterpret_cast<const char *>(ram + start), end - start);
        bool changed = false;
        for (std::size_t i = 0; i < text.size(); ++i) {
            const std::uint8_t before = i ? static_cast<std::uint8_t>(text[i - 1]) : ' ';
            if (letter(before)) continue;
            for (const auto &w : kWords) {
                const std::size_t n = std::strlen(w.word);
                if (text.compare(i, n, w.word) != 0 || (i + n < text.size() && letter(static_cast<std::uint8_t>(text[i + n])))) continue;
                text.replace(i, n, w.with);
                changed = true;
                break;
            }
            // the guild board's "\x81\x7E:CONFIRM": a plain multiplication sign for Cross, which becomes the Cross icon (drawn as A)
            if (i + 2 < text.size() && static_cast<std::uint8_t>(text[i]) == 0x81u && text[i + 1] == 0x7E && text[i + 2] == ':') {
                text[i + 1] = static_cast<char>(0x9B);
                changed = true;
            }
            if (text.compare(i, 8, "X button") == 0) {  // the planting minigame's "Right foot (X button)": Cross
                text[i] = 'A';
                changed = true;
            }
        }
        if (!changed) continue;
        text.resize(end - start, ' ');
        std::memcpy(ram + start, text.data(), text.size());
        done_to = end;
    }
}

// A program the boot program started (LoadExecPS2, ExecPS2) runs: the boot program's translation is off.
bool g_other_program = false;
void program_after_load();

void write_patch_word(std::uint32_t address, std::uint8_t bytes, std::uint64_t value) {
    switch (bytes) {
    case 1: st8(address, static_cast<std::uint8_t>(value)); break;
    case 2: st16(address, static_cast<std::uint16_t>(value)); break;
    case 4: st32(address, static_cast<std::uint32_t>(value)); break;
    default: st64(address, value); break;
    }
}

std::uint64_t read_patch_word(std::uint32_t address, std::uint8_t bytes) {
    switch (bytes) {
    case 1: return ld8(address);
    case 2: return ld16(address);
    case 4: return ld32(address);
    default: return ld64(address);
    }
}

// The widescreen switch (Options::wide_patches). The window thread only sets the request; the emulation thread takes it in
// apply_patches, so the picture's stretch and the game's words change between the same two frames.
std::atomic<int> g_wide_request{-1};             // -1 nothing asked, 0 off, 1 on
std::vector<std::uint64_t> g_wide_original;      // per line of wide_patches: the word at boot, before any patch

// Legaia 2's slot machine is a flat screen laid out for 4:3: in 16:9 its backgrounds stretched while the rest was drawn in toward the
// middle, so the coin counter left its box. It is shown 4:3 while it runs. Its start routine (0x16BF40) sets the field state to 25 and
// the main loop's update to 0x16BEA8; 16:9 comes back when it ends.
bool g_wide_held = false;  // 16:9 was taken away for it
void hold_4_3_on_flat_screens(bool asked) {
    if (asked) g_wide_held = false;  // the player's choice made just now is what counts
    const bool slot = ld32(legaia::Address{0x49E8A4}) == 25 && ld32(legaia::Address{0x49E964}) == legaia::Address{0x16BEA8};
    if (slot && g_options.widescreen) g_options.widescreen = false, g_wide_held = true;
    else if (!slot && g_wide_held) g_options.widescreen = true, g_wide_held = false;
}

void apply_patches(bool boot) {
    const int wide = g_wide_request.exchange(-1);
    if (wide >= 0 && (wide != 0) != g_options.widescreen) {
        g_options.widescreen = wide != 0;
        std::fprintf(stderr, "[wide] frame %llu: widescreen %s\n", static_cast<unsigned long long>(g_frames), wide ? "on" : "off");
    }
    if (g_other_program) return;   // the patches are for the boot program's memory
    if (!boot && !g_options.widescreen_built) hold_4_3_on_flat_screens(wide >= 0);
    if (boot && g_wide_original.size() != g_options.wide_patches.size()) {
        g_wide_original.clear();
        for (const Patch &p : g_options.wide_patches) g_wide_original.push_back(read_patch_word(p.address, p.bytes));
    }
    for (const Patch &p : g_options.patches) {
        if (boot ? p.place == 1 : p.place == 0) continue;
        write_patch_word(p.address, p.bytes, p.value);
    }
    // after the plain patches, so a widescreen word wins over a plain patch of the same word (an old patches.txt with the 16:9 line)
    if (g_wide_original.size() == g_options.wide_patches.size())
        for (std::size_t i = 0; i < g_options.wide_patches.size(); ++i) {
            const Patch &p = g_options.wide_patches[i];
            write_patch_word(p.address, p.bytes, g_options.widescreen ? p.value : g_wide_original[i]);
        }
}

// PS2_TRACK=address,length (hex, bytes of main memory): at every frame print the words of that range that changed since the
// last frame ("[track] frame N addr value"), the first frame prints them all. For finding what a game keeps in a state variable.
void track_words() {
    static const char *spec = std::getenv("PS2_TRACK");
    static const bool small_only = std::getenv("PS2_TRACK_SMALL") != nullptr;  // only changes between two values below 256 (state numbers, flags)
    static std::uint32_t base = 0, len = 0;
    static std::vector<std::uint32_t> last;
    static bool first = true;
    if (!spec) return;
    if (first) {
        first = false;
        if (std::sscanf(spec, "%x,%x", &base, &len) != 2) len = 0;
        len &= ~3u;
        last.assign(len / 4, 0);
    }
    for (std::uint32_t i = 0; i < len / 4; ++i) {
        const std::uint32_t v = ld32(base + i * 4);
        if (v != last[i] || g_frames == 0) {
            if (small_only && (v >= 256 || last[i] >= 256)) { last[i] = v; continue; }
            std::fprintf(stderr, "[track] frame %llu %08X %08X\n", static_cast<unsigned long long>(g_frames), base + i * 4, v);
            last[i] = v;
        }
    }
}

// PS2_IOP_LOAD=1: every 100 frames, the real time per frame the emulation thread spent on the IOP side (see load_stats.hpp)
void report_load() {
    if (!cost::on() || g_frames % 100 != 0) return;
    static std::uint64_t last_ns[cost::kParts] = {}, last_count[cost::kParts] = {}, last_cycles = 0, last_bytes = 0, last_frame = 0;
    const double frames = static_cast<double>(g_frames - last_frame);
    if (frames <= 0) return;
    auto ms = [&](int p) { return static_cast<double>(cost::g_ns[p] - last_ns[p]) / 1e6 / frames; };
    auto calls = [&](int p) { return static_cast<double>(cost::g_count[p] - last_count[p]) / frames; };
    std::fprintf(stderr,
                 "[load] frames %llu-%llu, ms per frame: sync_iop %.2f (%.0f calls) = iop run %.2f [interpreter %.2f for %.0f k cycles, jobs %.2f of which sound chip %.2f (%.0f ticks)] + sif pump %.2f; disc %.3f (%.2f reads, %.1f KB)\n",
                 static_cast<unsigned long long>(last_frame), static_cast<unsigned long long>(g_frames), ms(cost::kSync), calls(cost::kSync), ms(cost::kIopRun), ms(cost::kIopExec),
                 static_cast<double>(cost::g_exec_cycles - last_cycles) / 1000.0 / frames, ms(cost::kIopJobs), ms(cost::kSpuTick), calls(cost::kSpuTick), ms(cost::kSifPump), ms(cost::kDisc),
                 calls(cost::kDisc), static_cast<double>(cost::g_disc_bytes - last_bytes) / 1024.0 / frames);
    for (int p = 0; p < cost::kParts; ++p) {
        last_ns[p] = cost::g_ns[p];
        last_count[p] = cost::g_count[p];
    }
    last_cycles = cost::g_exec_cycles;
    last_bytes = cost::g_disc_bytes;
    last_frame = g_frames;
}

void path1_vblank_fence();
void path1_vblank_hand_on();

void vblank() {
    ++g_frames;
    write_gameplay_assists();
    write_ee_requests();
    if (g_options.aspect_flag) {
        const std::uint16_t wide = g_options.widescreen ? 1u : 0u;
        const std::uint32_t at = g_options.aspect_flag & 0x01FFFFFEu;
        std::memcpy(g_ram + at, &wide, sizeof wide);
        // The halfwords after the flag: the upper halves of three floats a toggle's LUI can load (eerecomp --toggles, IMM_ADDRESS), so a
        // game's widescreen patch follows the shape the picture is shown at (display_aspect: 16/9, or the window's own shape): +2 the
        // 3D's horizontal scale (4/3) / shape, +4 and +6 the left and right edges of the view, -/+ 320 * shape * 3/4 (a 640-wide picture).
        const float shape = display_aspect();
        const float values[3] = {(4.0f / 3.0f) / shape, -320.0f * shape * 0.75f, 320.0f * shape * 0.75f};
        for (int k = 0; k < 3; ++k) {
            std::uint32_t bits;
            std::memcpy(&bits, &values[k], sizeof bits);
            const std::uint16_t high = static_cast<std::uint16_t>((bits + 0x8000u) >> 16);  // rounded: the LUI loads only this half
            std::memcpy(g_ram + at + 2 + 2 * k, &high, sizeof high);
        }
    }
    crash::test_poll(crash::Thread::Game);
    // Offline EE cache preparation: capture only explicitly requested frames.
    // Disabled for normal runs; the filenames retain the frame and address so
    // a headless preparer can associate each image with the scripted input.
    static const auto aot_capture = [] {
        struct Config {
            std::string dir;
            std::vector<std::uint64_t> frames;
            std::vector<std::uint32_t> bases;
        } config;
        config.dir = os::env("PS2_CAPTURE_AOT_DIR");
        const std::string list = os::env("PS2_CAPTURE_AOT_FRAMES");
        const std::string base_list = os::env("PS2_CAPTURE_AOT_BASES");
        if (config.dir.empty() || list.empty() || base_list.empty()) return config;
        const auto parse_list = [](const std::string &text, bool addresses, auto &output) {
            std::size_t at = 0;
            while (at < text.size()) {
                const std::size_t next = text.find(',', at);
                const std::string token = text.substr(at, next == std::string::npos ? next : next - at);
                const char *digits = token.c_str();
                int radix = 10;
                if (addresses && token.size() > 2 && token[0] == '0' &&
                    (token[1] == 'x' || token[1] == 'X')) {
                    digits += 2;
                    radix = 16;
                }
                char *end = nullptr;
                const auto value = std::strtoull(digits, &end, radix);
                if (end == digits || *end) { output.clear(); return false; }
                output.push_back(value);
                if (next == std::string::npos) break;
                at = next + 1;
            }
            return !output.empty();
        };
        if (!parse_list(list, false, config.frames)) {
            std::fprintf(stderr, "[aot-capture] invalid PS2_CAPTURE_AOT_FRAMES list\n");
            return config;
        }
        std::vector<std::uint64_t> parsed_bases;
        if (!parse_list(base_list, true, parsed_bases)) {
            std::fprintf(stderr, "[aot-capture] invalid PS2_CAPTURE_AOT_BASES list\n");
            config.frames.clear();
            return config;
        }
        for (const auto base : parsed_bases) {
            constexpr std::uint32_t unit = 0x4000u;
            if (base == 0 || base > kRamSize - unit || base % unit != 0) {
                std::fprintf(stderr, "[aot-capture] invalid EE RAM base: %llX\n",
                             static_cast<unsigned long long>(base));
                config.frames.clear();
                config.bases.clear();
                return config;
            }
            config.bases.push_back(static_cast<std::uint32_t>(base));
        }
        std::sort(config.frames.begin(), config.frames.end());
        config.frames.erase(std::unique(config.frames.begin(), config.frames.end()), config.frames.end());
        std::sort(config.bases.begin(), config.bases.end());
        config.bases.erase(std::unique(config.bases.begin(), config.bases.end()), config.bases.end());
        return config;
    }();
    if (!aot_capture.frames.empty() &&
        std::binary_search(aot_capture.frames.begin(), aot_capture.frames.end(), g_frames)) {
        std::error_code error;
        std::filesystem::create_directories(aot_capture.dir, error);
        if (error) std::fprintf(stderr, "[aot-capture] cannot create directory: %s\n", error.message().c_str());
        else for (const std::uint32_t base : aot_capture.bases) {
            constexpr std::uint32_t unit = 0x4000u, cap = 0x400000u;
            std::uint32_t size = 0;
            while (size < cap && base + size + unit <= kRamSize &&
                   std::any_of(g_ram + base + size, g_ram + base + size + unit,
                               [](std::uint8_t byte) { return byte != 0; })) size += unit;
            if (!size) continue;
            char filename[80];
            std::snprintf(filename, sizeof filename, "frame_%010llu_%08X.bin",
                          static_cast<unsigned long long>(g_frames), base);
            const auto path = (std::filesystem::path(aot_capture.dir) / filename).string();
            if (std::FILE *file = os::open(path, "wb")) {
                const auto written = std::fwrite(g_ram + base, 1, size, file);
                std::fclose(file);
                std::fprintf(stderr, "[aot-capture] frame %llu base %08X bytes %u written %zu\n",
                             static_cast<unsigned long long>(g_frames), base, size, written);
            } else std::fprintf(stderr, "[aot-capture] cannot write %s\n", path.c_str());
        }
    }
    report_load();
    time_frames();
    apply_presses();
    latch_pads();
    quick::frame_check();
    apply_patches(false);
    rename_buttons();
    track_words();
    ee::live::frame_tick();   // code windows that settled are translated in the background, finished libraries come in here (docs/gvz.md)
    path1_vblank_fence();
    if (g_options.on_vblank) g_options.on_vblank();
    path1_vblank_hand_on();
    iop::sio2::flush_cards();
    if (g_options.trace_iop_modules && g_frames % 25 == 0) std::fprintf(stderr, "[frame] %llu prims %llu\n", static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(gs::primitives_drawn()));
    if (!g_options.frames_dir.empty() && frame_capture_requested(g_frames)) dump_frame();
    if (g_options.pal_at_60 && !g_options.rate_forced) {  // the lines of the picture on screen: DH + 1 of the display's second circuit
        const std::uint32_t lines = (static_cast<std::uint32_t>(gs::display_regs().display[1] >> 44) & 0x7FFu) + 1u;
        g_pal_runs_at_60.store(lines <= 480u, std::memory_order_relaxed);
    }
    hw::vblank_start();
    iop::vblank(true);
    schedule(hw::kEventVblankEnd + 100, now() + hblank_cycles() * 22u, [] { iop::vblank(false); });
    kernel::on_vblank_start();
    if (g_options.max_frames && g_frames >= g_options.max_frames) halt("frame limit reached");
    if (g_options.save_state_frame && g_frames == g_options.save_state_frame) g_state_request = g_file_state_request = true;
    if (quick::vblank_tick()) g_state_request = true;  // F5, F8 or F9 was pressed: served at the same safe point
    schedule(hw::kEventVblank, now() + frame_cycles(g_frames), vblank);
}

void idle(Cpu &c) {
    // A game that waits for a SIGNAL or FINISH interrupt from PATH1 gets it here (gif.hpp): then its handler runs before the clock moves on
    if (gif::path1_live() && gs::path1_may_interrupt() && gif::deliver_path1_live()) return;
    std::uint64_t next = next_event_time();
    if (next == UINT64_MAX && iop::idle()) {
        halt("deadlock: every thread waits and no event is pending");
        return;
    }
    next = std::min(next, now() + kEeClock / 2000);
    g_base = std::max(now(), next);
    g_given = 0;
    c.budget = 0;
    run_due_events();
}

}

void save_context(const Cpu &c, ThreadContext &t) {
    std::memcpy(t.r, c.r, sizeof t.r);
    t.hi = c.hi;
    t.lo = c.lo;
    t.sa = c.sa;
    t.pc = c.pc & ~kUnwind;
    std::memcpy(t.f, c.f, sizeof t.f);
    t.facc = c.facc;
    t.fcr31 = c.fcr31;
}

void load_context(Cpu &c, const ThreadContext &t) {
    std::memcpy(c.r, t.r, sizeof t.r);
    c.hi = t.hi;
    c.lo = t.lo;
    c.sa = t.sa;
    c.pc = t.pc;
    std::memcpy(c.f, t.f, sizeof t.f);
    c.facc = t.facc;
    c.fcr31 = t.fcr31;
}

std::uint64_t now() { return g_base + static_cast<std::uint64_t>((g_given - g_cpu.budget) * 100 / g_ee_speed); }
std::int64_t slice_used() { return g_given - g_cpu.budget; }
std::uint64_t slice_number() { return g_slices; }
std::uint64_t now_at(std::int64_t used) { return g_base + static_cast<std::uint64_t>(used * 100 / g_ee_speed); }

std::uint64_t rtc_seconds() {
    if (g_options.rtc_epoch) return g_options.rtc_epoch + now() / kEeClock;
    return static_cast<std::uint64_t>(std::time(nullptr));
}

// A line: 625 lines in two PAL fields, 525 in two NTSC ones (15,734 lines a second, the field rate above times 262.5)
std::uint64_t hblank_cycles() { return fields_50() ? kEeClock * 2u / (50u * 625u) : kEeClock * 1001u * 2u / (60000u * 525u); }

void set_budget(Cpu &c, std::int64_t cycles) {
    ++g_slices;
    g_base = now();
    g_given = cycles * g_ee_speed / 100;
    c.budget = static_cast<std::int32_t>(g_given);
}

void schedule(int event, std::uint64_t at, std::function<void()> action) {
    g_events.erase(std::remove_if(g_events.begin(), g_events.end(), [&](const Event &e) { return e.id == event; }), g_events.end());
    g_events.push_back({event, at, std::move(action)});
}

std::uint64_t scheduled_at(int event) {
    for (const Event &e : g_events)
        if (e.id == event) return e.at;
    return UINT64_MAX;
}

bool preempt(Cpu &c) {
    run_due_events();
    refill(c);
    return g_halted || g_state_request || g_state_operation.load(std::memory_order_relaxed) || kernel::must_unwind();
}

void halt(const std::string &reason) {
    if (!g_halted) std::fprintf(stderr, "[ee] halted: %s\n", reason.c_str());
    g_halted = true;
    g_halt_reason = reason;
}

bool halted() { return g_halted; }
namespace vu {
const std::atomic<bool> *g_stop = &g_halted;  // compiled VU1 loops read the flag itself (vu_ops.hpp)
}
const std::string &halt_reason() { return g_halt_reason; }

bool request_state_operation(bool loading, const char *path, void (*complete)(bool, bool)) {
    std::lock_guard<std::mutex> lock(g_state_mutex);
    if (g_state_operation.load(std::memory_order_acquire)) return false;
    g_state_path = path;
    g_state_complete = complete;
    g_state_operation.store(loading ? 2 : 1, std::memory_order_release);
    return true;
}

void set_party_switch(bool on) {
    static const bool forced = std::getenv("PS2_PARTY_SWITCH") && std::atoi(std::getenv("PS2_PARTY_SWITCH")) == 1;  // tests
    party_switch::g_enabled.store(on || forced, std::memory_order_relaxed);
}
void request_party_switch(int place, int reserve) {
    party_switch::g_requested.store(place >= 0 && place <= 2 ? place + (reserve == 1 ? 4 : 0) : -1, std::memory_order_relaxed);
}
int party_switch_requested() {
    const int asked = party_switch::g_requested.load(std::memory_order_relaxed);
    return asked < 0 ? -1 : asked & 3;
}

PartySwitchView party_switch_view() {
    using namespace party_switch;
    PartySwitchView v;
    v.on = rd(kSwitch) == 1 && g_enabled.load(std::memory_order_relaxed);
    v.battle = in_battle();
    v.input = v.battle && party_menu_up();  // a switch asked for now is made at once; later in the round it waits for the next one
    const std::uint32_t units = rd(kUnits) & 0x1FFFFFFu;
    for (int k = 0; k < 2; ++k) v.loaded[k] = v.on && v.battle && units && waits(kReserves[k]);
    for (int i = 0; i < 5; ++i) {
        PartySwitchView::Member &m = v.members[i];
        const std::int32_t c = i < 4 || v.loaded[1] ? static_cast<std::int32_t>(rd(kList + 4 * i)) : -1;
        m.character = c;
        if (c < 0 || c > 15) continue;
        const std::uint32_t rec = legaia::Address{0x3FDCA8} + static_cast<std::uint32_t>(c) * 0x1D8 + 0x1AC;
        for (int k = 0; k < 15 && PS2_RAM[rec + k] >= 0x20 && PS2_RAM[rec + k] < 0x7F; ++k) m.name += static_cast<char>(PS2_RAM[rec + k]);
        const std::uint32_t t = legaia::Address{0x3FB7B0} + static_cast<std::uint32_t>(c) * 0x48;  // the character's table (max HP/MP; HP/MP outside battle)
        const auto h = [&](std::uint32_t a) { return static_cast<int>(PS2_RAM[a] | PS2_RAM[a + 1] << 8); };
        m.hp_max = h(t + 0x20), m.hp = h(t + 0x22), m.mp_max = h(t + 0x24), m.mp = h(t + 0x26);
        if (v.battle && units && (i < 3 || v.loaded[i - 3])) {  // in battle the unit has the live numbers
            const std::uint32_t u = units + (i < 3 ? static_cast<std::uint32_t>(i) : kReserves[i - 3].unit) * kUnitSize;
            m.hp = static_cast<int>(rd(u + 0x1460)), m.mp = static_cast<int>(rd(u + 0x1464));
        }
        m.ko = m.hp <= 0;
    }
    return v;
}

void set_gameplay_assists(std::uint32_t address, bool no_random_encounters, bool always_escape, unsigned exp_multiplier_tenths) {
    const auto aligned = address & 0x01FFFFFCu;
    g_exp_multiplier_tenths.store(std::min(exp_multiplier_tenths, 100u), std::memory_order_relaxed);
    g_gameplay_assists.store(aligned | (no_random_encounters ? 1u : 0u) | (always_escape ? 2u : 0u), std::memory_order_relaxed);
}

void set_party_limit(std::uint32_t list, std::uint32_t order, std::uint32_t field_state, std::uint32_t walking) {
    const auto ok = [](std::uint32_t a) { return (a & 0x1FFFFFFFu) < kRamSize - 16 ? a & 0x1FFFFFFCu : 0u; };
    g_party_order.store((order & 0x1FFFFFFFu) < kRamSize - 4 ? order & 0x1FFFFFFFu : 0u, std::memory_order_relaxed);
    g_field_state.store(ok(field_state), std::memory_order_relaxed);
    g_field_walking.store(walking, std::memory_order_relaxed);
    g_party_list.store(ok(list), std::memory_order_relaxed);
}
void set_party_size(unsigned size) { g_party_size.store(std::clamp(size, 1u, 3u), std::memory_order_relaxed); }
unsigned party_size() { return g_party_size.load(std::memory_order_relaxed); }

bool read_ee(std::uint32_t address, void *out, std::size_t size) {
    address &= 0x1FFFFFFFu;
    if (address >= kRamSize || size > kRamSize - address) return false;
    std::memcpy(out, PS2_RAM + address, size);
    return true;
}

void set_frame_hook(void (*hook)()) { g_frame_hook.store(hook, std::memory_order_relaxed); }
void set_stick_hook(bool (*hook)(std::uint16_t &, std::uint8_t *)) { g_stick_hook.store(hook, std::memory_order_relaxed); }
void write_ee_now(std::uint32_t address, const void *bytes, std::size_t size) {
    address &= 0x1FFFFFFFu;
    if (address < kRamSize && size <= kRamSize - address) std::memcpy(PS2_RAM + address, bytes, size);
}

void write_ee_later(std::uint32_t address, std::vector<std::uint8_t> bytes) {
    std::lock_guard<std::mutex> hold(g_ee_writes_lock);
    g_ee_writes.emplace_back(address & 0x1FFFFFFFu, std::move(bytes));
}

void keep_ee(std::uint32_t address, std::vector<std::uint8_t> bytes) {
    std::lock_guard<std::mutex> hold(g_ee_writes_lock);
    g_ee_kept.emplace_back(address & 0x1FFFFFFFu, std::move(bytes));
}

void keep_scene_party(std::uint32_t from, std::uint32_t to) {
    from &= 0x1FFFFFFCu;
    to &= 0x1FFFFFFCu;
    if (from > kRamSize - 12 || to > kRamSize - 12) return;
    std::lock_guard<std::mutex> hold(g_ee_writes_lock);
    g_scene_party_from = from;
    g_scene_party_to = to;
}

void set_video_options(std::uint32_t options) { g_video_options.store(options, std::memory_order_relaxed); }
std::uint32_t video_options() { return g_video_options.load(std::memory_order_relaxed); }
namespace {
std::atomic<std::uint32_t> g_video_effects{0};
}
void set_video_effects(std::uint32_t effects) { g_video_effects.store(effects, std::memory_order_relaxed); }
std::uint32_t video_effects() { return g_video_effects.load(std::memory_order_relaxed); }
void set_video_scale(std::uint32_t scale) { g_video_scale.store(scale, std::memory_order_relaxed); }
std::uint32_t video_scale() { return g_video_scale.load(std::memory_order_relaxed); }
namespace {
std::atomic<int> g_anti_blur{-1};  // -1: not read from PS2_ANTI_BLUR yet
}
namespace {
std::atomic<float> g_display_aspect{16.0f / 9.0f};
}
void set_display_aspect(float aspect) { g_display_aspect.store(std::clamp(aspect, 4.0f / 3.0f, 32.0f / 9.0f), std::memory_order_relaxed); }
float display_aspect() { return g_display_aspect.load(std::memory_order_relaxed); }
void set_rainbow_palettes(const std::uint64_t *hashes, std::size_t count) { gs::set_rainbow_palettes(hashes, count); }
void set_rainbow(bool on) { gs::set_rainbow(on); }
bool rainbow() { return gs::rainbow_on(); }

TitleExtra title_extra() {
    std::lock_guard<std::mutex> hold(title::g_lock);
    return title::g_extra;
}
TitleExtraPlace title_extra_place() {
    const gs::TitleExtraPlace g = gs::title_extra_place();
    TitleExtraPlace p;
    p.shown = g.shown, p.x = g.x, p.y = g.y, p.height = g.height, p.alpha = g.alpha, p.grey = g.grey;
    p.word_x = g.word_x, p.texels = g.texels;
    return p;
}
bool title_extra_word(std::vector<std::uint32_t> &rgba, int &width, int &height) { return gs::title_extra_word(rgba, width, height); }
bool take_title_extra_open() {
    std::lock_guard<std::mutex> hold(title::g_lock);
    const bool open = title::g_open;
    title::g_open = false;
    return open;
}
void title_extra_back() {
    std::lock_guard<std::mutex> hold(title::g_lock);
    title::g_leave = 0;
    gs::title_extra_fade(128, false);
}

ConfigRow config_row() {
    std::lock_guard<std::mutex> hold(configrow::g_lock);
    return configrow::g_row;
}
bool take_config_row_open() {
    std::lock_guard<std::mutex> hold(configrow::g_lock);
    const bool open = configrow::g_open;
    configrow::g_open = false;
    return open;
}
bool play_menu_sound(int effect) {
    struct Sound {
        bool on = false;
        std::uint32_t routine = 0, gp = 0;
        std::array<std::uint32_t, 8> args{};
        int effect_arg = -1;
    };
    static const Sound sound = [] {
        Sound s;
        const char *spec = std::getenv("PS2_MENU_SOUND");
        if (!spec) return s;
        std::istringstream in(spec);
        std::string word;
        int n = 0;
        while (std::getline(in, word, ',') && n < 10) {
            if (n >= 2 && (word == "N" || word == "n")) s.effect_arg = n - 2;
            const std::uint32_t v = static_cast<std::uint32_t>(std::strtoul(word.c_str(), nullptr, 16));
            if (n == 0) s.routine = v;
            else if (n == 1) s.gp = v;
            else s.args[static_cast<std::size_t>(n - 2)] = v;
            ++n;
        }
        s.on = n == 10 && s.effect_arg >= 0;
        return s;
    }();
    if (!sound.on) return false;
    std::array<std::uint32_t, 8> args = sound.args;
    args[static_cast<std::size_t>(sound.effect_arg)] = static_cast<std::uint32_t>(effect);
    call_ee_later(sound.routine, sound.gp, args, true);
    return true;
}

void set_anti_blur(bool on) { g_anti_blur.store(on ? 1 : 0, std::memory_order_relaxed); }
bool anti_blur() {
    int on = g_anti_blur.load(std::memory_order_relaxed);
    if (on < 0) {  // read on first use, so switches.txt and a standalone game's settings can set it
        on = os::env("PS2_ANTI_BLUR") == "1" ? 1 : 0;
        int unset = -1;
        g_anti_blur.compare_exchange_strong(unset, on, std::memory_order_relaxed);
        on = g_anti_blur.load(std::memory_order_relaxed);
    }
    return on == 1;
}

namespace {

constexpr char kStateMagic[8] = {'P', 'S', '2', 'S', 'T', 'A', 'T', 'E'};
constexpr std::uint32_t kStateVersion = 12;

std::function<void()> event_action(int id, std::uint64_t at) {
    if (id == hw::kEventVblank) return vblank;
    if (id == hw::kEventVblankEnd + 100) return [] { iop::vblank(false); };
    if (id >= hw::kEventCount) return kernel::alarm_action(id - hw::kEventCount);
    return hw::event_action(id, at);
}

std::atomic<std::uint32_t> g_vu_fence{0};  // fences the vector thread has passed (counted here in its place without it)
std::uint32_t g_fences_posted = 0;         // the emulation thread's: fences it has posted (or counted)

void wait_vu_fence(std::uint32_t fence) {
    for (std::uint32_t passed = g_vu_fence.load(); static_cast<std::int32_t>(passed - fence) < 0; passed = g_vu_fence.load())
        gs::queue::wait(g_vu_fence, passed);
}

// A fence behind everything sent to the vector thread so far; returns its number. Without the thread VU1 runs here and has passed it
// at once. The thread that runs VU1 counts it for PATH1 too (gif::path1_fence).
std::uint32_t post_fence() {
    const std::uint32_t fence = ++g_fences_posted;
    if (gs::queue::vu_active()) {
        gs::queue::vu().post(gs::queue::kVuFence, 0, 0, nullptr, 0);
    } else {
        gif::path1_fence();
        g_vu_fence.store(fence);
    }
    return fence;
}

void sync_vu_thread() {
    if (!gs::queue::vu_active()) return;
    wait_vu_fence(post_fence());  // its own fence: the vblank's (below) may still be on the way
}

// PATH1's SIGNAL, FINISH and LABEL at a vblank (gif.hpp): a fence closes what was sent before it, and what the fence of two vblanks ago
// closed is handed on. post_present (on_vblank) returns only once the drawing thread has shown all but the last two pictures, so the
// vector thread, which hands the drawing thread its pictures, has passed the fence posted just before the picture of two vblanks ago: the
// wait below only matters without a drawing thread to pace it (tests), where it costs nothing to speak of. The fence of the vblank before
// is not that far yet: handing on what it closed waited for the vector thread at one vblank in six in Silent Hill 2.
// [0] two vblanks ago, [1] the last vblank, [2] this one.
std::uint32_t g_path1_fences[3] = {0, 0, 0};

void path1_vblank_fence() {
    g_path1_fences[0] = g_path1_fences[1];
    g_path1_fences[1] = g_path1_fences[2];
    g_path1_fences[2] = post_fence();
}

void path1_vblank_hand_on() {
    if (!g_path1_fences[0]) return;
    wait_vu_fence(g_path1_fences[0]);
    gif::deliver_path1_before(g_path1_fences[0]);
}

void machine_state(state::Stream &s) {
    char magic[8];
    std::memcpy(magic, kStateMagic, sizeof magic);
    s.bytes(magic, sizeof magic);
    std::uint32_t version = kStateVersion;
    s.pod(version);
    if (std::memcmp(magic, kStateMagic, sizeof magic) != 0) throw std::runtime_error("not a state file");
    // A state has no room for PATH1 SIGNAL, FINISH and LABEL writes not yet handed on (gif.hpp): a save hands them on first, before anything
    // is written, and a load forgets those of the run it leaves (after the vector thread below has finished its old work).
    if (!s.loading()) gif::save_path1();
    // Our version 4 differs from upstream's 4 (Cpu and thread layouts); 5 adds upstream's waiting HLE RPC replies; 6 adds the disc stream
    // of the IOP (sceCdSt*, where it is and whether it runs), so a state saved while a film or a music stream plays goes on streaming;
    // 7 adds the SIF RPC endpoints kept per server (guest servers, their order) and the IOP-to-EE request packet ring (SIF RPC rework, PR #27);
    // 8 adds the IOP's low-level hardware timers (AllocHardTimer, SetTimerCompare, SetTimerMode) that raise an interrupt;
    // 9 adds the count of GS FINISH events that wait until the game has cleared CSR.FINISH;
    // 10 adds the picture pace's last picture and a hold that is due (kernel.cpp, ps2/pace.hpp).
    // 11 preserves a VU0 program waiting for a VI write from the EE.
    // 12 adds the four host pads and the selected slot of the multitap (sio2.cpp); an older state has two pads and no slot.
    if (version != kStateVersion && !(s.loading() && (version >= 4 && version < kStateVersion))) throw std::runtime_error("state file from another version");
    s.set_version(version);
    s.tag("ee");
    s.pod(g_cpu);
    s.bytes(g_ram, kRamSize);
    s.bytes(g_spr, kScratchpadSize);
    s.pod(g_base);
    s.pod(g_given);
    s.pod(g_frames);
    s.pod(g_iop_synced);
    const bool forced_rate = g_options.rate_forced, forced_pal = g_options.pal;
    s.pod(g_options.pal);
    if (forced_rate) g_options.pal = forced_pal;  // --pal / --ntsc win over the state (a 50 Hz disc can be run at 60 Hz to see what a 60 Hz one asks)
    s.vec(g_events, [&s](Event &e) {
        s.pod(e.id);
        s.pod(e.at);
        if (s.loading()) e.action = event_action(e.id, e.at);
    });
    kernel::state(s);
    hw::state(s);
    dmac::state(s);
    sync_vu_thread();
    if (s.loading()) {
        gif::forget_path1();
        g_path1_fences[0] = g_path1_fences[1] = g_path1_fences[2] = 0;
    }
    vif::state(s);
    vu::state(s);
    ipu::state(s);
    gs::state(s);
    gif::state(s);
    iop::state(s);
    sif::state(s);
    s.tag("end");
    if (s.loading()) invalidate_window_instances();
}

}

bool save_state(const std::string &path) {
    try {
        state::Writer w;
        machine_state(w);
        // temp file + rename: a crash, a kill or a full disk during the write keeps the state that was there before
        std::string why;
        if (!os::replace_file(path, w.out.data(), w.out.size(), &why)) throw std::runtime_error(why);
        std::fprintf(stderr, "[state] saved frame %llu to %s (%zu KB)\n", static_cast<unsigned long long>(g_frames), path.c_str(), w.out.size() >> 10);
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot save: %s\n", e.what());
        return false;
    }
}

std::function<void()> g_state_loaded;

void on_state_loaded(std::function<void()> hook) { g_state_loaded = std::move(hook); }

bool load_state(const std::uint8_t *data, std::size_t size) {
    try {
        state::Reader r(data, size);
        machine_state(r);
        program_after_load();
        // The state's memory may come from a build with other patches (a cave's data words, a table): put the patches that hold
        // every frame back now, before the first frame runs, not at its end.
        apply_patches(false);
        g_resumed = true;
        write_gameplay_assists();
        if (g_state_loaded) g_state_loaded();
        std::fprintf(stderr, "[state] loaded frame %llu\n", static_cast<unsigned long long>(g_frames));
        return true;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[state] cannot load: %s\n", e.what());
        return false;
    }
}

bool load_state(const std::string &path) {
    std::ifstream in(os::path(path), std::ios::binary);
    if (!in) {
        std::fprintf(stderr, "[state] cannot open %s\n", path.c_str());
        return false;
    }
    const std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(in), {}};
    if (!load_state(data.data(), data.size())) return false;
    quick::card_note(os::path(path));  // a state made by a quick key has a copy of its memory card beside it; says so if the card differs
    return true;
}

#ifndef __EMSCRIPTEN__
#include "quick_keys.inc"
#else
namespace quick {
void pads_hook(PadSample (&)[kPads], unsigned &) {}
void frame_check() {}
bool vblank_tick() { return false; }
void service() {}
void finish() {}
void on_present(const gs::DisplayRegs &) {}
std::string card_note(const std::filesystem::path &) { return {}; }
}
bool replay_begin() { return false; }
bool replay_active() { return false; }
int replay_status() { return 0; }
void record_begin_run() {}
void quick_request(QuickKey) {}
bool quick_notice(QuickNotice &) { return false; }
void quick_watchdog() {}
std::string quick_folder(const char *) { return {}; }
std::string quick_newest_state() { return {}; }
#endif

std::uint64_t frame_count() { return g_frames; }

bool load_elf(const std::string &path, std::uint32_t &entry) {
    std::ifstream file(os::path(path), std::ios::binary);
    if (!file) return false;
    const std::vector<std::uint8_t> data{std::istreambuf_iterator<char>(file), {}};
    return load_elf(data, entry);
}

namespace {

// What is known of the program the console booted (the first load_elf), to tell it from a program it starts later.
struct BootProgram {
    bool known = false;
    std::uint64_t hash = 0;   // of the whole file
    struct Code {
        std::uint32_t address, size;
        std::uint64_t hash;   // of the segment's file contents
    };
    std::vector<Code> code;   // its executable segments in main memory
};
BootProgram g_boot_program;

std::uint64_t fnv64(const std::uint8_t *p, std::size_t n) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

void note_boot_program(std::span<const std::uint8_t> data) {
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; };
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; };
    g_boot_program.known = true;
    g_boot_program.hash = fnv64(data.data(), data.size());
    for (std::uint32_t i = 0; i < u16(44); ++i) {
        const std::uint64_t ph = u32(28) + std::uint64_t{i} * u16(42);
        if (ph + 32 > data.size() || u32(ph) != 1 || !(u32(ph + 24) & 1u)) continue;
        const std::uint32_t offset = u32(ph + 4), vaddr = physical(u32(ph + 8)), filesz = u32(ph + 16);
        if (!filesz || vaddr >= kRamSize || std::uint64_t{vaddr} + filesz > kRamSize || std::uint64_t{offset} + filesz > data.size()) continue;
        g_boot_program.code.push_back({vaddr, filesz, fnv64(data.data() + offset, filesz)});
    }
}

}

bool load_elf(std::span<const std::uint8_t> data, std::uint32_t &entry) {
    if (data.size() < 52 || std::memcmp(data.data(), "\x7f" "ELF", 4) != 0) return false;
    const auto u32 = [&](std::size_t o) { std::uint32_t v; std::memcpy(&v, data.data() + o, 4); return v; };
    const auto u16 = [&](std::size_t o) { std::uint16_t v; std::memcpy(&v, data.data() + o, 2); return v; };
    const bool boot_program = !g_boot_program.known;
    if (boot_program) note_boot_program(data);
    entry = u32(24);
    const std::uint32_t phoff = u32(28);
    // The zero fill of every segment comes first and the file contents after it, so a later segment's zero fill (Tekken 5's
    // overlay area is a 24 MiB segment with no file contents that lies over its own loader code) never wipes the contents of an
    // earlier one. Memory is zero at power-on, so this is what a loader that only copies the file contents gives.
    for (const bool copy : {false, true}) {
        for (std::uint32_t i = 0; i < u16(44); ++i) {
            const std::uint64_t ph = phoff + std::uint64_t{i} * u16(42);
            // The ELF comes from the disc: a program header past the end of the file, or a segment whose sums wrap round 4 GiB,
            // would read past the file or write past the 32 MiB of memory. ELF spec: p_offset + p_filesz lies inside the file and
            // the segment (p_vaddr up to p_memsz, and the p_filesz bytes copied) inside memory.
            if (ph > data.size() || data.size() - ph < 24) {
                std::fprintf(stderr, "[elf] damaged ELF: program header %u lies past the end of the file\n", i);
                return false;
            }
            if (u32(ph) != 1) continue;
            // A segment placed in the scratchpad (0x70000000..0x70003FFF) loads there instead of into main memory
            // (follows upstream 8ebb09b); the same checks apply, against the 16 KiB.
            if (const std::uint32_t at = u32(ph + 8); (at >> 14) == (kScratchpadBase >> 14)) {
                const std::uint32_t offset = u32(ph + 4), filesz = u32(ph + 16), memsz = u32(ph + 20);
                const std::uint32_t start = at & (kScratchpadSize - 1);
                if (std::uint64_t{start} + std::max(memsz, filesz) > kScratchpadSize || std::uint64_t{offset} + filesz > data.size()) {
                    std::fprintf(stderr, "[elf] damaged ELF: segment %u does not fit in the file or in the scratchpad\n", i);
                    return false;
                }
                if (copy) std::memcpy(g_spr + start, data.data() + offset, filesz);
                else if (memsz > filesz) std::memset(g_spr + start + filesz, 0, memsz - filesz);
                continue;
            }
            const std::uint32_t offset = u32(ph + 4), vaddr = physical(u32(ph + 8)), filesz = u32(ph + 16), memsz = u32(ph + 20);
            // A segment with no file contents that starts wholly outside main memory has nothing to load and nothing to clear
            // (Pro Evolution Soccer's boot ELFs end with an empty 0x800 byte entry at 0x03000000 or 0x04000000): it is left out,
            // before any write. One that has contents, or one that starts inside memory and runs past its end, stays refused.
            if (filesz == 0 && vaddr >= kRamSize) {
                if (!copy) std::fprintf(stderr, "[elf] segment %u (empty, %u bytes at 0x%08X) lies outside main memory: ignored\n", i, memsz, vaddr);
                continue;
            }
            if (std::uint64_t{vaddr} + std::max(memsz, filesz) > kRamSize || std::uint64_t{offset} + filesz > data.size()) {
                std::fprintf(stderr, "[elf] damaged ELF: segment %u does not fit in the file or in memory\n", i);
                return false;
            }
            if (copy) {
                std::memcpy(g_ram + vaddr, data.data() + offset, filesz);
                watch_span(vaddr, filesz, "boot:load_exec");
            } else if (memsz > filesz) {
                std::memset(g_ram + vaddr + filesz, 0, memsz - filesz);
            }
        }
    }
    if (boot_program) note_program_words();
    return true;
}

void sync_iop() {
    const cost::Timer whole(cost::kSync);
    const std::uint64_t t = now();
    if (t > g_iop_synced) {
        iop::run(t - g_iop_synced);
        g_iop_synced = t;
    }
    const cost::Timer pump_time(cost::kSifPump);
    sif::pump();
}

// Before the EE reads main memory through an uncached mirror (memory.cpp, load_fast). Bringing the IOP up to date costs a call
// into its interpreter, and a film player reads through the mirrors thousands of times a frame, so nothing is done while the
// IOP is at most kReadLag EE cycles (32 of its own) behind: no two writes of its code can be told apart at that distance.
void sync_iop_for_read() {
    constexpr std::uint64_t kReadLag = 256;
    if (now() > g_iop_synced + kReadLag) sync_iop();
}

void request_iop_sync() {
    if (g_cpu.budget > 64) set_budget(g_cpu, 64);
}

static void setup_ee_speed() {
    const std::string setting = os::env("PS2_EE_SPEED");
    if (setting.empty()) return;
    char *end = nullptr;
    const long v = std::strtol(setting.c_str(), &end, 10);
    if (!end || *end || v < 100 || v > 400) {
        std::fprintf(stderr, "[ee] PS2_EE_SPEED=%s is not a percent from 100 to 400: ignored\n", setting.c_str());
        return;
    }
    g_ee_speed = v;
    std::fprintf(stderr, "[ee] speed %ld %% of the console's clock (PS2_EE_SPEED)\n", v);
}

// The picture pace (ps2/pace.hpp): PS2_PACE (a window run sets it from the game's keys.ini, PS2_PACE_FROM names the
// file) wins over the built-in list of serials. A replay takes it from the recording instead (quick_keys.inc).
static void setup_pace() {
    const std::string serial = pace::serial_of(g_options.program_path);
    if (const std::string setting = os::env("PS2_PACE"); !setting.empty()) {
        if (const pace::Setting set = pace::parse_setting(setting); set.every) {
            const std::string from = os::env("PS2_PACE_FROM");
            kernel::pace_setup(set.every, set.sign, (from.empty() ? "PS2_PACE=" + setting : from + ": pace = " + setting).c_str());
            return;
        }
        std::fprintf(stderr, "[pace] PS2_PACE=%s is not 30, 20, 15, 60 or off (or one of them with 'copy' after it): ignored\n", setting.c_str());
    }
    if (const pace::Listed *l = pace::listed(serial)) {
        kernel::pace_setup(l->every, l->sign, ("built-in list for " + serial + ", " + l->why).c_str());
        return;
    }
    kernel::pace_setup(1, pace::Sign::flip, "");
}

// ---------------------------------------------------------------------------------------------------------------------
// Another program: LoadExecPS2 and ExecPS2 (EE system calls 0x06 and 0x07).
//
// On the console both end the running program: the kernel stops every thread and forgets its semaphores, handlers and alarms, and
// starts the new program's main thread with the arguments. LoadExecPS2 also clears user memory and loads the ELF from the disc (that is
// why ps2sdk's wrapper copies the file name and the arguments into kernel memory first, ee/kernel/src/exit.c, AFL-2.0). The IOP keeps
// running as it is here, as it does when a game reboots it with an IOPRP image (iop/sif.cpp); the new program's start-up reboots it
// and loads its modules again.
//
// The build's units serve the boot program's addresses without looking at memory, so they are switched off while another program runs
// (set_program_units): its code is served by the build's module for it (port.sh translates a program the exploring runs saw started,
// scripts/port.sh, recomp/main.cpp --programs), translated live (ee_live.cpp) or interpreted. Which program runs is part of a save state
// without a new field: the argument list of a program another one started sits at kExecArgv, the boot program's at kBootArgv.

namespace {

constexpr std::uint32_t kBootArgv = 0x00000800u;
constexpr std::uint32_t kExecArgv = 0x00002000u;
constexpr std::uint32_t kUserMemory = 0x00080000u;   // below it: the kernel's own memory, which LoadExecPS2 keeps

// The arguments as boot() lays them out: the pointers, a null, then the strings. Returns argc.
std::uint32_t write_args(std::uint32_t argv, const std::vector<std::string> &args) {
    std::uint32_t payload = argv + 4u * static_cast<std::uint32_t>(args.size() + 1);
    for (std::size_t i = 0; i < args.size(); ++i) {
        store<std::uint32_t>(g_ram + argv + 4 * i, payload);
        std::memcpy(g_ram + payload, args[i].c_str(), args[i].size() + 1);
        payload += static_cast<std::uint32_t>(args[i].size() + 1);
    }
    store<std::uint32_t>(g_ram + argv + 4 * args.size(), 0);
    return static_cast<std::uint32_t>(args.size());
}

std::string upper_text(std::string s) {
    for (char &ch : s) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return s;
}

// The name the build gives a program on the disc (scripts/port.sh, recomp/main.cpp --programs): prog_ and the file name, every
// character that is not a letter or digit made '_' ("cdrom0:\DATA\MAIN.ELF;1" is prog_MAIN_ELF).
std::string program_module_name(const std::string &path) {
    std::string name = path.substr(path.find_last_of(":\\/") + 1);
    name = upper_text(name.substr(0, name.find(';')));
    for (char &ch : name)
        if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
    return "prog_" + name;
}

// A file of the disc (cdrom0:\...), whole. False with why set when it is not there or is no program.
bool read_disc_program(const std::string &path, std::vector<std::uint8_t> &bytes, std::string &why) {
    const auto colon = path.find(':');
    const std::string device = colon == std::string::npos ? std::string() : upper_text(path.substr(0, colon));
    if (device == "ROM0") {
        why = path + " is a program of the console's own ROM (the console's menu or a tool in it), and there is no ROM here";
        return false;
    }
    if (device != "CDROM0" && device != "CDROM") {
        why = path + ": only programs on the disc (cdrom0:) can be started";
        return false;
    }
    if (!disc::is_open()) {
        why = path + ": no disc image is open";
        return false;
    }
    const auto entry = disc::find(path);
    if (!entry || entry->directory || entry->size < 52 || entry->size > (128u << 20)) {
        why = path + ": not found on the disc";
        return false;
    }
    const std::uint32_t sectors = (entry->size + disc::kSector - 1) / disc::kSector;
    bytes.assign(std::size_t{sectors} * disc::kSector, 0);
    if (!disc::read(entry->sector, sectors, bytes.data())) {
        why = path + ": the disc cannot be read there";
        return false;
    }
    bytes.resize(entry->size);
    if (std::memcmp(bytes.data(), "\x7f" "ELF\x01\x01", 6) != 0) {
        why = path + ": not a PS2 program (ELF)";
        return false;
    }
    return true;
}

// A copy of a started program in the game folder's programs\ (made when there is a game folder), so that the next port.sh build
// translates it ahead of time like the code windows the runner saves into overlays\ (ee_live.cpp). Game data: the folder stays local.
void keep_program_copy(const std::string &module, const std::string &path, const std::vector<std::uint8_t> &bytes) {
    if (g_options.game_dir.empty()) return;
    std::error_code error;
    const std::filesystem::path dir = os::path(g_options.game_dir) / "programs";
    std::string file = path.substr(path.find_last_of(":\\/") + 1);
    file = upper_text(file.substr(0, file.find(';')));
    const std::filesystem::path target = dir / os::path(file);
    if (std::filesystem::exists(target, error) || (!std::filesystem::create_directories(dir, error) && !std::filesystem::is_directory(dir, error))) return;
    std::ofstream(target, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    std::fprintf(stderr, "[exec] kept a copy of %s in %s for the next build (%s)\n", path.c_str(), os::utf8(dir).c_str(), module.c_str());
}

// Is the boot program's code what memory holds now, word for word? (ExecPS2 of code already in memory: the boot program itself, or not.)
bool boot_code_in_memory() {
    if (!g_boot_program.known || g_boot_program.code.empty()) return false;
    for (const BootProgram::Code &c : g_boot_program.code)
        if (fnv64(g_ram + c.address, c.size) != c.hash) return false;
    return true;
}

bool inside_boot_code(std::uint32_t pc) {
    pc = physical(pc);
    return std::any_of(g_boot_program.code.begin(), g_boot_program.code.end(), [&](const BootProgram::Code &c) { return pc - c.address < c.size; });
}

// Which program's translation serves from now on: the boot program's (its units), or another's (ee_live is told its ELF, empty when
// only memory knows it, and the build's module name for it).
void switch_program(bool boot_itself, std::span<const std::uint8_t> elf, const std::string &module) {
    set_program_units(boot_itself);
    invalidate_window_instances();
    g_other_program = !boot_itself;
    if (boot_itself) ee::live::boot_program_runs();
    else ee::live::program_changed(elf, module);
}

void start_program(Cpu &c, std::uint32_t entry, std::uint32_t gp, const std::vector<std::string> &args, bool boot_itself) {
    const std::int32_t budget = c.budget;   // the time of this slice goes on (now() counts from it)
    const std::uint64_t pcr_at = c.pcr_at;
    kernel::reset();
    const std::uint32_t argv = boot_itself ? kBootArgv : kExecArgv;
    const std::uint32_t argc = write_args(argv, args);
    kernel::start_main_thread(entry, gp, argc, argv);
    if (&c != &g_cpu) c = g_cpu;
    c.budget = budget;
    c.pcr_at = pcr_at;
    c.pc = entry | kUnwind;   // the old program's code returns to the main loop, which runs the new one from its entry
}

}  // namespace

bool exec_file(Cpu &c, const std::string &path, const std::vector<std::string> &args, std::string &why) {
    std::vector<std::uint8_t> bytes;
    if (!read_disc_program(path, bytes, why)) return false;
    const bool boot_itself = g_boot_program.known && fnv64(bytes.data(), bytes.size()) == g_boot_program.hash;
    const std::string module = boot_itself ? std::string() : program_module_name(path);
    std::fill(g_ram + kUserMemory, g_ram + kRamSize, std::uint8_t{0});
    std::uint32_t entry = 0;
    if (!load_elf(bytes, entry)) {
        why = path + ": a damaged program (ELF)";
        return false;
    }
    std::vector<std::string> list{path};
    list.insert(list.end(), args.begin(), args.end());
    if (boot_itself)
        std::fprintf(stderr, "[exec] LoadExecPS2 started %s again, the boot program itself (entry 0x%08X, %zu arguments)\n", path.c_str(), entry, args.size());
    else
        std::fprintf(stderr, "[exec] started %s as program %s (entry 0x%08X, %zu bytes, %zu arguments): the boot program's translation is off\n", path.c_str(),
                     module.c_str(), entry, bytes.size(), args.size());
    start_program(c, entry, 0, list, boot_itself);
    switch_program(boot_itself, bytes, module);
    if (!boot_itself) keep_program_copy(module, path, bytes);
    return true;
}

void exec_entry(Cpu &c, std::uint32_t entry, std::uint32_t gp, const std::vector<std::string> &args) {
    const bool boot_itself = inside_boot_code(entry) && boot_code_in_memory();
    std::fprintf(stderr, "[exec] ExecPS2 starts the code at 0x%08X (gp 0x%08X, %zu arguments)%s\n", entry, gp, args.size(),
                 boot_itself ? ": the boot program itself" : ": the boot program's translation is off");
    start_program(c, entry, gp, args, boot_itself);
    // The argument list a loader passes usually names the program it loaded; a disc path gives the live translation its segments.
    std::vector<std::uint8_t> bytes;
    std::string why;
    if (!boot_itself && !args.empty() && read_disc_program(args[0], bytes, why)) switch_program(false, bytes, program_module_name(args[0]));
    else switch_program(boot_itself, {}, std::string());
}

namespace {

// After a save state is loaded: the program it was saved in decides which translation serves (the address of its argument list).
void program_after_load() {
    const bool other = kernel::boot_argv() == kExecArgv;
    if (!other && !g_other_program) return;   // the boot program, as before: nothing to do
    if (!other) {
        switch_program(true, {}, std::string());
        std::fprintf(stderr, "[exec] the state was saved in the boot program: its translation is on again\n");
        return;
    }
    std::string path;
    for (std::uint32_t at = ld32(kExecArgv), k = 0; at && k < 256; ++k) {
        const char ch = static_cast<char>(ld8(at + k));
        if (!ch) break;
        path += ch;
    }
    std::vector<std::uint8_t> bytes;
    std::string why;
    const bool known = read_disc_program(path, bytes, why);
    switch_program(false, known ? std::span<const std::uint8_t>(bytes) : std::span<const std::uint8_t>(), known ? program_module_name(path) : std::string());
    std::fprintf(stderr, "[exec] the state was saved in a program the boot program started (%s): the boot program's translation is off\n", path.empty() ? "code in memory" : path.c_str());
}

}  // namespace

void boot(std::uint32_t entry, const std::vector<std::string> &args) {
    init_watch();
    hw::reset();
    kernel::reset();
    if (!g_options.disc_path.empty() && (!g_options.disc_program || !disc::is_open()) && !disc::open(g_options.disc_path))
        std::fprintf(stderr, "[ee] cannot open disc image %s\n", g_options.disc_path.c_str());
    iop::set_trace(g_options.trace_iop_modules, g_options.trace_iop_hle);
    iop::reset();
    std::vector<std::string> guest_args = args;
    std::size_t device = guest_args.empty() ? 0 : guest_args[0].find(':');
#ifdef _WIN32
    if (device == 1) device = std::string::npos;
#endif
    if (!guest_args.empty() && device == std::string::npos) {
        std::string name = guest_args[0].substr(guest_args[0].find_last_of("/\\") + 1);
        for (char &ch : name) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        guest_args[0] = "cdrom0:\\" + name + ";1";
    }
    std::uint32_t argv = 0x00000800u, payload = argv + 4u * static_cast<std::uint32_t>(guest_args.size() + 1);
    for (std::size_t i = 0; i < guest_args.size(); ++i) {
        store<std::uint32_t>(g_ram + argv + 4 * i, payload);
        std::memcpy(g_ram + payload, guest_args[i].c_str(), guest_args[i].size() + 1);
        payload += static_cast<std::uint32_t>(guest_args[i].size() + 1);
    }
    store<std::uint32_t>(g_ram + argv + 4 * guest_args.size(), 0);
    kernel::start_main_thread(entry, 0, static_cast<std::uint32_t>(guest_args.size()), argv);
    setup_pace();
    setup_ee_speed();
    apply_patches(true);
    schedule(hw::kEventVblank, frame_cycles(g_frames), vblank);
}

// ---------------------------------------------------------------------------------------------------------------------
// Where the three threads run (Windows). The laptop has 2 fast cores (4 logical processors, 0 to 3) and 8 small ones; the
// switches below are for trying placements without a new build, and PS2_CORES=1 shows where each thread really ran.
//   PS2_QOS=1          the runner opts out of Windows' power throttling (EcoQoS) for the process and for each of its three threads
//   PS2_IDEAL=a,b,c    ideal logical processor of the emulation, vector-unit and window threads ('-' leaves one alone)
//   PS2_AFFINITY=a,b,c hex masks of the logical processors each of the same three threads may use ('-' leaves one alone)
//   PS2_PRIO=a,b,c     thread priority (-2 to 2) of the same three
//   PS2_CORES=1        every 3 s: on which logical processors each thread was, from samples taken once per frame or work item
#ifdef _WIN32
extern "C" {
void *__stdcall GetCurrentThread(void);
void *__stdcall GetCurrentProcess(void);
unsigned long __stdcall SetThreadIdealProcessor(void *, unsigned long);
unsigned long long __stdcall SetThreadAffinityMask(void *, unsigned long long);
int __stdcall SetThreadPriority(void *, int);
int __stdcall SetThreadInformation(void *, int, void *, unsigned long);
int __stdcall SetProcessInformation(void *, int, void *, unsigned long);
unsigned long __stdcall GetCurrentProcessorNumber(void);
}
#endif

namespace {

enum class Who { Emulation = 0, Vu = 1, Render = 2 };

struct CoreLog {
    std::atomic<std::uint32_t> seen[3][64];
    std::uint64_t last_print = 0;
};
CoreLog g_core_log;

#ifdef _WIN32
std::string tune_item(const char *name, int index) {
    std::string text = os::env(name);
    for (int i = 0; i < index && !text.empty(); ++i) {
        const auto comma = text.find(',');
        text = comma == std::string::npos ? std::string() : text.substr(comma + 1);
    }
    const auto comma = text.find(',');
    return comma == std::string::npos ? text : text.substr(0, comma);
}
#endif

void thread_tune(Who who) {
#ifdef _WIN32
    static const bool cores = !os::env("PS2_CORES").empty();
    (void)cores;
    struct Throttling {
        unsigned long version, control, state;
    };
    if (!os::env("PS2_QOS").empty()) {
        Throttling t{1, 1, 0};  // control EXECUTION_SPEED, state 0: never throttle
        static const bool process = SetProcessInformation(GetCurrentProcess(), 4, &t, sizeof t) != 0;  // ProcessPowerThrottling
        (void)process;
        SetThreadInformation(GetCurrentThread(), 4, &t, sizeof t);  // ThreadPowerThrottling
    }
    const std::string ideal = tune_item("PS2_IDEAL", static_cast<int>(who));
    if (!ideal.empty() && ideal != "-") SetThreadIdealProcessor(GetCurrentThread(), static_cast<unsigned long>(std::atoi(ideal.c_str())));
    const std::string mask = tune_item("PS2_AFFINITY", static_cast<int>(who));
    if (!mask.empty() && mask != "-") SetThreadAffinityMask(GetCurrentThread(), std::strtoull(mask.c_str(), nullptr, 16));
    const std::string prio = tune_item("PS2_PRIO", static_cast<int>(who));
    if (!prio.empty() && prio != "-") SetThreadPriority(GetCurrentThread(), std::atoi(prio.c_str()));
#else
    (void)who;
#endif
}

// Called once per frame (emulation thread), per work item (vector-unit thread) or per loop (window thread); cheap.
void core_sample(Who who) {
#ifdef _WIN32
    static const bool on = !os::env("PS2_CORES").empty();
    if (!on) return;
    const unsigned long cpu = GetCurrentProcessorNumber();
    g_core_log.seen[static_cast<int>(who)][cpu & 63u].fetch_add(1, std::memory_order_relaxed);
    if (who != Who::Emulation) return;
    const std::uint64_t t = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (t - g_core_log.last_print < 3000) return;
    if (g_core_log.last_print) {
        static const char *const kNames[3] = {"emulation", "vector units", "window"};
        for (int w = 0; w < 3; ++w) {
            std::uint32_t total = 0, n[64];
            for (int i = 0; i < 64; ++i) total += n[i] = g_core_log.seen[w][i].exchange(0);
            if (!total) continue;
            std::string line;
            for (int i = 0; i < 64; ++i)
                if (n[i] * 50 >= total) line += " #" + std::to_string(i) + ":" + std::to_string(n[i] * 100 / total) + "%";
            std::fprintf(stderr, "[cores] %-12s%s\n", kNames[w], line.c_str());
        }
    }
    g_core_log.last_print = t;
#else
    (void)who;
#endif
}

}

int run() {
    crash::enter_thread(crash::Thread::Game);
    thread_tune(Who::Emulation);
    Cpu &c = g_cpu;
    const std::uint64_t started_at = now();  // for the share of waiting loops skipped (hw.cpp)
    if (!g_resumed) set_budget(c, kMaxSlice);
    while (!g_halted) {
        core_sample(Who::Emulation);
        if (const int operation = g_state_operation.load(std::memory_order_acquire)) {
            // Request fields stay immutable until completion; never serialize
            // from the browser thread while the emulated CPUs are running.
            const bool loading = operation == 2;
            const bool success = loading ? load_state(g_state_path) : save_state(g_state_path);
            const auto complete = g_state_complete;
            g_state_operation.store(0, std::memory_order_release);
            if (complete) complete(loading, success);
            // A malformed state may have partially replaced machine memory.
            if (loading && !success) halt("Quick load failed. Reload the player to continue safely.");
            if (g_halted) break;
        }
        if (g_state_request) {
            g_state_request = false;
            if (g_file_state_request) {
                g_file_state_request = false;
                save_state(g_options.save_state_path);
            }
            quick::service();
        }
        c.pc &= ~kUnwind;
        run_due_events();
        kernel::service(c);
        if (g_halted) break;
        if (c.pc == kIdle) {
            idle(c);
            continue;
        }
        if (c.budget <= 0) refill(c);
        for (;;) {
            dispatch(c, 0, 0);
            if ((c.pc & kUnwind) || c.budget <= 0 || c.pc == kIdle || c.pc == kHandlerReturn ||
                g_halted || g_state_request || g_state_operation.load(std::memory_order_relaxed) || kernel::must_unwind())
                break;
        }
    }
    quick::finish();  // a quick save or a report that is still being written to the disk
    kernel::dump();
    iop::dump();
    sif::dump();
    if (const char *peek = std::getenv("PS2_PEEK")) {
        std::uint32_t at = 0, len = 0;
        if (std::sscanf(peek, "%x,%x", &at, &len) == 2)
            for (std::uint32_t i = 0; i < len; i += 16) {
                std::fprintf(stderr, "[peek] %08X:", at + i);
                for (std::uint32_t j = 0; j < 16 && i + j < len; j += 4) std::fprintf(stderr, " %08X", ld32(at + i + j));
                std::fprintf(stderr, "\n");
            }
    }
    if (const std::string path = os::env("PS2_DUMP"); !path.empty()) {
        if (std::FILE *f = os::open(path, "wb")) {
            std::fwrite(g_ram, 1, kRamSize, f);
            std::fwrite(iop::ram_ptr(0), 1, iop::kRamSize, f);
            std::fwrite(iop::spu2::ram(), 2, 1u << 20, f);
            std::fclose(f);
        }
    }
    gs::stats();
    kernel::pace_report();
    unmapped_report();
    ipu::stats();
    if (const std::string path = os::env("PS2_DUMP_AUDIO"); !path.empty()) iop::spu2::dump_audio(path.c_str());
    if (std::getenv("PS2_TRACE_SPU2")) iop::spu2::dump_voices();
    dmac::stats();
    gif::stats();
    vif::stats();
    if (const std::uint64_t skipped = hw::spin_skipped_cycles())
        std::fprintf(stderr, "[spin] %llu cycles of waiting loops skipped (%.1f %% of the time since this run started)\n", static_cast<unsigned long long>(skipped),
                     100.0 * static_cast<double>(skipped) / static_cast<double>(std::max<std::uint64_t>(now() - started_at, 1)));
    std::fprintf(stderr, "[ee] stopped after %llu frames, %llu cycles: %s\n",
                 static_cast<unsigned long long>(g_frames), static_cast<unsigned long long>(now()), g_halt_reason.c_str());
    return 0;
}

bool display_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return gs::display(rgba, width, height); }
bool attach_window(const WindowTarget &t) { return gs::attach_window(static_cast<int>(t.kind), t.display, t.window, t.surface, t.selector, t.width, t.height); }
void detach_window() { gs::detach_window(); }
void resize_window(std::uint32_t width, std::uint32_t height) { gs::resize_window(width, height); }
bool present_frame() { return gs::present(); }
void keep_frame_depth() { gs::keep_depth(); }
void read_switches() {
    kernel::g_trace_irq = std::getenv("PS2_TRACE_INTC") != nullptr;  // PS2_TRACE_INTC=1: the interrupt trace
    read_dispatch_switches();                                          // PS2_INTERP_RANGE
    gs::gpu::hw::read_switches();                                      // PS2_GPU_HW_MEMLOG
    iop::sio2::read_switches();                                        // PS2_MULTITAP
}
void init_graphics() { gs::init(); }
void set_window_display(WindowTarget::Kind kind, void *display) { gs::set_window_display(static_cast<int>(kind), display); }
void start_render_thread() { gs::start_thread(); }
void start_vu_thread() { gs::queue::vu().start(32u << 20); }

void drain_vu_thread() {
    if (gs::queue::role() != gs::queue::Role::Emulation || !gs::queue::vu_active() || gs::queue::vu().empty()) return;
    sync_vu_thread();
}

std::atomic<double> g_vu_idle_ms{0.0};

double vu_thread_idle_ms() { return g_vu_idle_ms.load(); }
std::uint64_t vu1_interpreted_calls() { return vu::interpreted_calls(); }

void run_vu_thread() {
    gs::queue::role() = gs::queue::Role::Vu;
    gs::queue::Ring &in = gs::queue::vu();
    crash::enter_thread(crash::Thread::VectorUnit);
    thread_tune(Who::Vu);
    // PS2_VU_SPIN=<microseconds>: look for new work this long before going to sleep (a sleep and a wake-up cost a system call each)
    static const long spin_us = std::atol(os::env("PS2_VU_SPIN").c_str());
    // What this thread hands to the drawing thread goes in batches: the packets of the vector programs and of
    // PATH2/3 are published together when the batch reaches Ring::kBatchBytes or this thread runs out of work, every other message
    // (present, download, state, reset, ...) at once with what came before it. The order of the messages stays as it was.
    gs::queue::Ring &out = gs::queue::render();
    static const int batch = [] { const std::string v = os::env("PS2_HANDOVER_BATCH"); return v.empty() ? 2 : std::atoi(v.c_str()); }();
    // PATH3 textures and VIF1 DIRECT data go on to the drawing thread as a pointer into this thread's own queue instead of a copy;
    // PS2_HANDOVER_LEND=0 copies them as before.
    if (os::env("PS2_HANDOVER_LEND") != "0") in.lend_into(out);
    for (;;) {
        gs::queue::Header h;
        const std::uint8_t *payload = nullptr;
        core_sample(Who::Vu);
        crash::test_poll(crash::Thread::VectorUnit);
        if (batch) out.hold();
        while (in.peek(h, payload)) {
            switch (h.type) {
            case gs::queue::kVif1: vif::transfer_words(1, reinterpret_cast<const std::uint32_t *>(payload), h.arg0); break;
            case gs::queue::kVif1Write: vif::write(1, h.arg0, h.arg1); break;
            case gs::queue::kGif: gif::transfer(static_cast<int>(h.arg0), payload, h.arg1); break;
            case gs::queue::kPath3Idle: gif::vif1_idle(); break;
            case gs::queue::kGifReset:
                gif::drop_held();
                gif::reset_path1_scan();
                gs::queue::render().post(gs::queue::kGifReset, h.arg0, h.arg1, payload, h.bytes);
                break;
            case gs::queue::kVuReset:
                vif::reset_vu_side();
                vu::reset();
                break;
            case gs::queue::kVuFence:
                gif::path1_fence();
                g_vu_fence.fetch_add(1);
                gs::queue::notify(g_vu_fence);
                break;
            default: gs::queue::render().post(static_cast<gs::queue::Type>(h.type), h.arg0, h.arg1, payload, h.bytes); break;
            }
            in.pop(h);
            if (batch == 1 || (h.type != gs::queue::kVif1 && h.type != gs::queue::kVif1Write && h.type != gs::queue::kGif && h.type != gs::queue::kPath3Idle)) {
                out.flush();
                if (batch) out.hold();
            }
        }
        out.flush();
        const auto start = std::chrono::steady_clock::now();
        bool found = false;
        if (spin_us > 0) {
            const auto until = start + std::chrono::microseconds(spin_us);
            while (!(found = in.peek(h, payload)) && std::chrono::steady_clock::now() < until) {
#if defined(__x86_64__) || defined(_M_X64)
                __builtin_ia32_pause();
#endif
            }
        }
        if (!found) in.wait_for_work(50);
        g_vu_idle_ms.store(g_vu_idle_ms.load() + std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
}
void post_present() { gs::post_present(); }
void post_keep_depth() { gs::post_keep_depth(); }
void post_leave_out(bool on) { gs::post_leave_out(on); }
std::uint32_t picture_frame() { return gs::present_frame(); }

Rendered render_pending(bool surface, const std::function<void(const std::uint32_t *, std::uint32_t, std::uint32_t)> &copy,
                        const std::function<void()> &before_present, double budget_ms) {
    static std::vector<std::uint32_t> frame;
    static thread_local bool tuned = false;
    if (!tuned) {
        tuned = true;
        crash::enter_thread(crash::Thread::Gpu);
        thread_tune(Who::Render);
    }
    core_sample(Who::Render);
    crash::test_poll(crash::Thread::Gpu);
    return gs::render_pending([&](const gs::DisplayRegs &regs) {
        quick::on_present(regs);  // the picture for an F9 report is taken here, on the thread that may read the GPU
        if (before_present) before_present();
        if (surface) {
            gs::present(regs);
            if (!copy) return;
        }
        std::uint32_t width = 0, height = 0;
        if (copy && (g_options.sync_pictures ? gs::display(regs, frame, width, height) : gs::copy_frame(regs, frame, width, height))) copy(frame.data(), width, height);
    }, budget_ms);
}

void wait_render_work(int timeout_ms) { gs::queue::render().wait_for_work(timeout_ms); }
void wake_render_thread() { gs::queue::render().wake(); }
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return gs::copy_frame(rgba, width, height); }

bool parse_press(const std::string &spec, Press &press) {
    static const char *const kNames[16] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                           "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
    // "p2:" first picks one of the host's pads; without it the press is for pad 1
    press.pad = 0;
    std::string text = spec;
    if (text.size() > 2 && text[0] == 'p' && text[1] >= '1' && text[1] <= '4' && text[2] == ':') {
        press.pad = static_cast<std::uint8_t>(text[1] - '1');
        text.erase(0, 3);
    }
    const auto colon = text.find(':');
    if (colon == std::string::npos) return false;
    press.frame = std::strtoull(text.c_str(), nullptr, 10);
    std::string rest = text.substr(colon + 1);
    press.frames = 6;
    const auto second = rest.find(':');
    if (second != std::string::npos) {
        press.frames = static_cast<std::uint32_t>(std::strtoul(rest.c_str() + second + 1, nullptr, 10));
        rest = rest.substr(0, second);
    }
    press.buttons = 0;
    press.stick = 0;
    static const char *const kStick[4] = {"lup", "ldown", "lleft", "lright"};
    std::size_t start = 0;
    while (start <= rest.size()) {
        const auto plus = rest.find('+', start);
        const std::string name = rest.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        int bit = -1;
        for (int i = 0; i < 16; ++i)
            if (name == kNames[i]) bit = i;
        int axis = -1;
        for (int i = 0; i < 4; ++i)
            if (name == kStick[i]) axis = i;
        if (bit < 0 && axis < 0) return false;
        if (bit >= 0) press.buttons |= static_cast<std::uint16_t>(1u << bit);
        else press.stick |= static_cast<std::uint8_t>(1u << axis);
        if (plus == std::string::npos) break;
        start = plus + 1;
    }
    return true;
}

bool load_patches(const std::string &path) {
    std::FILE *f = os::open(path, "r");
    if (!f) return false;
    unsigned place = 0, bytes = 0;
    unsigned long address = 0;
    unsigned long long value = 0;
    while (std::fscanf(f, "%u %lx %u %llx", &place, &address, &bytes, &value) == 4)
        g_options.patches.push_back({static_cast<std::uint8_t>(place), static_cast<std::uint8_t>(bytes), static_cast<std::uint32_t>(address), value});
    std::fclose(f);
    return true;
}

bool load_widescreen_patches(const std::string &path) {
    std::FILE *f = os::open(path, "r");
    if (!f) return false;
    unsigned place = 0, bytes = 0;
    unsigned long address = 0;
    unsigned long long value = 0;
    while (std::fscanf(f, "%u %lx %u %llx", &place, &address, &bytes, &value) == 4)
        g_options.wide_patches.push_back({static_cast<std::uint8_t>(place), static_cast<std::uint8_t>(bytes), static_cast<std::uint32_t>(address), value});
    std::fclose(f);
    return true;
}

void set_widescreen(bool on) {
    if (g_options.widescreen_built) return;   // the 16:9 patch is part of the game: only the picture would change
    g_wide_request.store(on ? 1 : 0);
}

bool widescreen_wanted() {
    const int asked = g_wide_request.load();
    return asked >= 0 ? asked != 0 : g_options.widescreen;
}

bool parse_axis(const std::string &spec, AxisPress &press) {
    static const char *const kNames[4] = {"rx", "ry", "lx", "ly"};
    std::size_t at = 0;
    const auto field = [&](std::string &out) {
        const auto colon = spec.find(':', at);
        if (colon == std::string::npos) return false;
        out = spec.substr(at, colon - at);
        at = colon + 1;
        return true;
    };
    std::string frame, axis, value;
    if (!field(frame) || !field(axis)) return false;
    const auto tail = spec.find(':', at);
    value = spec.substr(at, tail == std::string::npos ? std::string::npos : tail - at);
    press.frame = std::strtoull(frame.c_str(), nullptr, 10);
    press.axis = -1;
    for (int i = 0; i < 4; ++i)
        if (axis == kNames[i]) press.axis = i;
    if (press.axis < 0) return false;
    press.value = static_cast<std::uint8_t>(std::strtoul(value.c_str(), nullptr, 0));
    press.frames = 6;
    if (tail != std::string::npos) press.frames = static_cast<std::uint32_t>(std::strtoul(spec.c_str() + tail + 1, nullptr, 10));
    return press.frame || press.frames;
}

double gpu_busy_ms() { return gs::gpu_busy_ms(); }

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(void, ps2_browser_yield, (), {
    if (!Module.yieldPort) {
        const channel = new MessageChannel();
        Module.yieldWaiters = [];
        channel.port1.onmessage = () => Module.yieldWaiters.shift()();
        Module.yieldPort = channel.port2;
    }
    await new Promise((resolve) => { Module.yieldWaiters.push(resolve); Module.yieldPort.postMessage(0); });
});
void browser_yield() { ps2_browser_yield(); }
#else
void browser_yield() {}
#endif

std::uint64_t frames_run() { return g_frames; }
std::uint64_t primitives_drawn() { return gs::primitives_drawn(); }
// The host's pads: two controller ports, or four slots when PS2_MULTITAP=1 (the second pair fills the first port's multitap).
int pad_count() { return iop::sio2::multitap_enabled() ? kPads : 2; }
// The host's pad state waits in g_pad_in until the next frame (latch_pads); only the values that change mark a port as changed.
void set_pad_buttons(std::uint16_t pressed, int pad) {
    if (pad < 0 || pad >= kPads) return;
    std::lock_guard<std::mutex> hold(g_pad_lock);
    pad_init();
    if (g_pad_in[pad].buttons != pressed) g_pad_dirty |= 1u << pad;
    g_pad_in[pad].buttons = pressed;
}
void set_pad_axis(int axis, std::uint8_t value, int pad) {
    if (pad < 0 || pad >= kPads || axis < 0 || axis > 3) return;
    std::lock_guard<std::mutex> hold(g_pad_lock);
    pad_init();
    if (g_pad_in[pad].axes[axis] != value) g_pad_dirty |= 1u << pad;
    g_pad_in[pad].axes[axis] = value;
}
void set_pad_pressure(int button, std::uint8_t value, int pad) {
    if (pad < 0 || pad >= kPads || (button != 8 && button != 9)) return;
    std::lock_guard<std::mutex> hold(g_pad_lock);
    pad_init();
    std::uint8_t &slot = button == 8 ? g_pad_in[pad].l2 : g_pad_in[pad].r2;
    if (slot != value) g_pad_dirty |= 1u << pad;
    slot = value;
}
void set_pad_connected(int pad, bool connected) {
    if (pad < 0 || pad >= kPads) return;
    std::lock_guard<std::mutex> hold(g_pad_lock);
    pad_init();
    if (g_pad_in[pad].connected != connected) g_pad_dirty |= 1u << pad;
    g_pad_in[pad].connected = connected;
}
// For tests without a running emulation (host/pad_test.cpp): take over the host's pad state now, as the next frame boundary would.
void latch_pads_now() { latch_pads(); }
std::uint16_t pad_rumble(int pad) { return iop::sio2::rumble(pad); }
void set_audio_sink(std::function<void(const std::int16_t *, std::size_t)> sink) { iop::spu2::set_sink(std::move(sink)); }


// ---------------------------------------------------------------------------------------------------------------- crash information

#ifdef _WIN32
extern "C" {
void *__stdcall GetModuleHandleW(const wchar_t *);
void *__stdcall GetProcAddress(void *, const char *);
void *__stdcall GetCurrentThread();
int __cdecl _close(int);
}
#endif
namespace crash {

namespace {

// the name for the crash report and the shorter one the system shows (Linux keeps 15 characters)
struct ThreadInfo {
    const char *report;
    const char *system;
    const char *test;  // the name PS2_CRASH_TEST uses
};
constexpr ThreadInfo kThreads[] = {
    {"main (window)", "ps2 main", "main"},
    {"emulation (EE)", "ps2 emulation", "game"},
    {"vector unit (VU1)", "ps2 vu1", "vu"},
    {"window and drawing (GPU)", "ps2 gpu", "gpu"},
    {"sound", "ps2 sound", "sound"},
    {"live compiler (EE code)", "ps2 live-ee", "live-ee"},
    {"live compiler (VU programs)", "ps2 live-vu", "live-vu"},
    {"log copy", "ps2 log", "tee"},
    {"watchdog", "ps2 watchdog", "watchdog"},
    {"drawing helper (tiles)", "ps2 tiles", "tiles"},
};
static_assert(sizeof kThreads / sizeof kThreads[0] == static_cast<std::size_t>(Thread::Count));

thread_local const char *t_name = nullptr;
void (*g_hook)() = nullptr;

enum class Kind { access, read, stack, divide, illegal, abort, thrown, param, live };
std::uint64_t g_test_frame = 0;
Kind g_test_kind = Kind::access;
std::string g_test_here;  // main, emu or tee: PS2_CRASH_TEST's thread when it is one of the fixed places

constexpr int kMaxLive = 1024;
LiveLibrary g_live[kMaxLive];
std::atomic<int> g_live_count{0};
std::mutex g_live_mutex;  // only between two loaders; the report reads without it

[[gnu::noinline]] int recurse(int depth) {
    // A frame this big is probed from the top down, so the overflow is found while most of a page is still left (under Wine the
    // handler has no room at all when the last bytes are used up one small frame after the other).
    volatile char pad[1000000];  // not a power of two: the last level then ends well above the limit
    pad[0] = static_cast<char>(depth);
    return recurse(depth + 1) + pad[0];
}

[[noreturn]] void fail(Kind kind) {
    switch (kind) {
    case Kind::access: *reinterpret_cast<volatile int *>(static_cast<std::uintptr_t>(g_test_frame & 0)) = 1; break;
    case Kind::read: {
        volatile int value = *reinterpret_cast<volatile int *>(static_cast<std::uintptr_t>(g_test_frame & 0));
        (void)value;
        break;
    }
    case Kind::stack: std::exit(recurse(0)); break;
    case Kind::divide: {
        volatile int zero = 0, some = 7;  // both unknown: 1 / x alone is turned into a comparison by the compiler, without a division
        std::exit(some / zero);
        break;
    }
    case Kind::illegal: __builtin_trap();
    case Kind::abort: std::abort();
    case Kind::thrown: throw std::runtime_error("PS2_CRASH_TEST");
    case Kind::live: {
        // a fault inside live-compiled code: the newest live library's init function (ps2_ee_live_init / ps2_vu_live_init) is called
        // with null pointers, which it writes through (test_fire waits until a library is loaded)
        int count = 0;
        const LiveLibrary *libraries = live_libraries(count);
        if (count > 0) {
            using InitFn = const void *(*)(const void *, std::uint32_t *);
            std::fprintf(stderr, "%p\n", reinterpret_cast<InitFn>(const_cast<void *>(libraries[count - 1].inside))(nullptr, nullptr));
        }
        break;
    }
    case Kind::param:
#ifdef _WIN32
        _close(12345);  // the C runtime calls its invalid-parameter handler for a file number that is not open
#endif
        break;
    }
    std::abort();  // a kind that did not end the program here (param outside Windows)
}

}  // namespace

int g_test_thread = -1;
std::atomic<std::uint64_t> g_last_syscall{0};

void set_thread_hook(void (*hook)()) { g_hook = hook; }

const char *thread_name() { return t_name; }

void enter_thread(Thread thread) {
    const ThreadInfo &info = kThreads[static_cast<std::size_t>(thread)];
    t_name = info.report;
#ifdef _WIN32
    // SetThreadDescription (Windows 10 1607 on) names the thread for debuggers and profilers; looked up so older systems still start
    using SetDescription = long(__stdcall *)(void *, const wchar_t *);
    if (void *kernel = GetModuleHandleW(L"kernel32.dll"))
        if (const auto set = reinterpret_cast<SetDescription>(GetProcAddress(kernel, "SetThreadDescription"))) {
            wchar_t wide[32];
            std::size_t i = 0;
            for (; info.system[i] && i < 31; ++i) wide[i] = static_cast<unsigned char>(info.system[i]);
            wide[i] = 0;
            set(GetCurrentThread(), wide);
        }
#elif !defined(__EMSCRIPTEN__) && defined(__linux__)
    pthread_setname_np(pthread_self(), info.system);
#elif defined(__APPLE__)
    pthread_setname_np(info.system);  // macOS names only the calling thread
#endif
    if (g_hook) g_hook();
}

Where where() {
    const std::uint64_t call = g_last_syscall.load(std::memory_order_relaxed);
    return Where{g_frames, g_cpu.pc, g_cpu.r[31].w[0], g_cpu.r[29].w[0], kernel::current_thread(), static_cast<std::uint32_t>(call >> 32),
                 static_cast<std::uint32_t>(call), call != 0};
}

void note_live_library(Thread kind, const void *inside) {
    std::lock_guard lock(g_live_mutex);
    const int n = g_live_count.load(std::memory_order_relaxed);
    if (n >= kMaxLive) return;
    std::uint64_t base = 0;
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
    Dl_info info{};
    if (dladdr(inside, &info) && info.dli_fbase) base = reinterpret_cast<std::uint64_t>(info.dli_fbase);
#endif
    g_live[n] = LiveLibrary{base, inside, kind};
    g_live_count.store(n + 1, std::memory_order_release);
}

const LiveLibrary *live_libraries(int &count) {
    count = g_live_count.load(std::memory_order_acquire);
    return g_live;
}

void test_parse(const char *spec) {
    if (!spec || !*spec) return;
    const char *colon = std::strchr(spec, ':');
    const std::string key = colon ? std::string(spec, colon) : std::string(spec);
    const char *second = colon ? std::strchr(colon + 1, ':') : nullptr;
    const std::string what = colon ? (second ? std::string(colon + 1, second) : std::string(colon + 1)) : std::string();
    g_test_frame = second ? std::strtoull(second + 1, nullptr, 10) : 0;
    static const std::pair<const char *, Kind> kinds[] = {{"access", Kind::access}, {"write", Kind::access}, {"read", Kind::read},
                                                          {"stack", Kind::stack},   {"divide", Kind::divide}, {"illegal", Kind::illegal},
                                                          {"abort", Kind::abort},   {"throw", Kind::thrown},  {"param", Kind::param},
                                                          {"live", Kind::live}};
    bool known_kind = what.empty();
    for (const auto &[name, kind] : kinds)
        if (what == name) {
            g_test_kind = kind;
            known_kind = true;
        }
    int which = -1;
    if (key == "main" || key == "emu" || key == "tee") g_test_here = key;
    else if (key == "window") which = static_cast<int>(Thread::Gpu);
    else
        for (std::size_t i = 0; i < sizeof kThreads / sizeof kThreads[0]; ++i)
            if (key == kThreads[i].test) which = static_cast<int>(i);
    if ((which < 0 && g_test_here.empty()) || !known_kind) {
        g_test_here.clear();
        std::fprintf(stderr, "[crash-test] PS2_CRASH_TEST=%s not understood: <thread>:<kind>[:<frame>], thread main, emu, game, vu, gpu, sound, live-ee, "
                             "live-vu, tee; kind access, read, stack, divide, illegal, abort, throw, param, live\n", spec);
        return;
    }
    g_test_thread = which;
    if (which >= 0)
        std::fprintf(stderr, "[crash-test] the %s thread will fail on purpose at frame %llu or later (PS2_CRASH_TEST=%s)\n", kThreads[which].report,
                     static_cast<unsigned long long>(g_test_frame), spec);
}

void test_fire(Thread thread) {
    if (g_frames < g_test_frame) return;
    if (g_test_kind == Kind::live && g_live_count.load(std::memory_order_acquire) == 0) return;  // no live library yet
    g_test_thread = -1;  // once
    std::fprintf(stderr, "[crash-test] the %s thread fails on purpose now, frame %llu\n", kThreads[static_cast<std::size_t>(thread)].report,
                 static_cast<unsigned long long>(g_frames));
    std::fflush(stderr);
    fail(g_test_kind);
}

void test_here(const char *where) {
    if (g_test_here.empty() || g_test_here != where) return;
    g_test_here.clear();
    std::fprintf(stderr, "[crash-test] fails on purpose now at %s\n", where);
    std::fflush(stderr);
    fail(g_test_kind);
}

}


}

#include "gs.hpp"

#include "backend.hpp"
#include "gif.hpp"
#include "queue.hpp"
#include "raster.hpp"
#include "tex_pack.hpp"
#include "../hw.hpp"
#include "../kernel.hpp"
#ifdef PS2_GPU
#include "gpu/gpu.hpp"
#endif

#include "ps2/video.hpp"
#include "ps2/hitch.hpp"
#include "ps2/memory.hpp"
#include "ps2/os.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <functional>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <unordered_map>
#include <sstream>
#include <filesystem>
#include <vector>

namespace ps2::vu { extern std::uint32_t g_trace_vu1_pc; void trace_dump(const char *path); }

namespace ps2::gs {

namespace trace {  // defined further down (PS2_TRACE_DRAWS)
extern std::uint64_t g_frame, g_number;
extern int g_path;
bool traced(std::uint64_t frame);
void offset_set(int ctx, std::uint64_t value);
bool any();  // PS2_TRACE_DRAWS is set: kick() looks at this flag instead of calling into the trace code for every shape
}

State g_state;
std::uint32_t g_setup_generation = 0;
static std::uint32_t g_ui_generation = 0;  // A repeated register write can still begin a new widescreen UI run.

void serve_state(const void *payload);

namespace {

alignas(64) std::uint8_t g_memory[kMemorySize];

std::uint64_t g_pmode, g_smode1, g_smode2, g_srfsh, g_synch1, g_synch2, g_syncv;
std::uint64_t g_dispfb[2], g_display[2], g_extbuf, g_extdata, g_extwrite, g_bgcolor;
std::uint64_t g_csr = 0x551B4000ull, g_imr = 0x7F00ull, g_busdir, g_siglblid;
std::uint32_t g_finish_pending = 0;  // FINISH events that arrived while CSR.FINISH was still set; raised as the game clears the bit
bool g_path1_drawing = false;  // one thread: write() is drawing a PATH1 packet (path1_drawing)
std::uint32_t g_finish_queued = 0;   // FINISH writes that came while an earlier one was still on its way; each gets its own event (not in a state)
std::uint64_t g_primitives = 0;
constexpr std::uint64_t kFinishDelay = 1000; // EE cycles from the FINISH write to CSR.FINISH

#ifdef PS2_GPU
bool gpu_on() { return gpu::mode() != gpu::Mode::off; }
bool cpu_raster() { return gpu::mode() != gpu::Mode::primary; }
#else
constexpr bool gpu_on() { return false; }
constexpr bool cpu_raster() { return true; }
#endif

bool trace_display() {
    static const bool enabled = std::getenv("PS2_TRACE_DISPLAY") != nullptr;
    return enabled;
}
// The lines of the picture the video mode displays: DH+1 lines at most, no more than the mode has (PAL 288 a field, NTSC 240; twice
// that interlaced), and fewer when the game moves the display rectangle down. DY counts lines from the top of the frame and the mode's
// first line is `top` (36 PAL, 25 NTSC; doubled interlaced): a rectangle that starts `below` lines under it loses that many lines at
// the bottom of the TV picture. Follows upstream a75fcdd and fe11596 (snuri00/ps2-web-recomp).
// Only the TV modes have those limits: NTSC (2) and PAL (3) of SetGsCrt, and 0 when it was never called. Progressive scan (480p 0x50),
// 1080i, 720p and VGA (the mode values of ps2sdk's graph library) show DH+1 lines whatever DY says, so a game moved to 480p by a
// no-interlacing patch is not cut to half of its height (upstream has this fault).
std::uint32_t shown_lines(std::uint32_t dh, std::uint32_t dy, std::uint64_t smode2) {
    const std::uint32_t mode = hw::crt_mode();
    if (mode != 0u && mode != 2u && mode != 3u) return dh;
    const std::uint32_t scale = (smode2 & 1u) ? 2u : 1u;
    const std::uint32_t lines = (ps2::g_options.pal ? 288u : 240u) * scale;
    const std::uint32_t top = (ps2::g_options.pal ? 36u : 25u) * scale, span = (ps2::g_options.pal ? 256u : 224u) * scale;
    const std::uint32_t below = dy > top ? std::min(dy - top, span) : 0u;
    return std::min({dh, lines, below ? span - below : lines});
}
// Height of the displayed picture in lines. The display rectangle's height DH+1 counts lines of the video frame, and a TV picture
// cannot have more than 576 of them (PAL; NTSC has 480). A game in interlaced field mode (SMODE2 INT=1, FFMD=0) that still asks for
// more (Silent Hill 2 sets 896 for a 448 line picture) counts the lines of both fields: the picture is half of it.
// `crop` is false for circuit 1 of the merged display: its rectangle sits where it sits to land in the picture, so its DY says nothing
// about lines lost at the bottom (Devil May Cry's message strip).
std::uint32_t display_height(std::uint64_t disp, std::uint64_t smode2, bool crop = true) {
    const std::uint32_t magv = (static_cast<std::uint32_t>(disp >> 27) & 3u) + 1;
    std::uint32_t dh = (static_cast<std::uint32_t>(disp >> 44) & 0x7FFu) + 1;
    if ((smode2 & 3u) == 1u && dh / magv > 576) dh /= 2;
    return shown_lines(dh, crop ? static_cast<std::uint32_t>(disp >> 12) & 0x7FFu : 0u, smode2) / magv;
}
// The two read circuits of the display (PMODE bits EN1 and EN2). With both on, the picture is circuit 2's, and circuit 1 shows over its own
// rectangle of it, blended by PMODE's fixed alpha ALP (MMOD set, bits 8-15). Devil May Cry shows its typed message windows this way: a
// 512x32 strip with the text sits at the end of video memory, circuit 1 puts it at the bottom of the picture, ALP is 0xFF (all of circuit 1),
// and nothing else of the picture shows the text. Positions come from DISPLAY1/DISPLAY2 (DX, DY: where the rectangle starts, in video
// clocks and lines, so the offset between the two is the offset in the picture).
// Only that case is merged: ALP 0xFF, SLBG clear (circuit 2 is the base, not the background colour), the same magnification. Other
// blends stay as they were, circuit 2 alone. In particular God of War and Resident Evil 4 turn both circuits on with ALP 0x80 and
// the same picture one line apart: the hardware's anti-flicker filter, a blur that emulators usually leave out as well.
// Source: the PMODE and DISPLAYx register descriptions of the GS user's manual, and what Devil May Cry shows.
DisplayOverlay display_overlay(std::uint64_t pmode, std::uint64_t smode2, std::uint64_t fb1, std::uint64_t disp1, std::uint64_t disp2) {
    DisplayOverlay o;
    if ((pmode & 3u) != 3u || !(pmode & 0x20u) || (pmode & 0x80u) || ((pmode >> 8) & 0xFFu) != 0xFFu) return o;
    const std::uint32_t magh1 = (static_cast<std::uint32_t>(disp1 >> 23) & 0xFu) + 1, magh2 = (static_cast<std::uint32_t>(disp2 >> 23) & 0xFu) + 1;
    const std::uint32_t magv1 = (static_cast<std::uint32_t>(disp1 >> 27) & 3u) + 1, magv2 = (static_cast<std::uint32_t>(disp2 >> 27) & 3u) + 1;
    if (magh1 != magh2 || magv1 != magv2) return o;
    o.width = ((static_cast<std::uint32_t>(disp1 >> 32) & 0xFFFu) + 1) / magh1;
    o.height = display_height(disp1, smode2, false);
    if (!o.width || !o.height || o.width > 2048 || o.height > 2048) return o;
    o.x = (static_cast<std::int32_t>(disp1 & 0xFFFu) - static_cast<std::int32_t>(disp2 & 0xFFFu)) / static_cast<std::int32_t>(magh2);
    o.y = (static_cast<std::int32_t>((disp1 >> 12) & 0x7FFu) - static_cast<std::int32_t>((disp2 >> 12) & 0x7FFu)) / static_cast<std::int32_t>(magv2);
    o.fbp = (static_cast<std::uint32_t>(fb1) & 0x1FFu) * 32;
    o.fbw = static_cast<std::uint32_t>(fb1 >> 9) & 0x3Fu;
    o.psm = static_cast<std::uint32_t>(fb1 >> 15) & 0x1Fu;
    o.dbx = static_cast<std::uint32_t>(fb1 >> 32) & 0x7FFu;
    o.dby = static_cast<std::uint32_t>(fb1 >> 43) & 0x7FFu;
    o.active = true;
    return o;
}
std::uint64_t g_writes[128];
std::vector<std::uint32_t> g_gpu_frame;
bool g_odd_field = false;
// For another renderer only: when the vertical blank began, and whether the game's last read of CSR came so soon after it that the
// console's FIELD bit would still have shown the old field (see priv_regs).
std::uint64_t g_vblank_at = 0;
bool g_field_read_early = false;

struct Transfer {
    bool active = false;
    std::uint32_t x = 0, y = 0;
    // For a renderer other than the one that saved (Extras). Both stood here unused (zero) before: `mark` is kMarked plus the kMark bits,
    // `cbp` the colour table's CBP0 and CBP1 plus 1, 0 for none.
    std::uint32_t cbp = 0, mark = 0;
} g_transfer;

constexpr std::uint32_t kMarked = 0x67730000u, kMarkClut = 1, kMarkEarly = 2;
std::uint32_t g_clut_cbp[2] = {~0u, ~0u};  // CBP0 and CBP1 (TEX0's CLD 2 to 5)

std::uint32_t g_off32[32][64], g_offz32[32][64];
std::uint32_t g_off16[64][64], g_off16s[64][64], g_offz16[64][64], g_offz16s[64][64];
std::uint32_t g_off8[64][128], g_off4[128][128];

const int kBlock32[4][8] = {{0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23}, {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
const int kBlockZ32[4][8] = {{24, 25, 28, 29, 8, 9, 12, 13}, {26, 27, 30, 31, 10, 11, 14, 15}, {16, 17, 20, 21, 0, 1, 4, 5}, {18, 19, 22, 23, 2, 3, 6, 7}};
const int kColumn32[2][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}};
const int kBlock16[8][4] = {{0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15}, {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
const int kBlock16S[8][4] = {{0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27}, {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
const int kBlockZ16[8][4] = {{24, 26, 16, 18}, {25, 27, 17, 19}, {28, 30, 20, 22}, {29, 31, 21, 23}, {8, 10, 0, 2}, {9, 11, 1, 3}, {12, 14, 4, 6}, {13, 15, 5, 7}};
const int kBlockZ16S[8][4] = {{24, 26, 8, 10}, {25, 27, 9, 11}, {16, 18, 0, 2}, {17, 19, 1, 3}, {28, 30, 12, 14}, {29, 31, 13, 15}, {20, 22, 4, 6}, {21, 23, 5, 7}};
const int kColumn16[2][16] = {{0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27}, {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31}};
const int kColumnWord[2][2][8] = {{{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}}, {{8, 9, 12, 13, 0, 1, 4, 5}, {10, 11, 14, 15, 2, 3, 6, 7}}};

void build_tables() {
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x) {
            const int column = (y & 7) / 2, cy = y & 1, cx = x & 7;
            g_off32[y][x] = static_cast<std::uint32_t>(kBlock32[y / 8][x / 8] * 256 + column * 64 + kColumn32[cy][cx] * 4);
            g_offz32[y][x] = static_cast<std::uint32_t>(kBlockZ32[y / 8][x / 8] * 256 + column * 64 + kColumn32[cy][cx] * 4);
        }
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
            const int column = (y & 7) / 2, cy = y & 1, cx = x & 15;
            const int inner = column * 64 + kColumn16[cy][cx] * 2;
            g_off16[y][x] = static_cast<std::uint32_t>(kBlock16[y / 8][x / 16] * 256 + inner);
            g_off16s[y][x] = static_cast<std::uint32_t>(kBlock16S[y / 8][x / 16] * 256 + inner);
            g_offz16[y][x] = static_cast<std::uint32_t>(kBlockZ16[y / 8][x / 16] * 256 + inner);
            g_offz16s[y][x] = static_cast<std::uint32_t>(kBlockZ16S[y / 8][x / 16] * 256 + inner);
        }
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 128; ++x) {
            const int block = kBlock32[(y / 16) & 3][(x / 16) & 7];
            int wx = x % 16, wy = y % 16;
            const int column = wy / 4;
            wy %= 4;
            std::uint32_t table = static_cast<std::uint32_t>((wy & 2) >> 1);
            const std::uint32_t byte = static_cast<std::uint32_t>(((wx & 8) >> 2) + ((wy & 2) >> 1));
            table ^= static_cast<std::uint32_t>((y / 4) & 1);
            g_off8[y][x] = static_cast<std::uint32_t>(block * 256 + column * 64 + kColumnWord[table][wy & 1][wx & 7] * 4) + byte;
        }
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x) {
            const int block = kBlock16[(y / 16) & 7][(x / 32) & 3];
            int wx = x % 32, wy = y % 16;
            const int column = wy / 4;
            wy %= 4;
            const std::uint32_t shift = static_cast<std::uint32_t>((wx & 0x18) + ((wy & 2) << 1));
            const std::uint32_t nibble = shift / 4;
            std::uint32_t table = static_cast<std::uint32_t>((wy & 2) >> 1);
            table ^= static_cast<std::uint32_t>(column & 1);
            g_off4[y][x] = static_cast<std::uint32_t>((column * 64 + block * 256 + kColumnWord[table][wy & 1][wx & 7] * 4) * 2) + nibble;
        }
}

std::uint32_t wrap(std::uint32_t a) { return a & (kMemorySize - 1); }

template <typename T>
T get(std::uint32_t a) {
    T v;
    std::memcpy(&v, g_memory + wrap(a), sizeof v);
    return v;
}

template <typename T>
void put(std::uint32_t a, T v) { std::memcpy(g_memory + wrap(a), &v, sizeof v); }

std::uint32_t page_address(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t pw, std::uint32_t ph) {
    const std::uint32_t per_row = std::max<std::uint32_t>(1, bw * 64 / pw);
    return bp * 256 + ((x / pw) + (y / ph) * per_row) * 8192;
}

void raise(std::uint32_t bit) {
    g_csr |= bit;
    if (!(g_imr & (bit << 8))) hw::intc_raise(0);
}

std::uint32_t bits_per_pixel(std::uint32_t psm) {
    switch (psm) {
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    case PSMT8: return 8;
    case PSMT4: return 4;
    case PSMT8H: return 8;
    case PSMT4HL: case PSMT4HH: return 4;
    default: return 32;
    }
}

struct DownloadKey {
    std::uint64_t buf, pos, reg;
    std::uint32_t offset, qwords;
    bool operator==(const DownloadKey &) const = default;
};

struct CachedDownload {
    DownloadKey key;
    std::vector<std::uint8_t> data;
    std::uint64_t used;
    std::uint64_t frame = 0;  // the frame the game last asked for this rectangle (frames_run)
    std::uint32_t vram_lo = 0, vram_hi = 0;  // source VRAM byte range [lo, hi) for invalidation on host->local/local->local writes
};

// Conservative byte range [lo, hi) in GS VRAM touched by a transfer rectangle (source when src=true, destination when src=false).
std::pair<std::uint32_t, std::uint32_t> transfer_vram_range(std::uint64_t buf, std::uint64_t pos, std::uint64_t reg, bool src) {
    const std::uint32_t shift = src ? 0u : 32u;
    const std::uint32_t bp = static_cast<std::uint32_t>(buf >> shift) & 0x3FFFu;
    const std::uint32_t bw = static_cast<std::uint32_t>(buf >> (shift + 16u)) & 0x3Fu;
    const std::uint32_t psm = static_cast<std::uint32_t>(buf >> (shift + 24u)) & 0x3Fu;
    const std::uint32_t x = static_cast<std::uint32_t>(pos >> shift) & 0x7FFu;
    const std::uint32_t y = static_cast<std::uint32_t>(pos >> (shift + 16u)) & 0x7FFu;
    const std::uint32_t w = static_cast<std::uint32_t>(reg) & 0xFFFu;
    const std::uint32_t h = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!w || !h) return {0, kMemorySize};
    const bool half = bits_per_pixel(psm) == 16;
    const std::uint32_t pw = psm == PSMT8 || psm == PSMT4 ? 128 : 64;
    const std::uint32_t ph = psm == PSMT4 ? 128 : psm == PSMT8 || half ? 64 : 32;
    const std::uint32_t lo = page_address(bp, bw, x, y, pw, ph);
    const std::uint32_t hi = page_address(bp, bw, x + w - 1, y + h - 1, pw, ph) + 8192;
    if (lo >= hi || hi > kMemorySize) return {0, kMemorySize};
    return {lo, hi};
}

// A cached download stands in for a fresh one only while the game reads the same rectangle every frame or so (the case the cache is
// for: the answer is then one frame old). A read of a rectangle last asked for longer ago than this waits for the real contents:
// Urban Reign reads its pause background once per pause, and the cache gave it the picture of the pause before.
constexpr std::uint64_t kCacheFrames = 2;

std::mutex g_cache_mutex;
std::vector<CachedDownload> g_download_cache;
std::atomic<std::uint32_t> g_download_cache_count{0};
std::uint64_t g_cache_clock = 0;
DownloadKey g_shadow{};
// The GS-to-memory download the last TRXDIR seen by the emulation thread started, latched at that write as the GS does (the game may
// set up its next transfer's registers before it is done reading). None while that TRXDIR started no download: a rectangle set up
// where the GIF scan does not see it (REGLIST, PATH1 on the vector thread) then keeps the FIFO reading as full (download_left).
struct ShadowDownload {
    bool active = false;
    std::uint32_t w = 0, h = 0, psm = 0;
    std::uint64_t qwords = 0;  // the rectangle's size, a last part-filled quadword counted
    std::uint32_t reads = 0;   // read_image calls since (PS2_TRACE_DOWNLOADS)
};
ShadowDownload g_shadow_download{};

// `refresh`: the drawing thread's fresh copy after a cache hit (kDownloadAsync). It updates the data of an entry that is still there and keeps
// the frame the game asked in: stamped with the drawing thread's later frame, a read in the next frame would look like a same-frame re-read
// and wait; an entry an upload or copy removed meanwhile stays removed (the copy was read before that write).
void remember(const DownloadKey &key, const std::uint8_t *data, std::size_t bytes, bool refresh = false) {
    std::lock_guard lock(g_cache_mutex);
    auto it = std::find_if(g_download_cache.begin(), g_download_cache.end(), [&](const CachedDownload &c) { return c.key == key; });
    if (refresh) {
        if (it == g_download_cache.end()) return;
        it->data.assign(data, data + bytes);
        return;
    }
    if (it == g_download_cache.end()) {
        if (g_download_cache.size() >= 16)
            g_download_cache.erase(std::min_element(g_download_cache.begin(), g_download_cache.end(),
                                                    [](const CachedDownload &a, const CachedDownload &b) { return a.used < b.used; }));
        it = g_download_cache.insert(g_download_cache.end(), CachedDownload{key, {}, 0});
    }
    const auto [lo, hi] = transfer_vram_range(key.buf, key.pos, key.reg, true);
    it->data.assign(data, data + bytes);
    it->used = ++g_cache_clock;
    it->frame = frames_run();
    it->vram_lo = lo;
    it->vram_hi = hi;
    g_download_cache_count.store(static_cast<std::uint32_t>(g_download_cache.size()), std::memory_order_relaxed);
}

void forget(const DownloadKey &key) {
    std::lock_guard lock(g_cache_mutex);
    std::erase_if(g_download_cache, [&](const CachedDownload &c) { return c.key == key; });
    g_download_cache_count.store(static_cast<std::uint32_t>(g_download_cache.size()), std::memory_order_relaxed);
}

// Evict any cached GS->host download whose source VRAM range is overwritten by a host->local or local->local transfer.
// Games like Ratchet: Deadlocked use the GS as a hardware texture swizzler by repeatedly uploading textures into the
// same scratch VRAM slot and downloading them back; without invalidation, the cache returns the previous texture's pixels.
void invalidate_download_cache(std::uint32_t lo, std::uint32_t hi) {
    if (!g_download_cache_count.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g_cache_mutex);
    std::erase_if(g_download_cache, [&](const CachedDownload &c) { return c.vram_lo < hi && lo < c.vram_hi; });
    g_download_cache_count.store(static_cast<std::uint32_t>(g_download_cache.size()), std::memory_order_relaxed);
}

#ifdef PS2_GPU
std::vector<std::pair<std::uint32_t, std::uint32_t>> g_seen_ranges;
std::uint32_t g_transfer_serial = 0, g_stale_first = 0, g_stale_bytes = 0;
bool g_transfer_stale = false;

void download_source(const State &s) {
    const std::uint32_t sbp = static_cast<std::uint32_t>(s.bitbltbuf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(s.bitbltbuf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(s.bitbltbuf >> 24) & 0x3Fu;
    const std::uint32_t x = static_cast<std::uint32_t>(s.trxpos) & 0x7FFu, y = static_cast<std::uint32_t>(s.trxpos >> 16) & 0x7FFu;
    const std::uint32_t w = static_cast<std::uint32_t>(s.trxreg) & 0xFFFu, h = static_cast<std::uint32_t>(s.trxreg >> 32) & 0xFFFu;
    const bool half = bits_per_pixel(spsm) == 16;
    const std::uint32_t pw = spsm == PSMT8 || spsm == PSMT4 ? 128 : 64, ph = spsm == PSMT4 ? 128 : spsm == PSMT8 || half ? 64 : 32;
    const std::uint32_t first = page_address(sbp, sbw, x, y, pw, ph);
    const std::uint32_t end = page_address(sbp, sbw, x + w - 1, y + h - 1, pw, ph) + 8192;
    ++g_transfer_serial;
    g_transfer_stale = false;
    if (!w || !h || x + w > 2048 || y + h > 2048 || end > kMemorySize) {
        gpu::download(g_memory);
        return;
    }
    const std::pair<std::uint32_t, std::uint32_t> range{first, end - first};
    const bool seen = std::find(g_seen_ranges.begin(), g_seen_ranges.end(), range) != g_seen_ranges.end();
    // A download started ahead lands before the game's next read of the cache (read_image); when none can be started (every slot waits) the
    // rectangle is read now: ignoring that left the emulation's copy of it as it was, and the cached answer with it (issue #135, the bottom
    // half of Code: Veronica X's blurred picture stayed at the effect's first frame).
    if (queue::active() && seen && gpu::download_async(g_memory, first, end - first, g_transfer_serial)) {
        g_transfer_stale = true;
        g_stale_first = first;
        g_stale_bytes = end - first;
        return;
    }
    gpu::download(g_memory, first, end - first);
    if (seen) return;
    g_seen_ranges.push_back(range);
    if (g_seen_ranges.size() > 8) g_seen_ranges.erase(g_seen_ranges.begin());
}
#endif

void exact_download() {
#ifdef PS2_GPU
    if (!g_transfer_stale) return;
    g_transfer_stale = false;
    if (!gpu::finish_download(g_transfer_serial)) gpu::download(g_memory, g_stale_first, g_stale_bytes);
#endif
}

void transfer_pixel(std::uint32_t value) {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu;
    const std::uint32_t dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    const std::uint32_t dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu;
    const std::uint32_t dsay = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    const std::uint32_t rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (!g_transfer.active || !rrw) return;
    write_pixel(dpsm, dbp, dbw, (dsax + g_transfer.x) & 0x7FFu, (dsay + g_transfer.y) & 0x7FFu, value);
    if (++g_transfer.x >= rrw) {
        g_transfer.x = 0;
        if (++g_transfer.y >= rrh) g_transfer.active = false;
    }
}

std::uint8_t g_carry[4];
std::size_t g_carried = 0;

static void feed_image_now(const std::uint8_t *data, std::size_t bytes) {
#ifdef PS2_GPU
    if (gpu_on() && (g_state.trxdir & 3u) == 0) gpu::image_data(data, bytes);
#endif
    if (!cpu_raster()) return;
    if (!g_transfer.active || (g_state.trxdir & 3u) != 0) return;
    const std::uint32_t psm = static_cast<std::uint32_t>(g_state.bitbltbuf >> 56) & 0x3Fu;
    const std::uint32_t bits = bits_per_pixel(psm);
    if (bits == 24) {
        for (std::size_t i = 0; i < bytes && g_transfer.active; ++i) {
            g_carry[g_carried++] = data[i];
            if (g_carried == 3) {
                transfer_pixel(g_carry[0] | (g_carry[1] << 8) | (g_carry[2] << 16));
                g_carried = 0;
            }
        }
        return;
    }
    for (std::size_t bit = 0; bit + bits <= bytes * 8 && g_transfer.active; bit += bits) {
        std::uint32_t v = 0;
        if (bits == 4) v = (data[bit / 8] >> (bit & 4)) & 15u;
        else std::memcpy(&v, data + bit / 8, bits / 8);
        transfer_pixel(v);
    }
}

// Xbox button icons (PS2_PAD_ICONS=xbox, Settings > Display > Button icons). Legaia 2 draws the face buttons in its own text (the battle's
// "ENTER COMMAND <circle> BUTTON DISPLAYS ARTS LIST") from an icon atlas it uploads to TBP 0x3340 (TBW 8, 8-bit): square, triangle, circle
// and cross on dark discs, texels x 2-93, y 194-213, their centres 11.5, 35.5, 60.5 and 83.5. That upload is held until it is complete,
// known by the discs' edge texels (index 0xC8 on row 203), and each symbol (indices 0xCF-0xE0) is painted out in the disc's grey (0xCE) and
// replaced by a letter: X blue (index 195) on the square, Y yellow (25) on the triangle, B red (0xD9) on the circle, A green (237) on the cross.
namespace padicons {
// read at the first upload, not when the program loads: a standalone game sets PS2_PAD_ICONS from its settings after that
bool xbox() {
    static const bool on = [] {
        const char *v = std::getenv("PS2_PAD_ICONS");
        return v && std::string(v) == "xbox";
    }();
    return on;
}
std::vector<std::uint8_t> g_held;
bool g_holding = false;
std::uint32_t g_fed = 0;  // bytes of the current upload so far (reset with TRXDIR)

// the letters are 7 texels wide and 5 rows of two texels high: the atlas is drawn half as high as it is (22 texels on 11 lines), so a row
// one texel high could fall between the lines
struct Icon {
    float centre;
    std::uint8_t colour;
    const char *rows[5];
};
constexpr Icon kIcons[4] = {
    {11.5f, 195, {"##...##", ".##.##.", "..###..", ".##.##.", "##...##"}},
    {35.5f, 25, {"##...##", ".##.##.", "..###..", "..###..", "..###.."}},
    {60.5f, 0xD9, {"######.", "##...##", "######.", "##...##", "######."}},
    {83.5f, 237, {".#####.", "##...##", "#######", "##...##", "##...##"}},
};

// the upload starting now may be one of the atlases with buttons on them: the battle and world-map icons at TBP 0x3340 (face buttons, the L1
// and R1 badges) or the camp's at 0x3940 (the SELECT badge), 8-bit, TBW 8, sent from their left edge
bool targets() {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu;
    const std::uint32_t dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu, dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    return (dbp == 0x3340u || dbp == 0x3940u) && dbw == 8u && dpsm == PSMT8 && dsax == 0 && rrw >= 150u;
}

// a 5 x 7 letter for the camp's badge
struct Letter {
    int x;
    const char *rows[7];
};

void patch(std::vector<std::uint8_t> &texels) {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu;
    const int dsay = static_cast<int>((pos >> 48) & 0x7FFu), rrw = static_cast<int>(reg & 0xFFFu), rrh = static_cast<int>((reg >> 32) & 0xFFFu);
    std::uint8_t outside = 0;
    // a texel of the atlas, or a scratch byte for one this upload does not hold
    const auto at = [&](int x, int y) -> std::uint8_t & {
        if (x < 0 || x >= rrw || y < dsay || y >= dsay + rrh) return outside = 0xFF, outside;
        return texels[static_cast<std::size_t>(y - dsay) * static_cast<std::size_t>(rrw) + static_cast<std::size_t>(x)];
    };
    const auto white = [](std::uint8_t v) { return v == 0xA2u || v == 0xA6u || (v >= 0xA9u && v <= 0xAEu); };
    bool changed = false;
    if (dbp == 0x3340u) {
        bool faces = true;
        for (const int x : {2, 21, 26, 45, 51, 70, 74, 93})
            if (at(x, 203) != 0xC8u) faces = false;
        if (faces) {
            for (const Icon &icon : kIcons) {
                for (int y = 194; y < 214; ++y)
                    for (int x = 0; x < 100; ++x)
                        if (std::fabs(static_cast<float>(x) - icon.centre) <= 11.5f && at(x, y) >= 0xCFu && at(x, y) <= 0xE0u) at(x, y) = 0xCE;
                const int left = static_cast<int>(icon.centre - 3.0f);
                for (int r = 0; r < 10; ++r)
                    for (int c = 0; c < 7; ++c)
                        if (icon.rows[r / 2][c] == '#') at(left + c, 198 + r) = icon.colour;
            }
            changed = true;
        }
        // the L1 and R1 badges (white 0xA9 on blue 0x9F, rows 110-119, also drawn half as high): their 1 (x 32-37 and 69-74) becomes a B
        if (at(31, 112) == 0x9Fu && white(at(33, 114)) && at(38, 112) == 0x9Fu && at(68, 112) == 0x9Fu && white(at(70, 114))) {
            static const char *const kB[5] = {"#####.", "##..##", "#####.", "##..##", "#####."};
            for (const int left : {32, 69}) {
                for (int y = 110; y < 120; ++y)
                    for (int x = left - 1; x <= left + 6; ++x)
                        if (white(at(x, y))) at(x, y) = 0x9F;
                for (int r = 0; r < 10; ++r)
                    for (int c = 0; c < 6; ++c)
                        if (kB[r / 2][c] == '#') at(left + c, 110 + r) = 0xA9;
            }
            changed = true;
        }
    } else if (at(98, 160) == 0x1Du && at(99, 160) == 0x89u && at(145, 160) == 0x77u && at(98, 170) == 0x1Cu) {
        // the camp's grey SELECT badge (x 98-145, y 160-170, letters 0x1A on 0x1C in rows 162-168) reads VIEW
        static const Letter kView[4] = {
            {111, {"#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.."}},
            {117, {".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###."}},
            {123, {"####.", "#....", "#....", "####.", "#....", "#....", "####."}},
            {129, {"#...#", "#...#", "#...#", "#.#.#", "#.#.#", "##.##", "#...#"}},
        };
        for (int y = 162; y < 169; ++y)
            for (int x = 103; x < 142; ++x) at(x, y) = 0x1C;
        for (const Letter &l : kView)
            for (int r = 0; r < 7; ++r)
                for (int c = 0; c < 5; ++c)
                    if (l.rows[r][c] == '#') at(l.x + c, 162 + r) = 0x1A;
        changed = true;
    }
    static bool told = false;
    if (changed && !told) std::fprintf(stderr, "[gs] Xbox icons: buttons drawn as Xbox ones (PS2_PAD_ICONS)\n");
    told = told || changed;
}
}  // namespace padicons

// Rainbow palettes (ps2/video.hpp set_rainbow_palettes). Each palette-sized upload (16 x 16 or 8 x 2 colours, 32 or 16 bits) is hashed as
// it is sent; its destination block is marked when the hash is one of the known ones and unmarked by any other palette sent there.
namespace rainbow {
std::atomic<bool> g_on{false};
std::mutex g_lock;
std::vector<std::uint64_t> g_known;  // sorted
std::vector<std::uint32_t> g_marked;  // palette blocks (CBP) holding a known palette
std::uint64_t g_hash = 0;
std::uint32_t g_fed = 0, g_whole = 0, g_dbp = 0;
bool g_palette = false;

// at TRXDIR: is the upload starting now a palette?
void begin(const State &s) {
    g_fed = 0;
    g_hash = 1469598103934665603ull;
    const std::uint64_t buf = s.bitbltbuf, pos = s.trxpos, reg = s.trxreg;
    const std::uint32_t dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu, w = static_cast<std::uint32_t>(reg) & 0xFFFu, h = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    const bool at_start = ((pos >> 32) & 0x7FFu) == 0 && ((pos >> 48) & 0x7FFu) == 0;
    const std::uint32_t bytes = dpsm == PSMCT32 ? 4u : (dpsm == PSMCT16 || dpsm == PSMCT16S) ? 2u : 0u;
    g_palette = (s.trxdir & 3u) == 0 && at_start && bytes && ((w == 16 && h == 16) || (w == 8 && h == 2));
    g_whole = w * h * bytes;
    g_dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu;
}

void feed(const std::uint8_t *data, std::size_t bytes) {
    if (!g_palette) return;
    for (std::size_t i = 0; i < bytes && g_fed < g_whole; ++i, ++g_fed) g_hash = (g_hash ^ data[i]) * 1099511628211ull;
    if (g_fed < g_whole) return;
    g_palette = false;
    static const bool log = !os::env("PS2_CLUT_LOG").empty();
    if (log) std::fprintf(stderr, "[clut] f%llu cbp %X %u bytes hash %016llx\n", static_cast<unsigned long long>(frames_run()), g_dbp, g_whole, static_cast<unsigned long long>(g_hash));
    std::lock_guard hold(g_lock);
    const bool known = std::binary_search(g_known.begin(), g_known.end(), g_hash);
    const auto it = std::find(g_marked.begin(), g_marked.end(), g_dbp);
    if (known && it == g_marked.end()) g_marked.push_back(g_dbp);
    else if (!known && it != g_marked.end()) g_marked.erase(it);
}

bool marked(std::uint32_t cbp) {
    std::lock_guard hold(g_lock);
    return std::find(g_marked.begin(), g_marked.end(), cbp) != g_marked.end();
}

// Should this kick be tinted: a textured triangle read through a marked palette (8- or 4-bit texture)?
bool wanted(const State &s, std::uint32_t prim) {
    if (prim < 3 || prim > 5 || !g_on.load(std::memory_order_relaxed)) return false;
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    if (!(attr & 0x10u)) return false;  // TME
    const std::uint64_t tex0 = s.ctx[(attr >> 9) & 1u].tex0;
    const std::uint32_t psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu;
    if (psm != PSMT8 && psm != PSMT4 && psm != PSMT8H && psm != PSMT4HL && psm != PSMT4HH) return false;
    return marked(static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu);
}

// the vertex colours times a saturated hue (kept about as bright: the colour the game lit the model with is a grey)
void tint(Vertex *v, int n, const State &s) {
    const float time = static_cast<float>(frames_run() % 100000u) / 120.0f;  // once round the colours every 2 s
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu), ofx = static_cast<int>(c.xyoffset & 0xFFFFu);
    for (int i = 0; i < n; ++i) {
        const float y = static_cast<float>(static_cast<int>(v[i].y) - ofy) / 16.0f, x = static_cast<float>(static_cast<int>(v[i].x) - ofx) / 16.0f;
        float h = time + (y + x * 0.5f) / 40.0f;  // bands across the model
        h = (h - std::floor(h)) * 6.0f;
        const float f = h - std::floor(h);
        float r, g, b;
        switch (static_cast<int>(h)) {
        case 0: r = 1, g = f, b = 0; break;
        case 1: r = 1 - f, g = 1, b = 0; break;
        case 2: r = 0, g = 1, b = f; break;
        case 3: r = 0, g = 1 - f, b = 1; break;
        case 4: r = f, g = 0, b = 1; break;
        default: r = 1, g = 0, b = 1 - f; break;
        }
        const auto mul = [](std::uint8_t ch, float k) { return static_cast<std::uint8_t>(std::min(255.0f, static_cast<float>(ch) * (0.3f + 1.4f * k))); };
        v[i].r = mul(v[i].r, r), v[i].g = mul(v[i].g, g), v[i].b = mul(v[i].b, b);
    }
}
}  // namespace rainbow

void feed_image(const std::uint8_t *data, std::size_t bytes) {
    rainbow::feed(data, bytes);
    if ((g_state.trxdir & 3u) == 0 && padicons::xbox()) {
        if (padicons::g_fed == 0 && !padicons::g_holding && padicons::targets()) {
            padicons::g_holding = true;
            padicons::g_held.clear();
        }
        padicons::g_fed += static_cast<std::uint32_t>(bytes);
        if (padicons::g_holding) {
            padicons::g_held.insert(padicons::g_held.end(), data, data + bytes);
            const std::uint64_t reg = g_state.trxreg;
            const std::size_t whole = static_cast<std::size_t>(reg & 0xFFFu) * static_cast<std::size_t>((reg >> 32) & 0xFFFu);
            if (padicons::g_held.size() < whole) return;
            padicons::g_holding = false;
            std::vector<std::uint8_t> held;
            held.swap(padicons::g_held);
            padicons::patch(held);
            feed_image_now(held.data(), held.size());
            return;
        }
    }
    feed_image_now(data, bytes);
}

void local_copy() {
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu, spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t dbp = static_cast<std::uint32_t>(buf >> 32) & 0x3FFFu, dbw = static_cast<std::uint32_t>(buf >> 48) & 0x3Fu, dpsm = static_cast<std::uint32_t>(buf >> 56) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t dsax = static_cast<std::uint32_t>(pos >> 32) & 0x7FFu, dsay = static_cast<std::uint32_t>(pos >> 48) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    // TRXPOS.DIR (bits 59..60) selects the GS pixel-transmission scan order for overlapping copies;
    // it does NOT flip or mirror the copied rectangle (dst(x, y) always receives src(x, y)).
    // Buffering the source rectangle first already preserves overlap semantics without flipping.
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(rrw) * rrh);
    for (std::uint32_t y = 0; y < rrh; ++y)
        for (std::uint32_t x = 0; x < rrw; ++x)
            pixels[y * rrw + x] = read_pixel(spsm, sbp, sbw, (ssax + x) & 0x7FFu, (ssay + y) & 0x7FFu);
    for (std::uint32_t y = 0; y < rrh; ++y)
        for (std::uint32_t x = 0; x < rrw; ++x)
            write_pixel(dpsm, dbp, dbw, (dsax + x) & 0x7FFu, (dsay + y) & 0x7FFu, pixels[y * rrw + x]);
}

// The colours a TEX0 loads, from g_memory into g_state.clut.
void read_clut(std::uint64_t tex0) {
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu;
    const std::uint32_t psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu;
    const std::uint32_t cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
    const std::uint32_t csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u;
    const std::uint32_t csa = static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu;
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    const std::uint32_t entries = eight ? 256u : 16u;
    const std::uint32_t texclut = static_cast<std::uint32_t>(g_state.texclut);
    for (std::uint32_t i = 0; i < entries; ++i) {
        std::uint32_t x, y;
        if (csm) {
            const std::uint32_t cbw = texclut & 0x3Fu, cou = (texclut >> 6) & 0x3Fu, cov = (texclut >> 12) & 0x3FFu;
            x = cou * 16 + i;
            y = cov;
            const std::uint32_t c = read_pixel(cpsm == 0 ? PSMCT32 : cpsm, cbp, cbw, x, y);
            const std::uint32_t slot = (csa * 16 + i) & 511u;
            g_state.clut[slot] = c;
            continue;
        }
        if (eight) {
            const std::uint32_t j = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
            x = j & 15u;
            y = j >> 4;
        } else {
            x = i & 7u;
            y = i >> 3;
        }
        const std::uint32_t c = read_pixel(cpsm == 0 ? PSMCT32 : cpsm, cbp, 1, x, y);
        const std::uint32_t slot = eight ? i : ((csa & 15u) * 16u + i) & 255u;
        g_state.clut[slot] = c;
    }
}

void load_clut(std::uint64_t tex0) {
    const std::uint32_t cld = static_cast<std::uint32_t>(tex0 >> 61) & 7u;
    std::uint32_t &cbp0 = g_clut_cbp[0], &cbp1 = g_clut_cbp[1];
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu;
    const std::uint32_t before0 = cbp0, before1 = cbp1;
    bool skipped = false;
    switch (cld) {
    case 0: skipped = true; break;
    case 1: break;
    case 2: cbp0 = cbp; break;
    case 3: cbp1 = cbp; break;
    case 4: if (cbp0 == cbp) skipped = true; cbp0 = cbp; break;
    case 5: if (cbp1 == cbp) skipped = true; cbp1 = cbp; break;
    default: skipped = true; break;
    }
    if (trace::traced(trace::g_frame))
        std::fprintf(stderr, "[gs-clut] f%llu after #%llu tex0 %016llX cld %u cbp %X csa %llu csm %llu cpsm %llX psm %llX | cbp0 %X cbp1 %X | %s\n", static_cast<unsigned long long>(trace::g_frame),
                     static_cast<unsigned long long>(trace::g_number), static_cast<unsigned long long>(tex0), cld, cbp, static_cast<unsigned long long>((tex0 >> 56) & 0x1Fu),
                     static_cast<unsigned long long>((tex0 >> 55) & 1u), static_cast<unsigned long long>((tex0 >> 51) & 0xFu), static_cast<unsigned long long>((tex0 >> 20) & 0x3Fu), before0, before1,
                     skipped ? "skipped" : "loaded");
    if (skipped) return;
#ifdef PS2_GPU
    if (gpu_on()) gpu::load_clut(tex0, g_state.texclut);
#endif
    if (cpu_raster()) read_clut(tex0);
}

}

std::uint8_t *memory() { return g_memory; }

void swizzle_tables(std::vector<std::uint32_t> &out) {
    out.clear();
    for (auto &row : g_off32) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_offz32) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off16) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off16s) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_offz16) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_offz16s) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off8) out.insert(out.end(), std::begin(row), std::end(row));
    for (auto &row : g_off4) out.insert(out.end(), std::begin(row), std::end(row));
}

// The base pointer (in 256-byte blocks) and buffer width of mip levels 0 to 6 (GS User's Manual: TEX0, TEX1 MTBA, MIPTBP1/2; docs/mipmap.md).
// MIPTBP1 holds levels 1 to 3 and MIPTBP2 levels 4 to 6, each as a 14-bit base pointer and a 6-bit width, 20 bits a level.
// With MTBA = 1 the chip works out levels 1 to 3 itself; the rule used here (each level right after the one before, the buffer width halved)
// is the natural packing and a guess in its details: the manual's restrictions on that mode are not checked.
void mip_levels(const Context &c, std::uint32_t bp[7], std::uint32_t bw[7]) {
    bp[0] = static_cast<std::uint32_t>(c.tex0) & 0x3FFFu;
    bw[0] = static_cast<std::uint32_t>(c.tex0 >> 14) & 0x3Fu;
    for (int n = 1; n <= 6; ++n) {
        const std::uint64_t r = n <= 3 ? c.miptbp1 : c.miptbp2;
        const int shift = ((n - 1) % 3) * 20;
        bp[n] = static_cast<std::uint32_t>(r >> shift) & 0x3FFFu;
        bw[n] = static_cast<std::uint32_t>(r >> (shift + 14)) & 0x3Fu;
    }
    if (!((c.tex1 >> 9) & 1u)) return;
    const std::uint32_t psm = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu;
    const std::uint32_t tw = std::min<std::uint32_t>(static_cast<std::uint32_t>(c.tex0 >> 26) & 0xFu, 10u), th = std::min<std::uint32_t>(static_cast<std::uint32_t>(c.tex0 >> 30) & 0xFu, 10u);
    for (std::uint32_t n = 1; n <= 3; ++n) {
        const std::uint32_t w = 1u << (tw > n - 1 ? tw - (n - 1) : 0u), h = 1u << (th > n - 1 ? th - (n - 1) : 0u);
        const std::uint32_t bytes = w * h * bits_per_pixel(psm) / 8u;
        bp[n] = (bp[n - 1] + std::max(1u, (bytes + 255u) / 256u)) & 0x3FFFu;
        bw[n] = std::max(1u, bw[n - 1] / 2u);
    }
}

std::uint32_t address32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    return wrap(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]);
}

std::uint32_t address_z32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    return wrap(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63]);
}

std::uint32_t address32_page_row(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, const std::uint32_t *&offsets) {
    offsets = g_off32[y & 31];
    return page_address(bp, bw, x, y, 64, 32);
}

std::uint32_t read_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    switch (psm) {
    case PSMCT32: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]);
    case PSMCT24: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) & 0xFFFFFFu;
    case PSMZ32: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63]);
    case PSMZ24: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63]) & 0xFFFFFFu;
    case PSMCT16: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16[y & 63][x & 63]);
    case PSMCT16S: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16s[y & 63][x & 63]);
    case PSMZ16: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16[y & 63][x & 63]);
    case PSMZ16S: return get<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16s[y & 63][x & 63]);
    case PSMT8: return get<std::uint8_t>(page_address(bp, bw, x, y, 128, 64) + g_off8[y & 63][x & 127]);
    case PSMT4: {
        const std::uint32_t n = g_off4[y & 127][x & 127];
        const std::uint8_t b = get<std::uint8_t>(page_address(bp, bw, x, y, 128, 128) + n / 2);
        return (n & 1u) ? b >> 4 : b & 15u;
    }
    case PSMT8H: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) >> 24;
    case PSMT4HL: return (get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) >> 24) & 15u;
    case PSMT4HH: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]) >> 28;
    default: return get<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63]);
    }
}

void write_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t value) {
    switch (psm) {
    case PSMCT32: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63], value); break;
    case PSMZ32: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63], value); break;
    case PSMCT24: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xFF000000u) | (value & 0xFFFFFFu));
        break;
    }
    case PSMZ24: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_offz32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xFF000000u) | (value & 0xFFFFFFu));
        break;
    }
    case PSMCT16: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMCT16S: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_off16s[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMZ16: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMZ16S: put<std::uint16_t>(page_address(bp, bw, x, y, 64, 64) + g_offz16s[y & 63][x & 63], static_cast<std::uint16_t>(value)); break;
    case PSMT8: put<std::uint8_t>(page_address(bp, bw, x, y, 128, 64) + g_off8[y & 63][x & 127], static_cast<std::uint8_t>(value)); break;
    case PSMT4: {
        const std::uint32_t n = g_off4[y & 127][x & 127];
        const std::uint32_t a = page_address(bp, bw, x, y, 128, 128) + n / 2;
        std::uint8_t b = get<std::uint8_t>(a);
        b = (n & 1u) ? static_cast<std::uint8_t>((b & 0x0Fu) | ((value & 15u) << 4)) : static_cast<std::uint8_t>((b & 0xF0u) | (value & 15u));
        put<std::uint8_t>(a, b);
        break;
    }
    case PSMT8H: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0x00FFFFFFu) | (value << 24));
        break;
    }
    case PSMT4HL: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0xF0FFFFFFu) | ((value & 15u) << 24));
        break;
    }
    case PSMT4HH: {
        const std::uint32_t a = page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63];
        put<std::uint32_t>(a, (get<std::uint32_t>(a) & 0x0FFFFFFFu) | ((value & 15u) << 28));
        break;
    }
    default: put<std::uint32_t>(page_address(bp, bw, x, y, 64, 32) + g_off32[y & 31][x & 63], value); break;
    }
}

// Another renderer than the painter and the software one (backend.hpp): PS2_GS=<its name>.
std::atomic<const Backend *> g_backend{nullptr};
bool g_backend_open = false;
static const Backend *g_offered = nullptr;
static std::uint32_t g_backend_scale = 1;
static std::uint32_t g_scale_beyond = 0;  // the resolution asked for when it is more than the painter takes: the other renderer gets it again

void offer(const Backend &backend) { g_offered = &backend; }
const char *offered_backend() { return g_offered ? g_offered->name : nullptr; }

// What the player set for the other renderer, handed on at the vertical blank: VSync (1), its fast kind (2), anti-blur (4), FXAA (8), the effects (16 to 128), FSR (256), Smooth motion's pictures (512 times 0 to 3); -1: tell it anew.
static std::atomic<int> g_backend_vsync{0};
static int g_backend_player = -1;
static std::atomic<bool> g_backend_effects{false};
bool backend_effects() { return g_backend_effects.load(std::memory_order_relaxed); }
void set_backend_vsync(bool on, bool fast) { g_backend_vsync.store((on ? 1 : 0) | (fast ? 2 : 0), std::memory_order_relaxed); }

static std::atomic<std::uint32_t> g_backend_between{0};
void set_backend_between(std::uint32_t pictures) { g_backend_between.store(std::min(pictures, 3u), std::memory_order_relaxed); }

static bool backend_stats() {
    static const bool on = !os::env("PS2_GS_STATS").empty();
    return on;
}

// PS2_GS_API=auto|d3d11|d3d12|vulkan, PS2_GS_CACHE=<folder> for its compiled shaders (next to the quick saves unless set)
static bool open_offered(std::uint32_t scale) {
    const Backend *b = g_offered;
    BackendOptions options;
    options.api = os::env("PS2_GS_API");
    if (options.api.empty()) options.api = "auto";
    options.cache_folder = os::env("PS2_GS_CACHE");
    if (options.cache_folder.empty()) options.cache_folder = quick_folder("gs-cache");
    if (!options.cache_folder.empty()) {
        std::error_code error;
        std::filesystem::create_directories(os::path(options.cache_folder), error);
        if (error) options.cache_folder.clear();
    }
    g_backend_scale = std::clamp<std::uint32_t>(scale, 1u, b->max_scale);
    options.scale = static_cast<float>(g_backend_scale);
    options.widescreen = g_options.widescreen;
    if (const std::string blend = os::env("PS2_GS_BLEND"); !blend.empty()) options.blending = std::clamp(std::atoi(blend.c_str()), 0, 5);
    options.fixes = os::env("PS2_GS_FIXES");
    options.filter = std::atoi(os::env("PS2_TEXTURE_FILTER").c_str());
    options.stats = backend_stats();
    static TexIndex *const textures = [] {
        auto *index = new TexIndex;  // for good: a thread of the renderer reads its files
        index->who = "gs";
        return index;
    }();
    if (textures->load_configured(false)) options.textures = textures;
    if (const std::string dump = os::env("PS2_TEX_DUMP"); !dump.empty() && dump != "0")
        std::fprintf(stderr, "[gs] PS2_TEX_DUMP: only the usual renderer writes textures out (PS2_GS=vulkan)\n");
    g_backend_player = -1;
    const auto start = std::chrono::steady_clock::now();
    if (b->open(options)) {
        g_backend_open = true;
        set_video_scale(g_backend_scale);
        std::fprintf(stderr, "[gs] drawing with %s's renderer (%s, %gx), opened in %.0f ms\n", b->name, options.api.c_str(), static_cast<double>(options.scale),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        return true;
    }
    std::fprintf(stderr, "[gs] %s's renderer (%s) could not start, the painter draws\n", b->name, options.api.c_str());
    return false;
}

const Backend *open_backend() {
    if (open_offered(static_cast<std::uint32_t>(std::max(std::atoi(os::env("PS2_SCALE").c_str()), 1)))) return g_offered;
    g_backend.store(nullptr);
#ifdef PS2_GPU
    if (!gpu::init(gpu::Mode::primary)) std::fprintf(stderr, "[gs] WebGPU unavailable, using the software renderer\n");
#endif
    return nullptr;
}

// What the display circuits read at this moment, with the field the picture is for (emulation thread). Our SetGsCrt does not write
// SMODE1 and SYNCV as the BIOS does; a renderer that tells the video mode by them gets the BIOS's values.
//
// `field` is the one the coming vertical blank begins, which is what PCSX2's core hands its renderer. But the console swaps CSR's FIELD
// about 3.5 lines after the blank begins (3 in PAL; PCSX2's Counters.cpp), and we swap it at the blank itself. A game that reads it
// at the blank (the kernel's SetVSyncFlag, which sceGsSyncV uses, writes CSR into the game's memory right then) is told the old field
// on the console and the new one here, so it draws each picture for the other field. A renderer that weaves the fields (field mode,
// SMODE2.FFMD) then puts every line pair the wrong way round: Gran Turismo 4's fixed texts break into lines. So when the game's last
// read came that early, the renderer gets the field the game was told. The painter does not weave and never asks.
static PrivRegs priv_regs(bool field) {
    field = field != g_field_read_early;
    PrivRegs r{g_pmode, g_smode1, g_smode2, g_srfsh, g_synch1, g_synch2, g_syncv, g_dispfb[0], g_display[0], g_dispfb[1], g_display[1], g_extbuf, g_extdata, g_extwrite, g_bgcolor, field};
    const std::uint32_t mode = hw::crt_mode();
    const bool pal = mode == 3u || (mode < 2u && g_options.pal);
    if (!r.smode1) {
        const std::uint64_t lc = mode == 0x51u || mode == 0x52u ? 22 : 32, cmod = mode >= 0x50u ? 0 : pal ? 3 : 2;  // GS manual, SMODE1
        r.smode1 = 4u | (lc << 3) | (cmod << 13);
    }
    if (!r.syncv) r.syncv = (pal ? 0x00A9000502101400ull : 0x00C7800601A01800ull) | ((r.smode2 & 1u) ? 1u : pal ? 4u : 2u);  // an odd front porch: interlaced
    return r;
}

// PS2_GS_STATS=1: every 60 vertical blanks, per frame: the graphics chip's time, the drawing thread's processor time (with one thread: all
// of the program's), draws and downloads. With the painter only the processor time (it has PS2_GPU_LIVE_TIME for the chip).
static void frame_stats(const Backend *b) {
    if (!backend_stats()) return;
    static std::uint32_t frames = 0;
    static double cpu = hitch::thread_cpu_ms(), chip = 0;
    static BackendStats last{};
    BackendStats now{};
    if (b) {
        now = b->stats();
        chip += now.chip_ms;
    }
    if (++frames < 60) return;
    const double cpu_now = hitch::thread_cpu_ms();
    if (!b) std::fprintf(stderr, "[gs-stats] frame %llu: drawing thread %.2f ms a frame (painter)\n", static_cast<unsigned long long>(frame_count()), (cpu_now - cpu) / frames);
    else std::fprintf(stderr, "[gs-stats] frame %llu: chip %.2f ms, drawing thread %.2f ms, %.0f draws, %.1f downloads a frame\n", static_cast<unsigned long long>(frame_count()),
                 chip / frames, (cpu_now - cpu) / frames, static_cast<double>(now.draws - last.draws) / frames, static_cast<double>(now.reads - last.reads) / frames);
    frames = 0, chip = 0, cpu = cpu_now, last = now;
}

static bool g_backend_vsynced = false;  // the picture of the coming vertical blank is made already (a present or a read picture just before it)

// The renderer makes (and, with a window, shows) a picture once per vertical blank: at the present or the read of the picture right before
// it, so the picture belongs to that frame as the painter's does, else at the blank itself.
static void backend_vsync(const Backend &b, const PrivRegs &r) {
    if (g_backend_vsynced) return;
    g_backend_vsynced = true;
    if (trace_display()) [[unlikely]] {
        static PrivRegs shown{};
        PrivRegs now = r;
        now.field = 0;
        if (std::memcmp(&now, &shown, sizeof now))
            std::fprintf(stderr, "[gs] display pmode %llX smode1 %llX smode2 %llX syncv %llX fb1 %llX disp1 %llX fb2 %llX disp2 %llX extwrite %llX bgcolor %llX\n",
                         static_cast<unsigned long long>(r.pmode), static_cast<unsigned long long>(r.smode1), static_cast<unsigned long long>(r.smode2),
                         static_cast<unsigned long long>(r.syncv), static_cast<unsigned long long>(r.dispfb1), static_cast<unsigned long long>(r.display1),
                         static_cast<unsigned long long>(r.dispfb2), static_cast<unsigned long long>(r.display2), static_cast<unsigned long long>(r.extwrite),
                         static_cast<unsigned long long>(r.bgcolor));
        shown = now;
    }
    b.set_widescreen(g_options.widescreen);
    if (const int player = g_backend_vsync.load(std::memory_order_relaxed) | (ps2::anti_blur() ? 4 : 0) | ((ps2::video_options() & 1u) ? 8 : 0) | static_cast<int>((ps2::video_effects() & 15u) << 4) |
                           ((ps2::video_options() & 6u) == 6u ? 256 : 0) | static_cast<int>(g_backend_between.load(std::memory_order_relaxed) << 9);
        player != g_backend_player) {
        g_backend_player = player;
        b.set_player(player & 1, player & 2, player & 4, player & 8, player & 256, static_cast<std::uint32_t>(player) >> 4 & 15u, static_cast<std::uint32_t>(player) >> 9 & 3u);
        g_backend_effects.store(b.effects(), std::memory_order_relaxed);
    }
    b.vsync(r);
    frame_stats(&b);
    // the resolution the quick menu asks for: from the next picture on
    if (const std::uint32_t wanted = std::clamp<std::uint32_t>(video_scale(), 1u, b.max_scale); wanted != g_backend_scale) {
        g_backend_scale = b.set_scale(wanted);
        set_video_scale(g_backend_scale);
        std::fprintf(stderr, "[gs] resolution switched to %ux\n", g_backend_scale);
    }
}

void init() {
    static bool built = false;
    if (built) return;
    build_tables();
    built = true;
    const std::string chosen = os::env("PS2_GS");
    if (const int scale = std::atoi(os::env("PS2_SCALE").c_str()); scale > 4) g_scale_beyond = static_cast<std::uint32_t>(scale);
    if (g_offered && chosen == g_offered->name) {
        g_backend.store(g_offered);  // opened on the drawing thread, with the window if there is one (attach_window) or at its first use
        return;
    }
    if (chosen == "pcsx2") std::fprintf(stderr, "[gs] PS2_GS=pcsx2: this program was built without that renderer, the painter draws\n");
#ifdef PS2_GPU
    const char *backend = std::getenv("PS2_GS");
    const gpu::Mode wanted = !backend || std::strcmp(backend, "gpu") == 0 || chosen == "pcsx2" ? gpu::Mode::primary : std::strcmp(backend, "both") == 0 ? gpu::Mode::mirror : gpu::Mode::off;
    if (wanted != gpu::Mode::off && !gpu::init(wanted)) std::fprintf(stderr, "[gs] WebGPU unavailable, using the software renderer\n");
#endif
}

void render_reset() {
#ifdef PS2_GPU
    g_seen_ranges.clear();
    g_transfer_stale = false;
#endif
    init();
    std::memset(&g_state, 0, sizeof g_state);
    std::memset(g_memory, 0, sizeof g_memory);
    ++g_setup_generation;
    ++g_ui_generation;
    g_transfer = Transfer{};
    g_primitives = 0;
    raster::reset();
    feed::forget();
    if (const Backend *b = backend()) b->reset(true);
}

// A reset through CSR clears the drawing environment, not just the vertex queue,
// as PCSX2 does: Downhill Domination's movie player leaves SCANMSK set for it.
void soft_reset() {
    std::uint32_t clut[512];
    std::memcpy(clut, g_state.clut, sizeof clut);
    std::memset(&g_state, 0, sizeof g_state);
    std::memcpy(g_state.clut, clut, sizeof clut);
    ++g_setup_generation;
    ++g_ui_generation;
    feed::forget();
    if (const Backend *b = backend()) b->reset(false);
}

void reset() {
    g_shadow = DownloadKey{};
    g_shadow_download = ShadowDownload{};
    {
        std::lock_guard lock(g_cache_mutex);
        g_download_cache.clear();
        g_download_cache_count.store(0, std::memory_order_relaxed);
    }
    g_csr = 0x551B4000ull;
    g_imr = 0x7F00ull;
    g_finish_pending = 0;
    g_finish_queued = 0;
    if (queue::active()) queue::post(queue::kReset, 0, 0, nullptr, 0);
    else render_reset();
}

// Draw trace, to find which draws make a part of the picture (docs/gow2-shadows.md, "The draw trace"):
// PS2_TRACE_DRAWS=<frame>[,<count>] prints the GS draws of <count> frames (default 1) from <frame> on, to stderr. A frame
// is the time from one vertical blank to the next, numbered like the --frames-dir pictures and --press (the numbers go on
// after --load-state); the draws of frame N first show in the picture of frame N+1 or later. Primitives in a row that draw
// with the same registers share one line: their numbers within the frame, how many, the box they cover, the first one's
// vertices (with the context's offset already taken off), then the registers, the context's XYOFFSET in pixels ("ofs x,y": a
// vertex's raw value is its printed one plus this) and the GIF path whose data drew it ("path 1" VU1 XGKICK, "2" VIF1 DIRECT,
// "3" GIF DMA). Every XYOFFSET write gets a [gs-ofs] line in order with the draws: which context, which path, the new offset.
// Image transfers into GS memory and copies inside it get a [gs-xfer] line.
// PS2_DRAW_RANGE=<first>,<last> draws only the primitives with those numbers in the traced frames and skips the others,
// to see what the frame looks like part way through; PS2_DRAW_SKIP=<first>,<last> skips just those, to see what they add.
// PS2_TRACE_PIXEL=<x>,<y> adds a [gs-pixel] line for every primitive of the traced frames that reaches that pixel (of any
// buffer): what became of it (drawn, or which test stopped it), the pixel and depth before and after (software renderer).
// Exact frame borders need one thread (--frames-dir or PS2_ONE_THREAD=1); with threads they can be off by a few draws.
namespace trace {

const char *spec() {
    static const char *value = std::getenv("PS2_TRACE_DRAWS");
    return value;
}

bool any() {  // read on first use, not when the program loads, so switches.txt can set it
    static const bool on = spec() != nullptr;
    return on;
}

std::uint64_t g_frame = 0;  // frame of the draws the render side is doing now
int g_path = 0;             // GIF path (1-3) of the data the render side is reading now (gif::render sets it; 0 before any)
std::uint64_t g_number = 0; // primitives so far in this frame
std::string g_state;        // registers of the line being collected
std::uint64_t g_first = 0, g_count = 0, g_line_frame = 0;
int g_x0, g_y0, g_x1, g_y1;
std::string g_vertices;

bool traced(std::uint64_t frame) {
    if (!spec()) [[likely]] return false;
    static const std::uint64_t from = std::strtoull(spec(), nullptr, 10);
    static const std::uint64_t count = std::strchr(spec(), ',') ? std::strtoull(std::strchr(spec(), ',') + 1, nullptr, 10) : 1;
    return frame >= from && frame < from + count;
}

void flush() {
    if (!g_count) return;
    std::fprintf(stderr, "[gs-draw] f%llu #%llu-%llu n%llu box %d,%d-%d,%d | %s| %s\n", static_cast<unsigned long long>(g_line_frame),
                 static_cast<unsigned long long>(g_first), static_cast<unsigned long long>(g_first + g_count - 1), static_cast<unsigned long long>(g_count), g_x0, g_y0,
                 g_x1, g_y1, g_vertices.c_str(), g_state.c_str());
    g_count = 0;
}

// An XYOFFSET write (A+D or REGLIST) in a traced frame: in order with the draws, so a sprite drawn with the offset before or after
// the one meant for it shows (issue #128).
void offset_set(int ctx, std::uint64_t value) {
    if (!traced(g_frame)) return;
    flush();
    std::fprintf(stderr, "[gs-ofs] f%llu after #%llu ctx%d path %d ofs %.4g,%.4g\n", static_cast<unsigned long long>(g_frame), static_cast<unsigned long long>(g_number), ctx,
                 g_path, static_cast<double>(value & 0xFFFFu) / 16.0, static_cast<double>((value >> 32) & 0xFFFFu) / 16.0);
}

void frame_start(std::uint64_t frame) {
    if (spec()) flush();
    g_frame = frame;
    g_number = 0;
    raster::g_probe.on = false;
}

std::string registers(const State &s, std::uint64_t attr) {
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    char line[1024];
    std::snprintf(line, sizeof line,
                  "prim %llu%s%s%s%s%s%s ctx%llu | FRAME fbp %llX fbw %llu psm %02llX fbmsk %08llX | ZBUF zbp %llX psm %02llX zmsk %llu | TEST ate %llu atst %llu aref %02llX"
                  " afail %llu date %llu datm %llu zte %llu ztst %llu | ALPHA a%llu b%llu c%llu d%llu fix %02llX pabe %llu fba %llu colclamp %llu | TEX0 tbp %llX tbw %llu"
                  " psm %02llX %llux%llu tcc %llu tfx %llu cbp %llX cpsm %02llX csm %llu csa %llu | TEX1 lcm %llu mxl %llu mmag %llu mmin %llu l %llu k %llu | CLAMP wms %llu"
                  " wmt %llu u %llu-%llu v %llu-%llu | TEXA ta0 %02llX aem %llu ta1 %02llX | dthe %llu dimx %016llX | scissor %llu,%llu-%llu,%llu scanmsk %llu ",
                  u(s.prim & 7u), (attr & 0x8u) ? " IIP" : "", (attr & 0x10u) ? " TME" : "", (attr & 0x20u) ? " FGE" : "", (attr & 0x40u) ? " ABE" : "",
                  (attr & 0x80u) ? " AA1" : "", (attr & 0x100u) ? " FST" : "", u((attr >> 9) & 1u), u(c.frame & 0x1FFu) * 32, u((c.frame >> 16) & 0x3Fu),
                  u((c.frame >> 24) & 0x3Fu), u(c.frame >> 32), u(c.zbuf & 0x1FFu) * 32, u(0x30u | ((c.zbuf >> 24) & 0xFu)), u((c.zbuf >> 32) & 1u), u(c.test & 1u),
                  u((c.test >> 1) & 7u), u((c.test >> 4) & 0xFFu), u((c.test >> 12) & 3u), u((c.test >> 14) & 1u), u((c.test >> 15) & 1u), u((c.test >> 16) & 1u),
                  u((c.test >> 17) & 3u), u(c.alpha & 3u), u((c.alpha >> 2) & 3u), u((c.alpha >> 4) & 3u), u((c.alpha >> 6) & 3u), u((c.alpha >> 32) & 0xFFu),
                  u(s.pabe & 1u), u(c.fba & 1u), u(s.colclamp & 1u), u(c.tex0 & 0x3FFFu), u((c.tex0 >> 14) & 0x3Fu), u((c.tex0 >> 20) & 0x3Fu),
                  1ull << ((c.tex0 >> 26) & 0xFu), 1ull << ((c.tex0 >> 30) & 0xFu), u((c.tex0 >> 34) & 1u), u((c.tex0 >> 35) & 3u), u((c.tex0 >> 37) & 0x3FFFu),
                  u((c.tex0 >> 51) & 0xFu), u((c.tex0 >> 55) & 1u), u((c.tex0 >> 56) & 0x1Fu), u(c.tex1 & 1u), u((c.tex1 >> 2) & 7u), u((c.tex1 >> 5) & 1u),
                  u((c.tex1 >> 6) & 7u), u((c.tex1 >> 19) & 3u), u((c.tex1 >> 32) & 0xFFFu), u(c.clamp & 3u), u((c.clamp >> 2) & 3u), u((c.clamp >> 4) & 0x3FFu),
                  u((c.clamp >> 14) & 0x3FFu), u((c.clamp >> 24) & 0x3FFu), u((c.clamp >> 34) & 0x3FFu), u(s.texa & 0xFFu), u((s.texa >> 15) & 1u),
                  u((s.texa >> 32) & 0xFFu), u(s.dthe & 1u), u(s.dimx), u(c.scissor & 0x7FFu), u((c.scissor >> 32) & 0x7FFu), u((c.scissor >> 16) & 0x7FFu),
                  u((c.scissor >> 48) & 0x7FFu), u(s.scanmsk & 3u));
    return line;
}

// PS2_DUMP_TEXAT=<n>,<path prefix>: at primitive <n> of the traced frame, writes the texture it uses (raw indices or colours,
// <prefix>_tex.pgm / .ppm) and the 256 palette entries the software renderer holds (<prefix>_clut.txt).
void dump_texture(const State &s, std::uint64_t attr, const char *spec) {
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const char *comma = std::strchr(spec, ',');
    if (!comma) return;
    const std::string prefix = comma + 1;
    const std::uint32_t tbp = static_cast<std::uint32_t>(c.tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((c.tex0 >> 14) & 0x3Fu), psm = static_cast<std::uint32_t>((c.tex0 >> 20) & 0x3Fu);
    const std::uint32_t w = 1u << ((c.tex0 >> 26) & 0xFu), h = 1u << ((c.tex0 >> 30) & 0xFu);
    const bool indexed = psm == PSMT8 || psm == PSMT4;
    std::FILE *f = os::open((prefix + (indexed ? "_tex.pgm" : "_tex.ppm")).c_str(), "wb");
    if (f) {
        std::fprintf(f, indexed ? "P5\n%u %u\n255\n" : "P6\n%u %u\n255\n", w, h);
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x) {
                const std::uint32_t v = read_pixel(psm, tbp, tbw, x, y);
                const std::uint8_t px[3] = {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v >> 16)};
                std::fwrite(px, 1, indexed ? 1 : 3, f);
            }
        std::fclose(f);
    }
    f = os::open((prefix + "_clut.txt").c_str(), "wb");
    if (f) {
        for (int i = 0; i < 256; ++i) std::fprintf(f, "%02X %08X\n", i, s.clut[i]);
        std::fclose(f);
    }
}

// Called for every primitive; false: skip drawing it (PS2_DRAW_RANGE).
bool draw(const State &s, int needed) {
    if (!traced(g_frame)) [[likely]] return true;
    static const char *range = std::getenv("PS2_DRAW_RANGE");
    static const std::uint64_t first = range ? std::strtoull(range, nullptr, 10) : 0;
    static const std::uint64_t last = range && std::strchr(range, ',') ? std::strtoull(std::strchr(range, ',') + 1, nullptr, 10) : ~0ull;
    static const char *skip = std::getenv("PS2_DRAW_SKIP");
    static const std::uint64_t skip_first = skip ? std::strtoull(skip, nullptr, 10) : 1;
    static const std::uint64_t skip_last = skip && std::strchr(skip, ',') ? std::strtoull(std::strchr(skip, ',') + 1, nullptr, 10) : skip_first;
    const std::uint64_t n = g_number++;
    if (static const char *vd = std::getenv("PS2_DUMP_VU1AT"); vd && std::strchr(vd, ',') && n == std::strtoull(vd, nullptr, 10)) ps2::vu::trace_dump(std::strchr(vd, ',') + 1);
    static const char *dump_at = std::getenv("PS2_DUMP_TEXAT");
    if (dump_at && n == std::strtoull(dump_at, nullptr, 10)) dump_texture(s, s.prmodecont & 1u ? s.prim : (s.prim & 7u) | (s.prmode & ~7ull), dump_at);
    raster::g_probe = raster::Probe{std::getenv("PS2_TRACE_PIXEL") != nullptr, g_frame, n};
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < needed; ++i) {
        const int x = (static_cast<int>(s.queue[i].x) - ofx) >> 4, y = (static_cast<int>(s.queue[i].y) - ofy) >> 4;
        x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
    if (static const char *tv = std::getenv("PS2_TRACE_VERTS"); tv && n >= std::strtoull(tv, nullptr, 10) && n <= (std::strchr(tv, ',') ? std::strtoull(std::strchr(tv, ',') + 1, nullptr, 10) : ~0ull)) {
        std::fprintf(stderr, "[gs-vert] f%llu #%llu", static_cast<unsigned long long>(g_frame), static_cast<unsigned long long>(n));
        for (int i = 0; i < needed; ++i) {
            const Vertex &v = s.queue[i];
            std::fprintf(stderr, " | %.3f %.3f %u %.5f %.5f %.5f uv %.2f %.2f rgba %02X%02X%02X%02X", (static_cast<int>(v.x) - ofx) / 16.0, (static_cast<int>(v.y) - ofy) / 16.0, v.z, v.s, v.t,
                         v.q, v.u / 16.0, v.v / 16.0, static_cast<unsigned>(v.r), static_cast<unsigned>(v.g), static_cast<unsigned>(v.b), static_cast<unsigned>(v.a));
        }
        std::fprintf(stderr, "\n");
    }
    std::string state = registers(s, attr);
    {
        char tail[80];
        std::snprintf(tail, sizeof tail, "| ofs %.4g,%.4g | path %d | vu1pc %X ", ofx / 16.0, ofy / 16.0, g_path, ps2::vu::g_trace_vu1_pc);
        state += tail;
    }
    if (g_count && state == g_state && n == g_first + g_count) {
        ++g_count;
        g_x0 = std::min(g_x0, x0), g_y0 = std::min(g_y0, y0), g_x1 = std::max(g_x1, x1), g_y1 = std::max(g_y1, y1);
    } else {
        flush();
        g_state.swap(state);
        g_first = n, g_count = 1, g_line_frame = g_frame;
        g_x0 = x0, g_y0 = y0, g_x1 = x1, g_y1 = y1;
        g_vertices.clear();
        for (int i = 0; i < needed; ++i) {
            const Vertex &v = s.queue[i];
            char text[192];
            std::snprintf(text, sizeof text, "v%d %.4g,%.4g z %X rgba %02X%02X%02X%02X stq %.4g,%.4g,%.9g uv %.4g,%.4g ", i, (static_cast<int>(v.x) - ofx) / 16.0,
                          (static_cast<int>(v.y) - ofy) / 16.0, v.z, v.r, v.g, v.b, v.a, v.s, v.t, v.q, v.u / 16.0, v.v / 16.0);
            g_vertices += text;
        }
    }
    return n >= first && n <= last && !(skip && n >= skip_first && n <= skip_last);
}

void transfer(const State &s, std::uint64_t dir) {
    if (!traced(g_frame)) [[likely]] return;
    flush();
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    const std::uint64_t b = s.bitbltbuf;
    std::fprintf(stderr, "[gs-xfer] f%llu after #%llu dir %llu | src bp %llX bw %llu psm %02llX at %llu,%llu | dst bp %llX bw %llu psm %02llX at %llu,%llu | %llux%llu\n",
                 u(g_frame), u(g_number), u(dir & 3u), u(b & 0x3FFFu), u((b >> 16) & 0x3Fu), u((b >> 24) & 0x3Fu), u(s.trxpos & 0x7FFu), u((s.trxpos >> 16) & 0x7FFu),
                 u((b >> 32) & 0x3FFFu), u((b >> 48) & 0x3Fu), u((b >> 56) & 0x3Fu), u((s.trxpos >> 32) & 0x7FFu), u((s.trxpos >> 48) & 0x7FFu), u(s.trxreg & 0xFFFu),
                 u((s.trxreg >> 32) & 0xFFFu));
}

}

// Anti-blur (ps2/video.hpp): is this sprite a game's frame blend, the full-screen pass that softens the picture for a TV? Legaia 2
// ends every frame with one: a sprite over the whole frame, textured from the other display buffer (the frame shown before), drawn
// with Cv = (Cs - Cd) * FIX / 128 + Cd, FIX 0x32, and bilinear filtering with the texture 0.6 pixels larger than the frame. Only that
// shape is taken: blending ALPHA A=Cs B=Cd C=FIX D=Cd, a texture that is another buffer of the frame's own width and format, and a
// sprite over at least 9/10 of the scissor in both directions. Fades and screen flashes are untextured or come from a buffer of
// another size, so they still draw.
std::uint64_t g_blends_skipped = 0;
static bool frame_blend(const State &s) {
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    if (!(attr & 0x10u) || !(attr & 0x40u)) return false;  // TME and ABE
    const Context &c = s.ctx[(attr >> 9) & 1u];
    if ((c.alpha & 0xFFu) != 0x64u) return false;  // A=0 (Cs) B=1 (Cd) C=2 (FIX) D=1 (Cd)
    const std::uint32_t tbp = static_cast<std::uint32_t>(c.tex0) & 0x3FFFu, tbw = static_cast<std::uint32_t>(c.tex0 >> 14) & 0x3Fu,
                        tpsm = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu;
    const std::uint32_t fbp = (static_cast<std::uint32_t>(c.frame) & 0x1FFu) * 32u, fbw = static_cast<std::uint32_t>(c.frame >> 16) & 0x3Fu,
                        fpsm = static_cast<std::uint32_t>(c.frame >> 24) & 0x3Fu;
    if (tbp == fbp || tbw != fbw || tpsm != fpsm || fbw == 0) return false;
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    const int x0 = std::min(static_cast<int>(s.queue[0].x), static_cast<int>(s.queue[1].x)) - ofx, x1 = std::max(static_cast<int>(s.queue[0].x), static_cast<int>(s.queue[1].x)) - ofx;
    const int y0 = std::min(static_cast<int>(s.queue[0].y), static_cast<int>(s.queue[1].y)) - ofy, y1 = std::max(static_cast<int>(s.queue[0].y), static_cast<int>(s.queue[1].y)) - ofy;
    const int sw = (static_cast<int>((c.scissor >> 16) & 0x7FFu) - static_cast<int>(c.scissor & 0x7FFu) + 1) * 16;
    const int sh = (static_cast<int>((c.scissor >> 48) & 0x7FFu) - static_cast<int>((c.scissor >> 32) & 0x7FFu) + 1) * 16;
    return sw > 0 && sh > 0 && (x1 - x0) * 10 >= sw * 9 && (y1 - y0) * 10 >= sh * 9;
}

// 16:9 without a stretched UI (PS2_WIDE_UI=1, with --widescreen). A game's widescreen patch widens the 3D view, but its 2D (text,
// windows, menus, HUD) is still laid out for a 4:3 picture, so the 16:9 display stretches it by 4/3. The 2D is drawn 3/4 as wide
// instead (wide_ui_scale: (4/3) / the picture's shape), which shows it at its own shape.
//
// What is 2D, from draw traces of Legaia 2 (village dialogue, world-map menu, field HUD, save list): no fog (FGE), one depth for the
// whole primitive, whatever its value (windows 0, bars 1, menu panels 2, digits 0xFFFFFE, text 0xFFFFFF), and a flat texture
// (Q = 1 on every vertex, or FST) or none. The 3D has fog or a depth per vertex, and Q far below 1 (perspective). Only primitives
// drawn into a display buffer count, not those into a texture the game draws for later.
//
// Where the 2D goes, element by element, not primitive by primitive (which pulled panels and their digits apart): a run is the 2D
// drawn with one set of registers in a row (a panel's background strip, its frame, a line of text); at the end of each picture the
// runs that overlap are joined into elements, and each run's element decides where that run goes in the next picture:
//   - a run over the whole width stays as it is (the world map's bars, a banner across the screen, a full-screen fade);
//   - an element no wider than half the picture that touches one side keeps that side (Legaia 2's "Skill GET" bar runs out at the
//     right edge); a wider one goes to the middle (the save list's cursor hand pokes out past the left edge);
//   - any other element moves toward the middle, as one piece.
// A run is known again by its registers and where it starts; one never seen in the last picture moves toward the middle. A single
// textured primitive over the whole picture without blending (a logo screen) is drawn 4:3 between black sides.
namespace wideui {
struct Run {
    std::uint64_t key;
    int x0, x1, y0, y1;  // in pixels of the frame buffer
    int width;           // the frame buffer's width in pixels
    int bottom;          // the scissor's last line + 1 (the picture's height, when the scissor is the whole picture)
    bool art = false;    // textured and blended: a picture with see-through parts (the title's logo and copyright lines), not a fade or a panel
    bool textured = false;
};
struct Element {
    int x0, x1, y0, y1;
    std::int8_t anchor;
};
std::vector<Run> g_runs;                              // this picture's
std::unordered_map<std::uint64_t, std::int8_t> g_anchor;  // last picture's: -1 left side, 0 middle, 1 right side, 2 as it is
std::vector<Element> g_elements;                      // last picture's, for a run not known by its key (a text texture that moves)
std::uint32_t g_run_generation = ~0u;
int g_run = -1;
std::int8_t g_run_anchor = 0;
// A logo screen (anchor 3): the picture is one textured run over the whole of it and nothing else but untextured fills (Legaia 2's
// Sony, Fresh Games and Prokion screens: the 640x448 logo texture drawn as two triangles). It is drawn 4:3 in the middle, and the sides
// are filled with the picture's own outer column of texels stretched across them, so the logo's background runs on to the window's
// edges, fades included. The title's red background is drawn the same way but has its logo and menu over it: it stays full width.
bool g_logo_fill = false;              // the primitive just squeezed is a logo screen's: draw_queue fills the sides
std::uint64_t g_logo_left = 0, g_logo_right = 0;  // the scissors of the two sides

// The end of a picture (each vertical blank, on the thread that draws): join the runs into elements and choose where each goes.
void frame_end() {
    g_anchor.clear();
    const std::size_t n = g_runs.size();
    std::vector<int> parent(n);
    for (std::size_t i = 0; i < n; ++i) parent[i] = static_cast<int>(i);
    const auto find = [&](int i) { while (parent[i] != i) i = parent[i] = parent[parent[i]]; return i; };
    // a run over the whole width stays as it is (a fade, a full-screen panel, a bar along the top or bottom edge); a thin one away from
    // those edges is a banner laid out for the 4:3 picture (the battle's "SELECT CHARACTER ACTION" strip, y 13-29) and moves with the rest
    const auto full = [](const Run &r) {
        const bool thin = (r.y1 - r.y0) * 5 <= r.bottom, edge = r.y0 <= 4 || r.y1 >= r.bottom - 4;
        // a tall see-through picture across the width is art laid out for 4:3 (Legaia 2's title logo and copyright lines): it moves in
        const bool art = r.art && !thin && (r.y1 - r.y0) * 10 < r.bottom * 9;
        return (r.x1 - r.x0) * 10 >= r.width * 9 && (!thin || edge) && !art;
    };
    int logo = -1;
    {
        int textured = 0;
        bool all_full = n > 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Run &run = g_runs[i];
            if ((run.x1 - run.x0) * 10 < run.width * 9 || (run.y1 - run.y0) * 10 < run.bottom * 9) all_full = false;
            if (run.textured) ++textured, logo = static_cast<int>(i);
        }
        if (!all_full || textured != 1) logo = -1;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (full(g_runs[i])) continue;
        for (std::size_t j = i + 1; j < n; ++j)
            if (!full(g_runs[j]) && g_runs[i].x0 <= g_runs[j].x1 && g_runs[j].x0 <= g_runs[i].x1 && g_runs[i].y0 <= g_runs[j].y1 && g_runs[j].y0 <= g_runs[i].y1)
                parent[find(static_cast<int>(j))] = find(static_cast<int>(i));
    }
    std::vector<int> lo(n, 1 << 30), hi(n, -(1 << 30)), top(n, 1 << 30), low(n, -(1 << 30)), side_lo(n, 1 << 30), side_hi(n, -(1 << 30));
    int height = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const int r = find(static_cast<int>(i));
        const Run &run = g_runs[i];
        lo[r] = std::min(lo[r], run.x0), hi[r] = std::max(hi[r], run.x1);
        // which side an element touches leaves out a small piece (under 64 pixels) that pokes out past the edge: the hand cursor, x -12..40 next
        // to the battle's leftmost enemy name, would pin that name box to the left edge while the others move in (a bar that runs out
        // at the edge, like Skill GET, does so with a large run)
        if (!((run.x0 < 0 || run.x1 > run.width) && run.x1 - run.x0 < 64)) side_lo[r] = std::min(side_lo[r], run.x0), side_hi[r] = std::max(side_hi[r], run.x1);
        top[r] = std::min(top[r], g_runs[i].y0), low[r] = std::max(low[r], g_runs[i].y1);
        height = std::max(height, g_runs[i].bottom);
    }
    g_elements.clear();
    // PS2_WIDE_UI_LOG=<frame>: the runs of that picture, the element each joined and where it goes (to see why a screen looks wrong)
    static const std::uint64_t log_frame = std::strtoull(os::env("PS2_WIDE_UI_LOG").c_str(), nullptr, 10);
    const bool log = log_frame && trace::g_frame == log_frame;
    for (std::size_t i = 0; i < n; ++i) {
        const Run &run = g_runs[i];
        const int r = find(static_cast<int>(i));
        // only a narrow element keeps its side (a bar that runs out at the edge, Skill GET at 35 % of the width); a wider one that merely
        // reaches it goes to the middle like the rest: the save list, whose cursor hand pokes out past the left edge, and the battle's
        // Arts list, half the width at the right edge, which belongs beside the command buttons in the middle
        const bool narrow = (hi[r] - lo[r]) * 5 <= run.width * 2;
        const bool left = narrow && side_lo[r] <= 4, right = narrow && side_hi[r] >= run.width - 4;
        // a thin bar across the whole width at the very top or bottom of the picture (the world map's) keeps its width: its pieces stay,
        // its text and icons move with the rest. A piece is a tile of the bar: the world map's bars are columns of three tiles (border,
        // body, border) with the same left and right ends, which a line of text never shares exactly with another run.
        const bool bar = (hi[r] - lo[r]) * 10 >= run.width * 9 && (low[r] - top[r]) * 5 <= height && (top[r] <= 4 || low[r] >= height - 4);
        bool piece = false;
        if (bar)
            for (std::size_t j = 0; j < n && !piece; ++j)
                piece = j != i && find(static_cast<int>(j)) == r && g_runs[j].x0 == run.x0 && g_runs[j].x1 == run.x1 && g_runs[j].y0 != run.y0;
        g_anchor[run.key] = static_cast<int>(i) == logo ? 3 : full(run) || piece ? 2 : left && !right ? -1 : right && !left ? 1 : 0;
        if (static_cast<int>(i) == r && !full(run)) g_elements.push_back(Element{lo[r], hi[r], top[r], low[r], static_cast<std::int8_t>(left && !right ? -1 : right && !left ? 1 : 0)});
        if (log)
            std::fprintf(stderr, "[wide-ui] run %zu x %d-%d y %d-%d element %d (x %d-%d y %d-%d, picture height %d): %s\n", i, run.x0, run.x1, run.y0,
                         run.y1, r, lo[r], hi[r], top[r], low[r], height,
                         g_anchor[run.key] == 3 ? "logo screen, 4:3 with filled sides" : g_anchor[run.key] == 2 ? "as it is" : g_anchor[run.key] < 0 ? "left side" : g_anchor[run.key] > 0 ? "right side" : "middle");
    }
    g_runs.clear();
    g_run_generation = ~0u;
    g_run = -1;
}
}  // namespace wideui

std::atomic<std::uint32_t> g_shown_page[2] = {~0u, ~0u};  // the last two different DISPFB pages (2048 words): the display buffers
static void note_shown_page(std::uint64_t dispfb) {
    const std::uint32_t page = static_cast<std::uint32_t>(dispfb) & 0x1FFu;
    if (page == g_shown_page[0].load(std::memory_order_relaxed)) return;
    g_shown_page[1].store(g_shown_page[0].load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_shown_page[0].store(page, std::memory_order_relaxed);
}
static float wide_ui_scale() { return (4.0f / 3.0f) / ps2::display_aspect(); }
static bool wide_ui_on() {
    static const bool on = os::env("PS2_WIDE_UI") == "1";  // read on first use, after switches.txt and a standalone game's settings
    return on;
}
std::uint64_t g_wide_ui_moved = 0;
static bool wide_ui_squeeze(const State &s, int needed, Vertex *out, std::uint64_t &scissor) {
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    if (attr & 0x20u) return false;  // FGE: the 3D world
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const std::uint32_t page = static_cast<std::uint32_t>(c.frame) & 0x1FFu;
    if (page != g_shown_page[0].load(std::memory_order_relaxed) && page != g_shown_page[1].load(std::memory_order_relaxed)) return false;
    for (int i = 1; i < needed; ++i)
        if (s.queue[i].z != s.queue[0].z) return false;
    // textured with S, T, Q: flat only when Q is 1 everywhere (no perspective). Close to 1 counts: Legaia 2's item target list draws its
    // HP/MP labels, slashes and portraits with Q 1.00001431 (a division in the game's own code), and left out they stayed while their
    // digits (Q exactly 1) moved in over them. Perspective in the 3D is far from 1, and its depth differs per vertex anyway.
    if ((attr & 0x10u) && !(attr & 0x100u))
        for (int i = 0; i < needed; ++i)
            if (std::fabs(s.queue[i].q - 1.0f) > 1.0f / 1024.0f) return false;
    if ((attr & 7u) == 6u && frame_blend(s)) return false;
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu);
    const int sy0 = static_cast<int>((c.scissor >> 32) & 0x7FFu), sy1 = static_cast<int>((c.scissor >> 48) & 0x7FFu);
    // the picture's width and middle come from the frame buffer, not from the scissor: Legaia 2's menus set the scissor to the window
    // they draw, and that window must still move with its text
    const int fw = static_cast<int>((c.frame >> 16) & 0x3Fu) * 64 * 16, sh = (sy1 - sy0 + 1) * 16;
    if (fw <= 0 || sh <= 0) return false;
    int x0 = 1 << 30, x1 = -(1 << 30), y0 = 1 << 30, y1 = -(1 << 30);
    for (int i = 0; i < needed; ++i) {
        x0 = std::min(x0, static_cast<int>(s.queue[i].x)), x1 = std::max(x1, static_cast<int>(s.queue[i].x));
        y0 = std::min(y0, static_cast<int>(s.queue[i].y)), y1 = std::max(y1, static_cast<int>(s.queue[i].y));
    }
    // the run this primitive belongs to: a new one when registers other than a vertex's were written since the last 2D primitive
    using namespace wideui;
    if (g_ui_generation != g_run_generation || g_run < 0) {
        g_run_generation = g_ui_generation;
        // where it starts, in 16-pixel steps (the GS counts 16 to a pixel), and the size of its first primitive, in 2-pixel steps: a bar
        // that bobs by a pixel (Skill GET) is the same run, the 4-pixel border strip on top of a 14-pixel bar piece is another
        const std::uint64_t size = (static_cast<std::uint64_t>(((x1 - x0) >> 5) & 0x3FFu) << 10) | static_cast<std::uint64_t>(((y1 - y0) >> 5) & 0x3FFu);
        const std::uint64_t key = (c.tex0 * 0x9E3779B97F4A7C15ull) ^ (attr << 40) ^ (static_cast<std::uint64_t>(((x0 - ofx) >> 8) & 0xFFFu) << 20) ^
                                  static_cast<std::uint64_t>(((y0 - static_cast<int>((c.xyoffset >> 32) & 0xFFFFu)) >> 8) & 0xFFFFFu) ^ (size * 0xC2B2AE3D27D4EB4Full);
        g_runs.push_back(Run{key, 1 << 30, -(1 << 30), 1 << 30, -(1 << 30), fw / 16, static_cast<int>((c.scissor >> 48) & 0x7FFu) + 1, (attr & 0x50u) == 0x50u,
                                (attr & 0x10u) != 0});
        g_run = static_cast<int>(g_runs.size()) - 1;
        const auto known = g_anchor.find(key);
        g_run_anchor = 0;
        if (known != g_anchor.end()) g_run_anchor = known->second;
        else {  // not known by its key (Legaia 2's Arts list draws its words from a text texture that moves): the element it starts in
            const int px = (x0 - ofx) / 16, py = (y0 - static_cast<int>((c.xyoffset >> 32) & 0xFFFFu)) / 16;
            for (const Element &e : g_elements)
                if (px >= e.x0 && px <= e.x1 && py >= e.y0 && py <= e.y1) {
                    g_run_anchor = e.anchor;
                    break;
                }
        }
    }
    Run &run = g_runs[static_cast<std::size_t>(g_run)];
    const int ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    run.x0 = std::min(run.x0, (x0 - ofx) / 16), run.x1 = std::max(run.x1, (x1 - ofx) / 16);
    run.y0 = std::min(run.y0, (y0 - ofy) / 16), run.y1 = std::max(run.y1, (y1 - ofy) / 16);
    if (g_run_anchor == 2) return false;
    // a primitive over the whole width stays, except a thin banner away from the top and bottom edges (as in frame_end's `full`)
    const int py0 = (y0 - ofy) / 16, py1 = (y1 - ofy) / 16, lines = sh / 16;
    const bool banner = (py1 - py0) * 5 <= lines && py0 > 4 && py1 < lines - 4;
    const bool art = (attr & 0x50u) == 0x50u && (py1 - py0) * 5 > lines && (y1 - y0) * 10 < sh * 9;  // as in frame_end's `full`
    if (g_run_anchor != 3 && (x1 - x0) * 10 >= fw * 9 && !banner && !art && (!(attr & 0x10u) || (attr & 0x40u) || (y1 - y0) * 10 < sh * 9)) return false;
    const float scale = wide_ui_scale();
    const int edge = g_run_anchor < 0 ? ofx : g_run_anchor == 1 ? ofx + fw : ofx + fw / 2;  // (3, a logo screen: the middle)
    for (int i = 0; i < needed; ++i) {
        out[i] = s.queue[i];
        out[i].x = static_cast<std::uint32_t>(std::clamp(edge + static_cast<int>(std::lround((static_cast<int>(s.queue[i].x) - edge) * scale)), 0, 0xFFFF));
    }
    // A sprite cut from a font or icon texture, drawn narrower than it was made: a bilinear read at its sides reached into the next
    // glyph (a dot after Legaia 2's HUD digits). Its horizontal texture range is pulled in by half a texel each side: U in 12.4 (FST),
    // or S, which counts the texture's width (TEX0 TW) as 1 (Legaia 2's digits are S, T, Q = 1).
    // Only for a sprite the game reads bilinearly (TEX1 MMAG): read nearest, there is no next glyph to reach, and the pull-in cut half of
    // a stroke at the side of the cell away (the left of an L or M, the right of a D in Legaia 2's menus at 21:9).
    if ((attr & 7u) == 6u && (attr & 0x10u) && needed == 2 && ((c.tex1 >> 5) & 1u)) {
        if (attr & 0x100u) {
            Vertex &a = out[0].u <= out[1].u ? out[0] : out[1], &b = out[0].u <= out[1].u ? out[1] : out[0];
            if (b.u - a.u > 16) a.u += 8, b.u -= 8;  // 12.4: 8 is half a texel
        } else {
            const float half = 0.5f / static_cast<float>(1u << ((c.tex0 >> 26) & 0xFu));
            Vertex &a = out[0].s <= out[1].s ? out[0] : out[1], &b = out[0].s <= out[1].s ? out[1] : out[0];
            if (b.s - a.s > 4.0f * half) a.s += half, b.s -= half;
        }
    }
    // the scissor moves with it: Legaia 2 sets it to the panel it draws, and the panel's digits must not be cut off where it was
    const int edge_px = (edge - ofx) / 16;
    // rounded outward exactly (rounded to the nearest, the last digit of a panel was cut off at some window shapes; a pixel more showed
    // a sliver of what the game keeps clipped at the panel's edge)
    const int sx0 = static_cast<int>(c.scissor & 0x7FFu), sx1 = static_cast<int>((c.scissor >> 16) & 0x7FFu);
    const int nx0 = std::clamp(edge_px + static_cast<int>(std::floor((sx0 - edge_px) * scale)), 0, 2047);
    const int nx1 = std::clamp(edge_px + static_cast<int>(std::ceil((sx1 + 1 - edge_px) * scale)) - 1, nx0, 2047);
    scissor = (c.scissor & ~0x07FF07FFull) | static_cast<std::uint64_t>(nx0) | (static_cast<std::uint64_t>(nx1) << 16);
    g_logo_fill = g_run_anchor == 3 && (attr & 0x100u) && needed >= 2;
    if (g_logo_fill) {
        g_logo_left = nx0 > sx0 ? (c.scissor & ~0x07FF07FFull) | static_cast<std::uint64_t>(sx0) | (static_cast<std::uint64_t>(nx0 - 1) << 16) : 0;
        g_logo_right = nx1 < sx1 ? (c.scissor & ~0x07FF07FFull) | static_cast<std::uint64_t>(nx1 + 1) | (static_cast<std::uint64_t>(sx1) << 16) : 0;
    }
    if (!g_wide_ui_moved++) std::fprintf(stderr, "[gs] 16:9 UI: 2D drawn %.3f as wide, element by element (PS2_WIDE_UI)\n", scale);
    return true;
}

// The title menu's extra line (ps2::title_extra, PS2_TITLE_EXTRA): the menu's rows and cursor are sprites cut from one texture at known
// U, V (texel units, FST): the rows start at row U, the cursor at cursor U, V. Their places are noted for the host, and while the extra line
// is selected the cursor is left out (it would point at the row the game still has selected).
static void draw_queue(State &s, int needed);
namespace feed {  // another renderer draws (backend.hpp): below, after kick()
void read_memory();
void shape(State &s, int needed);
void load_palette(std::uint64_t tex0);
}

namespace titlemenu {
struct Glyph {
    int u, v, w;  // a letter of the menu's texture: its left texel, the top of its row, its width (the rows are as high as the menu's)
    int advance;  // how far the next letter starts: the width less the outline it shares with the next one, as in the game's words
};
struct Config {
    bool on = false;
    int cursor_u = 0, cursor_v = 0, row_u = 0;
    std::vector<Glyph> text;  // PS2_TITLE_EXTRA_TEXT: the extra row's letters, cut from the menu's own texture (u:v:w ...)
};
const Config &config() {
    static const Config c = [] {
        Config c;
        unsigned addr = 0, value = 0;
        if (const char *spec = std::getenv("PS2_TITLE_EXTRA"))
            c.on = std::sscanf(spec, "%x,%u,%d,%d,%d", &addr, &value, &c.cursor_u, &c.cursor_v, &c.row_u) == 5;
        if (const char *text = std::getenv("PS2_TITLE_EXTRA_TEXT")) {
            std::istringstream in(text);
            for (std::string word; in >> word;) {
                Glyph g{};
                const int got = std::sscanf(word.c_str(), "%d:%d:%d:%d", &g.u, &g.v, &g.w, &g.advance);
                if (got < 4) g.advance = g.w;
                if (got >= 3) c.text.push_back(g);
            }
        }
        return c;
    }();
    return c;
}
std::mutex g_lock;
TitleMenuSeen g_seen, g_now;  // the last whole picture's, and the one being drawn
std::atomic<bool> g_show{false}, g_selected{false};  // from the pad side (system.cpp title): the menu is up, the extra row is chosen
// The extra row was confirmed: the game's own rows fade out (g_fade, 128 down to 0) and the cursor goes, as the game does with the row
// it keeps when CONTINUE is chosen (system.cpp title, ps2::title_extra_back)
std::atomic<int> g_fade{128};
std::atomic<bool> g_leaving{false};
std::vector<std::uint32_t> g_word;  // the extra row's word (title_extra_word): RGBA, texels of the menu's texture, as high as its rows
int g_word_w = 0, g_word_h = 0;
int g_word_left = 0;  // where its first column goes: texels right of the row's left edge
void build_word(int band);
// The title menu's texture, read back from graphics memory (RGBA, the GS's 0x80 alpha as 255) the first time a row of it is drawn: the
// extra row's word is made from its letters (title_extra_word)
std::vector<std::uint32_t> g_tex;
int g_tex_w = 0, g_tex_h = 0;
std::uint64_t g_tex0 = 0;
void read_texture(std::uint64_t tex0, std::uint64_t texclut_reg) {
    if (tex0 == g_tex0 && !g_tex.empty()) return;
    if (backend_on()) feed::read_memory();
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) gpu::download(g_memory);  // the uploads are the GPU's: its graphics memory read back, once
#endif
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0 & 0x3FFFu), tbw = static_cast<std::uint32_t>((tex0 >> 14) & 0x3Fu), psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
    const int w = 1 << ((tex0 >> 26) & 0xFu), h = 1 << ((tex0 >> 30) & 0xFu);
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu, cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
    const std::uint32_t csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u, csa = static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu;
    const bool eight = psm == PSMT8 || psm == PSMT8H, four = psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH;
    const auto colour = [&](std::uint32_t raw, bool sixteen) -> std::uint32_t {
        if (!sixteen) return raw;
        const std::uint32_t r = (raw & 31u) << 3, g = ((raw >> 5) & 31u) << 3, b = ((raw >> 10) & 31u) << 3, a = raw & 0x8000u ? 0x80u : 0u;
        return r | g << 8 | b << 16 | a << 24;
    };
    std::uint32_t clut[256] = {};
    if (eight || four) {
        const std::uint32_t entries = eight ? 256u : 16u, cfmt = cpsm == 0 ? PSMCT32 : cpsm;
        const bool sixteen = cfmt != PSMCT32;
        for (std::uint32_t i = 0; i < entries; ++i) {
            std::uint32_t x, y, bw = 1;
            if (csm) {
                const std::uint32_t texclut = static_cast<std::uint32_t>(texclut_reg);
                bw = texclut & 0x3Fu, x = ((texclut >> 6) & 0x3Fu) * 16 + i, y = (texclut >> 12) & 0x3FFu;
            } else if (eight) {
                const std::uint32_t j = (i & ~0x18u) | ((i & 0x08u) << 1) | ((i & 0x10u) >> 1);
                x = j & 15u, y = j >> 4;
            } else {  // a 16-colour palette: 8 x 2, csa picks which of the 8 x 2 blocks
                x = (i & 7u) + (csa % 2) * 8, y = (i >> 3) + (csa / 2) * 2;
            }
            clut[i] = colour(read_pixel(cfmt, cbp, bw, x, y), sixteen);
        }
    }
    g_tex.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::uint32_t v = read_pixel(psm, tbp, tbw, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
            std::uint32_t k = eight || four ? clut[v & (eight ? 0xFFu : 0xFu)] : colour(v, psm == PSMCT16 || psm == PSMCT16S);
            const std::uint32_t a = std::min<std::uint32_t>(k >> 24, 0x80u) * 255 / 0x80;
            g_tex[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = (k & 0xFFFFFFu) | a << 24;
        }
    g_tex_w = w, g_tex_h = h, g_tex0 = tex0;
    g_word.clear();
    std::fprintf(stderr, "[title] the menu's texture read: %dx%d tbp %X tbw %u psm %X cbp %X cpsm %X csm %u csa %u\n", w, h, tbp, tbw, psm, cbp, cpsm, csm, csa);
    if (const char *dump = std::getenv("PS2_TITLE_TEX_DUMP")) {  // a PAM picture of it, with its alpha
        if (std::FILE *f = os::open(dump, "wb")) {
            std::fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", w, h);
            std::fwrite(g_tex.data(), 4, g_tex.size(), f);
            std::fclose(f);
        }
    }
}
int g_row_fade_now = 128;  // the fade of the shape kick() is drawing (a row of the game's), applied to its vertex alpha there
bool g_extra_due = false, g_extra_drawn = false;    // the extra row is drawn right after the game's last row, once a picture
Vertex g_cursor_colour{};                              // the game's cursor's vertex colour (it blinks), for the one drawn on the extra row
// a sprite of the title menu's texture: false to leave it out
bool sprite(const State &s, int needed, int &lift_by) {
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    if (!(attr & 0x10u) || !(attr & 0x100u)) return true;  // textured, with UV
    const Context &c = s.ctx[(attr >> 9) & 1u];
    // a sprite, or one of the two triangles a quad is drawn with (the title menu's are): the box of its vertices and texels
    int u0 = 1 << 30, u1 = -1, v0 = 1 << 30, x0 = 1 << 30, y0 = 1 << 30, y1 = -(1 << 30);
    for (int i = 0; i < needed; ++i) {
        u0 = std::min(u0, static_cast<int>(s.queue[i].u)), u1 = std::max(u1, static_cast<int>(s.queue[i].u));
        v0 = std::min(v0, static_cast<int>(s.queue[i].v));
        x0 = std::min(x0, static_cast<int>(s.queue[i].x)), y0 = std::min(y0, static_cast<int>(s.queue[i].y)), y1 = std::max(y1, static_cast<int>(s.queue[i].y));
    }
    const int h = (y1 - y0) / 16;
    u0 /= 16, v0 /= 16, x0 = (x0 - static_cast<int>(c.xyoffset & 0xFFFFu)) / 16, y0 = (y0 - static_cast<int>((c.xyoffset >> 32) & 0xFFFFu)) / 16;
    const Config &cfg = config();
    // with the extra row the game's menu moves up half a row, so the three rows fit where its two were (Legaia 2's copyright text starts
    // right below CONTINUE); the places noted are the game's own
    const auto lift = [&] {
        if (g_show.load(std::memory_order_relaxed) && g_seen.last_row_y > g_seen.first_row_y) lift_by = (g_seen.last_row_y - g_seen.first_row_y) / 2;
    };
    if (u0 == cfg.cursor_u && v0 == cfg.cursor_v) {
        std::lock_guard<std::mutex> hold(g_lock);
        g_now.frame = trace::g_frame + 1, g_now.cursor_y = y0, g_now.cursor_x = x0;
        g_cursor_colour = s.queue[0];
        lift();
        return !g_selected.load(std::memory_order_relaxed) && !g_leaving.load(std::memory_order_relaxed);
    }
    if (u0 == cfg.row_u && (u1 / 16 - u0) > 64) {  // a row: wider than the cursor
        std::lock_guard<std::mutex> hold(g_lock);
        if (c.tex0 != g_tex0 && !cfg.text.empty()) read_texture(c.tex0, s.texclut);  // now: the game puts other art in the same place later in the picture
        // texels per line, from the row's own top and bottom vertex (Legaia 2 draws its 32-texel rows into 16-line fields)
        int top = 0, bottom = 0;
        for (int i = 1; i < needed; ++i) {
            if (s.queue[i].y < s.queue[top].y) top = i;
            if (s.queue[i].y > s.queue[bottom].y) bottom = i;
        }
        const int dy = static_cast<int>(s.queue[bottom].y) - static_cast<int>(s.queue[top].y);
        const int texels = dy > 0 ? (static_cast<int>(s.queue[bottom].v) - static_cast<int>(s.queue[top].v)) * h / dy : h;
        if (y0 > g_now.last_row_y) g_now.last_row_y = y0, g_now.row_x = x0, g_now.row_height = h;
        if (static_cast<int>(s.queue[0].a) >= g_now.row_alpha || g_now.rows == 0) g_now.row_alpha = s.queue[0].a, g_now.row_grey = s.queue[0].r;
        {
            int i = 0;
            while (i < g_now.rows && g_now.row_y[i] != y0) ++i;
            if (i == g_now.rows && i < 8) g_now.row_y[i] = y0, g_now.row_a[i] = 0, ++g_now.rows;
            if (i < 8) g_now.row_a[i] = std::max(g_now.row_a[i], static_cast<int>(s.queue[0].a));
        }
        if (y0 >= g_now.last_row_y && h > 0 && texels > 0 && texels <= 4 * h) g_now.row_texels = texels;
        if (g_word.empty() && !cfg.text.empty() && texels > 0 && texels <= 4 * h) build_word(texels);
        if (g_now.first_row_y < 0 || y0 < g_now.first_row_y) g_now.first_row_y = y0;
        if (std::abs(y0 - g_seen.last_row_y) <= 1 && !g_extra_drawn && g_show.load(std::memory_order_relaxed)) g_extra_due = true;
        lift();
        // (a row faded out is still drawn, with no alpha: the extra row is drawn after the game's last one)
        g_row_fade_now = g_fade.load(std::memory_order_relaxed);
    }
    return true;
}

// The extra row, in the game's own letters: quads cut from the menu's texture, drawn with the game's last row's registers and vertex
// colours one row spacing below it, and the game's cursor before it when it is chosen. Goes through draw_queue, so the 16:9 UI moves it
// with the rest of the menu.
// The extra row's word from the game's own letters (PS2_TITLE_EXTRA_TEXT: a box around each, u:v:width, v the top of its row). A box's
// bright texels are its letter; the game's black outlines run into one another between letters, so each letter keeps the outline
// around its own strokes (the texture's, where no other letter's strokes are) and lets it fade where it reaches past that, and the
// letters are set 3 texels apart as the game's words have them.
void build_word(int band) {
    const Config &cfg = config();
    g_word.clear(), g_word_w = g_word_h = 0;
    if (cfg.text.empty() || g_tex.empty() || band <= 0) return;
    const auto texel = [&](int x, int y) -> std::uint32_t {
        if (x < 0 || y < 0 || x >= g_tex_w || y >= g_tex_h) return 0;
        return g_tex[static_cast<std::size_t>(y) * static_cast<std::size_t>(g_tex_w) + static_cast<std::size_t>(x)];
    };
    const auto bright = [&](std::uint32_t t) { return static_cast<int>(std::max({t & 0xFFu, (t >> 8) & 0xFFu, (t >> 16) & 0xFFu})); };
    constexpr int kStroke = 12, kSeed = 128, kReach = 4, kGap = 3, kFirst = 14;  // kFirst: the game's words start 14 texels into the row
    struct Letter {
        int x0, x1, v;                       // the box searched (texture texels) and its row's top
        std::vector<std::uint8_t> mine;      // over [x0 - kReach, x1 + kReach) x band: this letter's strokes
        int s0 = 1 << 30, s1 = -1;           // its strokes' left and right texels
    };
    std::vector<Letter> letters;
    for (const Glyph &g : cfg.text) {
        Letter l{g.u, g.u + g.w, g.v, {}, 1 << 30, -1};
        const int lw = l.x1 - l.x0 + 2 * kReach;
        l.mine.assign(static_cast<std::size_t>(lw) * static_cast<std::size_t>(band), 0);
        std::vector<std::pair<int, int>> todo;
        for (int y = 0; y < band; ++y)
            for (int x = l.x0; x < l.x1; ++x)
                if (bright(texel(x, l.v + y)) >= kSeed) todo.emplace_back(x, y);
        while (!todo.empty()) {  // the strokes: the bright texels joined to the box's brightest, through their soft edges
            const auto [x, y] = todo.back();
            todo.pop_back();
            if (x < l.x0 - 1 || x > l.x1 || y < 0 || y >= band) continue;
            std::uint8_t &m = l.mine[static_cast<std::size_t>(y) * static_cast<std::size_t>(lw) + static_cast<std::size_t>(x - l.x0 + kReach)];
            if (m || bright(texel(x, l.v + y)) < kStroke) continue;
            m = 1;
            l.s0 = std::min(l.s0, x), l.s1 = std::max(l.s1, x);
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if (dx || dy) todo.emplace_back(x + dx, y + dy);
        }
        if (l.s1 >= l.s0) letters.push_back(std::move(l));
    }
    if (letters.empty()) return;
    // where each letter goes in the word: its strokes kGap texels after the last one's
    std::vector<int> at(letters.size());
    int pen = kReach;
    for (std::size_t i = 0; i < letters.size(); ++i) {
        at[i] = pen - letters[i].s0;  // word column = texture column + at[i]
        pen += letters[i].s1 - letters[i].s0 + 1 + kGap;
    }
    g_word_w = pen - kGap + kReach, g_word_h = band;
    g_word_left = kFirst - kReach;
    std::vector<float> outline(static_cast<std::size_t>(g_word_w) * static_cast<std::size_t>(band), 0.0f);
    std::vector<std::uint32_t> strokes(outline.size(), 0);
    for (std::size_t i = 0; i < letters.size(); ++i) {
        const Letter &l = letters[i];
        const int lw = l.x1 - l.x0 + 2 * kReach;
        const auto is_mine = [&](int x, int y) {
            const int i2 = x - l.x0 + kReach;
            return i2 >= 0 && i2 < lw && y >= 0 && y < band && l.mine[static_cast<std::size_t>(y) * static_cast<std::size_t>(lw) + static_cast<std::size_t>(i2)];
        };
        for (int y = 0; y < band; ++y)
            for (int x = l.s0 - kReach; x <= l.s1 + kReach; ++x) {
                const int wx = x + at[i];
                if (wx < 0 || wx >= g_word_w) continue;
                const std::size_t o = static_cast<std::size_t>(y) * static_cast<std::size_t>(g_word_w) + static_cast<std::size_t>(wx);
                const std::uint32_t t = texel(x, l.v + y);
                if (is_mine(x, y)) {
                    strokes[o] = t;
                    continue;
                }
                double d = 1e9;  // to the nearest of this letter's strokes
                for (int yy = std::max(0, y - kReach); yy <= std::min(band - 1, y + kReach); ++yy)
                    for (int xx = x - kReach; xx <= x + kReach; ++xx)
                        if (is_mine(xx, yy)) d = std::min(d, std::hypot(static_cast<double>(xx - x), static_cast<double>(yy - y)));
                // the texture's own outline as far as this letter's reaches (2 texels, fading out by 3.5); another letter's strokes
                // there are outline too
                const double fade = std::clamp((3.5 - d) / 1.5, 0.0, 1.0);
                const double a = (bright(t) >= kStroke ? 1.0 : (t >> 24) / 255.0) * fade;
                outline[o] = std::max(outline[o], static_cast<float>(a));
            }
    }
    g_word.assign(outline.size(), 0);
    for (std::size_t o = 0; o < outline.size(); ++o) {
        const std::uint32_t s2 = strokes[o];
        const double sa = (s2 >> 24) / 255.0, oa = outline[o];
        const double na = sa + oa * (1 - sa);
        if (na <= 0) continue;
        const auto ch = [&](int shift) { return static_cast<std::uint32_t>(std::lround(((s2 >> shift) & 0xFFu) * sa / na)) << shift; };  // over black
        g_word[o] = ch(0) | ch(8) | ch(16) | static_cast<std::uint32_t>(std::lround(na * 255)) << 24;
    }
    std::fprintf(stderr, "[title] the extra row's word: %zu letters, %dx%d texels\n", letters.size(), g_word_w, g_word_h);
    if (const char *dump = std::getenv("PS2_TITLE_WORD_DUMP")) {
        if (std::FILE *f = os::open(dump, "wb")) {
            std::fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", g_word_w, g_word_h);
            std::fwrite(g_word.data(), 4, g_word.size(), f);
            std::fclose(f);
        }
    }
}

void draw_extra(State &s, int needed) {
    g_extra_due = false;
    g_extra_drawn = true;
    TitleMenuSeen seen;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        seen = g_seen;
    }
    if (seen.first_row_y < 0 || seen.last_row_y <= seen.first_row_y) return;
    const Config &cfg = config();
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    const int spacing = seen.last_row_y - seen.first_row_y;
    const int y = seen.last_row_y + spacing - spacing / 2, h = seen.row_height, texels = seen.row_texels;
    const Vertex saved[3] = {s.queue[0], s.queue[1], s.queue[2]};
    const auto quad = [&](int x, int u, int v, int w, const Vertex *colour = nullptr) {
        Vertex corner[4];
        for (int i = 0; i < 4; ++i) {
            corner[i] = saved[0];
            if (colour) corner[i].r = colour->r, corner[i].g = colour->g, corner[i].b = colour->b, corner[i].a = colour->a;
            const int dx = i & 1 ? w : 0;
            corner[i].x = static_cast<std::uint32_t>((x + dx) * 16 + ofx), corner[i].y = static_cast<std::uint32_t>((y + (i & 2 ? h : 0)) * 16 + ofy);
            corner[i].u = static_cast<std::uint32_t>((u + dx) * 16), corner[i].v = static_cast<std::uint32_t>((v + (i & 2 ? texels : 0)) * 16);
        }
        if (needed == 2) {  // a sprite: two corners
            s.queue[0] = corner[0], s.queue[1] = corner[3];
            draw_queue(s, 2);
        } else {  // two triangles
            s.queue[0] = corner[0], s.queue[1] = corner[1], s.queue[2] = corner[2];
            draw_queue(s, 3);
            s.queue[0] = corner[1], s.queue[1] = corner[2], s.queue[2] = corner[3];
            draw_queue(s, 3);
        }
    };
    // (the word itself is drawn by the host over the picture: title_extra_word)
    if (g_selected.load(std::memory_order_relaxed) && !g_leaving.load(std::memory_order_relaxed)) quad(seen.cursor_x, cfg.cursor_u, cfg.cursor_v, 32, &g_cursor_colour);
    s.queue[0] = saved[0], s.queue[1] = saved[1], s.queue[2] = saved[2];
}
void frame_end() {
    std::lock_guard<std::mutex> hold(g_lock);
    if (g_now.frame) {
        int most = 0;
        for (int i = 0; i < g_now.rows; ++i) most = std::max(most, g_now.row_a[i]);
        g_now.last_lit_row_y = -1;
        for (int i = 0; i < g_now.rows; ++i)  // lit: near the brightest (the game fades all its rows in and out together)
            if (g_now.row_a[i] * 4 >= most * 3) g_now.last_lit_row_y = std::max(g_now.last_lit_row_y, g_now.row_y[i]);
        g_seen = g_now;
    }
    g_now = TitleMenuSeen{};
    g_now.row_alpha = 0;
    g_extra_drawn = false;
}
}  // namespace titlemenu

// The extra row of a game's own options page (ps2/video.hpp config_row). PS2_CONFIG_ROW_LOOK says how the page is drawn: the font's
// texture (TBP, hex), the hand cursor's (hex), the first row's top line, the rows' spacing, how many rows come before the extra one, the
// top line of the row that follows them, the rows' left edge, how far left of it the hand is drawn, the help line's left edge and top
// line (Legaia 2's CONFIG: 3140,3340,41.5,13,11,185.5,56,44,192,18.5). The rows before the extra one are drawn closer together so it fits
// above the next one; with the extra row chosen the game's hand and highlight bar (left on the row above, where the game's cursor stays)
// are drawn on it, and its help line in place of the game's. Letters come from the game's own font in graphics memory, drawn with the
// registers of the game's own next row (configrow::draw_extra), and go through draw_queue so the 16:9 UI moves them with the page.
namespace configrow {
struct Look {
    bool on = false;
    std::uint32_t font = 0, hand = 0;
    int first = 0, spacing = 0, rows = 0, next = 0, left = 0, hand_left = 0, help_left = 0, help_top = 0;  // 1/16 lines and pixels
    int tight = 0;  // the spacing the rows get
    std::string word, help;
};
const Look &look() {
    static const Look l = [] {
        Look l;
        unsigned font = 0, hand = 0;
        float first = 0, spacing = 0, next = 0, help_top = 0;
        int rows = 0, left = 0, hand_left = 0, help_left = 0;
        const char *spec = std::getenv("PS2_CONFIG_ROW_LOOK");
        const char *text = std::getenv("PS2_CONFIG_ROW_TEXT");
        if (!spec || !text || !std::getenv("PS2_CONFIG_ROW")) return l;
        if (std::sscanf(spec, "%x,%x,%f,%f,%d,%f,%d,%d,%d,%f", &font, &hand, &first, &spacing, &rows, &next, &left, &hand_left, &help_left, &help_top) != 10 || rows < 1)
            return l;
        const std::string t = text;
        const std::size_t bar = t.find('|');
        l.word = t.substr(0, bar);
        if (bar != std::string::npos) l.help = t.substr(bar + 1);
        l.font = font, l.hand = hand;
        l.first = static_cast<int>(first * 16), l.spacing = static_cast<int>(spacing * 16), l.rows = rows, l.next = static_cast<int>(next * 16);
        l.left = left * 16, l.hand_left = hand_left * 16, l.help_left = help_left * 16, l.help_top = static_cast<int>(help_top * 16);
        l.tight = (l.next - l.first) / (rows + 1);
        l.on = l.tight > 0 && l.tight <= l.spacing;
        return l;
    }();
    return l;
}
// Legaia 2's menu font (sys_tmd.dat, 16x16 cells, drawn 16 wide and 8 lines high): a letter's cell, -1 when the font has none
bool glyph(char ch, int &u, int &v, bool &low) {
    static const char *const kRows[] = {
        "0123456789.-!/%+",  // V 160
        "ABCDEFGHIJKLMNOP",  // 176
        "QRSTUVWXYZ:;()\x01\x01",
        "abcdefghijklmnop",  // 208
        "qrstuvwxyz_\x01\x01?,\x27",
    };
    for (int r = 0; r < 5; ++r)
        for (int i = 0; i < 16; ++i)
            if (kRows[r][i] == ch) {
                u = i * 16, v = 160 + r * 16, low = r >= 3;
                return true;
            }
    if (ch == '&') return u = 0, v = 144, low = false, true;
    return false;
}
std::atomic<bool> g_show{false}, g_selected{false};
std::atomic<std::uint64_t> g_settled{0};  // the last picture with the page's next row where it belongs (counted in g_pictures)
std::atomic<std::uint64_t> g_pictures{1};  // pictures ended here (the GS's own count: trace::g_frame is not the game's after a state load)
bool g_now_settled = false, g_extra_drawn = false, g_extra_due = false;
bool g_help_due = false, g_help_drawn = false;  // the help line is drawn with the registers of the game's own (its window's scissor)
int g_field = 0;  // this field's offset from the page's places (0 or half a line), for what is drawn at a place of its own
bool settled() {
    const std::uint64_t at = g_settled.load(std::memory_order_relaxed);
    return g_show.load(std::memory_order_relaxed) && at && at + 3 >= g_pictures.load(std::memory_order_relaxed);
}
// a sprite of the page: false to leave it out; move_x, move_y (1/16 pixels and lines) to draw it elsewhere
bool sprite(const State &s, int needed, int &move_x, int &move_y) {
    if (needed != 2) return true;
    const Look &l = look();
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    const int x0 = std::min(static_cast<int>(s.queue[0].x), static_cast<int>(s.queue[1].x)) - ofx;
    const int x1 = std::max(static_cast<int>(s.queue[0].x), static_cast<int>(s.queue[1].x)) - ofx;
    const int y0 = std::min(static_cast<int>(s.queue[0].y), static_cast<int>(s.queue[1].y)) - ofy;
    const int y1 = std::max(static_cast<int>(s.queue[0].y), static_cast<int>(s.queue[1].y)) - ofy;
    const bool textured = attr & 0x10u;
    const std::uint32_t tbp = static_cast<std::uint32_t>(c.tex0 & 0x3FFFu);
    const bool font = textured && tbp == l.font && y1 - y0 <= 16 * 16;
    // the next row's first letter where the game puts it: the page is settled (an interlaced picture's odd field is half a line lower)
    if (font && x0 == l.left && std::abs(y0 - l.next) <= 8 && !g_extra_drawn) {
        g_field = y0 - l.next;
        g_now_settled = true;
        if (settled()) g_extra_due = true;
    }
    if (!settled()) return true;
    const bool selected = g_selected.load(std::memory_order_relaxed);
    const bool hand = textured && tbp == l.hand && x1 - x0 == 52 * 16 && y1 - y0 <= 16 * 16;
    const bool bar = !textured && x1 - x0 > 400 * 16 && y1 - y0 <= 12 * 16;
    if (font && selected && y0 < l.first - 8 * 16 && x0 >= l.help_left && !l.help.empty()) {  // the game's help line: ours in its place
        if (!g_help_drawn) g_help_due = true, g_field = (y0 - l.help_top) & 15;  // (a small letter is a whole line lower)
        return false;
    }
    if (!font && !hand && !bar && !(textured && tbp == l.hand && y1 - y0 <= 16 * 16)) return true;
    const int top = l.first - 4 * 16;
    if (y0 < top || y0 >= top + l.rows * l.spacing) return true;
    const int row = (y0 - top) / l.spacing;
    move_y = -row * (l.spacing - l.tight);
    if (selected && row == l.rows - 1 && (hand || bar)) {  // the game's cursor stays on the row above the extra one: its hand and bar go there
        move_y += l.tight;
        if (hand) move_x = (l.left - l.hand_left) - x0;
    }
    return true;
}
// the extra row in the font of the game's own next row (whose first letter is in s.queue), or its help line in place of the game's
void draw_extra(State &s, bool help = false) {
    if (help) g_help_due = false, g_help_drawn = true;
    else g_extra_due = false, g_extra_drawn = true;
    const Look &l = look();
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    const Vertex saved[2] = {s.queue[0], s.queue[1]};
    const bool selected = g_selected.load(std::memory_order_relaxed);
    const auto text = [&](const std::string &str, int x, int y, std::uint32_t rgba) {
        for (char ch : str) {
            int u = 0, v = 0;
            bool low = false;
            if (glyph(ch, u, v, low)) {
                Vertex corner[2] = {saved[0], saved[0]};
                for (int i = 0; i < 2; ++i) {
                    corner[i].r = rgba >> 24, corner[i].g = (rgba >> 16) & 0xFF, corner[i].b = (rgba >> 8) & 0xFF, corner[i].a = rgba & 0xFF;
                    corner[i].x = static_cast<std::uint32_t>(x + i * 16 * 16 + ofx);
                    corner[i].y = static_cast<std::uint32_t>(y + g_field + (low ? 16 : 0) + i * 8 * 16 + ofy);
                    corner[i].u = static_cast<std::uint32_t>((u + i * 16) * 16), corner[i].v = static_cast<std::uint32_t>((v + i * 16) * 16 + 4);
                }
                s.queue[0] = corner[0], s.queue[1] = corner[1];
                draw_queue(s, 2);
            }
            x += 10 * 16;
        }
    };
    // the game's own colours: its action rows are grey until chosen, its help line and chosen rows light
    if (help) text(l.help, l.help_left, l.help_top, 0x7878787Fu);
    else text(l.word, l.left, l.first + l.rows * l.tight, selected ? 0x7878787Fu : 0x40404040u);
    s.queue[0] = saved[0], s.queue[1] = saved[1];
}
void frame_end() {
    const std::uint64_t picture = g_pictures.fetch_add(1, std::memory_order_relaxed);
    if (g_now_settled) g_settled.store(picture, std::memory_order_relaxed);
    g_now_settled = g_extra_drawn = g_extra_due = g_help_due = g_help_drawn = false;
}
}  // namespace configrow

void config_row_state(bool shown, bool selected) {
    configrow::g_show.store(shown, std::memory_order_relaxed);
    configrow::g_selected.store(selected, std::memory_order_relaxed);
}
bool config_row_seen() {
    const std::uint64_t at = configrow::g_settled.load(std::memory_order_relaxed);
    return at && at + 8 >= configrow::g_pictures.load(std::memory_order_relaxed);
}

// The battle's Switch Party button (Settings > Gameplay > Party switching), drawn by the GS as one of the game's own command boxes.
namespace battlebtn {
// The game's command boxes (UP/LEFT/RIGHT/DOWN, ATTACK/ITEM/GUARD/ORIGIN): two shaded parallelogram strips (a darkening pass, then
// purple fading to the right; z 0xFFFFFD, 16 lines high, the top 24 pixels right of the bottom), the yellow underline (sprites of
// texture 0x3380, z 0xFFFFFE, 8 lines from the top, from 8 pixels in to 30 short of the right) and white letters in the menu font
// (sprites, z 0xFFFFFF). The strips mostly take the packed strip path past kick(), so a box is found by its underline; ours is the
// page's last box again (the one last in the picture before), a row lower and widened to both sides as the label needs: its two passes drawn as
// the game's (same corners, colours and blending), its underline pieces, and the label in the game's font, right after the first
// letter of that box with the registers the game drew it with.
std::mutex g_lock;
std::string g_text;
std::atomic<bool> g_show{false};
std::atomic<std::uint64_t> g_seen{0};
std::atomic<int> g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};  // where it was last drawn, in the game's 640x224 page
struct Piece {
    Vertex v[2];
    std::uint64_t prim, prmode, prmodecont;
    Context ctx[2];
};
std::vector<Piece> g_line;         // the underline pieces of the box being drawn
int g_boxes = 0;
int g_uy0 = -1, g_ux0 = 0, g_ux1 = 0;  // the box's underline (1/16, without the offset)
int g_last_y = -1, g_prev_last_y = -1, g_prev_boxes = 0;
int g_gap = 0, g_prev_gap = 0;     // the smallest step down between two rows of boxes (1/16), this picture and the one before
bool g_done = false, g_due = false, g_letter = false;
Piece g_first{};                   // the first letter of the box
constexpr int kRow = 24;           // lines lower than the last box when the page's own row step was not seen (the game's is 24)
void replay(State &s) {
    g_done = true;
    std::string text;
    {
        std::lock_guard hold(g_lock);
        text = g_text;
    }
    if (g_line.empty() || text.empty()) return;
    const int width = (static_cast<int>(text.size()) - 1) * 10 + 16;
    const int bx0 = g_ux0 - 8 * 16, bx1 = g_ux1 + 30 * 16, by0 = g_uy0 - 8 * 16, by1 = by0 + 16 * 16;
    const int half = std::max(0, (width + 2 * 40) * 16 - (bx1 - bx0)) / 2, mid = (bx0 + bx1) / 2;  // wider by `half` on each side, so it stays under the others
    const int down = g_prev_gap >= 16 * 16 && g_prev_gap <= 40 * 16 ? g_prev_gap : kRow * 16;  // one of the page's own rows lower
    const std::uint64_t prim = s.prim, prmode = s.prmode, prmodecont = s.prmodecont;
    const Context ctx0 = s.ctx[0], ctx1 = s.ctx[1];
    const Vertex q[3] = {s.queue[0], s.queue[1], s.queue[2]};
    const Piece &l = g_first;
    std::uint64_t attr = l.prim;
    if (!(l.prmodecont & 1u)) attr = (l.prim & 7u) | (l.prmode & ~7ull);
    const int c = static_cast<int>((attr >> 9) & 1u);
    const int ofx = static_cast<int>(l.ctx[c].xyoffset & 0xFFFFu), ofy = static_cast<int>((l.ctx[c].xyoffset >> 32) & 0xFFFFu);
    const auto use = [&](const Piece &p) {
        s.prim = p.prim, s.prmode = p.prmode, s.prmodecont = p.prmodecont, s.ctx[0] = p.ctx[0], s.ctx[1] = p.ctx[1];
        ++g_setup_generation, ++g_ui_generation;
    };
    // the two passes: triangles of the letter's registers less the texture, blended as the game blends them
    const int X0 = bx0 - half + ofx, X1 = bx1 + half + ofx, Y0 = by0 + down + ofy, Y1 = by1 + down + ofy;
    const std::uint32_t xs[4] = {static_cast<std::uint32_t>(X0 + 24 * 16), static_cast<std::uint32_t>(X1), static_cast<std::uint32_t>(X0),
                                 static_cast<std::uint32_t>(X1 - 24 * 16)};
    const std::uint32_t ys[4] = {static_cast<std::uint32_t>(Y0), static_cast<std::uint32_t>(Y0), static_cast<std::uint32_t>(Y1),
                                 static_cast<std::uint32_t>(Y1)};
    for (int pass = 0; pass < 2; ++pass) {
        Piece p = l;
        p.prim = 3u | 0x8u | 0x40u | 0x100u | (static_cast<std::uint64_t>(c) << 9);  // triangle, Gouraud, blended, UV, the context
        p.prmodecont |= 1u;
        p.ctx[c].alpha = pass == 0 ? 0x8000000042ull : 0x8000000044ull;  // (0 - Cs) * As + Cd, then (Cs - Cd) * As + Cd
        use(p);
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            v[i] = l.v[0];
            v[i].x = xs[i], v[i].y = ys[i], v[i].z = 0xFFFFFDu;
            const bool right = i == 1 || i == 3;
            const std::uint32_t rgba = pass == 0 ? 0x80808020u : right ? 0x0C153D00u : 0x4D27C780u;
            v[i].r = rgba >> 24, v[i].g = (rgba >> 16) & 0xFF, v[i].b = (rgba >> 8) & 0xFF, v[i].a = rgba & 0xFF;
        }
        s.queue[0] = v[0], s.queue[1] = v[1], s.queue[2] = v[2];
        draw_queue(s, 3);
        s.queue[0] = v[1], s.queue[1] = v[2], s.queue[2] = v[3];
        draw_queue(s, 3);
    }
    // the underline: its ends move out with the box's, the piece across the middle stretches
    const auto palette = [&](const Piece &p) {  // its own palette (a texture of 8 or 4 bits)
        const std::uint64_t tex0 = p.ctx[c].tex0;
        const std::uint32_t psm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3Fu);
        if (psm == 0x13u || psm == 0x14u || psm == 0x1Bu || psm == 0x24u || psm == 0x2Cu) backend_on() ? feed::load_palette(tex0) : load_clut((tex0 & ~(7ull << 61)) | (1ull << 61));
    };
    if (!g_line.empty()) palette(g_line.front());
    for (const Piece &p : g_line) {
        use(p);
        const int pofx = static_cast<int>(p.ctx[c].xyoffset & 0xFFFFu);
        for (int i = 0; i < 2; ++i) s.queue[i] = p.v[i], s.queue[i].y += static_cast<std::uint32_t>(down);
        const int a = static_cast<int>(p.v[0].x) - pofx, b = static_cast<int>(p.v[1].x) - pofx;
        const bool right = std::min(a, b) >= mid, across = !right && std::max(a, b) > mid;
        s.queue[0].x += static_cast<std::uint32_t>(right || (across && a > b) ? half : -half);
        s.queue[1].x += static_cast<std::uint32_t>(right || (across && b > a) ? half : -half);
        draw_queue(s, 2);
    }
    // the label in the letters' font and registers, in the middle of the box
    use(l);
    palette(l);
    const int top = std::min(static_cast<int>(l.v[0].y), static_cast<int>(l.v[1].y)) + down;
    int x = mid - width * 8 + ofx;
    for (char ch : text) {
        int u = 0, v = 0;
        bool low = false;
        if (configrow::glyph(ch, u, v, low)) {
            for (int i = 0; i < 2; ++i) {
                s.queue[i] = l.v[0];
                s.queue[i].x = static_cast<std::uint32_t>(x + i * 16 * 16);
                s.queue[i].y = static_cast<std::uint32_t>(top + (low ? 16 : 0) + i * 8 * 16);
                s.queue[i].u = static_cast<std::uint32_t>((u + i * 16) * 16), s.queue[i].v = static_cast<std::uint32_t>((v + i * 16) * 16 + 4);
            }
            draw_queue(s, 2);
        }
        x += 10 * 16;
    }
    s.prim = prim, s.prmode = prmode, s.prmodecont = prmodecont, s.ctx[0] = ctx0, s.ctx[1] = ctx1;
    s.queue[0] = q[0], s.queue[1] = q[1], s.queue[2] = q[2];
    ++g_setup_generation, ++g_ui_generation;
    g_x0.store((bx0 - half) / 16), g_x1.store((bx1 + half) / 16), g_y0.store((by0 + down) / 16), g_y1.store((by1 + down) / 16);
    g_seen.store(configrow::g_pictures.load(std::memory_order_relaxed), std::memory_order_relaxed);
}
// every primitive before it is drawn (kick): finds the boxes by their underlines and letters
void before(State &s, int needed, std::uint32_t prim) {
    if (g_done || g_due || prim != 6 || needed != 2) return;
    std::uint64_t attr = s.prim;
    if (!(s.prmodecont & 1u)) attr = (s.prim & 7u) | (s.prmode & ~7ull);
    if (!(attr & 0x100u) || !(attr & 0x10u)) return;  // UV-textured sprites of the page
    const std::uint32_t z = std::min(s.queue[0].z, s.queue[1].z);
    if (z != 0xFFFFFEu && z != 0xFFFFFFu) return;
    const Context &c = s.ctx[(attr >> 9) & 1u];
    const int ofx = static_cast<int>(c.xyoffset & 0xFFFFu), ofy = static_cast<int>((c.xyoffset >> 32) & 0xFFFFu);
    const int x0 = std::min(static_cast<int>(s.queue[0].x), static_cast<int>(s.queue[1].x)) - ofx;
    const int x1 = std::max(static_cast<int>(s.queue[0].x), static_cast<int>(s.queue[1].x)) - ofx;
    const int y0 = std::min(static_cast<int>(s.queue[0].y), static_cast<int>(s.queue[1].y)) - ofy;
    const int y1 = std::max(static_cast<int>(s.queue[0].y), static_cast<int>(s.queue[1].y)) - ofy;
    Piece p{};
    p.v[0] = s.queue[0], p.v[1] = s.queue[1], p.prim = s.prim, p.prmode = s.prmode, p.prmodecont = s.prmodecont, p.ctx[0] = s.ctx[0], p.ctx[1] = s.ctx[1];
    if (z == 0xFFFFFEu) {  // an underline piece: 8 lines high, from the box's underline texture
        if ((c.tex0 & 0x3FFFu) != 0x3380u || y1 - y0 != 8 * 16) return;
        if (y0 != g_uy0 || g_letter || x0 < g_ux0 - 16) {  // a new box
            if (y0 < 40 * 16) return;  // the page's banner
            g_line.clear(), g_letter = false;
            if (g_uy0 >= 0 && y0 - g_uy0 > 8 * 16 && (!g_gap || y0 - g_uy0 < g_gap)) g_gap = y0 - g_uy0;
            g_uy0 = y0, g_ux0 = x0, g_ux1 = x1, ++g_boxes, g_last_y = y0;
        }
        g_ux1 = std::max(g_ux1, x1);
        g_line.push_back(p);
        return;
    }
    // a letter of the box whose underline was just drawn (its row, 8 lines high, in the 0x3140 font)
    if (g_uy0 < 0 || g_letter || y1 - y0 != 8 * 16 || y0 < g_uy0 - 8 * 16 || y1 > g_uy0 + 8 * 16 || (c.tex0 & 0x3FFFu) != 0x3140u) return;
    g_letter = true, g_first = p;
    if (g_prev_boxes >= 3 && std::abs(g_uy0 - g_prev_last_y) <= 16) g_due = true;  // (a field is half a line off the other)  // the page's last box: ours right after this letter
}
void after(State &s) {
    g_due = false;
    replay(s);
}
void frame_end() {
    static int quiet = 0;  // pictures without boxes in a row
    if (g_boxes) g_prev_last_y = g_last_y, g_prev_boxes = g_boxes, g_prev_gap = g_gap, quiet = 0;
    else if (++quiet > 4) g_prev_boxes = 0, g_prev_last_y = -1;
    g_last_y = g_uy0 = -1, g_boxes = 0, g_gap = 0, g_done = g_due = g_letter = false, g_line.clear();
}
}  // namespace battlebtn

void set_battle_button(bool show, const std::string &text) {
    {
        std::lock_guard hold(battlebtn::g_lock);
        battlebtn::g_text = text;
    }
    battlebtn::g_show.store(show, std::memory_order_relaxed);
}
bool battle_button_seen(int &x0, int &y0, int &x1, int &y1) {
    x0 = battlebtn::g_x0.load(), y0 = battlebtn::g_y0.load(), x1 = battlebtn::g_x1.load(), y1 = battlebtn::g_y1.load();
    const std::uint64_t at = battlebtn::g_seen.load(std::memory_order_relaxed);
    return battlebtn::g_show.load(std::memory_order_relaxed) && at && at + 4 >= configrow::g_pictures.load(std::memory_order_relaxed);
}

void set_rainbow_palettes(const std::uint64_t *hashes, std::size_t count) {
    std::lock_guard hold(rainbow::g_lock);
    rainbow::g_known.assign(hashes, hashes + count);
    std::sort(rainbow::g_known.begin(), rainbow::g_known.end());
}
void set_rainbow(bool on) { rainbow::g_on.store(on, std::memory_order_relaxed); }
bool rainbow_on() { return rainbow::g_on.load(std::memory_order_relaxed); }

TitleMenuSeen title_menu_seen() {
    std::lock_guard<std::mutex> hold(titlemenu::g_lock);
    return titlemenu::g_seen;
}
bool title_extra_word(std::vector<std::uint32_t> &rgba, int &width, int &height) {
    std::lock_guard<std::mutex> hold(titlemenu::g_lock);
    if (titlemenu::g_word.empty()) return false;
    rgba = titlemenu::g_word, width = titlemenu::g_word_w, height = titlemenu::g_word_h;
    return true;
}
TitleExtraPlace title_extra_place() {
    TitleExtraPlace p;
    if (!titlemenu::config().on || !titlemenu::g_show.load(std::memory_order_relaxed)) return p;
    std::lock_guard<std::mutex> hold(titlemenu::g_lock);
    const TitleMenuSeen &seen = titlemenu::g_seen;
    if (seen.first_row_y < 0 || seen.last_row_y <= seen.first_row_y || seen.row_height <= 0) return p;
    const int spacing = seen.last_row_y - seen.first_row_y;
    p.shown = true;
    p.x = seen.row_x + 14, p.y = seen.last_row_y + spacing - spacing / 2, p.height = seen.row_height;  // as draw_extra places its row
    p.word_x = seen.row_x + titlemenu::g_word_left, p.texels = seen.row_texels;
    p.alpha = std::min(seen.row_alpha, 0x80) / 128.0 * titlemenu::g_fade.load(std::memory_order_relaxed) / 128.0;
    p.grey = std::min(seen.row_grey, 0x80) / 128.0;
    return p;
}
void title_extra_state(bool shown, bool selected) {
    titlemenu::g_show.store(shown, std::memory_order_relaxed);
    titlemenu::g_selected.store(selected, std::memory_order_relaxed);
}
void title_extra_fade(int fade, bool leaving) {
    titlemenu::g_fade.store(std::clamp(fade, 0, 128), std::memory_order_relaxed);
    titlemenu::g_leaving.store(leaving, std::memory_order_relaxed);
}

// The shape in s.queue onto the picture: the drawing the GS does for a kick (also the title menu's extra row, titlemenu::draw_extra)
static void draw_queue(State &s, int needed) {
    if (backend_on()) [[unlikely]] return feed::shape(s, needed);
    if (!trace::any() || trace::draw(s, needed)) {
        Vertex squeezed[3];
        std::uint64_t scissor = 0;
        if (g_options.widescreen && wide_ui_on() && wide_ui_squeeze(s, needed, squeezed, scissor)) [[unlikely]] {
            // Invalidate the renderer's setup around the temporary scissor. It belongs to the same widescreen UI run.
            Context &c = s.ctx[((s.prmodecont & 1u ? s.prim : s.prmode) >> 9) & 1u];
            const std::uint64_t game_scissor = c.scissor;
            if (wideui::g_logo_fill) {  // a logo screen: each side first, the picture's outer texel column across it (wideui::g_logo_fill)
                wideui::g_logo_fill = false;
                std::uint32_t lo = ~0u, hi = 0;
                for (int i = 0; i < needed; ++i) lo = std::min(lo, s.queue[i].u), hi = std::max(hi, s.queue[i].u);
                for (const auto &[side, u] : {std::pair{wideui::g_logo_left, lo + 8}, std::pair{wideui::g_logo_right, hi > 8 ? hi - 8 : hi}}) {
                    if (!side) continue;
                    Vertex fill[3];
                    for (int i = 0; i < needed; ++i) fill[i] = s.queue[i], fill[i].u = u;
                    c.scissor = side;
                    ++g_setup_generation;
                    if (cpu_raster()) raster::draw(s, fill, needed);
#ifdef PS2_GPU
                    if (gpu_on()) gpu::draw(s, fill, needed);
#endif
                }
            }
            c.scissor = scissor;
            ++g_setup_generation;
            if (cpu_raster()) raster::draw(s, squeezed, needed);
#ifdef PS2_GPU
            if (gpu_on()) gpu::draw(s, squeezed, needed);
#endif
            c.scissor = game_scissor;
            ++g_setup_generation;
        } else {
            if (cpu_raster()) raster::draw(s, s.queue, needed);
#ifdef PS2_GPU
            if (gpu_on()) gpu::draw(s, s.queue, needed);
#endif
        }
    }
}

// What stays in the queue for the next shape of a strip or fan
[[gnu::always_inline]] static inline void next_shape(State &s, std::uint32_t prim) {
    switch (prim) {
    case 2:
        s.queue[0] = s.queue[1];
        s.count = 1;
        break;
    case 4:
        s.queue[0] = s.queue[1];
        s.queue[1] = s.queue[2];
        s.count = 2;
        break;
    case 5:
        s.queue[1] = s.queue[2];
        s.count = 2;
        break;
    default:
        s.count = 0;
        break;
    }
}

// Inlined into the PACKED run (write_packed_run): as a call of its own it cost the ship about 0.15 ms of the drawing thread a frame.
[[gnu::always_inline]] static inline void kick(bool draw) {
    State &s = g_state;
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 7u;
    const int needed = prim == 0 ? 1 : (prim == 1 || prim == 2 || prim == 6) ? 2 : prim == 7 ? 1 : 3;
    if (s.count < needed) return;
    if (draw && prim == 6 && ps2::anti_blur() && frame_blend(s)) [[unlikely]] {
        if (!g_blends_skipped++) std::fprintf(stderr, "[gs] anti-blur: leaving out the game's full-screen frame blend (fixed alpha 0x%02X)\n",
                                              static_cast<unsigned>((s.ctx[((s.prmodecont & 1u ? s.prim : s.prmode) >> 9) & 1u].alpha >> 32) & 0xFFu));
        draw = false;
    }
    int lift_by = 0;  // lines the title menu's row is drawn higher (titlemenu::sprite); the game's vertices stay as they are
    if (draw && (prim == 6 || (prim >= 3 && prim <= 5)) && titlemenu::config().on && !titlemenu::sprite(s, needed, lift_by)) [[unlikely]] draw = false;
    int move_x = 0, move_y = -lift_by * 16;  // the same in 1/16 pixels and lines, for the options page's extra row (configrow::sprite)
    if (draw && prim == 6 && configrow::look().on && configrow::g_show.load(std::memory_order_relaxed) && !configrow::sprite(s, needed, move_x, move_y))
        [[unlikely]] draw = false;
    if (draw && battlebtn::g_show.load(std::memory_order_relaxed)) [[unlikely]] battlebtn::before(s, needed, prim);
    if (draw) {
        // Rainbow palettes: the tinted colours are drawn, the game's stay in the queue (a strip's next triangle reuses them)
        Vertex untinted[3];
        bool tinted = rainbow::wanted(s, prim);
        if (tinted) [[unlikely]] {
            untinted[0] = s.queue[0], untinted[1] = s.queue[1], untinted[2] = s.queue[2];
            rainbow::tint(s.queue, needed, s);
        }
        if (titlemenu::g_row_fade_now < 128) [[unlikely]] {  // a title row fading out (titlemenu::g_fade): its alpha less
            if (!tinted) untinted[0] = s.queue[0], untinted[1] = s.queue[1], untinted[2] = s.queue[2], tinted = true;
            for (int i = 0; i < needed; ++i) s.queue[i].a = static_cast<std::uint8_t>(s.queue[i].a * titlemenu::g_row_fade_now / 128);
            titlemenu::g_row_fade_now = 128;
        }
        if (move_x || move_y) [[unlikely]] {
            const Vertex game[3] = {s.queue[0], s.queue[1], s.queue[2]};
            for (int i = 0; i < needed; ++i) s.queue[i].x += static_cast<std::uint32_t>(move_x), s.queue[i].y += static_cast<std::uint32_t>(move_y);
            draw_queue(s, needed);
            s.queue[0] = game[0], s.queue[1] = game[1], s.queue[2] = game[2];
        } else
            draw_queue(s, needed);
        if (tinted) [[unlikely]] s.queue[0] = untinted[0], s.queue[1] = untinted[1], s.queue[2] = untinted[2];
        ++g_primitives;
        if (titlemenu::g_extra_due) [[unlikely]] titlemenu::draw_extra(s, needed);
        if (configrow::g_extra_due) [[unlikely]] configrow::draw_extra(s);
        if (battlebtn::g_due) [[unlikely]] battlebtn::after(s);
    }
    if (configrow::g_help_due) [[unlikely]] configrow::draw_extra(s, true);
    next_shape(s, prim);
}

// Another renderer (gs/backend.hpp) reads the GIF data itself, so what is changed above, shape by shape, would never reach it. In a game
// that has such changes (on()), gif.cpp's walk comes through here first and keeps the registers in g_state, without drawing:
//  - a tag's data go to the renderer as they came, in one piece with the tags around them, as long as nothing in them is changed;
//  - at the first shape to be changed, what came before it is sent, the renderer's packet is ended there, and the rest of that tag goes
//    as register writes of our own (A+D): the shape as it should be, the ones after it as lists of their own;
//  - before the next tag that goes as it came, the renderer gets back every register the shapes changed, and the vertices that wait for the
//    rest of their shape.
// The 3D (fog on) is never changed, so its vertices are not looked at but for the last ones of a run (skip()).
namespace feed {
bool on() {
    static const bool wanted = os::env("PS2_GS_PLAIN") != "1" && (wide_ui_on() || titlemenu::config().on || configrow::look().on);  // PS2_GS_PLAIN=1: the game's data as they are
    return wanted;
}
struct alignas(16) Quad {
    std::uint64_t value, reg;
};
std::vector<Quad> g_out(1);  // register writes on their way; the first is the tag's place (Backend::registers)
int g_path = 0;
const std::uint8_t *g_data = nullptr;  // the message in hand
std::uint32_t g_at = 0;                // the quadword of it that is being read
std::int64_t g_raw = -1;               // the first one not sent yet, to go as it came; -1: this tag goes as register writes
bool g_ours[4] = {};                   // per path: the tag under way goes as register writes
bool g_stale = false;                  // the renderer's registers are not all the game's
bool g_half = false;                   // REGLIST: the second register of the quadword is read, this is the first:
std::uint32_t g_half_reg = 0;
std::uint64_t g_half_value = 0;
// what the renderer has
Context g_has[2];
std::uint32_t g_has_prim = 0;  // ~0: to be written in any case (its queue may hold vertices)
std::uint64_t g_has_rgbaq = 0;
bool g_has_colour = false, g_has_ac = true;

void put(std::uint32_t reg, std::uint64_t value) { g_out.push_back({value, reg}); }
void send() {
    if (g_out.size() <= 1) return;
    if (const Backend *b = backend()) b->registers(&g_out[0].value, static_cast<std::uint32_t>(g_out.size() - 1));
    g_out.resize(1);
}
void send_raw() {
    if (g_raw >= 0 && g_at > g_raw) backend()->transfer(g_path, g_data + g_raw * 16, g_at - static_cast<std::uint32_t>(g_raw));
    if (g_raw >= 0) g_raw = g_at;
}
std::uint64_t attributes(const State &s) { return s.prmodecont & 1u ? s.prim : (s.prim & 7u) | (s.prmode & ~7ull); }
// From here on the renderer gets what we write. The registers are the game's, all but the quadword in hand is sent.
void take_over(const State &s) {
    g_has[0] = s.ctx[0], g_has[1] = s.ctx[1];
    g_has_prim = ~0u, g_has_colour = false, g_has_ac = s.prmodecont & 1u;
    g_ours[g_path] = g_stale = true;
}
void begin(const State &s) {
    if (g_ours[g_path]) return;
    send_raw();
    backend()->end_packet(g_path);
    g_raw = -1;
    if (g_half) put(g_half_reg, g_half_value);
    take_over(s);
}
void context(int i, const Context &c, std::uint64_t scissor) {
    Context &h = g_has[i];
    const auto one = [&](std::uint32_t reg, std::uint64_t &has, std::uint64_t want) {
        if (has != want) put(reg + static_cast<std::uint32_t>(i), has = want);
    };
    constexpr std::uint64_t kLoad = 7ull << 61;  // CLD: the colours are loaded where the game writes TEX0, not again here
    if ((h.tex0 ^ c.tex0) & ~kLoad) put(0x06 + static_cast<std::uint32_t>(i), c.tex0 & ~kLoad);
    h.tex0 = c.tex0;
    one(0x08, h.clamp, c.clamp), one(0x14, h.tex1, c.tex1), one(0x18, h.xyoffset, c.xyoffset);
    one(0x34, h.miptbp1, c.miptbp1), one(0x36, h.miptbp2, c.miptbp2), one(0x40, h.scissor, scissor), one(0x42, h.alpha, c.alpha);
    one(0x47, h.test, c.test), one(0x4A, h.fba, c.fba), one(0x4C, h.frame, c.frame), one(0x4E, h.zbuf, c.zbuf);
}
void prim(std::uint64_t attr) {
    const std::uint32_t want = static_cast<std::uint32_t>(attr) & 0x7FFu;
    if (want == g_has_prim) return;
    put(0x00, want);
    if (!g_has_ac) put(0x1B, want);  // PRIM gives only the shape then
    g_has_prim = want;
}
void corner(const Vertex &v, std::uint64_t attr, std::uint32_t xyz) {
    std::uint32_t q, s, t;
    std::memcpy(&q, &v.q, 4), std::memcpy(&s, &v.s, 4), std::memcpy(&t, &v.t, 4);
    const std::uint64_t rgbaq = v.r | static_cast<std::uint64_t>(v.g) << 8 | static_cast<std::uint64_t>(v.b) << 16 | static_cast<std::uint64_t>(v.a) << 24 | static_cast<std::uint64_t>(q) << 32;
    if (!g_has_colour || rgbaq != g_has_rgbaq) put(0x01, g_has_rgbaq = rgbaq), g_has_colour = true;
    if (attr & 0x10u) {
        if (attr & 0x100u) put(0x03, v.u | static_cast<std::uint64_t>(v.v) << 16);
        else put(0x02, s | static_cast<std::uint64_t>(t) << 32);
    }
    if (attr & 0x20u) put(0x0A, static_cast<std::uint64_t>(v.f) << 56);
    put(xyz, (v.x & 0xFFFFu) | static_cast<std::uint64_t>(v.y & 0xFFFFu) << 16 | static_cast<std::uint64_t>(v.z) << 32);
}
void draw(const State &s, const Vertex *v, int needed, std::uint64_t scissor) {
    const std::uint64_t attr = attributes(s);
    const int i = static_cast<int>((attr >> 9) & 1u);
    context(i, s.ctx[i], scissor);
    prim((attr & ~7ull) | (needed == 1 ? 0u : needed == 3 ? 3u : (attr & 7u) == 6u ? 6u : 1u));
    for (int k = 0; k < needed; ++k) corner(v[k], attr, 0x05);
}
// The shape in s.queue: as draw_queue() for the painter. One that stays as it is and is still in the data to be sent needs nothing.
void shape(State &s, int needed) {
    const int i = static_cast<int>((attributes(s) >> 9) & 1u);
    Vertex squeezed[3];
    std::uint64_t scissor = 0;
    if (g_options.widescreen && wide_ui_on() && wide_ui_squeeze(s, needed, squeezed, scissor)) {
        begin(s);
        if (wideui::g_logo_fill) {
            wideui::g_logo_fill = false;
            std::uint32_t lo = ~0u, hi = 0;
            for (int k = 0; k < needed; ++k) lo = std::min(lo, s.queue[k].u), hi = std::max(hi, s.queue[k].u);
            for (const auto &[side, u] : {std::pair{wideui::g_logo_left, lo + 8}, std::pair{wideui::g_logo_right, hi > 8 ? hi - 8 : hi}}) {
                if (!side) continue;
                Vertex fill[3];
                for (int k = 0; k < needed; ++k) fill[k] = s.queue[k], fill[k].u = u;
                draw(s, fill, needed, side);
            }
        }
        draw(s, squeezed, needed, scissor);
    } else if (g_ours[g_path]) draw(s, s.queue, needed, s.ctx[i].scissor);
}
// (Switch Party's pieces: a colour table that is not the one of the shape before)
void load_palette(std::uint64_t tex0) {
    const std::uint32_t i = static_cast<std::uint32_t>(attributes(g_state) >> 9) & 1u;
    put(0x06 + i, (tex0 & ~(7ull << 61)) | (1ull << 61));
    g_has[i].tex0 = tex0;
}
// The renderer's graphics memory into g_memory, which stands still otherwise (the title menu's texture, once)
void read_memory() {
    send_raw();
    send();
    backend()->read_memory(g_memory);
}
// As the painter's kick(), without its colours for the title's rows and palettes that Mystics' effects change
void kick(bool draw) {
    State &s = g_state;
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 7u;
    const int needed = prim == 0 ? 1 : (prim == 1 || prim == 2 || prim == 6) ? 2 : prim == 7 ? 1 : 3;
    if (s.count < needed) return;
    if (prim == 7 || (draw && prim == 6 && ps2::anti_blur() && frame_blend(s))) draw = false;  // the renderer leaves the blend out itself
    if (draw) {
        int lift_by = 0, move_x = 0;
        bool keep = !(prim >= 3 && titlemenu::config().on) || titlemenu::sprite(s, needed, lift_by);
        int move_y = -lift_by * 16;
        if (keep && prim == 6 && configrow::look().on && configrow::g_show.load(std::memory_order_relaxed)) keep = configrow::sprite(s, needed, move_x, move_y);
        if (keep && battlebtn::g_show.load(std::memory_order_relaxed)) battlebtn::before(s, needed, prim);
        const int fade = std::exchange(titlemenu::g_row_fade_now, 128);
        const bool more = titlemenu::g_extra_due || configrow::g_extra_due || battlebtn::g_due;
        if (!keep) begin(s);
        else if (move_x || move_y || fade < 128 || more) {
            begin(s);
            const Vertex game[3] = {s.queue[0], s.queue[1], s.queue[2]};
            for (int i = 0; i < needed; ++i) {
                s.queue[i].x += static_cast<std::uint32_t>(move_x), s.queue[i].y += static_cast<std::uint32_t>(move_y);
                s.queue[i].a = static_cast<std::uint8_t>(s.queue[i].a * fade / 128);
            }
            shape(s, needed);
            s.queue[0] = game[0], s.queue[1] = game[1], s.queue[2] = game[2];
            if (titlemenu::g_extra_due) titlemenu::draw_extra(s, needed);
            if (configrow::g_extra_due) configrow::draw_extra(s);
            if (battlebtn::g_due) battlebtn::after(s);
        } else shape(s, needed);
    }
    if (configrow::g_help_due) [[unlikely]] {
        begin(s);
        configrow::draw_extra(s, true);
    }
    next_shape(s, prim);
}
void next_vertex(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint8_t f) {
    State &s = g_state;
    if (s.count >= 3) s.count = 2;
    Vertex &v = s.queue[s.count++];
    v.x = x, v.y = y, v.z = z, v.f = f;
    v.r = static_cast<std::uint8_t>(s.rgbaq), v.g = static_cast<std::uint8_t>(s.rgbaq >> 8);
    v.b = static_cast<std::uint8_t>(s.rgbaq >> 16), v.a = static_cast<std::uint8_t>(s.rgbaq >> 24);
    const std::uint32_t q = static_cast<std::uint32_t>(s.rgbaq >> 32);
    std::memcpy(&v.q, &q, 4), std::memcpy(&v.s, &s.st, 4), std::memcpy(&v.t, reinterpret_cast<const char *>(&s.st) + 4, 4);
    v.u = static_cast<std::uint32_t>(s.uv) & 0x3FFFu, v.v = static_cast<std::uint32_t>(s.uv >> 16) & 0x3FFFu;
}
void vertex(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint8_t f, bool draw) {
    next_vertex(x, y, z, f);
    kick(draw);
}
// write() without the drawing and all that is the renderer's own (transfers, colour tables) or the emulation side's (SIGNAL, FINISH)
void write(std::uint32_t reg, std::uint64_t value) {
    State &s = g_state;
    const auto xyz = [&](bool fog, bool draw) {
        vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu, static_cast<std::uint32_t>(value >> 32) & (fog ? 0xFFFFFFu : ~0u),
               static_cast<std::uint8_t>((fog ? value : s.fog) >> 56), draw);
    };
    switch (reg) {  // a vertex's
    case 0x01: s.rgbaq = value; return;
    case 0x02: s.st = value; return;
    case 0x03: s.uv = value; return;
    case 0x04: return xyz(true, true);
    case 0x05: return xyz(false, true);
    case 0x0A: s.fog = value; return;
    case 0x0C: return xyz(true, false);
    case 0x0D: return xyz(false, false);
    default: break;
    }
    ++g_ui_generation;
    const bool ours = g_ours[g_path];
    const std::uint32_t i = reg & 1u;
    bool later = true;  // ours: context() and prim() write it when it is needed
    switch (reg) {
    case 0x00: s.prim = value, s.count = 0; break;
    case 0x06: case 0x07: s.ctx[i].tex0 = g_has[i].tex0 = value, later = false; break;
    case 0x08: case 0x09: s.ctx[i].clamp = value; break;
    case 0x14: case 0x15: s.ctx[i].tex1 = value; break;
    case 0x16: case 0x17: {
        constexpr std::uint64_t kMask = 0xFFFFFFE0'03F00000ull;
        if (ours) context(static_cast<int>(i), s.ctx[i], g_has[i].scissor);  // it changes a part of the renderer's TEX0
        s.ctx[i].tex0 = (s.ctx[i].tex0 & ~kMask) | (value & kMask);
        g_has[i].tex0 = s.ctx[i].tex0, later = false;
        break;
    }
    case 0x18: case 0x19:
        if ((g_smode2 & 3u) == 3u && ps2::anti_blur()) value &= ~(8ull << 32);  // as write()
        s.ctx[i].xyoffset = value;
        break;
    case 0x1A: s.prmodecont = value, g_has_ac = value & 1u, g_has_prim = ~0u, later = false; break;
    case 0x1B: s.prmode = value; break;
    case 0x1C: s.texclut = value, later = false; break;
    case 0x22: s.scanmsk = value, later = false; break;
    case 0x34: case 0x35: s.ctx[i].miptbp1 = value; break;
    case 0x36: case 0x37: s.ctx[i].miptbp2 = value; break;
    case 0x3B: s.texa = value, later = false; break;
    case 0x3D: s.fogcol = value, later = false; break;
    case 0x40: case 0x41: s.ctx[i].scissor = value; break;
    case 0x42: case 0x43: s.ctx[i].alpha = value; break;
    case 0x44: s.dimx = value, later = false; break;
    case 0x45: s.dthe = value, later = false; break;
    case 0x46: s.colclamp = value, later = false; break;
    case 0x47: case 0x48: s.ctx[reg - 0x47].test = value; break;
    case 0x49: s.pabe = value, later = false; break;
    case 0x4A: case 0x4B: s.ctx[i].fba = value; break;
    case 0x4C: case 0x4D: s.ctx[i].frame = value; break;
    case 0x4E: case 0x4F: s.ctx[i].zbuf = value; break;
    default: later = false; break;
    }
    if (ours && !later) put(reg, value);
}
void packed(std::uint32_t reg, const std::uint8_t *data) {
    State &s = g_state;
    Reg128 q;
    std::memcpy(&q, data, 16);
    switch (reg) {
    case 0x0: write(0x00, q.d[0] & 0x7FFu); break;
    case 0x1: {
        std::uint32_t qbits;
        std::memcpy(&qbits, &s.q, 4);
        s.rgbaq = (q.w[0] & 0xFFu) | ((q.w[1] & 0xFFu) << 8) | ((q.w[2] & 0xFFu) << 16) | ((q.w[3] & 0xFFu) << 24) | (static_cast<std::uint64_t>(qbits) << 32);
        break;
    }
    case 0x2: s.st = q.d[0], std::memcpy(&s.q, &q.w[2], 4); break;
    case 0x3: s.uv = (q.w[0] & 0x3FFFu) | ((q.w[1] & 0x3FFFu) << 16); break;
    case 0x4: case 0xC:
        vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, (q.w[2] >> 4) & 0xFFFFFFu, static_cast<std::uint8_t>((q.w[3] >> 4) & 0xFFu), reg == 0x4 && !((q.d[1] >> 47) & 1u));
        break;
    case 0x5: case 0xD:
        vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, q.w[2], static_cast<std::uint8_t>(s.fog >> 56), reg == 0x5 && !((q.d[1] >> 47) & 1u));
        break;
    case 0xA: s.fog = static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56; break;
    case 0xE: write(static_cast<std::uint32_t>(q.d[1] & 0xFFu), q.d[0]); break;
    case 0xF: break;
    default: write(reg, q.d[0]); break;
    }
}
// The game's registers and waiting vertices back into the renderer
void settle() {
    if (!g_stale) return;
    const State &s = g_state;
    for (int i = 0; i < 2; ++i) context(i, s.ctx[i], s.ctx[i].scissor);
    put(0x00, s.prim & 0x7FFu);
    if (!g_has_ac) put(0x1B, s.prmode);
    for (int i = 0; i < std::min(s.count, 2); ++i) {
        const Vertex &v = s.queue[i];
        put(0x03, v.u | static_cast<std::uint64_t>(v.v) << 16);
        put(0x0A, static_cast<std::uint64_t>(v.f) << 56);
        corner(v, 0x10u, 0x0D);
    }
    put(0x01, s.rgbaq), put(0x02, s.st), put(0x03, s.uv), put(0x0A, s.fog);
    g_stale = false;
    send();
}
void message(int path, const std::uint8_t *data, bool in_tag) {
    g_path = path, g_data = data, g_at = 0, g_half = false, g_raw = -1;
    if (!in_tag) g_ours[path] = false;
    else if (!g_ours[path]) settle(), g_raw = 0;
    else if (!g_stale) take_over(g_state);  // other packets came in between
}
void tag(std::uint32_t at) {
    g_at = at, g_half = false;
    g_ours[g_path] = false;
    if (g_raw < 0) settle(), g_raw = at;
    g_state.q = 1.0f;
}
void at(std::uint32_t quadword) { g_at = quadword, g_half = false; }
void second_half(std::uint32_t reg, std::uint64_t value) { g_half = true, g_half_reg = reg, g_half_value = value; }
void message_end(std::uint32_t qwc) {
    g_at = qwc;
    send_raw();
    send();
}
// `loops` whole loops of a PACKED tag without A+D or PRIM: how many of them need not be looked at (the last vertices are, for the strip).
// Triangles are changed only by the title menu (textured, UV) and the 16:9 UI: not those with fog, into another buffer than the shown
// ones, or in perspective (every Q away from 1), as wide_ui_squeeze tells the 3D.
std::uint32_t skip(const std::uint8_t *data, std::uint32_t loops, std::uint64_t regs, std::uint32_t nreg) {
    if (loops < 2 || g_ours[g_path]) return 0;
    const std::uint64_t attr = attributes(g_state);
    const std::uint32_t type = static_cast<std::uint32_t>(attr) & 7u;
    if ((type != 3u && type != 4u) || ((attr & 0x110u) == 0x110u && titlemenu::config().on)) return 0;
    // the usual vertex (ST, RGBAQ, XYZF2 or XYZ2) in a strip: the last two are taken as they are, below; else the last loops are looked at
    const std::uint32_t pattern = nreg == 3 ? static_cast<std::uint32_t>(regs) & 0xFFFu : 0;
    const bool usual = pattern == 0x412u || pattern == 0x512u, whole = usual && type == 4u;
    const std::uint32_t over = whole ? loops : loops > 5 ? (loops - 3) / 3 * 3 : 0;
    if (!over) return 0;
    const auto done = [&] {
        for (std::uint32_t k = loops - 2; whole && k < loops; ++k) {
            const std::uint8_t *at = data + static_cast<std::size_t>(k) * 48;
            packed(0x2, at), packed(0x1, at + 16);
            Reg128 q;
            std::memcpy(&q, at + 32, 16);
            const bool fog = pattern == 0x412u;
            next_vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, fog ? (q.w[2] >> 4) & 0xFFFFFFu : q.w[2], static_cast<std::uint8_t>(fog ? q.w[3] >> 4 : g_state.fog >> 56));
            if (g_state.count == 3) next_shape(g_state, 4);
        }
        return over;
    };
    if ((attr & 0x20u) || !g_options.widescreen || !wide_ui_on()) return done();
    const std::uint32_t page = static_cast<std::uint32_t>(g_state.ctx[(attr >> 9) & 1u].frame) & 0x1FFu;
    if (page != g_shown_page[0].load(std::memory_order_relaxed) && page != g_shown_page[1].load(std::memory_order_relaxed)) return done();
    if ((attr & 0x110u) != 0x10u || !usual) return 0;
    for (std::uint32_t k = 0; k < over; ++k) {
        float q;
        std::memcpy(&q, data + static_cast<std::size_t>(k) * 48 + 8, 4);
        if (std::fabs(q - 1.0f) <= 1.0f / 1024.0f) return 0;
    }
    return done();
}
void forget() {
    g_stale = false;
    for (bool &o : g_ours) o = false;
    g_out.resize(1);
}
}  // namespace feed

[[gnu::always_inline]] static inline void vertex(std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint8_t f, bool draw) {
    State &s = g_state;
    if (s.count >= 3) s.count = 2;
    Vertex &v = s.queue[s.count++];
    v.x = x;
    v.y = y;
    v.z = z;
    v.f = f;
    v.r = static_cast<std::uint8_t>(s.rgbaq);
    v.g = static_cast<std::uint8_t>(s.rgbaq >> 8);
    v.b = static_cast<std::uint8_t>(s.rgbaq >> 16);
    v.a = static_cast<std::uint8_t>(s.rgbaq >> 24);
    std::uint32_t qbits = static_cast<std::uint32_t>(s.rgbaq >> 32), sbits = static_cast<std::uint32_t>(s.st), tbits = static_cast<std::uint32_t>(s.st >> 32);
    std::memcpy(&v.q, &qbits, 4);
    std::memcpy(&v.s, &sbits, 4);
    std::memcpy(&v.t, &tbits, 4);
    v.u = static_cast<std::uint32_t>(s.uv) & 0x3FFFu;
    v.v = static_cast<std::uint32_t>(s.uv >> 16) & 0x3FFFu;
    kick(draw);
}

// PS2_TRACE_GSSEQ=<n>: the register writes from the n-th on. Read on first use, so switches.txt can set it.
static const char *gsseq() {
    static const char *const value = std::getenv("PS2_TRACE_GSSEQ");
    return value;
}

void write(std::uint32_t reg, std::uint64_t value) {
    State &s = g_state;
    ++g_writes[reg & 127u];
    constexpr std::uint64_t kVertexRegs = (1ull << 0x01) | (1ull << 0x02) | (1ull << 0x03) | (1ull << 0x04) | (1ull << 0x05) | (1ull << 0x0A) | (1ull << 0x0C) | (1ull << 0x0D);
    if (reg >= 64 || !((kVertexRegs >> reg) & 1u)) ++g_ui_generation;
    // The setup cache checks primitive attributes and palette slot directly. The remaining setup registers invalidate it on change.
    const auto set_draw_reg = [&](std::uint64_t &target) {
        if (target != value) {
            target = value;
            ++g_setup_generation;
        }
    };
    if (gsseq()) [[unlikely]] {
        static std::uint64_t n = 0, start = std::strtoull(gsseq(), nullptr, 10);
        if (++n >= start && n < start + 100000) std::fprintf(stderr, "[gs] w %02X %016llX\n", reg, static_cast<unsigned long long>(value));
    }
    // With one thread the GIF does not scan its packets (gif.cpp, out()): the emulation thread's copy of the transfer registers
    // (download_left, the VIF1 FIFO count) is kept here, since this is the emulation thread then
    if (reg >= 0x50 && reg <= 0x53 && !queue::active()) note_transfer(reg, value);
    switch (reg) {
    case 0x00:
        s.prim = value;
        s.count = 0;
        break;
    case 0x01: s.rgbaq = value; break;
    case 0x02: s.st = value; break;
    case 0x03: s.uv = value; break;
    case 0x04: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32) & 0xFFFFFFu, static_cast<std::uint8_t>(value >> 56), true); break;
    case 0x05: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32), static_cast<std::uint8_t>(s.fog >> 56), true); break;
    case 0x06: case 0x07:
        set_draw_reg(s.ctx[reg - 6].tex0);
        load_clut(value);
        break;
    case 0x08: case 0x09: set_draw_reg(s.ctx[reg - 8].clamp); break;
    case 0x0A: s.fog = value; break;
    case 0x0C: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32) & 0xFFFFFFu, static_cast<std::uint8_t>(value >> 56), false); break;
    case 0x0D: vertex(static_cast<std::uint32_t>(value) & 0xFFFFu, static_cast<std::uint32_t>(value >> 16) & 0xFFFFu,
                      static_cast<std::uint32_t>(value >> 32), static_cast<std::uint8_t>(s.fog >> 56), false); break;
    case 0x14: case 0x15: set_draw_reg(s.ctx[reg - 0x14].tex1); break;
    case 0x16: case 0x17: {
        Context &c = s.ctx[reg - 0x16];
        const std::uint64_t mask = 0xFFFFFFE0'03F00000ull;
        value = (c.tex0 & ~mask) | (value & mask);
        set_draw_reg(c.tex0);
        load_clut(c.tex0);
        break;
    }
    case 0x18: case 0x19:
        // Anti-blur in field mode (SMODE2 INT and FFMD): a game that draws every other field half a line lower, to sit on a TV's
        // interlaced lines (Legaia 2: OFY 1936.0 / 1936.5), shakes on a PC screen, where both fields are shown in the same place, and
        // its 2D reads textures half a texel off. The half line is left out, so every field is drawn in the same place.
        if ((g_smode2 & 3u) == 3u && ps2::anti_blur()) value &= ~(8ull << 32);
        set_draw_reg(s.ctx[reg - 0x18].xyoffset);
        if (trace::any()) [[unlikely]] trace::offset_set(static_cast<int>(reg - 0x18), value);
        break;
    case 0x1A: s.prmodecont = value; break;
    case 0x1B: s.prmode = value; break;
    case 0x1C: s.texclut = value; break;
    case 0x22: set_draw_reg(s.scanmsk); break;
    case 0x34: case 0x35: set_draw_reg(s.ctx[reg - 0x34].miptbp1); break;
    case 0x36: case 0x37: set_draw_reg(s.ctx[reg - 0x36].miptbp2); break;
    case 0x3B: set_draw_reg(s.texa); break;
    case 0x3D: set_draw_reg(s.fogcol); break;
    case 0x3F:
#ifdef PS2_GPU
        if (gpu_on()) gpu::texflush();
#endif
        break;
    case 0x40: case 0x41: set_draw_reg(s.ctx[reg - 0x40].scissor); break;
    case 0x42: case 0x43: set_draw_reg(s.ctx[reg - 0x42].alpha); break;
    case 0x44: s.dimx = value; break;
    case 0x45: s.dthe = value; break;
    case 0x46: set_draw_reg(s.colclamp); break;
    case 0x47: case 0x48: set_draw_reg(s.ctx[reg - 0x47].test); break;
    case 0x49: set_draw_reg(s.pabe); break;
    case 0x4A: case 0x4B: set_draw_reg(s.ctx[reg - 0x4A].fba); break;
    case 0x4C: case 0x4D:
        set_draw_reg(s.ctx[reg - 0x4C].frame);
        // one thread: PATH2 and PATH3 reach the GS here, unread by gif.cpp's scan (as SIGNAL below); PATH1's FRAME is the scan's then
        if (!queue::active() && !g_path1_drawing) frame_set(trace::g_path, value);
        break;
    case 0x4E: case 0x4F: set_draw_reg(s.ctx[reg - 0x4E].zbuf); break;
    case 0x50: s.bitbltbuf = value; break;
    case 0x51: s.trxpos = value; break;
    case 0x52: s.trxreg = value; break;
    case 0x53:
        if (trace_display()) {
            std::fprintf(stderr, "[gs] trx dir %llu buf 0x%016llX pos 0x%016llX reg 0x%016llX\n", static_cast<unsigned long long>(value & 3u),
                         static_cast<unsigned long long>(s.bitbltbuf), static_cast<unsigned long long>(s.trxpos), static_cast<unsigned long long>(s.trxreg));
        }
        trace::transfer(s, value);
        s.trxdir = value;
        g_transfer = Transfer{};
        rainbow::begin(s);
        padicons::g_fed = 0;
        padicons::g_holding = false;  // an atlas upload cut short is left out (the game sends it whole)
        g_carried = 0;
#ifdef PS2_GPU
        if (gpu_on()) {
            if ((value & 3u) == 0) gpu::image_begin(s);
            else if ((value & 3u) == 2) gpu::local_copy(s);
            else if ((value & 3u) == 1 && !cpu_raster()) download_source(s);
        }
#endif
        if ((value & 3u) == 0) g_transfer.active = true;
        else if ((value & 3u) == 2) { if (cpu_raster()) local_copy(); }
        else if ((value & 3u) == 1) g_transfer.active = true;
        break;
    case 0x54:
        feed_image(reinterpret_cast<const std::uint8_t *>(&value), 8);
        break;
    case 0x60: case 0x61: case 0x62:
        if (!queue::active() && !g_path1_drawing) signal(reg, value);
        break;
    default:
        break;
    }
}

// A game that counts FINISH events (Metal Gear Solid 3) would lose those that land while CSR.FINISH is still set from the one
// before: they merge into one. So a FINISH that arrives with the bit set waits and is raised, one by one, as the game clears the
// bit (follows upstream 75ccb0b, where the FINISH is raised at the write itself).
static bool trace_finish() {
    static const bool on = !ps2::os::env("PS2_TRACE_FINISH").empty();   // debugging: one line for every FINISH event and every write to CSR
    return on;
}

void raise_finish() {
    if (trace_finish()) std::fprintf(stderr, "[gs] FINISH event f%llu csr %llX imr %llX pending %u\n", static_cast<unsigned long long>(frame_count()),
                                     static_cast<unsigned long long>(g_csr), static_cast<unsigned long long>(g_imr), g_finish_pending);
    if (g_csr & 2u) ++g_finish_pending;
    else raise(2);
    if (g_finish_queued) {
        --g_finish_queued;
        schedule(hw::kEventGsFinish, now() + kFinishDelay, raise_finish);
    }
}

void path1_drawing(bool on) { g_path1_drawing = on; }

bool path1_may_interrupt() { return (g_imr & 0x300u) != 0x300u; }

void signal(std::uint32_t reg, std::uint64_t value) {
    const std::uint32_t mask = static_cast<std::uint32_t>(value >> 32), id = static_cast<std::uint32_t>(value);
    switch (reg) {
    case 0x60:
        g_siglblid = (g_siglblid & ~static_cast<std::uint64_t>(mask)) | (id & mask);
        raise(1);
        break;
    case 0x61:
        queue::note_finish();   // PS2_WAIT_STATS only
        // The GS only gets to FINISH after it has drawn what came before, so it must not be visible the
        // moment the DMA starts: ps2sdk's graph_wait_vsync writes CSR back right after starting the DMA,
        // and a FINISH that is already set would be wiped before draw_wait_finish ever sees it.
        // The scheduler keeps one event per id, so a second FINISH written before the first has fired would replace it and one event
        // would be lost; a game that counts them (Metal Gear Solid 3 sends three in a row and waits for all three) then waits for ever.
        // The later ones wait in g_finish_queued and follow one kFinishDelay apart.
        if (scheduled_at(hw::kEventGsFinish) != UINT64_MAX) {
            ++g_finish_queued;
            if (trace_finish()) std::fprintf(stderr, "[gs] FINISH write f%llu queued behind an earlier one (%u waiting)\n",
                                             static_cast<unsigned long long>(frame_count()), g_finish_queued);
        } else schedule(hw::kEventGsFinish, now() + kFinishDelay, raise_finish);
        break;
    case 0x62: {
        const std::uint64_t label = (g_siglblid >> 32 & ~static_cast<std::uint64_t>(mask)) | (id & mask);
        g_siglblid = (g_siglblid & 0xFFFFFFFFull) | (label << 32);
        break;
    }
    default: break;
    }
}

void frame_set(int path, std::uint64_t value) {
    if (!pace::into_shown(value, g_pmode, g_dispfb[0], g_dispfb[1])) return;
    if (trace_display())
        std::fprintf(stderr, "[gs] frame 0x%llX into the shown buffer (path %d) f%llu\n", static_cast<unsigned long long>(value), path,
                     static_cast<unsigned long long>(frame_count()));
    kernel::pace_copy();  // the end-of-run count; the hold of a game with 'pace = 30 copy'
}

static void write_packed_generic(std::uint32_t reg, const Reg128 &q);

// The register writes of the PACKED mode that make up almost every shape (colour, texture coordinates, vertices) go straight to the code that
// stores them; write() would unpack the vertex words into one 64-bit value just for vertex() to take them apart again. It counts the register
// in g_writes (statistics) and does not change g_setup_generation for these registers, as write() does. The rest, and everything while
// PS2_TRACE_GSSEQ prints the writes, goes the old way.
[[gnu::always_inline]] static inline void packed_one(std::uint32_t reg, const Reg128 &q) {
    State &s = g_state;
    switch (reg) {
    case 0x1: {
        std::uint32_t qbits;
        std::memcpy(&qbits, &s.q, 4);
        s.rgbaq = (q.w[0] & 0xFFu) | ((q.w[1] & 0xFFu) << 8) | ((q.w[2] & 0xFFu) << 16) | ((q.w[3] & 0xFFu) << 24) |
                  (static_cast<std::uint64_t>(qbits) << 32);
        break;
    }
    case 0x2:
        s.st = q.d[0];
        std::memcpy(&s.q, &q.w[2], 4);
        break;
    case 0x3: s.uv = (q.w[0] & 0x3FFFu) | ((q.w[1] & 0x3FFFu) << 16); break;
    case 0x4: {
        const bool adc = (q.d[1] >> 47) & 1u;
        ++g_writes[adc ? 0x0C : 0x04];
        vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, (q.w[2] >> 4) & 0xFFFFFFu, static_cast<std::uint8_t>((q.w[3] >> 4) & 0xFFu), !adc);
        break;
    }
    case 0x5: {
        const bool adc = (q.d[1] >> 47) & 1u;
        ++g_writes[adc ? 0x0D : 0x05];
        vertex(q.w[0] & 0xFFFFu, q.w[1] & 0xFFFFu, q.w[2], static_cast<std::uint8_t>(s.fog >> 56), !adc);
        break;
    }
    default: write_packed_generic(reg, q); break;
    }
}

void write_packed(std::uint32_t reg, const Reg128 &q) {
    if (gsseq()) [[unlikely]] {
        write_packed_generic(reg, q);
        return;
    }
    packed_one(reg, q);
}

// Fast path for the dominant 3-register PACKED vertex triplet (ST, RGBAQ, XYZF2/XYZ2 -> regs 0x412 / 0x512).
// Keeps g_state (st, q, rgbaq, queue, count), g_writes, and g_primitives bit-identical to running packed_one() on
// each qword, while eliminating per-qword register decode, switch dispatch, wrap checks, rgbaq/st pack-then-unpack,
// per-vertex 80-byte triangle-strip queue shifts, and 4x8-bit -> 32-bit store-forwarding stalls on Vertex::r..a.
template <bool Xyzf>
[[gnu::always_inline]] static inline std::uint32_t packed_run_st_rgbaq_xyz(const std::uint8_t *data, std::uint32_t count) {
    State &s = g_state;
    const std::uint32_t triplets = count / 3u;
    const std::uint8_t *p = data;
    const std::uint32_t prim = static_cast<std::uint32_t>(s.prim) & 7u;
    const std::uint32_t uv_u = static_cast<std::uint32_t>(s.uv) & 0x3FFFu;
    const std::uint32_t uv_v = static_cast<std::uint32_t>(s.uv >> 16) & 0x3FFFu;
    const std::uint8_t fixed_fog = static_cast<std::uint8_t>(s.fog >> 56);
#ifdef PS2_GPU
    // Fast triangle-strip path (prim == 4, GPU active, no CPU raster or draw trace):
    // Accumulate up to 64 vertices into a sliding stack buffer with a draw bitmask and submit the entire chunk
    // in one gpu::draw_strip() call instead of shifting 80 bytes of s.queue[0..1] and crossing into gpu::draw()
    // on every single vertex.
    if (prim == 4u && gpu_on() && !cpu_raster() && !trace::any()) [[likely]] {
        static_assert(offsetof(Vertex, g) == offsetof(Vertex, r) + 1 && offsetof(Vertex, b) == offsetof(Vertex, r) + 2 &&
                      offsetof(Vertex, a) == offsetof(Vertex, r) + 3);
        constexpr std::uint32_t kChunk = 64u;
        Vertex strip[kChunk + 2u];
        std::uint32_t n = static_cast<std::uint32_t>(std::min(s.count, 2));
        for (std::uint32_t i = 0; i < n; ++i) strip[i] = s.queue[i];
        std::uint64_t draw_mask = 0;
        std::uint64_t w_draw = 0, w_adc = 0, prims_drawn = 0;
        std::uint64_t last_st = 0;
        std::uint32_t last_qbits = 0, last_rgba = 0;
        for (std::uint32_t t = 0; t < triplets; ++t, p += 48) {
            if (t + 4u < triplets) __builtin_prefetch(p + 192, 0, 1);
            if (n == kChunk + 2u) [[unlikely]] {
                if (draw_mask) gpu::draw_strip(s, strip, static_cast<int>(n), draw_mask);
                draw_mask = 0;
                strip[0] = strip[kChunk];
                strip[1] = strip[kChunk + 1u];
                n = 2u;
            }
            Reg128 q0, q1, q2;
            std::memcpy(&q0, p, 16);
            std::memcpy(&q1, p + 16, 16);
            std::memcpy(&q2, p + 32, 16);
            last_st = q0.d[0];
            last_qbits = q0.w[2];
            last_rgba = (q1.w[0] & 0xFFu) | ((q1.w[1] & 0xFFu) << 8) | ((q1.w[2] & 0xFFu) << 16) | ((q1.w[3] & 0xFFu) << 24);
            const bool adc = (q2.d[1] >> 47) & 1u;
            if (adc) ++w_adc; else ++w_draw;
            Vertex &v = strip[n++];
            v.x = q2.w[0] & 0xFFFFu;
            v.y = q2.w[1] & 0xFFFFu;
            v.z = Xyzf ? ((q2.w[2] >> 4) & 0xFFFFFFu) : q2.w[2];
            v.f = Xyzf ? static_cast<std::uint8_t>((q2.w[3] >> 4) & 0xFFu) : fixed_fog;
            std::memcpy(&v.r, &last_rgba, 4);
            const std::uint32_t sbits = static_cast<std::uint32_t>(last_st), tbits = static_cast<std::uint32_t>(last_st >> 32);
            std::memcpy(&v.q, &last_qbits, 4);
            std::memcpy(&v.s, &sbits, 4);
            std::memcpy(&v.t, &tbits, 4);
            v.u = uv_u;
            v.v = uv_v;
            if (n >= 3u && !adc) {
                draw_mask |= 1ull << (n - 3u);
                ++prims_drawn;
            }
        }
        if (draw_mask) gpu::draw_strip(s, strip, static_cast<int>(n), draw_mask);
        s.st = last_st;
        std::memcpy(&s.q, &last_qbits, 4);
        s.rgbaq = static_cast<std::uint64_t>(last_rgba) | (static_cast<std::uint64_t>(last_qbits) << 32);
        g_writes[Xyzf ? 0x04 : 0x05] += w_draw;
        g_writes[Xyzf ? 0x0C : 0x0D] += w_adc;
        g_primitives += prims_drawn;
        // only the fields: the padding behind `f` is whatever was on the stack here, and a save state holds the queue byte for byte
        const auto keep = [&s](int slot, const Vertex &from) { std::memcpy(&s.queue[slot], &from, offsetof(Vertex, f) + sizeof from.f); };
        if (n >= 2u) {
            keep(0, strip[n - 2u]);
            keep(1, strip[n - 1u]);
            if (n >= 3u) keep(2, strip[n - 1u]);  // keep dead slot bit-identical for save-state SHA-256
            s.count = 2;
        } else {
            for (std::uint32_t i = 0; i < n; ++i) keep(static_cast<int>(i), strip[i]);
            s.count = static_cast<int>(n);
        }
        return triplets * 3u;
    }
#endif
    for (std::uint32_t t = 0; t < triplets; ++t, p += 48) {
        if (t + 4u < triplets) __builtin_prefetch(p + 192, 0, 1);
        Reg128 q0, q1, q2;
        std::memcpy(&q0, p, 16);
        std::memcpy(&q1, p + 16, 16);
        std::memcpy(&q2, p + 32, 16);
        // 0x2: ST + Q
        const std::uint64_t st = q0.d[0];
        const std::uint32_t qbits = q0.w[2];
        s.st = st;
        std::memcpy(&s.q, &qbits, 4);
        // 0x1: RGBAQ
        const std::uint32_t rgba = (q1.w[0] & 0xFFu) | ((q1.w[1] & 0xFFu) << 8) | ((q1.w[2] & 0xFFu) << 16) | ((q1.w[3] & 0xFFu) << 24);
        s.rgbaq = static_cast<std::uint64_t>(rgba) | (static_cast<std::uint64_t>(qbits) << 32);
        // 0x4 (XYZF2) or 0x5 (XYZ2)
        const bool adc = (q2.d[1] >> 47) & 1u;
        ++g_writes[Xyzf ? (adc ? 0x0C : 0x04) : (adc ? 0x0D : 0x05)];
        if (s.count >= 3) s.count = 2;
        Vertex &v = s.queue[s.count++];
        v.x = q2.w[0] & 0xFFFFu;
        v.y = q2.w[1] & 0xFFFFu;
        v.z = Xyzf ? ((q2.w[2] >> 4) & 0xFFFFFFu) : q2.w[2];
        v.f = Xyzf ? static_cast<std::uint8_t>((q2.w[3] >> 4) & 0xFFu) : fixed_fog;
        std::memcpy(&v.r, &rgba, 4);
        const std::uint32_t sbits = static_cast<std::uint32_t>(st), tbits = static_cast<std::uint32_t>(st >> 32);
        std::memcpy(&v.q, &qbits, 4);
        std::memcpy(&v.s, &sbits, 4);
        std::memcpy(&v.t, &tbits, 4);
        v.u = uv_u;
        v.v = uv_v;
        kick(!adc);
    }
    return triplets * 3u;
}

// `count` qwords of PACKED data in a row, the first for descriptor `reg` of `regs` (`nreg` of them): the same writes in the same order as
// write_packed for each one, but one call for the run instead of one per qword. On the God of War ship (about 53,000 small triangles a
// frame, nine qwords each) the calls, the trace check and the reloads around them took about 0.3 ms of the drawing thread a frame.
void write_packed_run(const std::uint8_t *data, std::uint32_t count, std::uint64_t regs, std::uint32_t nreg, std::uint32_t reg) {
    if (gsseq()) [[unlikely]] {
        for (std::uint32_t k = 0; k < count; ++k) {
            Reg128 q;
            std::memcpy(&q, data + static_cast<std::size_t>(k) * 16, 16);
            const std::uint32_t r = static_cast<std::uint32_t>(regs >> (reg * 4)) & 0xFu;
            write_packed_generic(r, q);
            if (++reg >= nreg) reg = 0;
        }
        return;
    }
    std::uint32_t k = 0;
    if (nreg == 3 && reg == 0 && count >= 3) {
        const std::uint32_t pat = static_cast<std::uint32_t>(regs) & 0xFFFu;
        if (pat == 0x412u) k = packed_run_st_rgbaq_xyz<true>(data, count);
        else if (pat == 0x512u) k = packed_run_st_rgbaq_xyz<false>(data, count);
    }
    for (; k < count; ++k) {
        Reg128 q;
        std::memcpy(&q, data + static_cast<std::size_t>(k) * 16, 16);
        const std::uint32_t r = static_cast<std::uint32_t>(regs >> (reg * 4)) & 0xFu;
        packed_one(r, q);
        if (++reg >= nreg) reg = 0;
    }
}

static void write_packed_generic(std::uint32_t reg, const Reg128 &q) {
    State &s = g_state;
    static const char *const seq = std::getenv("PS2_TRACE_GSSEQ");
    if (seq) [[unlikely]] {
        static std::uint64_t n = 0, start = std::strtoull(seq, nullptr, 10);
        if (++n >= start && n < start + 100000) std::fprintf(stderr, "[gs] w %02X %016llX\n", reg, static_cast<unsigned long long>(q.d[0]));
    }
    switch (reg) {
    case 0x0: write(0x00, q.d[0] & 0x7FFu); break;
    case 0x1: {
        std::uint32_t qbits;
        std::memcpy(&qbits, &s.q, 4);
        s.rgbaq = (q.w[0] & 0xFFu) | ((q.w[1] & 0xFFu) << 8) | ((q.w[2] & 0xFFu) << 16) | ((q.w[3] & 0xFFu) << 24) |
                  (static_cast<std::uint64_t>(qbits) << 32);
        break;
    }
    case 0x2:
        s.st = q.d[0];
        std::memcpy(&s.q, &q.w[2], 4);
        break;
    case 0x3: s.uv = (q.w[0] & 0x3FFFu) | ((q.w[1] & 0x3FFFu) << 16); break;
    case 0x4: {
        const std::uint64_t v = (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) |
                                (static_cast<std::uint64_t>((q.w[2] >> 4) & 0xFFFFFFu) << 32) |
                                (static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56);
        write(((q.d[1] >> 47) & 1u) ? 0x0C : 0x04, v);
        break;
    }
    case 0x5: {
        const std::uint64_t v = (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) | (static_cast<std::uint64_t>(q.w[2]) << 32);
        write(((q.d[1] >> 47) & 1u) ? 0x0D : 0x05, v);
        break;
    }
    case 0xA: s.fog = static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56; break;
    case 0xC: write(0x0C, (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) |
                              (static_cast<std::uint64_t>((q.w[2] >> 4) & 0xFFFFFFu) << 32) |
                              (static_cast<std::uint64_t>((q.w[3] >> 4) & 0xFFu) << 56)); break;
    case 0xD: write(0x0D, (q.w[0] & 0xFFFFu) | (static_cast<std::uint64_t>(q.w[1] & 0xFFFFu) << 16) | (static_cast<std::uint64_t>(q.w[2]) << 32)); break;
    case 0xE: write(static_cast<std::uint32_t>(q.d[1] & 0xFFu), q.d[0]); break;
    case 0xF: break;
    default: write(reg, q.d[0]); break;
    }
}

void write_image(const std::uint8_t *data, std::uint32_t qwords) { feed_image(data, static_cast<std::size_t>(qwords) * 16); }

std::atomic<std::uint32_t> g_downloads{0};

// The depth round trip (issue #122). Digital Devil Saga reads its whole depth buffer back every frame and later
// writes the same bytes back, never looking at them on the EE; waiting for the drawing thread for that was half of its emulation
// thread's time. Here such a download does not wait: the drawing thread copies the depth (every sample) where the download stands in
// the drawing order, and main memory is left as it was under a page guard. Exact for every game, because no one sees the missing bytes:
//  - any touch of the guarded pages (a load or store of the game, a DMA, the IOP, a save state; any thread, any code) stops in the
//    guard handler, which waits for the real bytes, writes them and drops the guard, before the access goes on;
//  - a GIF upload whose data are exactly those bytes (same address, same length, still guarded, so unchanged since the download) is
//    sent as a ticket; the drawing thread puts the saved depth back when that upload is the download's rectangle and format and has
//    had no data yet, and otherwise uploads the real bytes, read from the copy.
// Only rectangles that are whole pages of PSMZ32, PSMZ16 or PSMZ16S, downloaded in one piece into main memory, on the compute path,
// where page guards exist (Windows, Linux). On by default on Windows since a player's Digital Devil Saga confirmed it (#122: no hang,
// no touch, same pictures, the frame 9.4 to 5.5 ms); off by default on Linux until it has been checked on more machines (#173);
// elsewhere guard() says no anyway. PS2_DEPTH_TRIP=0 turns it off (every depth download waits, as before), =1 on;
// PS2_DEPTH_TRIP_LOG=1 prints what it did once in a while.
namespace {
namespace trip {
#ifdef PS2_GPU
constexpr std::uint32_t kSlots = gpu::kTripSlots;

bool enabled() {
    static const bool on = [] {
        const char *v = std::getenv("PS2_DEPTH_TRIP");
        if (!v || !*v) {  // the default: on on Windows, off on Linux for now (read on first use, so switches.txt is seen)
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
            return true;
#else
            return false;
#endif
        }
        return std::atoi(v) != 0;
    }();
    return on;
}

// Any thread: the renderer in use can keep a copy on the card (whether it does is decided at the download's place in the drawing order).
bool supported() {
    const Backend *b = g_backend.load();
    return b ? b->trip_save != nullptr : gpu::trip_supported();
}

bool log_on() {
    static const bool on = [] {
        const char *v = std::getenv("PS2_DEPTH_TRIP_LOG");
        return v && std::atoi(v) != 0;
    }();
    return on;
}

// The download's rectangle as whole pages: first byte and length in graphics memory (equal to the bytes the download gives).
bool shape(std::uint64_t buf, std::uint64_t pos, std::uint64_t reg, std::uint32_t &first, std::uint32_t &bytes) {
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    if (spsm != PSMZ32 && spsm != PSMZ16 && spsm != PSMZ16S) return false;
    const std::uint32_t ph = spsm == PSMZ32 ? 32u : 64u;  // a page is 64 pixels wide in all three
    if (!sbw || sbp % 32u || ssax || rrw != sbw * 64u || rrw > 2048 || !rrh || ssay % ph || rrh % ph || ssay + rrh > 2048) return false;
    const std::uint64_t at = static_cast<std::uint64_t>(sbp) * 256 + static_cast<std::uint64_t>(ssay / ph) * sbw * 8192;
    const std::uint64_t size = static_cast<std::uint64_t>(rrh / ph) * sbw * 8192;
    if (at + size > kMemorySize) return false;
    first = static_cast<std::uint32_t>(at);
    bytes = static_cast<std::uint32_t>(size);
    return true;
}

// What a download of this rectangle gives, read from g_memory (16- and 32-bit formats: the pixels one after another).
void decode_rect(std::uint64_t buf, std::uint64_t pos, std::uint64_t reg, std::uint8_t *out, std::uint32_t bytes) {
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu;
    const std::uint32_t step = bits_per_pixel(spsm) / 8;
    for (std::uint32_t i = 0; (i + 1) * step <= bytes; ++i) {
        const std::uint32_t v = read_pixel(spsm, sbp, sbw, (ssax + i % rrw) & 0x7FFu, (ssay + i / rrw) & 0x7FFu);
        std::memcpy(out + static_cast<std::size_t>(i) * step, &v, step);
    }
}

struct Payload {
    std::uint64_t buf, pos, reg;
    std::uint32_t slot, id;
};

// The drawing thread's side, one per slot.
struct Slot {
    std::uint32_t id = 0;
    bool saved = false, have_real = false;
    std::uint64_t buf = 0, pos = 0, reg = 0;
    std::uint32_t first = 0, bytes = 0;
    std::vector<std::uint8_t> real;
    std::atomic<std::uint32_t> wanted{0}, ready{0};
};
Slot g_slots[kSlots];
std::atomic<std::uint32_t> g_wants{0};
std::uint32_t g_served = 0;

// The emulation side: downloads whose bytes are not in main memory yet. A slot is free, armed (its bytes still missing, the pages
// guarded) or being made right by one thread (resolve). Only the emulation thread arms; any thread that touches the pages makes them
// right. The state changes under g_mutex, but nobody ever waits while holding it (issue #122: the emulation thread waited for the
// drawing thread inside it while the vector thread, which has to pass the download on, blocked on it in trip_match). trip_match reads
// a slot without the lock (state, id and bytes are atomics; it checks state and id again after reading the bytes).
constexpr std::uint32_t kFree = 0, kArmed = 1, kResolving = 2;
struct Armed {
    std::atomic<std::uint32_t> state{kFree}, id{0};
    std::atomic<std::uint8_t *> lo{nullptr}, hi{nullptr};  // the bytes the download wrote
    std::uint8_t *page_lo = nullptr, *page_hi = nullptr;  // the guarded pages around them (under g_mutex)
    std::atomic<std::uint32_t> freed{0};                   // counts the times it was made right, for a thread that waits for another's
};
std::recursive_mutex g_mutex;
Armed g_armed[kSlots];
std::atomic<std::uint32_t> g_armed_count{0};  // slots that are not free
std::uint32_t g_next_id = 0;

struct Counts {
    std::atomic<std::uint32_t> kept{0}, restored{0}, uploaded{0}, resolved{0}, touches{0};
} g_counts;

bool log_every() {  // PS2_DEPTH_TRIP_LOG=2: after every event (tests/depth_trip.py)
    static const bool on = [] {
        const char *v = std::getenv("PS2_DEPTH_TRIP_LOG");
        return v && std::atoi(v) >= 2;
    }();
    return on;
}

void report() {
    if (!log_on()) return;
    static std::atomic<std::uint32_t> last{0};
    const std::uint32_t kept = g_counts.kept.load();
    if (kept - last.load() < 300 && kept != 1 && !log_every()) return;
    last = kept;
    std::fprintf(stderr, "[depth-trip] frame %llu: %u depth downloads not waited for, %u uploads put back from the copy, %u uploads from its bytes, %u times the game touched them first (%u guard stops)\n",
                 static_cast<unsigned long long>(frame_count()), kept, g_counts.restored.load(), g_counts.uploaded.load(), g_counts.resolved.load(), g_counts.touches.load());
}

// Drawing thread: the real bytes of slot k, from its copy.
void decode(std::uint32_t k) {
    Slot &s = g_slots[k];
    if (const Backend *b = backend()) {
        s.real.assign(s.bytes, 0);
        if (!b->trip_read(k, s.real.data(), s.bytes)) std::fprintf(stderr, "[depth-trip] the renderer lost its copy of a depth download\n");
        s.have_real = true;
        return;
    }
    std::vector<std::uint8_t> pages(s.bytes), keep(g_memory + s.first, g_memory + s.first + s.bytes);
    gpu::trip_read(k, s.bytes, pages.data());
    std::memcpy(g_memory + s.first, pages.data(), s.bytes);
    s.real.assign(s.bytes, 0);
    decode_rect(s.buf, s.pos, s.reg, s.real.data(), s.bytes);
    std::memcpy(g_memory + s.first, keep.data(), s.bytes);
    s.have_real = true;
}

void serve(std::uint32_t k) {
    Slot &s = g_slots[k];
    const std::uint32_t want = s.wanted.load(std::memory_order_acquire);
    if (!want || want != s.id || s.ready.load(std::memory_order_acquire) == want || !(s.saved || s.have_real)) return;
    if (!s.have_real) decode(k);
    s.ready.store(want, std::memory_order_release);
    queue::notify(s.ready);
}

void serve_all() {
    const std::uint32_t w = g_wants.load(std::memory_order_acquire);
    if (w == g_served) return;
    g_served = w;
    for (std::uint32_t k = 0; k < kSlots; ++k) serve(k);
}

// Drawing thread, at the download's place in the drawing order.
void on_download(const Payload &p, std::uint32_t qwords) {
    Slot &s = g_slots[p.slot % kSlots];
    s.id = p.id;
    s.saved = s.have_real = false;
    s.buf = p.buf, s.pos = p.pos, s.reg = p.reg;
    if (!shape(p.buf, p.pos, p.reg, s.first, s.bytes)) s.bytes = qwords * 16;
    const Backend *b = backend();  // it looks at its own transfer; ours stands still then
    const bool same = !b && g_transfer.active && (g_state.trxdir & 3u) == 1 && g_state.bitbltbuf == p.buf && g_state.trxpos == p.pos && g_state.trxreg == p.reg &&
                      g_transfer.x == 0 && g_transfer.y == 0 && s.bytes == qwords * 16;
    if (b && s.bytes == qwords * 16 && b->trip_save(p.slot % kSlots, p.buf, p.pos, p.reg, s.bytes)) {
        s.saved = true;
    } else if (same && gpu_on() && !cpu_raster() && gpu::trip_supported()) {
        g_transfer_stale = false;  // the download started by download_source is not needed
        gpu::trip_save(p.slot % kSlots, s.first, s.bytes);
        s.saved = true;
        g_transfer.active = false;
    } else {  // not the transfer the emulation side saw (never expected), or the other renderer has no such depth: as kDownload does, and keep that
        exact_download();
        s.real.assign(static_cast<std::size_t>(qwords) * 16, 0);
        render_read_image(s.real.data(), qwords);
        s.have_real = true;
    }
    serve(p.slot % kSlots);
}

// Any thread but the drawing one: the real bytes of the trip in slot k, id; waits for the drawing thread to reach the download.
std::vector<std::uint8_t> fetch(std::uint32_t k, std::uint32_t id) {
    Slot &s = g_slots[k];
    if (queue::role() == queue::Role::Render) {  // the drawing thread touched the memory itself: it cannot wait for itself
        if (s.id == id && (s.saved || s.have_real)) {
            if (!s.have_real) decode(k);
            return s.real;
        }
        std::fprintf(stderr, "[depth-trip] the drawing thread touched a download it has not reached yet\n");
        return {};
    }
    if (queue::role() == queue::Role::Vu) queue::outbox().flush();  // its held batch may hold the download
    s.wanted.store(id, std::memory_order_release);
    g_wants.fetch_add(1, std::memory_order_acq_rel);
    queue::render().wake();
    for (std::uint32_t r = s.ready.load(std::memory_order_acquire); r != id; r = s.ready.load(std::memory_order_acquire)) queue::wait(s.ready, r, queue::Wait::Download);
    return s.real;
}

// Two trips may share a page at their ends (Digital Devil Saga downloads two depth buffers straight after each other into main memory,
// neither on a page boundary). A shared page can only be opened once the bytes of every trip on it are in place, so trips that share
// pages, directly or through others, are made right together: a group.
bool share_pages(const Armed &a, const Armed &b) { return a.page_lo < b.page_hi && b.page_lo < a.page_hi; }

// Makes right every trip pick() chooses, with its whole group (called under g_mutex for each slot that is not free): the armed ones
// are marked as being made right, their real bytes are taken from the drawing thread (waiting for it if need be) with g_mutex
// released, then all of them are written into main memory and their guards dropped at once. A group another thread is making right
// is waited for (on its count, not on the mutex). So no thread ever waits for the drawing thread while holding g_mutex.
template <class Pick>
void resolve(Pick pick) {
    for (;;) {
        std::uint32_t mine[kSlots], ids[kSlots], n = 0, theirs = kSlots, seen = 0;
        {
            std::lock_guard lock(g_mutex);
            bool in[kSlots] = {};
            for (std::uint32_t k = 0; k < kSlots; ++k) in[k] = g_armed[k].state.load() != kFree && pick(g_armed[k]);
            for (bool grew = true; grew;) {  // the groups of the picked ones
                grew = false;
                for (std::uint32_t k = 0; k < kSlots; ++k) {
                    if (in[k] || g_armed[k].state.load() == kFree) continue;
                    for (std::uint32_t j = 0; j < kSlots && !in[k]; ++j) in[k] = in[j] && share_pages(g_armed[j], g_armed[k]);
                    grew = grew || in[k];
                }
            }
            for (std::uint32_t k = 0; k < kSlots && theirs == kSlots; ++k)
                if (in[k] && g_armed[k].state.load() == kResolving) {
                    theirs = k;
                    seen = g_armed[k].freed.load();
                }
            // While another thread makes a group right, take nothing: a trip that shares its pages is in that group and its thread's.
            for (std::uint32_t k = 0; k < kSlots && theirs == kSlots; ++k) {
                Armed &a = g_armed[k];
                if (!in[k]) continue;
                a.state.store(kResolving);
                ids[n] = a.id.load();
                mine[n++] = k;
            }
        }
        if (!n && theirs == kSlots) return;
        if (n) {
            std::vector<std::uint8_t> real[kSlots];
            for (std::uint32_t i = 0; i < n; ++i) real[i] = fetch(mine[i], ids[i]);
            std::lock_guard lock(g_mutex);
            for (std::uint32_t i = 0; i < n; ++i) {
                const Armed &a = g_armed[mine[i]];
                queue::guard(a.page_lo, static_cast<std::size_t>(a.page_hi - a.page_lo), false);
            }
            for (std::uint32_t i = 0; i < n; ++i) {
                Armed &a = g_armed[mine[i]];
                std::uint8_t *lo = a.lo.load(), *hi = a.hi.load();
                if (real[i].size() == static_cast<std::size_t>(hi - lo)) std::memcpy(lo, real[i].data(), real[i].size());
                a.state.store(kFree);
                g_armed_count.fetch_sub(1);
                g_counts.resolved.fetch_add(1);
                a.freed.fetch_add(1);
                queue::notify(a.freed);
            }
        } else {
            if (queue::role() == queue::Role::Vu) queue::outbox().flush();  // its held batch may hold the download the other thread waits for
            Armed &a = g_armed[theirs];
            for (std::uint32_t f = a.freed.load(); f == seen; f = a.freed.load()) queue::wait(a.freed, f, queue::Wait::Download);
        }
        report();
    }
}

std::uint8_t *page_down(std::uint8_t *p) { return reinterpret_cast<std::uint8_t *>(reinterpret_cast<std::uintptr_t>(p) & ~(queue::guard_page() - 1)); }
std::uint8_t *page_up(std::uint8_t *p) { return page_down(p + queue::guard_page() - 1); }

bool on_fault(std::uintptr_t address) {
    const std::uintptr_t ram = reinterpret_cast<std::uintptr_t>(g_ram);
    if (address < ram || address >= ram + kRamSize) return false;
    g_counts.touches.fetch_add(1);
    const auto covers = [&](const Armed &a) { return address >= reinterpret_cast<std::uintptr_t>(a.page_lo) && address < reinterpret_cast<std::uintptr_t>(a.page_hi); };
    for (;;) {
        resolve(covers);
        std::lock_guard lock(g_mutex);
        bool held = false;
        for (const Armed &a : g_armed) held = held || (a.state.load() != kFree && covers(a));
        if (held) continue;  // armed again meanwhile: that one too
        // Nothing holds the page (any more): it was made right just now or by another thread meanwhile. Nothing else guards main
        // memory, so open the page.
        queue::guard(page_down(reinterpret_cast<std::uint8_t *>(address)), queue::guard_page(), false);
        return true;
    }
}

// Emulation side: every trip whose pages meet these bytes is made right first (a download into that memory).
void touch(const std::uint8_t *data, std::size_t bytes) {
    if (!g_armed_count.load(std::memory_order_acquire)) return;
    resolve([&](const Armed &a) { return a.page_lo < data + bytes && data < a.page_hi; });
}

// Emulation side, for a depth download: true when it was left to the drawing thread.
bool arm(const DownloadKey &key, std::uint8_t *data, std::uint32_t qwords) {
    const std::size_t bytes = static_cast<std::size_t>(qwords) * 16;
    std::uint32_t first = 0, size = 0;
    if (!enabled() || key.offset || !shape(key.buf, key.pos, key.reg, first, size) || size != bytes || !supported()) return false;
    std::uint8_t *lo = data, *hi = data + bytes, *page_lo = page_down(lo), *page_hi = page_up(hi);
    if (page_lo < g_ram || page_hi > g_ram + kRamSize) return false;
    static const bool handler = (queue::on_guard_fault(on_fault), true);
    (void)handler;
    const auto meets = [&](const Armed &a) { return a.page_lo < page_hi && page_lo < a.page_hi; };
    // the same bytes again: the new download overwrites all of them, so the old ones are never seen; it takes the old one's slot
    const auto same = [&](const Armed &a) { return a.state.load() == kArmed && a.lo.load() == lo && a.hi.load() == hi; };
    // In the way: a trip whose bytes this download overwrites in part, or one on these pages that is being made right (that thread
    // opens its pages when it is done). One that only shares a page at the ends, with bytes of its own, stays: the two are a group.
    const auto in_way = [&](const Armed &a) {
        return meets(a) && !same(a) && ((a.lo.load() < hi && lo < a.hi.load()) || a.state.load() == kResolving);
    };
    for (bool full = false;;) {
        // Trips in the way are made right first, with g_mutex released (only this thread arms, so they stay so).
        resolve([&](const Armed &a) { return full || in_way(a); });
        std::lock_guard lock(g_mutex);
        std::uint32_t slot = kSlots;
        bool busy = false;
        for (std::uint32_t k = 0; k < kSlots; ++k) {
            const Armed &a = g_armed[k];
            if (same(a)) slot = k;
            else if (a.state.load() != kFree && in_way(a)) busy = true;  // another thread began to make it right meanwhile
        }
        if (busy) continue;
        for (std::uint32_t k = 0; k < kSlots && slot == kSlots; ++k)
            if (g_armed[k].state.load() == kFree) slot = k;
        if (slot == kSlots) {  // all four in use: make them right first
            full = true;
            continue;
        }
        if (!queue::guard(page_lo, static_cast<std::size_t>(page_hi - page_lo), true)) return false;
        Armed &a = g_armed[slot];
        const bool replaced = a.state.load() == kArmed;
        if (!++g_next_id) ++g_next_id;
        a.id.store(g_next_id);
        a.lo.store(lo);
        a.hi.store(hi);
        a.page_lo = page_lo;
        a.page_hi = page_hi;
        if (!replaced) g_armed_count.fetch_add(1);
        a.state.store(kArmed);
        const Payload p{key.buf, key.pos, key.reg, slot, g_next_id};
        queue::post(queue::kDownloadTrip, qwords, 0, &p, sizeof p);
        g_counts.kept.fetch_add(1);
        report();
        return true;
    }
}
#else
void serve_all() {}
void touch(const std::uint8_t *, std::size_t) {}
bool arm(const DownloadKey &, std::uint8_t *, std::uint32_t) { return false; }
#endif
}  // namespace trip
}  // namespace

// Without g_mutex: any thread may ask at any time (gif::out on the vector thread, for every XGKICK while a trip is armed), and the
// answer "no" is always safe (the real bytes go, and a touch of them makes them right first).
bool trip_match(const std::uint8_t *data, std::uint32_t qwc, TripTicket &ticket) {
#ifdef PS2_GPU
    if (!trip::g_armed_count.load(std::memory_order_acquire)) return false;
    const std::uint8_t *end = data + static_cast<std::size_t>(qwc) * 16;
    for (std::uint32_t k = 0; k < trip::kSlots; ++k) {
        const trip::Armed &a = trip::g_armed[k];
        if (a.state.load() != trip::kArmed) continue;
        const std::uint32_t id = a.id.load();
        if (a.lo.load() != data || a.hi.load() != end || a.state.load() != trip::kArmed || a.id.load() != id) continue;
        ticket = TripTicket{k, id};
        return true;
    }
#else
    (void)data, (void)qwc, (void)ticket;
#endif
    return false;
}

TripCounts trip_counts() {
#ifdef PS2_GPU
    const trip::Counts &c = trip::g_counts;
    return TripCounts{c.kept.load(), c.restored.load(), c.uploaded.load(), c.resolved.load(), c.touches.load()};
#else
    return {};
#endif
}

std::vector<std::uint8_t> trip_fetch(const TripTicket &ticket) {
#ifdef PS2_GPU
    return trip::fetch(ticket.slot % trip::kSlots, ticket.id);
#else
    (void)ticket;
    return {};
#endif
}

bool trip_restore(const TripTicket &ticket, std::uint32_t qwc, int path) {
#ifdef PS2_GPU
    trip::Slot &s = trip::g_slots[ticket.slot % trip::kSlots];
    if (s.id != ticket.id || !s.saved || static_cast<std::size_t>(qwc) * 16 != s.bytes) return false;
    if (const Backend *b = backend()) {
        if (!b->trip_restore(ticket.slot % trip::kSlots, path, qwc)) return false;
        trip::g_counts.restored.fetch_add(1);
        trip::report();
        return true;
    }
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const bool same = g_transfer.active && (g_state.trxdir & 3u) == 0 && g_transfer.x == 0 && g_transfer.y == 0 && ((buf >> 32) & 0x3FFFu) == (s.buf & 0x3FFFu) && ((buf >> 48) & 0x3Fu) == ((s.buf >> 16) & 0x3Fu) &&
                      ((buf >> 56) & 0x3Fu) == ((s.buf >> 24) & 0x3Fu) && ((pos >> 32) & 0x7FFu) == (s.pos & 0x7FFu) && ((pos >> 48) & 0x7FFu) == ((s.pos >> 16) & 0x7FFu) &&
                      (reg & 0xFFFu) == (s.reg & 0xFFFu) && ((reg >> 32) & 0xFFFu) == ((s.reg >> 32) & 0xFFFu);
    if (!same || !gpu::trip_restore(ticket.slot % trip::kSlots, s.first, s.bytes)) return false;
    // g_transfer stays as it is: an upload on this path (the card's) hands its data to gpu::image_data, which does not count x and y,
    // so after a whole upload the transfer is still active until the next TRXDIR, and a save state must say the same either way.
    trip::g_counts.restored.fetch_add(1);
    trip::report();
    return true;
#else
    (void)ticket, (void)qwc, (void)path;
    return false;
#endif
}

const std::vector<std::uint8_t> &trip_bytes(const TripTicket &ticket) {
    static const std::vector<std::uint8_t> none;
#ifdef PS2_GPU
    trip::Slot &s = trip::g_slots[ticket.slot % trip::kSlots];
    if (s.id != ticket.id || !(s.saved || s.have_real)) {
        std::fprintf(stderr, "[depth-trip] an upload ticket for a download the drawing thread does not have\n");
        return none;
    }
    if (!s.have_real) trip::decode(ticket.slot % trip::kSlots);
    trip::g_counts.uploaded.fetch_add(1);
    trip::report();
    return s.real;
#else
    (void)ticket;
    return none;
#endif
}

void read_image(std::uint8_t *data, std::uint32_t qwords) {
    DownloadKey key = g_shadow;
    key.qwords = qwords;
    g_shadow.offset += qwords * 16;  // with one thread too: download_left follows it
    ++g_shadow_download.reads;
    if (!queue::active()) {
        render_read_image(data, qwords);
        return;
    }
    const std::size_t bytes = static_cast<std::size_t>(qwords) * 16;
    const std::uint32_t kind = static_cast<std::uint32_t>(key.buf >> 24) & 0x3Fu;
    if ((kind == PSMZ32 || kind == PSMZ16 || kind == PSMZ16S) && trip::arm(key, data, qwords)) return;
    trip::touch(data, bytes);  // a download into memory a depth trip still holds: that one is made right first
    // A depth buffer is always read as it is now: a game that reads its depth and writes it back (Digital Devil Saga does it in
    // every frame) would otherwise put the depth of the frame before back and draw against it (lights that are tested against
    // the ceiling go missing while the camera moves).
    const std::uint32_t spsm = static_cast<std::uint32_t>(key.buf >> 24) & 0x3Fu;
    const bool depth = spsm == PSMZ32 || spsm == PSMZ24 || spsm == PSMZ16 || spsm == PSMZ16S;
    if (!depth) {
        std::lock_guard lock(g_cache_mutex);
        const auto it = std::find_if(g_download_cache.begin(), g_download_cache.end(), [&](const CachedDownload &c) { return c.key == key; });
        const std::uint64_t age = it != g_download_cache.end() ? frames_run() - it->frame : 0;
        if (it != g_download_cache.end() && it->data.size() == bytes && age >= 1 && age <= kCacheFrames) {
            std::memcpy(data, it->data.data(), bytes);
            it->used = ++g_cache_clock;
            it->frame = frames_run();
            queue::post(queue::kDownloadAsync, qwords, 0, &key, sizeof key);
            return;
        }
    }
    const std::uint32_t seen = g_downloads.load();
    const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(data);
    queue::post(queue::kDownload, qwords, 0, &target, sizeof target);
    while (g_downloads.load() == seen) queue::wait(g_downloads, seen, queue::Wait::Download);
    remember(key, data, bytes);
}

void note_transfer(std::uint32_t reg, std::uint64_t value) {
    switch (reg) {
    case 0x50: g_shadow.buf = value; break;
    case 0x51: g_shadow.pos = value; break;
    case 0x52: g_shadow.reg = value; break;
    default: {
        ShadowDownload &d = g_shadow_download;
        if (static const bool trace = std::getenv("PS2_TRACE_DOWNLOADS") != nullptr; trace && d.active)
            // One line per download, written when the next transfer starts: the rectangle and how much of it the game read
            std::fprintf(stderr, "[gs] download %ux%u psm %02X: %llu qwords, read %u in %u reads (frame %llu)\n", d.w, d.h, d.psm,
                         static_cast<unsigned long long>(d.qwords), g_shadow.offset / 16, d.reads,
                         static_cast<unsigned long long>(frames_run()));
        g_shadow.offset = 0;
        d = ShadowDownload{};
        const std::uint32_t xdir = static_cast<std::uint32_t>(value & 3u);
        if (xdir == 0u || xdir == 2u) {
            // Host->local upload or local->local copy overwrites destination VRAM; invalidate any overlapping cached download.
            const auto [lo, hi] = transfer_vram_range(g_shadow.buf, g_shadow.pos, g_shadow.reg, false);
            invalidate_download_cache(lo, hi);
        } else if (xdir == 1u && g_shadow.reg) {
            d.active = true;
            d.w = g_shadow.reg & 0xFFFu;
            d.h = (g_shadow.reg >> 32) & 0xFFFu;
            d.psm = (g_shadow.buf >> 24) & 0x3Fu;
            d.qwords = (std::uint64_t{d.w} * d.h * bits_per_pixel(d.psm) + 127) / 128;
        }
        break;
    }
    }
}

int download_left() {
    const ShadowDownload &d = g_shadow_download;
    if (!d.active) return -1;
    // A last part-filled quadword counts as waiting: a game that polls FQC before each quadword it reads from the FIFO gets it. (Before
    // this count the FIFO read as full all the time, so a game that reads fewer quadwords than this and then waits for an empty FIFO
    // would have waited before too. ATV Offroad Fury 3 reads whole rectangles: 512x256 PSMCT32 in one DMA transfer.)
    const std::uint64_t read = g_shadow.offset / 16;
    return read >= d.qwords ? 0 : static_cast<int>(std::min<std::uint64_t>(d.qwords - read, 0x7FFFFFFF));
}

void render_read_image(std::uint8_t *data, std::uint32_t qwords) {
    if (const Backend *b = backend()) {
        b->read_image(data, qwords);
        return;
    }
    const std::size_t bytes = static_cast<std::size_t>(qwords) * 16;
    std::memset(data, 0, bytes);
    if (!g_transfer.active || (g_state.trxdir & 3u) != 1) return;
    const std::uint64_t buf = g_state.bitbltbuf, pos = g_state.trxpos, reg = g_state.trxreg;
    const std::uint32_t sbp = static_cast<std::uint32_t>(buf) & 0x3FFFu, sbw = static_cast<std::uint32_t>(buf >> 16) & 0x3Fu;
    const std::uint32_t spsm = static_cast<std::uint32_t>(buf >> 24) & 0x3Fu;
    const std::uint32_t ssax = static_cast<std::uint32_t>(pos) & 0x7FFu, ssay = static_cast<std::uint32_t>(pos >> 16) & 0x7FFu;
    const std::uint32_t rrw = static_cast<std::uint32_t>(reg) & 0xFFFu, rrh = static_cast<std::uint32_t>(reg >> 32) & 0xFFFu;
    const std::uint32_t bits = bits_per_pixel(spsm);
    auto next = [&]() {
        const std::uint32_t v = read_pixel(spsm, sbp, sbw, (ssax + g_transfer.x) & 0x7FFu, (ssay + g_transfer.y) & 0x7FFu);
        if (++g_transfer.x >= rrw) {
            g_transfer.x = 0;
            if (++g_transfer.y >= rrh) g_transfer.active = false;
        }
        return v;
    };
    if (bits == 24) {
        for (std::size_t i = 0; i < bytes && (g_transfer.active || g_carried); ++i) {
            if (!g_carried) {
                const std::uint32_t v = next();
                g_carry[0] = static_cast<std::uint8_t>(v);
                g_carry[1] = static_cast<std::uint8_t>(v >> 8);
                g_carry[2] = static_cast<std::uint8_t>(v >> 16);
                g_carried = 3;
            }
            data[i] = g_carry[3 - g_carried--];
        }
        return;
    }
    for (std::size_t bit = 0; bit + bits <= bytes * 8 && g_transfer.active; bit += bits) {
        const std::uint32_t v = next();
        if (bits == 4) data[bit / 8] |= static_cast<std::uint8_t>((v & 15u) << (bit & 4));
        else std::memcpy(data + bit / 8, &v, bits / 8);
    }
}

std::uint64_t read_privileged(std::uint32_t address) {
    // CSR and SIGLBLID show PATH1's SIGNAL, FINISH and LABEL: in a run that uses them, what VU1 kicked before this read is in them (gif.hpp)
    if (gif::path1_live() && ((address & 0x1FFFu) == 0x1000 || (address & 0x1FFFu) == 0x1080)) gif::deliver_path1_live();
    switch (address & 0x1FFFu) {
    case 0x1000:
        if (g_offered) g_field_read_early = now() - g_vblank_at < hblank_cycles() * (g_options.pal ? 6u : 7u) / 2u;
        return g_csr | (g_odd_field ? 0x2000u : 0u);
    case 0x1010: return g_imr;
    case 0x1040: return g_busdir;
    case 0x1080: return g_siglblid;
    default: return 0;
    }
}

void write_privileged(std::uint32_t address, std::uint64_t value) {
    // in a run that uses PATH1's SIGNAL, FINISH and LABEL, a write to CSR, IMR or SIGLBLID acts on what was sent before it (gif.hpp)
    if (const std::uint32_t a = address & 0x1FF0u; gif::path1_live() && (a == 0x1000 || a == 0x1010 || a == 0x1080)) gif::deliver_path1_live();
    switch (address & 0x1FF0u) {
    case 0x0000:
        if (trace_display() && value != g_pmode) std::fprintf(stderr, "[gs] pmode 0x%llX\n", static_cast<unsigned long long>(value));
        g_pmode = value;
        break;
    case 0x0010: g_smode1 = value; break;
    case 0x0020:
        if (trace_display() && value != g_smode2) std::fprintf(stderr, "[gs] smode2 0x%llX\n", static_cast<unsigned long long>(value));
        g_smode2 = value;
        break;
    case 0x0030: g_srfsh = value; break;
    case 0x0040: g_synch1 = value; break;
    case 0x0050: g_synch2 = value; break;
    case 0x0060: g_syncv = value; break;
    case 0x0070:
        if (value != g_dispfb[0]) {
            if (trace_display()) std::fprintf(stderr, "[gs] dispfb1 0x%llX f%llu\n", static_cast<unsigned long long>(value), static_cast<unsigned long long>(frame_count()));
            kernel::pace_picture();  // a new picture shown (the end-of-run count; the hold of a game with a picture pace)
        }
        if (g_pmode & 1u) note_shown_page(value);
        g_dispfb[0] = value;
        break;
    case 0x0080:
        if (trace_display() && value != g_display[0]) std::fprintf(stderr, "[gs] display1 0x%llX\n", static_cast<unsigned long long>(value));
        g_display[0] = value;
        break;
    case 0x0090:
        if (value != g_dispfb[1]) {
            if (trace_display()) std::fprintf(stderr, "[gs] dispfb2 0x%llX f%llu\n", static_cast<unsigned long long>(value), static_cast<unsigned long long>(frame_count()));
            kernel::pace_picture();  // a new picture shown (the end-of-run count; the hold of a game with a picture pace)
        }
        note_shown_page(value);
        g_dispfb[1] = value;
        break;
    case 0x00A0:
        if (trace_display() && value != g_display[1]) std::fprintf(stderr, "[gs] display2 0x%llX\n", static_cast<unsigned long long>(value));
        g_display[1] = value;
        break;
    case 0x00B0: g_extbuf = value; break;
    case 0x00C0: g_extdata = value; break;
    case 0x00D0: g_extwrite = value; break;
    case 0x00E0: g_bgcolor = value; break;
    case 0x1000:
        if (trace_finish()) std::fprintf(stderr, "[gs] CSR write %llX f%llu csr %llX pending %u\n", static_cast<unsigned long long>(value),
                                         static_cast<unsigned long long>(frame_count()), static_cast<unsigned long long>(g_csr), g_finish_pending);
        g_csr &= ~(value & 0x1Fu);
        if ((value & 2u) && g_finish_pending) {
            --g_finish_pending;
            raise(2);
        }
        if (value & 0x200u) {
            g_finish_pending = 0;
            g_finish_queued = 0;
            g_csr = 0x551B4000ull;
            if (queue::active()) queue::post(queue::kSoftReset, 0, 0, nullptr, 0);
            else soft_reset();
        }
        break;
    case 0x1010:
        g_imr = value;
        if (g_csr & ~(g_imr >> 8) & 0x1Fu) hw::intc_raise(0);
        break;
    case 0x1040: g_busdir = value; break;
    case 0x1080: g_siglblid = value; break;
    default: break;
    }
}


// PS2_GSTEX_DUMP=frame,tbp,tbw,psm,cbp,width,height,file.ppm (hex tbp/cbp; psm 13 = 8 bit, 14 = 4 bit): porting work, writes that texture as
// the GS memory has it, through its CLUT (32-bit, CSM1), at that frame's vertical blank. Use with PS2_GS=cpu (the GPU keeps its own copy).
static void debug_tex_dump(std::uint64_t frame) {
    static const char *spec = std::getenv("PS2_GSTEX_DUMP");
    if (!spec) return;
    unsigned long long at = 0;
    unsigned tbp = 0, tbw = 0, psm = 0, cbp = 0, w = 0, h = 0;
    char file[512] = {};
    if (std::sscanf(spec, "%llu,%x,%u,%x,%x,%u,%u,%511s", &at, &tbp, &tbw, &psm, &cbp, &w, &h, file) != 8 || frame != at) return;
    std::FILE *f = std::fopen(file, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const std::uint32_t i = read_pixel(psm, tbp, tbw, x, y);
            const unsigned cx = psm == PSMT8 ? (i & 7u) | ((i & 0x10u) ? 8u : 0u) : i & 7u, cy = psm == PSMT8 ? ((i >> 5) << 1) | ((i >> 3) & 1u) : (i >> 3) & 1u;
            const std::uint32_t c = read_pixel(PSMCT32, cbp, 1, cx, cy);
            const unsigned a = std::min(255u, (c >> 24) * 2u);
            const unsigned char px[3] = {static_cast<unsigned char>((c & 255u) * a / 255u), static_cast<unsigned char>(((c >> 8) & 255u) * a / 255u),
                                         static_cast<unsigned char>(((c >> 16) & 255u) * a / 255u)};
            std::fwrite(px, 1, 3, f);
        }
    std::fclose(f);
    // and the indices as they are (one byte a texel), then the CLUT's 256 colours (RGBA, 4 bytes each)
    if (std::FILE *g = std::fopen((std::string(file) + ".idx").c_str(), "wb")) {
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) std::fputc(static_cast<int>(read_pixel(psm, tbp, tbw, x, y)), g);
        for (std::uint32_t i = 0; i < 256; ++i) {
            const std::uint32_t c = read_pixel(PSMCT32, cbp, 1, (i & 7u) | ((i & 0x10u) ? 8u : 0u), ((i >> 5) << 1) | ((i >> 3) & 1u));
            std::fwrite(&c, 4, 1, g);
        }
        std::fclose(g);
    }
    std::fprintf(stderr, "[gs] wrote texture %X (psm %u) through CLUT %X to %s\n", tbp, psm, cbp, file);
}

void vblank(bool start) {
    if (start) {
        g_vblank_at = now();
        g_odd_field = !g_odd_field;
        raise(8);
        if (backend_on()) {
            const PrivRegs regs = priv_regs(g_odd_field);
            if (queue::active()) queue::post(queue::kRegisters, 0, 0, &regs, sizeof regs);
            else if (const Backend *b = backend()) {
                backend_vsync(*b, regs);
                g_backend_vsynced = false;
            }
        }
        if (queue::active()) queue::post(queue::kVblank, static_cast<std::uint32_t>(frame_count()), 0, nullptr, 0);
        else {
            trace::frame_start(frame_count());
            wideui::frame_end();
            titlemenu::frame_end();
            configrow::frame_end();
            battlebtn::frame_end();
            debug_tex_dump(frame_count());
#ifdef PS2_GPU
            if (gpu_on()) gpu::flush();
#endif
        }
    }
}

bool interlaced_odd_field() { return g_odd_field; }

// The window pictures go to, kept so that another renderer can take it over while the game runs.
static struct {
    bool known = false;
    int kind = 0;
    void *display = nullptr;
    std::uint64_t window = 0;
    void *surface = nullptr;
    const char *selector = nullptr;
    std::uint32_t width = 0, height = 0;
} g_window;

void set_window_display(int kind, void *display) {
#ifdef PS2_GPU
    gpu::set_window_display(static_cast<gpu::SurfaceTarget::Kind>(kind), display);
#else
    (void)kind, (void)display;
#endif
}

bool attach_window(int kind, void *display, std::uint64_t window, void *surface, const char *selector, std::uint32_t width, std::uint32_t height) {
    g_window = {true, kind, display, window, surface, selector, width, height};
    if (backend_on() && g_backend.load()->set_window(kind, display, window, surface, width, height) && backend()) return true;
    if (backend_on()) return false;
#ifdef PS2_GPU
    if (gpu::mode() != gpu::Mode::primary) return false;
    const gpu::SurfaceTarget target{static_cast<gpu::SurfaceTarget::Kind>(kind), display, window, surface, selector, width, height};
    return gpu::attach_surface(target);
#else
    (void)kind, (void)display, (void)window, (void)surface, (void)selector, (void)width, (void)height;
    return false;
#endif
}

void detach_window() {
#ifdef PS2_GPU
    gpu::detach_surface();
#endif
}

void resize_window(std::uint32_t width, std::uint32_t height) {
    g_window.width = width, g_window.height = height;
    if (const Backend *b = backend()) {
        b->resize_window(width, height);
        return;
    }
#ifdef PS2_GPU
    gpu::resize_surface(width, height);
#else
    (void)width, (void)height;
#endif
}

double gpu_busy_ms() {
    if (backend_on()) return g_backend_open ? g_backend.load()->busy_ms() : 0.0;
#ifdef PS2_GPU
    return gpu::busy_ms();
#else
    return 0.0;
#endif
}

DisplayRegs display_regs() { return DisplayRegs{g_pmode, g_smode2, {g_dispfb[0], g_dispfb[1]}, {g_display[0], g_display[1]}}; }

bool present() { return present(display_regs()); }

bool present(const DisplayRegs &r, bool show) {
    if (const Backend *b = backend()) {
        if (!queue::active()) backend_vsync(*b, priv_regs(!g_odd_field));  // with threads the registers came through the queue (kRegisters)
        return true;
    }
#ifdef PS2_GPU
    if (!gpu::has_surface()) return false;
    const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
    if (circuit < 0) return true;
    const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
    const std::uint32_t magh = (static_cast<std::uint32_t>(disp >> 23) & 0xFu) + 1;
    const std::uint32_t width = ((static_cast<std::uint32_t>(disp >> 32) & 0xFFFu) + 1) / magh, height = display_height(disp, r.smode2);
    if (!width || !height || width > 2048 || height > 2048) return true;
    const gpu::DisplaySource src{(static_cast<std::uint32_t>(fb) & 0x1FFu) * 32, static_cast<std::uint32_t>(fb >> 9) & 0x3Fu, static_cast<std::uint32_t>(fb >> 15) & 0x1Fu,
                                 static_cast<std::uint32_t>(fb >> 32) & 0x7FFu, static_cast<std::uint32_t>(fb >> 43) & 0x7FFu, width, height, (r.smode2 & 3u) == 3u, display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1])};
    if (!show) {
        gpu::keep_depth(src);
        return true;
    }
    return gpu::present(src);
#else
    (void)show;
    return false;
#endif
}

void keep_depth() { present(display_regs(), false); }

bool display(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return display(display_regs(), rgba, width, height); }

bool display(const DisplayRegs &r, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    if (const Backend *b = backend()) {
        if (!queue::active()) backend_vsync(*b, priv_regs(!g_odd_field));
        return b->picture(rgba, width, height);
    }
    const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
    if (circuit < 0) return false;
    const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
    const std::uint32_t fbp = static_cast<std::uint32_t>(fb) & 0x1FFu, fbw = static_cast<std::uint32_t>(fb >> 9) & 0x3Fu;
    const std::uint32_t psm = static_cast<std::uint32_t>(fb >> 15) & 0x1Fu;
    const std::uint32_t dbx = static_cast<std::uint32_t>(fb >> 32) & 0x7FFu, dby = static_cast<std::uint32_t>(fb >> 43) & 0x7FFu;
    const std::uint32_t magh = (static_cast<std::uint32_t>(disp >> 23) & 0xFu) + 1;
    const std::uint32_t dw = (static_cast<std::uint32_t>(disp >> 32) & 0xFFFu) + 1;
    width = dw / magh;
    height = display_height(disp, r.smode2);
    if (!width || !height || width > 2048 || height > 2048) return false;
    const bool halved = (r.smode2 & 3u) == 3u;
#ifdef PS2_GPU
    if (gpu_on()) {
        const gpu::DisplaySource src{fbp * 32, fbw, psm, dbx, dby, width, height, halved, display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1])};
        if (!cpu_raster()) return gpu::display(src, rgba, width, height);
        static const bool compare = std::getenv("PS2_GS_COMPARE") != nullptr;
        std::uint32_t gw = 0, gh = 0;
        if (compare) g_gpu_frame.clear(), gpu::display(src, g_gpu_frame, gw, gh);
    }
#endif
    rgba.resize(static_cast<std::size_t>(width) * height);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint32_t c = read_pixel(psm, fbp * 32, fbw, dbx + x, dby + (halved ? y / 2 : y));
            if (psm == PSMCT16 || psm == PSMCT16S)
                c = ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9) | 0xFF000000u;
            rgba[static_cast<std::size_t>(y) * width + x] = c | 0xFF000000u;
        }
    if (const DisplayOverlay o = display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1]); o.active) {
        const std::uint32_t ofbp = o.fbp, ofbw = o.fbw, opsm = o.psm;
        for (std::uint32_t y = 0; y < o.height; ++y) {
            const std::int32_t py = o.y + static_cast<std::int32_t>(y);
            if (py < 0 || py >= static_cast<std::int32_t>(height)) continue;
            for (std::uint32_t x = 0; x < o.width; ++x) {
                const std::int32_t px = o.x + static_cast<std::int32_t>(x);
                if (px < 0 || px >= static_cast<std::int32_t>(width)) continue;
                std::uint32_t c = read_pixel(opsm, ofbp, ofbw, o.dbx + x, o.dby + (halved ? y / 2 : y));
                if (opsm == PSMCT16 || opsm == PSMCT16S) c = ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9);
                rgba[static_cast<std::size_t>(py) * width + static_cast<std::uint32_t>(px)] = c | 0xFF000000u;
            }
        }
    }
#ifdef PS2_GPU
    if (!g_gpu_frame.empty() && g_gpu_frame.size() == rgba.size()) {
        std::size_t differ = 0;
        int worst = 0;
        for (std::size_t i = 0; i < rgba.size(); ++i) {
            int delta = 0;
            for (int ch = 0; ch < 24; ch += 8)
                delta = std::max(delta, std::abs(static_cast<int>((rgba[i] >> ch) & 0xFFu) - static_cast<int>((g_gpu_frame[i] >> ch) & 0xFFu)));
            if (delta > 2) ++differ;
            worst = std::max(worst, delta);
        }
        std::fprintf(stderr, "[gs] gpu differs in %zu of %zu pixels (max %d)\n", differ, rgba.size(), worst);
        if (std::strcmp(std::getenv("PS2_GS_COMPARE"), "show") == 0) rgba.swap(g_gpu_frame);
    }
#endif
    return true;
}

bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return copy_frame(display_regs(), rgba, width, height); }

bool copy_frame(const DisplayRegs &r, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    if (backend_on()) return display(r, rgba, width, height);  // its fields are put together already
    static std::vector<std::uint32_t> previous;
    bool got = false;
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) {
        const int circuit = (r.pmode & 2u) ? 1 : (r.pmode & 1u) ? 0 : -1;
        if (circuit < 0) return false;
        const std::uint64_t fb = r.dispfb[circuit], disp = r.display[circuit];
        const std::uint32_t magh = (static_cast<std::uint32_t>(disp >> 23) & 0xFu) + 1;
        const std::uint32_t w = ((static_cast<std::uint32_t>(disp >> 32) & 0xFFFu) + 1) / magh, h = display_height(disp, r.smode2);
        if (!w || !h || w > 2048 || h > 2048) return false;
        const gpu::DisplaySource src{(static_cast<std::uint32_t>(fb) & 0x1FFu) * 32, static_cast<std::uint32_t>(fb >> 9) & 0x3Fu, static_cast<std::uint32_t>(fb >> 15) & 0x1Fu,
                                     static_cast<std::uint32_t>(fb >> 32) & 0x7FFu, static_cast<std::uint32_t>(fb >> 43) & 0x7FFu, w, h, (r.smode2 & 3u) == 3u, display_overlay(r.pmode, r.smode2, r.dispfb[0], r.display[0], r.display[1])};
        got = gpu::display_async(src, rgba, width, height);
    } else
#endif
        got = display(r, rgba, width, height);
    if (!got) return false;
    if (previous.size() != rgba.size()) {
        previous = rgba;
        return true;
    }
    static const bool weave_off = std::getenv("PS2_NO_DEINTERLACE") != nullptr;
    // Anti-blur leaves this out too: the two fields averaged soften the picture and leave ghosts, as the game's own frame blend does
    const bool blend = (r.smode2 & 3u) == 3u && !weave_off && !ps2::anti_blur();
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        const std::uint32_t c = rgba[i];
        if (blend) rgba[i] = (c & previous[i]) + (((c ^ previous[i]) & 0xFEFEFEFEu) >> 1);
        previous[i] = c;
    }
    return true;
}

std::atomic<std::uint32_t> g_presented{0};
std::uint32_t g_posted_presents = 0;

std::atomic<std::uint32_t> g_idle_done{0};

// Returns once everything sent to the GS so far is drawn. With a drawing thread (a window, PS2_THREADS=1) the graphics card's command
// stream is that thread's: another thread (PS2_TIME) sends a kIdle message behind what it sent and waits for the answer, as a state does
// (state() below). Calling gpu::wait_idle here as well flushed and submitted from two threads at once ("Encoding must not have ended",
// a hung card), and without the graphics card it returned before the drawing thread had drawn anything.
void flush_and_wait() {
    if (queue::active() && queue::role() != queue::Role::Render) {
        const std::uint32_t seen = g_idle_done.load();
        queue::post(queue::kIdle, 0, 0, nullptr, 0);
        while (g_idle_done.load() == seen) queue::wait(g_idle_done, seen);
        return;
    }
    if (const Backend *b = backend()) {
        b->wait_idle();
        return;
    }
#ifdef PS2_GPU
    if (gpu_on()) gpu::wait_idle();
#endif
}

// The drawing thread's ring, 8 MiB: the largest message seen in nine games is 256 KiB, anything over
// 2 MiB goes through a heap copy (queue.cpp), and a smaller ring keeps the copy in the cache (Silent Hill 2 6 % faster than with 32 MiB).
// PS2_GS_RING_MB=<n> sets another size (a power of two is taken).
void start_thread() {
    const char *mb = std::getenv("PS2_GS_RING_MB");
    queue::render().start((mb && std::atoi(mb) > 0 ? static_cast<std::size_t>(std::atoi(mb)) : 8u) << 20);
}

std::uint32_t g_present_frame = 0;

std::uint32_t present_frame() { return g_present_frame; }

void post_present() {
    static const std::uint32_t max_pending = [] {
        const char *setting = std::getenv("PS2_PRESENT_BACKLOG");
        return static_cast<std::uint32_t>(setting ? std::clamp(std::atoi(setting), 0, 6) : 2);
    }();
    const DisplayRegs regs = display_regs();
    if (backend_on()) {
        const PrivRegs all = priv_regs(!g_odd_field);
        queue::post(queue::kRegisters, 1, 0, &all, sizeof all);
    }
    queue::post(queue::kPresent, static_cast<std::uint32_t>(frame_count()), 0, &regs, sizeof regs);
    ++g_posted_presents;
    queue::stats_vblank(static_cast<std::uint32_t>(frame_count()), g_posted_presents - g_presented.load(), kernel::pace_pictures(),
                        kernel::pace_refreshes(), kernel::pace_copies());   // PS2_WAIT_STATS only
    for (std::uint32_t done = g_presented.load(); g_posted_presents - done > max_pending; done = g_presented.load()) queue::wait(g_presented, done, queue::Wait::Present);
}

// Speed-up, a frame the screen does not get: a present message marked depth only (arg1 1), so the drawing thread keeps the frame's
// depth for the depth effects of the picture shown later (keep_depth). Nothing waits for it.
void post_keep_depth() {
    const DisplayRegs regs = display_regs();
    queue::post(queue::kPresent, static_cast<std::uint32_t>(frame_count()), 1, &regs, sizeof regs);
}

// In the order of the drawing, as the presents are: a present message with arg1 2 (leave the shapes out) or 3 (draw them again).
void post_leave_out(bool on) {
    if (!queue::active()) return;
    const DisplayRegs regs = display_regs();
    queue::post(queue::kPresent, static_cast<std::uint32_t>(frame_count()), on ? 2 : 3, &regs, sizeof regs);
}

static void serve_renderer(bool other);

Rendered render_pending(const std::function<void(const DisplayRegs &)> &on_present, double budget_ms) {
    queue::role() = queue::Role::Render;
    queue::Header h;
    const std::uint8_t *payload = nullptr;
    const auto start = std::chrono::steady_clock::now();
    struct BusyNote {   // PS2_WAIT_STATS only: how long the window thread works, for the share of its time
        std::chrono::steady_clock::time_point from;
        ~BusyNote() { if (queue::wait_stats()) queue::note_window_busy(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count())); }
    } busy_note{start};
    // PS2_HITCH_LOG=<ms>: per picture, how long the window thread worked on each kind of message (wall clock and its own CPU time), and any
    // single message that took longer than the limit (docs/hitches.md). The picture's lines are printed when it is handed to the screen.
    static double busy[16] = {};
    static std::uint32_t messages[16] = {}, last_frame = 0;
    static double cpu_at_start = 0;
    const bool hitch_on = hitch::on();
    trip::serve_all();
    for (std::uint32_t n = 1; queue::render().peek(h, payload); ++n) {
        trip::serve_all();  // a thread that touched a depth download's memory waits for its bytes
        if (!(n & 7u) && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() > budget_ms) return Rendered::busy;
        bool presented = false;
        hitch::Clock::time_point step_start{};
        double step_cpu = 0;
        if (hitch_on) {
            step_start = hitch::Clock::now();
            step_cpu = hitch::thread_cpu_ms();
            if (!cpu_at_start) cpu_at_start = step_cpu;
        }
        switch (h.type) {
        case queue::kGif: gif::render(static_cast<int>(h.arg0), payload, h.arg1); break;
        case queue::kGifReset: gif::render_reset(); break;
        case queue::kReset: render_reset(); break;
        case queue::kSoftReset: soft_reset(); break;
        case queue::kVblank:
            trace::frame_start(h.arg0);
            wideui::frame_end();
            titlemenu::frame_end();
            configrow::frame_end();
            battlebtn::frame_end();  // as vblank() does without the drawing thread: else the Switch Party box is drawn once, never again
            debug_tex_dump(h.arg0);
            if (!backend_on()) frame_stats(nullptr);  // PS2_GS_STATS only
#ifdef PS2_GPU
            if (gpu_on()) gpu::flush();
#endif
            break;
        case queue::kRegisters:  // another renderer's vertical blank, right before kPresent (arg0 1) or kVblank (0)
            if (const Backend *b = backend()) {
                PrivRegs regs;
                std::memcpy(&regs, payload, sizeof regs);
                backend_vsync(*b, regs);
                if (!h.arg0) g_backend_vsynced = false;
            }
            break;
        case queue::kPresent: {
            DisplayRegs regs;
            std::memcpy(&regs, payload, sizeof regs);
#ifdef PS2_GPU
            for (int i = 0; i < 2; ++i)
                if ((regs.pmode >> i) & 1u) gpu::note_shown_buffer(static_cast<std::uint32_t>(regs.dispfb[i]) & 0x1FFu);
#endif
            if (h.arg1 >= 2) {  // post_leave_out
#ifdef PS2_GPU
                gpu::g_leave_out = h.arg1 == 2;
#endif
                break;
            }
            if (h.arg1 == 1) {  // post_keep_depth
#ifdef PS2_GPU
                if (gpu_on()) present(regs, false);
#endif
                break;
            }
            g_present_frame = h.arg0;
            on_present(regs);
            presented = true;
            break;
        }
        case queue::kState: serve_state(payload); break;
        case queue::kRenderer: serve_renderer(h.arg0 != 0); break;
        case queue::kIdle:
            flush_and_wait();
            g_idle_done.fetch_add(1);
            queue::notify(g_idle_done);
            break;
        case queue::kDownload: {
            std::uintptr_t target;
            std::memcpy(&target, payload, sizeof target);
            exact_download();
            render_read_image(reinterpret_cast<std::uint8_t *>(target), h.arg0);
            g_downloads.fetch_add(1);
            queue::notify(g_downloads);
            break;
        }
        case queue::kDownloadTrip: {
#ifdef PS2_GPU
            trip::Payload p;
            std::memcpy(&p, payload, sizeof p);
            trip::on_download(p, h.arg0);
#endif
            break;
        }
        case queue::kDownloadAsync: {
            DownloadKey key;
            std::memcpy(&key, payload, sizeof key);
            std::vector<std::uint8_t> fresh(static_cast<std::size_t>(h.arg0) * 16);
            render_read_image(fresh.data(), h.arg0);
            if (const Backend *b = backend()) b->transfer_registers(g_state.bitbltbuf, g_state.trxpos, g_state.trxreg);
            if (key.buf == g_state.bitbltbuf && key.pos == g_state.trxpos && key.reg == g_state.trxreg) remember(key, fresh.data(), fresh.size(), true);
            else forget(key);
            break;
        }
        default: break;
        }
        if (hitch_on) {
            const double ms = hitch::ms_since(step_start);
            const unsigned kind = h.type < 16 ? h.type : 15;
            busy[kind] += ms;
            ++messages[kind];
            if (h.type == queue::kVblank) last_frame = h.arg0;
            if (ms > hitch::threshold_ms())
                std::fprintf(stderr, "[hitch] window thread: one message of kind %u (arg %u, %u bytes) took %.1f ms (its CPU time %.1f ms), around frame %u\n", h.type, h.arg0, h.arg1, ms,
                             hitch::thread_cpu_ms() - step_cpu, last_frame);
            if (presented) {
                double total = 0;
                for (const double b : busy) total += b;
                static std::FILE *const table = [] {  // PS2_HITCH_PICTURES=<file>: one line per picture
                    const std::string path = os::env("PS2_HITCH_PICTURES");
                    std::FILE *f = path.empty() ? nullptr : os::open(path.c_str(), "w");
                    if (f) std::fprintf(f, "frame gap_ms gif_msgs gif_ms other_ms flush_ms acquire_ms submit_ms present_ms\n");
                    return f;
                }();
                if (table) {
                    static hitch::Clock::time_point last_picture = hitch::Clock::now();
                    const auto now = hitch::Clock::now();
                    const hitch::PictureTimes &pt = hitch::picture_times();
                    std::fprintf(table, "%u %.2f %u %.2f %.2f %.2f %.2f %.2f %.2f\n", last_frame, std::chrono::duration<double, std::milli>(now - last_picture).count(), messages[queue::kGif],
                                 busy[queue::kGif], total - busy[queue::kGif] - busy[queue::kPresent], pt.flush, pt.acquire, pt.submit, pt.present);
                    last_picture = now;
                }
                if (total > hitch::threshold_ms()) {
                    std::fprintf(stderr, "[hitch] window thread, picture after frame %u: %.1f ms busy (CPU %.1f ms):", last_frame, total, hitch::thread_cpu_ms() - cpu_at_start);
                    static const char *const names[] = {"wrap", "gif", "gif-reset", "reset", "soft-reset", "vblank", "present", "download", "vif1", "vif1-write", "vu-reset", "state", "vu-fence", "download-async", "path3-idle"};
                    for (unsigned k = 0; k < 16; ++k)
                        if (messages[k]) std::fprintf(stderr, " %s %u msgs %.1f ms;", k < sizeof names / sizeof *names ? names[k] : "other", messages[k], busy[k]);
                    std::fprintf(stderr, "\n");
                }
                for (unsigned k = 0; k < 16; ++k) busy[k] = 0, messages[k] = 0;
                cpu_at_start = 0;
            }
        }
        queue::render().pop(h);
        if (presented) {
            g_presented.fetch_add(1);
            queue::notify(g_presented);
            return Rendered::presented;
        }
    }
    return Rendered::idle;
}

std::uint64_t primitives_drawn() { return g_primitives; }  // another renderer counts its own (PS2_GS_STATS)

// Another renderer's picture memory, for the two dumps below (one thread only: the renderer belongs to the drawing thread).
static void fetch_memory() {
    const Backend *b = queue::active() ? nullptr : backend();
    static State none;
    Extras extras;
    if (b) b->save(none, g_memory, extras);
}

void close_backend() {
    if (!g_backend_open) return;
    g_backend.load()->close();
    g_backend_open = false;
    g_backend.store(nullptr);
}

void dump_region(const char *spec) {
    fetch_memory();
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) gpu::download(g_memory);
#endif
    unsigned bp = 0, bw = 0, psm = 0, w = 0, h = 0;
    char path[256] = {};
    if (std::sscanf(spec, "%x,%u,%u,%u,%u,%255s", &bp, &bw, &psm, &w, &h, path) != 6) return;
    std::FILE *f = os::open(path, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (unsigned y = 0; y < h; ++y)
        for (unsigned x = 0; x < w; ++x) {
            const std::uint32_t c = read_pixel(psm, bp, bw, x, y);
            const std::uint8_t px[3] = {static_cast<std::uint8_t>(c), static_cast<std::uint8_t>(c >> 8), static_cast<std::uint8_t>(c >> 16)};
            std::fwrite(px, 1, 3, f);
        }
    std::fclose(f);
}

// PS2_DUMP_VRAM_RAW=<path>: the 4 MB of graphics memory as the program ends, and its hash on the log.
void dump_raw(const char *path) {
    fetch_memory();
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster()) gpu::download(g_memory);
#endif
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint32_t i = 0; i < kMemorySize; ++i) h = (h ^ g_memory[i]) * 1099511628211ull;
    std::fprintf(stderr, "[gs] graphics memory hash %016llx\n", static_cast<unsigned long long>(h));
    if (std::FILE *f = os::open(path, "wb")) {
        std::fwrite(g_memory, 1, kMemorySize, f);
        std::fclose(f);
    }
}

void stats() {
    if (const std::string spec = os::env("PS2_DUMP_VRAM"); !spec.empty()) dump_region(spec.c_str());
    if (const std::string raw = os::env("PS2_DUMP_VRAM_RAW"); !raw.empty()) dump_raw(raw.c_str());
#ifdef PS2_GPU
    gpu::stats();
#endif
    std::fprintf(stderr, "[gs] %llu primitives drawn, register writes:", static_cast<unsigned long long>(g_primitives));
    for (int r = 0; r < 128; ++r)
        if (g_writes[r]) std::fprintf(stderr, " %02X:%llu", r, static_cast<unsigned long long>(g_writes[r]));
    std::fprintf(stderr, "\n");
}

}

namespace ps2::gs {

namespace {

std::atomic<std::uint32_t> g_state_done{0};
std::string g_state_error;

// The colour table of the texture in use from g_memory into g_state.clut, for a state whose own is not known.
void reread_clut() {
    const Context &c = g_state.ctx[(g_state.prim >> 9) & 1u];
    const std::uint32_t psm = static_cast<std::uint32_t>(c.tex0 >> 20) & 0x3Fu;
    if ((psm & 7u) == 3u || (psm & 7u) == 4u) read_clut(c.tex0);
}

// What the painter has besides g_state, for a state or another renderer; its picture memory is in g_memory already.
void painter_extras(Extras &e) {
#ifdef PS2_GPU
    if (gpu_on() && !cpu_raster() && (g_state.trxdir & 3u) == 0 && g_transfer.active) {  // the graphics chip's side knows where an upload is
        g_transfer.active = gpu::image_progress(g_transfer.x, g_transfer.y, g_carry, e.part_bytes);
        g_carried = g_transfer.active ? e.part_bytes : 0;
        if (!g_transfer.active) g_transfer.x = g_transfer.y = 0;
    }
#endif
    e.transfer = g_transfer.active && (g_state.trxdir & 3u) < 2;
    e.x = g_transfer.x, e.y = g_transfer.y;
    e.part_bytes = static_cast<std::uint32_t>(g_carried);
    std::memcpy(e.part, g_carry, sizeof e.part);
    e.clut = true;
    std::memcpy(e.clut_cbp, g_clut_cbp, sizeof e.clut_cbp);
}

// The other direction: g_state and g_memory are another renderer's or a state's.
void extras_to_painter(const Extras &e) {
    g_transfer.active = e.transfer;
    g_transfer.x = e.x, g_transfer.y = e.y;
    g_carried = e.part_bytes;
    std::memcpy(g_carry, e.part, sizeof e.part);
    if (!e.clut) reread_clut();
    std::memcpy(g_clut_cbp, e.clut_cbp, sizeof e.clut_cbp);
}

void render_state(ps2::state::Stream &s) {
    flush_and_wait();
    if (s.loading()) {
        // What was read back from the picture memory of the program that has run on is not the picture memory that is loaded now: the
        // copies kept to answer the next read (and the ranges that are read a frame late) start again, as in a program that was
        // started to load the state.
        {
            std::lock_guard lock(g_cache_mutex);
            g_download_cache.clear();
            g_download_cache_count.store(0, std::memory_order_relaxed);
        }
#ifdef PS2_GPU
        g_seen_ranges.clear();
        g_transfer_stale = false;
#endif
    }
    std::vector<std::uint32_t> vram, clut;
    std::uint32_t scale = 1;
    Extras extras;
    if (s.saving()) {
        if (const Backend *b = backend()) {
            feed::settle();
            if (!b->save(g_state, g_memory, extras)) throw std::runtime_error("the renderer gave no state");
            extras_to_painter(extras);
        } else {
#ifdef PS2_GPU
            if (gpu_on()) {
                gpu::download(g_memory);
                gpu::read_state(vram, scale, clut);
                if (!cpu_raster()) std::copy_n(clut.begin(), std::min<std::size_t>(clut.size(), 512), g_state.clut);
            }
#endif
            painter_extras(extras);
        }
        g_transfer.mark = kMarked | kMarkClut | (g_field_read_early ? kMarkEarly : 0u);
        g_transfer.cbp = ((g_clut_cbp[0] + 1) & 0x7FFFu) | ((g_clut_cbp[1] + 1) & 0x7FFFu) << 16;
    }
    s.pod(g_state);
    ++g_setup_generation;
    ++g_ui_generation;
    s.pod(g_pmode);
    s.pod(g_smode1);
    s.pod(g_smode2);
    s.pod(g_srfsh);
    s.pod(g_synch1);
    s.pod(g_synch2);
    s.pod(g_syncv);
    s.pod(g_dispfb);
    s.pod(g_display);
    s.pod(g_extbuf);
    s.pod(g_extdata);
    s.pod(g_extwrite);
    s.pod(g_bgcolor);
    s.pod(g_csr);
    s.pod(g_imr);
    s.pod(g_busdir);
    s.pod(g_siglblid);
    if (s.version() >= 9) s.pod(g_finish_pending);
    else g_finish_pending = 0;
    if (s.loading()) g_finish_queued = 0;   // a state keeps the event that is on its way, not the ones queued behind it
    s.pod(g_primitives);
    s.pod(g_odd_field);
    s.pod(g_transfer);
    s.pod(g_carry);
    s.size(g_carried);
    s.bytes(g_memory, kMemorySize);
    s.pod(scale);
    s.vec(vram);
    s.vec(clut);
    if (s.loading()) {
        const bool marked = (g_transfer.mark & 0xFFFF0000u) == kMarked;
        const auto any = [](std::uint32_t word) { return word != 0; };
        if (clut.size() >= 512) std::copy_n(clut.begin(), 512, g_state.clut);
        // an older state: the painter's has the table, PCSX2's renderer's had none (all zero)
        extras.clut = marked ? (g_transfer.mark & kMarkClut) != 0 : std::any_of(std::begin(g_state.clut), std::end(g_state.clut), any);
        for (int i = 0; i < 2; ++i) extras.clut_cbp[i] = marked ? ((g_transfer.cbp >> (i * 16)) & 0x7FFFu) - 1 : Extras::kNoCbp;
        extras.transfer = g_transfer.active;
        extras.x = g_transfer.x, extras.y = g_transfer.y;
        extras.part_bytes = static_cast<std::uint32_t>(g_carried);
        std::memcpy(extras.part, g_carry, sizeof extras.part);
        g_field_read_early = marked && (g_transfer.mark & kMarkEarly);
        if (!backend_on()) extras_to_painter(extras);
    }
#ifdef PS2_GPU
    if (s.loading() && gpu_on()) {
        if (vram.empty()) {
            vram.resize(kMemorySize / 4);
            std::memcpy(vram.data(), g_memory, kMemorySize);
            clut.assign(g_state.clut, g_state.clut + 512);
            scale = 1;
        }
        gpu::write_state(vram, scale, clut);
        if (extras.transfer && (g_state.trxdir & 3u) == 0 && (g_transfer.mark & 0xFFFF0000u) == kMarked) gpu::image_resume(g_state, extras.x, extras.y, extras.part, extras.part_bytes);
    }
#endif
    if (const Backend *b = s.loading() ? backend() : nullptr) feed::forget(), b->load(g_state, g_memory, extras);
}

std::atomic<std::uint32_t> g_renderer_done{0};
std::string g_renderer_error;

// A long stop of the drawing thread with the window still answering, where the host offers that (Windows).
void while_busy(const std::function<void()> &work) {
    if (g_options.while_busy) g_options.while_busy(work);
    else work();
}

bool window_to_painter() {
#ifdef PS2_GPU
    if (!g_window.known) return true;
    const gpu::SurfaceTarget target{static_cast<gpu::SurfaceTarget::Kind>(g_window.kind), g_window.display, g_window.window, g_window.surface, g_window.selector, g_window.width, g_window.height};
    return gpu::attach_surface(target);
#else
    return !g_window.known;
#endif
}

// The state in g_state, g_memory and `extras` into the painter that has just been opened.
void fill_painter(const Extras &extras) {
    extras_to_painter(extras);
    ++g_setup_generation;
#ifdef PS2_GPU
    g_seen_ranges.clear();
    g_transfer_stale = false;
    if (!gpu_on()) return;
    std::vector<std::uint32_t> vram(kMemorySize / 4);
    std::memcpy(vram.data(), g_memory, kMemorySize);
    gpu::write_state(vram, 1, std::vector<std::uint32_t>(g_state.clut, g_state.clut + 512));
    if (extras.transfer && (g_state.trxdir & 3u) == 0) gpu::image_resume(g_state, extras.x, extras.y, extras.part, extras.part_bytes);
#endif
}

bool open_for_window(std::uint32_t scale) {
    if (g_window.known && !g_offered->set_window(g_window.kind, g_window.display, g_window.window, g_window.surface, g_window.width, g_window.height)) return false;
    return open_offered(scale);
}

// On the drawing thread, between two frames. The new renderer is opened before the old one is given up, except for the window, which takes
// only one swap chain.
bool change_renderer(bool other, std::string &why) {
    if (!g_offered) {
        why = "this program has only one renderer";
        return false;
    }
    if (other == backend_on()) return true;
    const auto start = std::chrono::steady_clock::now();
    Extras extras;
    flush_and_wait();
    if (other) {
#ifdef PS2_GPU
        if (gpu_on() && (cpu_raster() || !gpu::can_suspend())) {
            why = "the graphics switches of this run keep the classic renderer";
            return false;
        }
        std::vector<std::uint32_t> vram, clut;
        std::uint32_t at_scale = 1;
        if (gpu_on()) {
            gpu::download(g_memory);
            gpu::read_state(vram, at_scale, clut);
            std::copy_n(clut.begin(), std::min<std::size_t>(clut.size(), 512), g_state.clut);
            vram = {};
        }
#endif
        painter_extras(extras);
#ifdef PS2_GPU
        if (gpu_on()) gpu::detach_surface();
#endif
        const std::uint32_t now_at = video_scale();
        if (!open_for_window(g_scale_beyond && now_at == 4 ? g_scale_beyond : now_at)) {
            why = std::string(g_offered->name) + "'s renderer could not start";
            set_video_scale(now_at);
            if (!window_to_painter()) std::fprintf(stderr, "[gs] the painter did not get the window back: no picture until the next start\n");
            return false;
        }
        g_backend.store(g_offered);
        g_backend_vsynced = false;
        feed::forget();
        g_offered->load(g_state, g_memory, extras);
#ifdef PS2_GPU
        if (gpu_on()) gpu::suspend();
#endif
    } else {
        if (!g_backend_open) {  // chosen, but nothing was drawn yet
            why = "the renderer is not open yet";
            return false;
        }
        feed::settle();
        if (!g_offered->save(g_state, g_memory, extras)) {
            why = "the renderer gave no state";
            return false;
        }
        const std::uint32_t asked = video_scale();
        g_scale_beyond = asked > 4 ? asked : 0;
        const std::uint32_t scale = std::min(asked, 4u);
#ifdef PS2_GPU
        bool ready = false;
        while_busy([&] { ready = gpu::suspended() ? gpu::resume(scale) : gpu::init(gpu::Mode::primary, scale); });
        if (!ready) {
            set_video_scale(asked);
            why = "the classic renderer could not start";
            return false;
        }
#endif
        g_offered->close();
        g_backend_open = false;
        g_backend.store(nullptr);
        if (!window_to_painter()) {
            why = "the classic renderer did not get the window";
#ifdef PS2_GPU
            gpu::suspend();
#endif
            if (open_for_window(asked)) {
                g_backend.store(g_offered);
                feed::forget();
                g_offered->load(g_state, g_memory, extras);
            }
            return false;
        }
        fill_painter(extras);
        set_video_scale(scale);
    }
    gif::renderer_changed(other);
    std::fprintf(stderr, "[gs] frame %llu: %s draws from here on (%ux), changed in %.0f ms\n", static_cast<unsigned long long>(frame_count()),
                 other ? (std::string(g_offered->name) + "'s renderer").c_str() : "the painter", video_scale(),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    return true;
}

}

static bool g_renderer_ok = false;

static void serve_renderer(bool other) {
    g_renderer_ok = change_renderer(other, g_renderer_error);
    g_renderer_done.fetch_add(1);
    queue::notify(g_renderer_done);
}

bool use_backend(bool other, std::string &why) {
#ifdef PS2_GPU
    trip::resolve([](const trip::Armed &) { return true; });  // a depth download that only the old renderer holds
#endif
    g_renderer_error.clear();
    if (queue::active()) {
        const std::uint32_t seen = g_renderer_done.load();
        queue::post(queue::kRenderer, other, 0, nullptr, 0);
        while (g_renderer_done.load() == seen) queue::wait(g_renderer_done, seen, queue::Wait::State);
    } else {
        serve_renderer(other);
    }
    why = g_renderer_error;
    if (!g_renderer_ok) std::fprintf(stderr, "[gs] the renderer stays: %s\n", why.c_str());
    return g_renderer_ok;
}

void serve_state(const void *payload) {
    std::uintptr_t target;
    std::memcpy(&target, payload, sizeof target);
    try {
        render_state(*reinterpret_cast<ps2::state::Stream *>(target));
    } catch (const std::exception &e) {
        g_state_error = e.what();
    }
    g_state_done.fetch_add(1);
    queue::notify(g_state_done);
}

void state(ps2::state::Stream &s) {
    s.tag("gs");
    if (!queue::active()) {
        render_state(s);
        return;
    }
    g_state_error.clear();
    const std::uint32_t seen = g_state_done.load();
    const std::uintptr_t target = reinterpret_cast<std::uintptr_t>(&s);
    queue::post(queue::kState, 0, 0, &target, sizeof target);
    while (g_state_done.load() == seen) queue::wait(g_state_done, seen, queue::Wait::State);
    if (!g_state_error.empty()) throw std::runtime_error(g_state_error);
}

}

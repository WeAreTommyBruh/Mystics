#pragma once

#include "ps2/cpu.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ps2::state {
class Stream;
}

namespace ps2::gs {

inline constexpr std::uint32_t kMemorySize = 4u << 20;

enum Psm : std::uint32_t {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

struct Vertex {
    std::uint32_t x, y, z;
    std::uint8_t r, g, b, a;
    float q, s, t;
    std::uint32_t u, v;
    std::uint8_t f;
};

struct Context {
    std::uint64_t tex0, clamp, tex1, tex2, xyoffset, miptbp1, miptbp2, scissor, alpha, test, fba, frame, zbuf;
};

struct State {
    std::uint64_t prim, prmode, prmodecont, rgbaq, st, uv, fog, texclut, scanmsk, texa, fogcol, dimx, dthe, colclamp, pabe;
    std::uint64_t bitbltbuf, trxpos, trxreg, trxdir;
    Context ctx[2];
    float q;
    Vertex queue[3];
    int count;
    std::uint32_t clut[512];
};

extern State g_state;
extern std::uint32_t g_setup_generation;
std::uint8_t *memory();

void init();
void state(ps2::state::Stream &s);
void reset();
void write(std::uint32_t reg, std::uint64_t value);
void signal(std::uint32_t reg, std::uint64_t value);
// Emulation thread, in console time: the game set FRAME_1 or FRAME_2 by A+D on GIF path `path` (1 to 3). When its base is a shown
// buffer's, the game starts drawing into what the TV shows: the picture pace's sign of a new picture for one-buffer games (kernel::pace_copy).
void frame_set(int path, std::uint64_t value);
// With one thread, gif.cpp sends PATH1 packets through write() between path1_drawing(true) and (false): their SIGNAL, FINISH and LABEL
// are left to gif::deliver_path1 then, as with threads.
void path1_drawing(bool on);
// IMR lets SIGNAL or FINISH interrupt the EE (an idle EE then hands PATH1's on, gif::deliver_path1)
bool path1_may_interrupt();
void raise_finish();
void note_transfer(std::uint32_t reg, std::uint64_t value);
// Emulation thread: the quadwords of the current GS-to-memory download (TRXDIR 1) the game has not read yet, by DMA channel 1 or from
// the VIF1 FIFO, counted from TRXREG and the pixel format since the last TRXDIR write; -1 when that write did not start a download or
// no rectangle was ever set (vif.cpp FQC). PS2_TRACE_DOWNLOADS=1 prints each download's size and what the game read of it.
int download_left();
void write_packed(std::uint32_t reg, const Reg128 &q);
void write_packed_run(const std::uint8_t *data, std::uint32_t count, std::uint64_t regs, std::uint32_t nreg, std::uint32_t reg);
void write_image(const std::uint8_t *data, std::uint32_t qwords);
void read_image(std::uint8_t *data, std::uint32_t qwords);
void render_read_image(std::uint8_t *data, std::uint32_t qwords);
// The depth round trip (gs.cpp). A depth download the emulation thread does not wait for leaves its bytes
// out of main memory, under a page guard, until something touches them; an upload of exactly those bytes reaches the GIF as a
// ticket instead of the bytes. trip_match (any thread, no lock; only the emulation side gets a yes): these qwords are such a
// download's bytes, untouched. A GIF transfer from main memory asks in gif::out, a VIF1 chain's REF tag in dmac::run_chain (the ticket
// then goes through the VIF as DIRECT data, vif::transfer_trip). trip_fetch (any thread but the drawing one): the bytes, waiting for
// the drawing thread if need be. trip_restore and trip_bytes (drawing thread): put the saved memory back in place of the upload under
// way (false if it is not that upload), or give the bytes for a normal one. trip_counts: what it did so far (tests/depth_trip.cpp).
struct TripTicket {
    std::uint32_t slot = 0, id = 0;
};
struct TripCounts {
    std::uint32_t kept = 0, restored = 0, uploaded = 0, resolved = 0, touches = 0;
};
bool trip_match(const std::uint8_t *data, std::uint32_t qwc, TripTicket &ticket);
std::vector<std::uint8_t> trip_fetch(const TripTicket &ticket);
bool trip_restore(const TripTicket &ticket, std::uint32_t qwc, int path);
const std::vector<std::uint8_t> &trip_bytes(const TripTicket &ticket);
TripCounts trip_counts();
void render_reset();

std::uint64_t read_privileged(std::uint32_t address);
void write_privileged(std::uint32_t address, std::uint64_t value);
void vblank(bool start);
bool interlaced_odd_field();
// the title menu's rows and cursor sprite as the last picture drew them (ps2::title_extra); title_extra_hide leaves the cursor out
struct TitleMenuSeen {
    std::uint64_t frame = 0;  // the picture they were seen in (0: never)
    int cursor_x = 0, cursor_y = 0, first_row_y = -1, last_row_y = -1, row_x = 0, row_height = 0, row_texels = 0;
    int row_alpha = 0x80, row_grey = 0x80;  // the brightest row's vertex colour: the game fades its rows in and out with it
    // the lowest row that can be chosen: the game draws a row it does not offer (CONTINUE without a save) at a quarter of the others'
    // alpha, and its cursor does not go there
    int last_lit_row_y = -1;
    int rows = 0, row_y[8] = {}, row_a[8] = {};  // each row's top line and alpha this picture
};
void set_rainbow_palettes(const std::uint64_t *hashes, std::size_t count);
void set_rainbow(bool on);
bool rainbow_on();
TitleMenuSeen title_menu_seen();
// from the pad side each picture: the title menu is up (the extra row is drawn), the extra row is chosen (the game's cursor is left out
// and drawn before the extra row)
void title_extra_state(bool shown, bool selected);
// the extra row was confirmed: the game's rows drawn with this alpha (128 whole, 0 left out), no cursor while leaving
void title_extra_fade(int fade, bool leaving);
// where the extra row's word goes (frame pixels and lines, after the menu's lift) and how bright: the host draws the word over the picture
struct TitleExtraPlace {
    bool shown = false;
    int x = 0, y = 0, height = 0;  // the word's left edge (where the game's words start), its row's top line and height
    int word_x = 0, texels = 0;    // where title_extra_word's first column goes, and the texels of its rows' height
    double alpha = 1.0, grey = 1.0;
};
TitleExtraPlace title_extra_place();
// the extra row's word made from the game's own letters (PS2_TITLE_EXTRA_TEXT), RGBA in texels of its texture; false before it is
bool title_extra_word(std::vector<std::uint32_t> &rgba, int &width, int &height);
// The extra row of a game's own options page (ps2/video.hpp config_row): from the pad side each picture, the page is up and the extra row
// is chosen; the GS answers with the picture the page was last seen settled in (its rows where the game puts them, not sliding in).
void config_row_state(bool shown, bool selected);
bool config_row_seen();
// the battle's Switch Party button, drawn as a command box (gs.cpp battlebtn); seen: drawn lately, with its box in the game's 640x224 page
void set_battle_button(bool show, const std::string &text);
bool battle_button_seen(int &x0, int &y0, int &x1, int &y1);  // the page was seen settled in one of the last few pictures

// Base pointer and buffer width of the texture's mip levels 0 to 6 (TEX0, TEX1 MTBA, MIPTBP1/2), the same for both renderers.
void mip_levels(const Context &c, std::uint32_t bp[7], std::uint32_t bw[7]);
std::uint32_t address32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);
std::uint32_t address_z32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);  // the byte a PSMZ32 pixel lives at
// Byte base of the page containing (x, y), and the row's byte offsets within that page.
std::uint32_t address32_page_row(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, const std::uint32_t *&offsets);
std::uint32_t read_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);
void write_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t value);

// The second read circuit of the picture: when a game turns on both circuits of the display (PMODE EN1 and EN2), the picture of
// circuit 2 is the one in `DisplaySource`, and circuit 1 shows over a rectangle of it (a strip, a window) instead of it. Positions are
// in pixels of the picture, measured from its top left corner; the rectangle may stick out of the picture, which clips it.
struct DisplayOverlay {
    bool active = false;
    std::uint32_t fbp = 0, fbw = 0, psm = 0, dbx = 0, dby = 0;  // where circuit 1 reads, like the source's own
    std::int32_t x = 0, y = 0;                                  // top left corner of its rectangle in the picture
    std::uint32_t width = 0, height = 0;                        // size of its rectangle, in picture pixels
};

struct DisplayRegs {
    std::uint64_t pmode, smode2, dispfb[2], display[2];
};
DisplayRegs display_regs();

bool display(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display(const DisplayRegs &regs, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
// Frame for hosts that draw it themselves, with interlaced fields blended like present(); may lag a frame.
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool copy_frame(const DisplayRegs &regs, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
void set_window_display(int kind, void *display);  // before init (ps2/system.hpp)
bool attach_window(int kind, void *display, std::uint64_t window, void *surface, const char *selector, std::uint32_t width, std::uint32_t height);
void detach_window();
void resize_window(std::uint32_t width, std::uint32_t height);
bool present();
bool present(const DisplayRegs &regs, bool show = true);  // show false: only keep the frame's depth (keep_depth)
void keep_depth();  // a frame the screen does not get (speed-up): its depth is kept for the depth effects
void start_thread();
void flush_and_wait();
void post_present();
void post_leave_out(bool on);  // from here on the shapes are not drawn (Skip Arts: frames nobody sees), or are again
void post_keep_depth();  // speed-up, a frame not shown: the drawing thread keeps its depth (keep_depth)
std::uint32_t present_frame();  // the emulation frame the picture that is being presented belongs to (drawing thread)
Rendered render_pending(const std::function<void(const DisplayRegs &)> &on_present, double budget_ms);
double gpu_busy_ms();
std::uint64_t primitives_drawn();
void stats();

}

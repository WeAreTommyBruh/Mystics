#include "gamemenu.hpp"

#include "ps2/disc.hpp"

#include <algorithm>
#include <sstream>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>

namespace gamemenu {

namespace {

// ---------------------------------------------------------------- the game's art, read from the disc

// A 256 x 256 sheet of 8-bit texels and its palette (straight RGBA, alpha 0 to 0x80 as the PS2 has it)
struct Sheet {
    std::vector<std::uint8_t> texels;
    std::array<std::uint32_t, 256> clut{};
    bool ok() const { return texels.size() == 256 * 256; }
    std::uint32_t at(int x, int y) const { return clut[texels[static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(x)]]; }
};

struct Assets {
    bool ready = false;
    Sheet panels, labels, icons, icons_xbox, icons_nintendo, font;
};
Assets g_assets;

std::uint16_t u16(const std::uint8_t *p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }
std::uint32_t u32(const std::uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }

// Legaia 2's FS.DIR (host/undub.cpp has the same): scrambled with a running XOR, then 16-byte rows, a name in two reversed halves
struct Files {
    std::vector<std::uint8_t> dir;
    std::size_t root = 0;
    std::uint32_t bin = 0;
    bool open(std::string &why) {
        const auto d = ps2::disc::find("FS.DIR"), b = ps2::disc::find("FS.BIN");
        if (!d || !b) return why = "the disc has no FS.DIR / FS.BIN", false;
        dir.resize((d->size + ps2::disc::kSector - 1) / ps2::disc::kSector * ps2::disc::kSector);
        if (dir.size() < 32 || !ps2::disc::read(d->sector, static_cast<std::uint32_t>(dir.size() / ps2::disc::kSector), dir.data()))
            return why = "FS.DIR cannot be read", false;
        dir.resize(d->size);
        std::uint32_t key = 0x6E6B7270u * (u16(&dir[4]) ^ u16(&dir[6]));
        for (std::size_t at = 16; at + 4 <= dir.size(); at += 4) {
            const std::uint32_t v = u32(&dir[at]) ^ key;
            for (int i = 0; i < 4; ++i) dir[at + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v >> (8 * i));
            key = key * 5 + 1;
        }
        for (std::size_t at = 16; at + 16 <= dir.size(); at += 4)
            if (std::memcmp(&dir[at], "TOOR", 4) == 0 && dir[at + 4] == 1) {
                root = at;
                bin = b->sector;
                return true;
            }
        return why = "FS.DIR has no root", false;
    }
    std::optional<std::vector<std::uint8_t>> read(const std::string &name) {
        for (std::size_t at = root; at + 16 <= dir.size(); at += 16) {
            const std::uint8_t *r = &dir[at];
            char stored[9] = {};
            for (int i = 0; i < 4; ++i) stored[i] = static_cast<char>(r[3 - i]), stored[4 + i] = static_cast<char>(r[15 - i]);
            if (r[4] == 0 || name != stored) continue;
            const std::uint32_t sectors = u16(r + 6), sector = u32(r + 8);
            if (!sectors || sectors > 64) return std::nullopt;
            std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sectors) * ps2::disc::kSector);
            if (!ps2::disc::read(bin + sector, sectors, bytes.data())) return std::nullopt;
            return bytes;
        }
        return std::nullopt;
    }
};

// rw_*.dat: a 256-byte header, the palette (its entries 8-15 and 16-23 of each 32 swapped, as the GS keeps them), 256 x 256 texels
bool sheet(const std::vector<std::uint8_t> &file, Sheet &out) {
    if (file.size() < 0x500 + 65536) return false;
    for (int i = 0; i < 256; ++i) {
        const int stored = (i & ~0x18) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
        out.clut[static_cast<std::size_t>(i)] = u32(&file[0x100 + static_cast<std::size_t>(stored) * 4]);
    }
    out.texels.assign(file.begin() + 0x500, file.begin() + 0x500 + 65536);
    return true;
}

// sys_tmd.dat: the menu font, 4-bit, 256 x 256 from 0x580 (128 bytes a row, the low nibble first), its 16 colours at 0x100 and 0x140
bool font_sheet(const std::vector<std::uint8_t> &file, Sheet &out) {
    if (file.size() < 0x580 + 128 * 256) return false;
    for (int i = 0; i < 16; ++i) out.clut[static_cast<std::size_t>(i)] = u32(&file[(i < 8 ? 0x100 : 0x140 - 32) + static_cast<std::size_t>(i) * 4]);
    out.texels.resize(65536);
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
            const std::uint8_t b = file[0x580 + static_cast<std::size_t>(y) * 128 + static_cast<std::size_t>(x / 2)];
            out.texels[static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(x)] = static_cast<std::uint8_t>(x & 1 ? b >> 4 : b & 15);
        }
    return true;
}

// The face buttons with letters (gs.cpp padicons does the same to the game's own upload): the symbol's colours become the button's
// grey, then the letter is drawn in two-texel rows (the icons are drawn half as high as they are)
void letter_icons(Sheet &s, const char *const letters) {
    struct Shape {
        char letter;
        const char *rows[5];
    };
    static const Shape kShapes[] = {
        {'X', {"##...##", ".##.##.", "..###..", ".##.##.", "##...##"}},
        {'Y', {"##...##", ".##.##.", "..###..", "..###..", "..###.."}},
        {'B', {"######.", "##...##", "######.", "##...##", "######."}},
        {'A', {".#####.", "##...##", "#######", "##...##", "##...##"}},
    };
    static const float kCentre[4] = {11.5f, 35.5f, 60.5f, 83.5f};       // Square, Triangle, Circle, Cross
    static const std::uint8_t kColour[4] = {195, 25, 0xD9, 237};       // their symbols' own colours
    for (int i = 0; i < 4; ++i) {
        for (int y = 194; y < 214; ++y)
            for (int x = 0; x < 100; ++x) {
                std::uint8_t &t = s.texels[static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(x)];
                if (std::fabs(static_cast<float>(x) - kCentre[i]) <= 11.5f && t >= 0xCFu && t <= 0xE0u) t = 0xCE;
            }
        const Shape *shape = nullptr;
        for (const Shape &sh : kShapes)
            if (sh.letter == letters[i]) shape = &sh;
        if (!shape) continue;
        const int left = static_cast<int>(kCentre[i] - 3.0f);
        for (int r = 0; r < 10; ++r)
            for (int c = 0; c < 7; ++c)
                if (shape->rows[r / 2][c] == '#') s.texels[static_cast<std::size_t>(198 + r) * 256 + static_cast<std::size_t>(left + c)] = kColour[i];
    }
}

// ---------------------------------------------------------------- the font

// Legaia 2's menu font: 16 x 16 cells, letters drawn 16 wide and 8 lines high, 10 pixels apart. Codes below 0x20 are its arrows.
constexpr char kLeftArrow = '\x10', kRightArrow = '\x11', kUpArrow = '\x12', kDownArrow = '\x13';
struct Cell {
    int u, v;
    bool low;  // drawn one line lower (the small letters)
};
std::optional<Cell> cell(char ch) {
    static const char *const kRows[] = {"0123456789.-!/%+", "ABCDEFGHIJKLMNOP", "QRSTUVWXYZ:;()\x01\x01", "abcdefghijklmnop",
                                        "qrstuvwxyz_\x01\x01?,\x27"};
    for (int r = 0; r < 5; ++r)
        for (int i = 0; i < 16; ++i)
            if (kRows[r][i] == ch) return Cell{i * 16, 160 + r * 16, r >= 3};
    switch (ch) {
    case '&': return Cell{0, 144, false};
    case kRightArrow: return Cell{4 * 16, 144, false};
    case kLeftArrow: return Cell{5 * 16, 144, false};
    case kUpArrow: return Cell{6 * 16, 144, false};
    case kDownArrow: return Cell{7 * 16, 144, false};
    case '#': return Cell{10 * 16, 144, false};
    case '^': return Cell{12 * 16, 144, false};
    case '=': return Cell{13 * 16, 144, false};
    case '|': return Cell{14 * 16, 144, false};
    case '~': return Cell{13 * 16, 128, false};
    case '{': return Cell{14 * 16, 128, false};
    case '}': return Cell{15 * 16, 128, false};
    case '$': return Cell{12 * 16, 112, false};
    case '@': return Cell{13 * 16, 112, false};
    default: return std::nullopt;
    }
}

// ---------------------------------------------------------------- drawing

// The page is laid out as the game lays out its own: 640 pixels across, 224 lines down (each two lines of the picture)
struct Canvas {
    quickmenu::Picture *out = nullptr;
    double sx = 1, sy = 1;  // picture pixels per game pixel and per game line
    int clip_x0 = 0, clip_y0 = 0, clip_x1 = 0, clip_y1 = 0;  // picture pixels
    void unclip() { clip_x0 = clip_y0 = 0, clip_x1 = out->width, clip_y1 = out->height; }
    void clip(double x0, double y0, double x1, double y1) {
        clip_x0 = std::max(0, static_cast<int>(std::lround(x0 * sx))), clip_y0 = std::max(0, static_cast<int>(std::lround(y0 * sy)));
        clip_x1 = std::min(out->width, static_cast<int>(std::lround(x1 * sx))), clip_y1 = std::min(out->height, static_cast<int>(std::lround(y1 * sy)));
    }
};

struct Colour {
    double r, g, b, a;  // 0x80 is 1 (the GS's modulate)
};
Colour rgba(std::uint32_t v) {  // 0xRRGGBBAA, as the traces print the game's vertex colours
    return {static_cast<double>(v >> 24), static_cast<double>((v >> 16) & 0xFF), static_cast<double>((v >> 8) & 0xFF), static_cast<double>(v & 0xFF)};
}

enum class Blend { normal, add };

void put(Canvas &c, int px, int py, double r, double g, double b, double a, Blend blend) {
    if (a <= 0) return;
    a = std::min(a, 1.0);
    std::uint32_t &d = c.out->rgba[static_cast<std::size_t>(py) * static_cast<std::size_t>(c.out->width) + static_cast<std::size_t>(px)];
    const double dr = d & 0xFF, dg = (d >> 8) & 0xFF, db = (d >> 16) & 0xFF, da = (d >> 24) / 255.0;
    double nr, ng, nb;
    if (blend == Blend::add) nr = dr + r * a, ng = dg + g * a, nb = db + b * a;
    else if (da <= 0) nr = r, ng = g, nb = b;
    else nr = dr + (r - dr) * a, ng = dg + (g - dg) * a, nb = db + (b - db) * a;
    const double na = blend == Blend::add ? std::max(da, a) : da + a * (1 - da);
    const auto byte = [](double v) { return static_cast<std::uint32_t>(std::clamp(v + 0.5, 0.0, 255.0)); };
    d = byte(nr) | byte(ng) << 8 | byte(nb) << 16 | byte(na * 255) << 24;
}

int g_filter = 1;  // Prompts::filter of the drawing being made

// A box of a sheet onto the page (game pixels and lines), sampled sharp: each texel a block of the picture's pixels, blended at its
// edges only. `shade` gives the vertex colour at a place of the page (the game's windows darken towards their bottom right).
template <typename Shade>
void sprite(Canvas &c, const Sheet &s, double u0, double v0, double u1, double v1, double x0, double y0, double x1, double y1, Shade shade,
            Blend blend = Blend::normal) {
    const int px0 = std::max(c.clip_x0, static_cast<int>(std::lround(x0 * c.sx))), px1 = std::min(c.clip_x1, static_cast<int>(std::lround(x1 * c.sx)));
    const int py0 = std::max(c.clip_y0, static_cast<int>(std::lround(y0 * c.sy))), py1 = std::min(c.clip_y1, static_cast<int>(std::lround(y1 * c.sy)));
    if (px0 >= px1 || py0 >= py1) return;
    const double du = (u1 - u0) / ((x1 - x0) * c.sx), dv = (v1 - v0) / ((y1 - y0) * c.sy);  // texels per picture pixel
    const int tu0 = static_cast<int>(std::floor(std::min(u0, u1) + 0.01)), tu1 = static_cast<int>(std::ceil(std::max(u0, u1) - 0.01)) - 1;
    const int tv0 = static_cast<int>(std::floor(std::min(v0, v1) + 0.01)), tv1 = static_cast<int>(std::ceil(std::max(v0, v1) - 0.01)) - 1;
    // the blend between two texels, as the game's Text and menus setting has it (gs.wgsl sharpen): over 2 picture pixels (sharp),
    // over 1 (sharpest), or over the whole texel (soft and bilinear: plain bilinear filtering)
    const double blend_pixels = g_filter == 1 ? 2.0 : g_filter == 2 ? 1.0 : 0.0;
    const auto sharp = [blend_pixels](double f, double per) {
        if (blend_pixels <= 0) return f;
        return std::clamp((f - 0.5) / std::max(std::fabs(per) * blend_pixels, 1e-6) + 0.5, 0.0, 1.0);
    };
    for (int py = py0; py < py1; ++py) {
        const double v = v0 + ((py + 0.5) - y0 * c.sy) * dv - 0.5;
        const int iv = static_cast<int>(std::floor(v));
        const double fv = sharp(v - iv, dv);
        const int va = std::clamp(iv, tv0, tv1), vb = std::clamp(iv + 1, tv0, tv1);
        for (int px = px0; px < px1; ++px) {
            const double u = u0 + ((px + 0.5) - x0 * c.sx) * du - 0.5;
            const int iu = static_cast<int>(std::floor(u));
            const double fu = sharp(u - iu, du);
            const int ua = std::clamp(iu, tu0, tu1), ub = std::clamp(iu + 1, tu0, tu1);
            const std::uint32_t t[4] = {s.at(ua, va), s.at(ub, va), s.at(ua, vb), s.at(ub, vb)};
            const double w[4] = {(1 - fu) * (1 - fv), fu * (1 - fv), (1 - fu) * fv, fu * fv};
            double r = 0, g = 0, b = 0, a = 0;
            for (int i = 0; i < 4; ++i) {
                const double ta = std::min<double>(t[i] >> 24, 128) / 128.0 * w[i];
                r += (t[i] & 0xFF) * ta, g += ((t[i] >> 8) & 0xFF) * ta, b += ((t[i] >> 16) & 0xFF) * ta, a += ta;
            }
            if (a <= 0) continue;
            r /= a, g /= a, b /= a;
            const Colour k = shade(px / c.sx, py / c.sy);
            put(c, px, py, std::min(255.0, r * k.r / 128), std::min(255.0, g * k.g / 128), std::min(255.0, b * k.b / 128), a * k.a / 128, blend);
        }
    }
}
template <typename Shade>
void sprite(Canvas &c, const Sheet &s, double u0, double v0, double u1, double v1, double x0, double y0, double x1, double y1, Colour k, Blend blend = Blend::normal) {
    sprite(c, s, u0, v0, u1, v1, x0, y0, x1, y1, [k](double, double) { return k; }, blend);
}
void flat(Canvas &c, double x0, double y0, double x1, double y1, Colour k, Blend blend) {
    const int px0 = std::max(c.clip_x0, static_cast<int>(std::lround(x0 * c.sx))), px1 = std::min(c.clip_x1, static_cast<int>(std::lround(x1 * c.sx)));
    const int py0 = std::max(c.clip_y0, static_cast<int>(std::lround(y0 * c.sy))), py1 = std::min(c.clip_y1, static_cast<int>(std::lround(y1 * c.sy)));
    for (int py = py0; py < py1; ++py)
        for (int px = px0; px < px1; ++px) put(c, px, py, k.r, k.g, k.b, k.a / 128, blend);
}

// one of the game's windows: its panel (corners 4 x 4 texels drawn 8 x 4, the middle 40 x 40 tiled at 80 x 40), shaded as the game
// shades it (lighter at the top left)
void window(Canvas &c, double x0, double y0, double x1, double y1) {
    const Sheet &s = g_assets.panels;
    constexpr double U = 153.6, V = 57.2;
    const auto shade = [=](double x, double y) {
        const double fx = std::clamp((x - x0) / (x1 - x0), 0.0, 1.0), fy = std::clamp((y - y0) / (y1 - y0), 0.0, 1.0);
        const double v = 0x6C - 0x1D * fy - 0x09 * fx;
        return Colour{v, v, v, 0x7F};
    };
    // columns and rows: [place from, to, texel from, to] with the middle tiled
    struct Span {
        double p0, p1, t0, t1;
    };
    const auto spans = [](double a, double b, double edge, double tile, double t) {
        std::vector<Span> out;
        out.push_back({a, a + edge, t, t + 4});
        for (double p = a + edge; p < b - edge - 0.01; p += tile) {
            const double end = std::min(p + tile, b - edge);
            out.push_back({p, end, t + 4, t + 4 + 40 * (end - p) / tile});
        }
        out.push_back({b - edge, b, t + 44, t + 48});
        return out;
    };
    for (const Span &row : spans(y0, y1, 4, 40, V))
        for (const Span &col : spans(x0, x1, 8, 80, U)) sprite(c, s, col.t0, row.t0, col.t1, row.t1, col.p0, row.p0, col.p1, row.p1, shade);
}

struct Word {
    double u0, v0, u1, v1;
};
constexpr Word kMenu{0.8, 128.5, 41.0, 139.5}, kHelp{42.2, 128.5, 78.3, 139.5}, kOption{96.8, 164.6, 150.0, 175.6};

// a header word of the game's (rw_ico2), drawn as it draws them: half as wide again, three quarters as high, with a shadow
void header(Canvas &c, const Word &w, double x, double y) {
    const double wide = (w.u1 - w.u0) * 1.5, high = (w.v1 - w.v0) * 0.75;
    sprite<int>(c, g_assets.labels, w.u0, w.v0, w.u1, w.v1, x + 2, y + 1, x + 2 + wide, y + 1 + high, rgba(0x0101013F));
    sprite<int>(c, g_assets.labels, w.u0, w.v0, w.u1, w.v1, x, y, x + wide, y + high, rgba(0x8080807F));
}

constexpr int kAdvance = 10;
int text_width(const std::string &t) { return static_cast<int>(t.size()) * kAdvance; }
// a line in the game's font, its letters' tops at y (the small letters a line lower, as the game draws them)
void text(Canvas &c, const std::string &t, double x, double y, std::uint32_t colour, double advance = kAdvance) {
    for (char ch : t) {
        if (const auto k = cell(ch)) {
            const double ty = y + (k->low ? 1 : 0);
            // 15 of the cell's 16 texel rows: its last holds a pixel of some letters below it on the sheet
            sprite<int>(c, g_assets.font, k->u, k->v, k->u + 16, k->v + 15, x, ty, x + 16, ty + 7.5, rgba(colour));
        }
        x += advance;
    }
}
// a line that must fit in `room` pixels: its letters closer together (down to 8 apart), and cut with "..." past that
void text_fit(Canvas &c, std::string t, double x, double y, std::uint32_t colour, double room) {
    double advance = kAdvance;
    if (t.size() * advance > room) advance = std::max(8.0, room / static_cast<double>(t.size()));
    if (t.size() * advance > room) t = t.substr(0, static_cast<std::size_t>(room / advance) - 3) + "...";
    text(c, t, x, y, colour, advance);
}

bool draw_title_word(const std::string &t, double height, double advance, double px, double py, double grey, double alpha, int filter,
                     quickmenu::Picture &out) {
    if (!g_assets.ready || t.empty() || px <= 0 || py <= 0) return false;
    // a cell is 16 texels: 16 pixels across and 7.5 lines down in the game's pages, its letters 10 pixels apart; here as tall as asked,
    // and as much wider as the letters are further apart
    const double fx = advance / kAdvance, fy = height / 7.5;
    const double width = (static_cast<double>(t.size()) - 1) * advance + 16 * fx;
    // the letters alone first (white: the font's few coloured texels at its corners left out), then a black outline around them as the
    // title's own words have, about one of the game's pixels wide; the picture has room for it on every side (out.x, out.y: where the
    // letters' box starts in it, negative)
    const int pad = std::max(1, static_cast<int>(std::lround(0.7 * px)));
    quickmenu::Picture letters;
    letters.width = std::max(1, static_cast<int>(std::ceil(width * px))), letters.height = std::max(1, static_cast<int>(std::ceil(height * py)));
    letters.rgba.assign(static_cast<std::size_t>(letters.width) * static_cast<std::size_t>(letters.height), 0);
    Canvas c;
    c.out = &letters;
    c.sx = px, c.sy = py;
    c.unclip();
    g_filter = std::clamp(filter, 0, 3);
    double x = 0;
    for (char ch : t) {
        if (const auto cellk = cell(ch)) {
            const double ty = cellk->low ? fy : 0;
            sprite<int>(c, g_assets.font, cellk->u, cellk->v, cellk->u + 16, cellk->v + 15, x, ty, x + 16 * fx, ty + 7.5 * fy, Colour{0x80, 0x80, 0x80, 0x80});
        }
        x += advance;
    }
    out.width = letters.width + 2 * pad, out.height = letters.height + 2 * pad;
    out.x = out.y = -pad;
    out.rgba.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), 0);
    const auto at = [&](int lx, int ly) -> double {  // the letters' alpha, 0 outside
        if (lx < 0 || ly < 0 || lx >= letters.width || ly >= letters.height) return 0;
        return (letters.rgba[static_cast<std::size_t>(ly) * static_cast<std::size_t>(letters.width) + static_cast<std::size_t>(lx)] >> 24) / 255.0;
    };
    const std::uint32_t light = static_cast<std::uint32_t>(std::lround(std::clamp(grey, 0.0, 1.0) * 0xF0));
    for (int oy = 0; oy < out.height; ++oy)
        for (int ox = 0; ox < out.width; ++ox) {
            const int lx = ox - pad, ly = oy - pad;
            double edge = 0;  // the outline: the most of a letter within pad pixels (a round brush)
            for (int dy = -pad; dy <= pad && edge < 1; ++dy)
                for (int dx = -pad; dx <= pad; ++dx)
                    if (dx * dx + dy * dy <= pad * pad + pad) edge = std::max(edge, at(lx + dx, ly + dy));
            const double la = at(lx, ly), na = (la + edge * (1 - la)) * std::clamp(alpha, 0.0, 1.0);
            if (na <= 0) continue;
            const double whole = la + edge * (1 - la);
            const std::uint32_t v = static_cast<std::uint32_t>(std::lround(light * (whole > 0 ? la / whole : 0)));  // white over black
            out.rgba[static_cast<std::size_t>(oy) * static_cast<std::size_t>(out.width) + static_cast<std::size_t>(ox)] =
                v | v << 8 | v << 16 | static_cast<std::uint32_t>(std::lround(na * 255)) << 24;
        }
    return true;
}

// the game's colours (its CONFIG page): light text, grey for what is not chosen or not available, the help line light
constexpr std::uint32_t kLight = 0x7878787F, kGrey = 0x40404040, kHeading = 0x80703C7F;

// ---------------------------------------------------------------- the page's layout (game pixels and lines, the CONFIG page's)
constexpr double kRowTop = 41.5, kRowStep = 13;
constexpr int kRowsShown = 12;
constexpr double kLabelX = 56, kValueX = 260, kPromptY = 201.5;

const char *page_title(Page p) {
    switch (p) {
    case Page::categories: return "Settings";
    case Page::display: return "Display";
    case Page::graphics: return "Graphics";
    case Page::performance: return "Performance";
    case Page::audio: return "Audio";
    case Page::controls: return "Controls";
    case Page::keys: return "Buttons & keys";
    case Page::system: return "System";
    case Page::debug: return "Debug & cheats";
    case Page::party: return "Switch Party";
    case Page::mods: return "Mods";
    case Page::mod_info: return "Mod";
    }
    return "";
}

}  // namespace

// ---------------------------------------------------------------- the font's letters for any text

bool title_word(const std::string &t, double height, double advance, double px, double py, double grey, double alpha, int filter,
                quickmenu::Picture &out) {
    return draw_title_word(t, height, advance, px, py, grey, alpha, filter, out);
}
bool button_icon(int icon, int pad_style, double height, double px, double py, double alpha, int filter, quickmenu::Picture &out) {
    if (!g_assets.ready || icon < 0 || icon > 3 || px <= 0 || py <= 0) return false;
    const Sheet &icons = pad_style == 1 ? g_assets.icons_xbox : pad_style == 2 ? g_assets.icons_nintendo : g_assets.icons;
    // drawn as the prompts are: 22 texels square, 22 pixels across and 11 lines down in the game's pages; here `height` lines tall
    static const double kU[4] = {1.0, 25.0, 50.2, 73.3};
    const double w = 22 * height / 11;
    out.width = std::max(1, static_cast<int>(std::ceil(w * px))), out.height = std::max(1, static_cast<int>(std::ceil(height * py)));
    out.x = out.y = 0;
    out.rgba.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), 0);
    Canvas c;
    c.out = &out;
    c.sx = px, c.sy = py;
    c.unclip();
    g_filter = std::clamp(filter, 0, 3);
    const double a = std::clamp(alpha, 0.0, 1.0) * 0x80;
    sprite<int>(c, icons, kU[icon], 193.8, kU[icon] + 22.1, 215.8, 0, 0, w, height, Colour{0x80, 0x80, 0x80, a});
    return true;
}

bool font_has(const std::string &t, std::string *missing) {
    bool all = true;
    for (char ch : t)
        if (ch != ' ' && !cell(ch)) {
            all = false;
            if (missing && missing->find(ch) == std::string::npos) *missing += ch;
        }
    return all;
}

std::string font_safe(const std::string &t) {
    std::string out;
    for (std::size_t i = 0; i < t.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(t[i]);
        if (ch == ' ' || cell(static_cast<char>(ch))) {
            out += static_cast<char>(ch);
            continue;
        }
        switch (ch) {
        case '[': out += "Left Bracket"; continue;
        case ']': out += "Right Bracket"; continue;
        case '\\': out += "Backslash"; continue;
        case '`': out += "Grave"; continue;
        case '"': out += "''"; continue;
        case '*': out += "Multiply"; continue;
        case '<': out += "Less"; continue;
        case '>': out += "Greater"; continue;
        default: break;
        }
        if (ch >= 0xC0 && i + 1 < t.size()) {  // UTF-8: a Latin letter with an accent keeps its letter
            const unsigned code = ((ch & 0x1Fu) << 6) | (static_cast<unsigned char>(t[i + 1]) & 0x3Fu);
            static const char *const kLatin1 = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
            ++i;
            while (i + 1 < t.size() && (static_cast<unsigned char>(t[i + 1]) & 0xC0u) == 0x80u) ++i;
            out += code >= 0xC0 && code <= 0xFF && cell(kLatin1[code - 0xC0]) ? kLatin1[code - 0xC0] : '?';
            continue;
        }
        out += '?';
    }
    return out;
}

// ---------------------------------------------------------------- loading

bool load_assets(const std::vector<std::string> &names, std::string &why) {
    if (g_assets.ready) return true;
    if (names.size() < 4) return why = "standalone.ini names no menu_assets", false;
    Files files;
    if (!files.open(why)) return false;
    Assets a;
    const auto get = [&](const std::string &name, bool (*decode)(const std::vector<std::uint8_t> &, Sheet &), Sheet &out) {
        const auto bytes = files.read(name);
        if (!bytes || !decode(*bytes, out)) return why = name + " cannot be read from the disc", false;
        return true;
    };
    if (!get(names[0], sheet, a.panels) || !get(names[1], sheet, a.labels) || !get(names[2], sheet, a.icons) || !get(names[3], font_sheet, a.font))
        return false;
    // a quick look that these are the files expected: the hand cursor's and the font's 'A' are where the menu takes them from
    if ((a.icons.at(10, 146) >> 24) == 0 || (a.font.at(3, 179) >> 24) == 0) return why = "the disc's menu files are not the ones expected", false;
    a.icons_xbox = a.icons, a.icons_nintendo = a.icons;
    letter_icons(a.icons_xbox, "XYBA");
    letter_icons(a.icons_nintendo, "YXAB");
    a.ready = true;
    g_assets = std::move(a);
    std::fprintf(stderr, "[gamemenu] the game's menu art read from the disc (%s, %s, %s, %s)\n", names[0].c_str(), names[1].c_str(), names[2].c_str(),
                 names[3].c_str());
    return true;
}

bool assets_ready() { return g_assets.ready; }

// ---------------------------------------------------------------- the cursor and the inputs

void Menu::open(Page first) {
    open_ = true;
    capture_ = -1;
    armed_ = -1;
    key_note_.clear();
    stack_.assign(1, Place{first, 0, 0});
    refresh();
    if (first == Page::party)  // the hand on the first member that can go out (or on the first reserve, where there are two to pick from)
        for (int i = 0; i < static_cast<int>(shown_.size()); ++i)
            if (shown_[static_cast<std::size_t>(i)].kind == Row::action && shown_[static_cast<std::size_t>(i)].enabled) {
                place().selected = i;
                fit();
                break;
            }
}

const Row *Menu::chosen() const {
    if (!open_ || stack_.empty()) return nullptr;
    const int at = stack_.back().selected;
    return at >= 0 && at < static_cast<int>(shown_.size()) ? &shown_[static_cast<std::size_t>(at)] : nullptr;
}

void Menu::refresh() {
    shown_ = rows_ ? rows_(page()) : std::vector<Row>{};
    if (stack_.empty()) return;
    Place &p = place();
    if (shown_.empty()) {
        p.selected = 0;
        return;
    }
    p.selected = std::clamp(p.selected, 0, static_cast<int>(shown_.size()) - 1);
    if (!selectable(p.selected)) {
        for (int i = 0; i < static_cast<int>(shown_.size()); ++i)
            if (selectable(i)) {
                p.selected = i;
                break;
            }
    }
    fit();
}

bool Menu::selectable(int i) const { return i >= 0 && i < static_cast<int>(shown_.size()) && shown_[static_cast<std::size_t>(i)].kind != Row::header &&
                                                  shown_[static_cast<std::size_t>(i)].kind != Row::line; }

void Menu::fit() {
    Place &p = place();
    const int n = static_cast<int>(shown_.size());
    if (p.selected < p.top) p.top = p.selected;
    if (p.selected >= p.top + kRowsShown) p.top = p.selected - kRowsShown + 1;
    // a heading right above the first row shown comes into view with it
    if (p.top > 0 && p.top == p.selected && shown_[static_cast<std::size_t>(p.top - 1)].kind == Row::header) --p.top;
    p.top = std::clamp(p.top, 0, std::max(0, n - kRowsShown));
}

Request Menu::move(int delta) {
    if (!open_ || capturing()) return {};
    refresh();
    const int n = static_cast<int>(shown_.size());
    if (!n) return {};
    Place &p = place();
    int i = p.selected;
    for (int tries = 0; tries < n; ++tries) {
        i = (i + delta + n) % n;
        if (selectable(i)) break;
    }
    if (i == p.selected) return {};
    p.selected = i;
    armed_ = -1;
    fit();
    Request r{Request::redraw};
    r.sound = 0;
    return r;
}

Request Menu::wheel(int step) { return move(step); }

Request Menu::act(const Row &row, int step, bool by_enter) {
    const int at = place().selected;
    const auto with = [](Request r, int sound) {
        r.sound = sound;
        return r;
    };
    if (!row.enabled) return with({}, by_enter || row.kind == Row::toggle || row.kind == Row::choice || row.kind == Row::slider ? 3 : -1);
    switch (row.kind) {
    case Row::header:
    case Row::line: return {};
    case Row::page:
        if (!by_enter) return {};
        stack_.push_back(Place{row.target, 0, 0});
        armed_ = -1;
        refresh();
        return with({Request::redraw}, 1);
    case Row::key:
        if (!by_enter) return {};
        capture_ = row.index;
        return with({Request::capture_key, quickmenu::Command::none, 1, page(), row.index}, 1);
    case Row::button:
        if (!by_enter) return {};
        capture_ = row.index;
        return with({Request::capture_button, quickmenu::Command::none, 1, page(), row.index}, 1);
    case Row::action:
        if (!by_enter) return {};
        if (row.confirm && armed_ != at) {
            armed_ = at;
            return with({Request::redraw}, 1);
        }
        armed_ = -1;
        if (row.command == quickmenu::Command::none) return with({Request::reset_page, quickmenu::Command::none, 1, page()}, 1);
        return with({Request::run, row.command, 1}, 1);
    case Row::toggle:
        if (row.opens && by_enter) {
            detail_ = row.index;
            stack_.push_back(Place{row.target, 0, 0});
            armed_ = -1;
            Request r{Request::redraw, quickmenu::Command::none, 1, row.target, row.index};
            refresh();
            return with(r, 1);
        }
        [[fallthrough]];
    case Row::choice:
    case Row::slider: {
        Request r{Request::run, row.command, step};
        r.index = row.index;
        return with(r, 0);
    }
    case Row::cheat: {
        Request r{Request::run, by_enter ? quickmenu::Command::debug_row : quickmenu::Command::debug_side, step};
        r.index = row.index;
        return with(r, by_enter ? 1 : 0);
    }
    }
    return {};
}

Request Menu::side(int step) {
    if (!open_ || capturing()) return {};
    refresh();
    if (!selectable(place().selected)) return {};
    const Row &row = shown_[static_cast<std::size_t>(place().selected)];
    if (row.kind != Row::toggle && row.kind != Row::choice && row.kind != Row::slider && row.kind != Row::cheat) return {};
    return act(row, step, false);
}

Request Menu::confirm() {
    if (!open_ || capturing()) return {};
    refresh();
    if (!selectable(place().selected)) return {};
    return act(shown_[static_cast<std::size_t>(place().selected)], 1, true);
}

Request Menu::back() {
    if (!open_) return {};
    Request r{Request::redraw};
    r.sound = 2;
    if (capturing()) {
        capture_ = -1;
        return r;
    }
    armed_ = -1;
    key_note_.clear();
    if (stack_.size() <= 1) {
        r.kind = Request::close;
        return r;
    }
    stack_.pop_back();
    refresh();
    return r;
}

Request Menu::pointer(int x, int y) {
    if (!open_ || capturing() || hits_.empty()) return {};
    const double gx = (x - pic_x_) / sx_, gy = (y - pic_y_) / sy_;
    for (const Hit &h : hits_)
        if (h.step == 0 && gx >= h.x0 && gx < h.x1 && gy >= h.y0 && gy < h.y1) {
            if (place().selected == h.row || !selectable(h.row)) return {};
            place().selected = h.row;
            armed_ = -1;
            Request r{Request::redraw};
            r.sound = 0;
            return r;
        }
    return {};
}

Request Menu::click(int x, int y) {
    if (!open_ || capturing()) return {};
    const double gx = (x - pic_x_) / sx_, gy = (y - pic_y_) / sy_;
    // arrows first (they are inside their row's box)
    for (int pass = 0; pass < 2; ++pass)
        for (const Hit &h : hits_)
            if ((pass == 0) == (h.step != 0) && gx >= h.x0 && gx < h.x1 && gy >= h.y0 && gy < h.y1 && selectable(h.row)) {
                const bool moved = place().selected != h.row;
                place().selected = h.row;
                refresh();
                const Row &row = shown_[static_cast<std::size_t>(h.row)];
                if (h.step != 0) return act(row, h.step, false);
                if (moved && row.confirm) armed_ = -1;
                return act(row, 1, true);
            }
    return {};
}

// ---------------------------------------------------------------- drawing the page

void Menu::draw(int window_width, int window_height, const Prompts &prompts, std::uint64_t frame, quickmenu::Picture &out, bool content) {
    // the game's 4:3 area: the whole height of its picture, in the middle (narrower windows: the whole width, in the middle)
    const int area = prompts.picture_height > 0 ? std::min(prompts.picture_height, window_height) : window_height;
    int w = area * 4 / 3, h = area;
    if (w > window_width) w = window_width, h = window_width * 3 / 4;
    w = std::max(w, 64), h = std::max(h, 48);
    out.width = w, out.height = h;
    out.x = (window_width - w) / 2, out.y = (window_height - h) / 2;
    pic_x_ = out.x, pic_y_ = out.y;
    sx_ = w / 640.0, sy_ = h / 224.0;
    if (!g_assets.ready || stack_.empty()) {
        out.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
        return;
    }
    Canvas c;
    c.sx = sx_, c.sy = sy_;
    g_filter = std::clamp(prompts.filter, 0, 3);
    if (chrome_.width != w || chrome_.height != h || chrome_filter_ != g_filter) {  // the windows: the menu's own name, the help line, the page
        chrome_.width = w, chrome_.height = h;
        chrome_filter_ = g_filter;
        chrome_.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
        c.out = &chrome_;
        c.unclip();
        window(c, 20, 9.5, 174, 31.5);
        window(c, 176, 9.5, 628, 31.5);
        window(c, 20, 32.5, 628, 217.5);
        header(c, kMenu, 28, 6.5);
        header(c, kHelp, 184, 6.5);
        header(c, kOption, 28, 29.5);
        content = true;
    }
    if (content || base_.width != w || base_.height != h) draw_content(prompts);
    out.rgba = base_.rgba;
    if (bar_y_ < 0) return;
    // the chosen row: the game's blue bar, pulsing (its alpha 0x17 to 0x27 and back over 32 pictures, blue with it), and its hand
    c.out = &out;
    c.unclip();
    const double y = bar_y_;
    const int phase = static_cast<int>(frame % 32), a = 0x17 + (phase < 16 ? phase : 32 - phase);
    flat(c, 28, y - 1, 620, y + 10, Colour{0x40, 0x40, static_cast<double>(std::min(0xFF, 0x7F + (a - 0x17) * 8)), static_cast<double>(a)}, Blend::add);
    const int hand = static_cast<int>((frame / 6) % 4);
    const double u = 1.0 + hand * 26.1;
    sprite<int>(c, g_assets.icons, u, 144.6, u + 26.1, 159.6, kLabelX - 44, y - 3, kLabelX + 8, y + 12, rgba(0x7F7F7F7F));
}

void Menu::draw_content(const Prompts &prompts) {
    refresh();
    hits_.clear();
    bar_y_ = -1;
    base_ = chrome_;
    Canvas c;
    c.out = &base_;
    c.sx = sx_, c.sy = sy_;
    c.unclip();
    const Sheet &icons = prompts.pad_style == 1 ? g_assets.icons_xbox : prompts.pad_style == 2 ? g_assets.icons_nintendo : g_assets.icons;

    const Place &p = stack_.back();
    const Row *chosen = selectable(p.selected) ? &shown_[static_cast<std::size_t>(p.selected)] : nullptr;
    {  // the page's name in the small window, as the game shows the command its page is for
        const std::string title = page_title(page());
        text_fit(c, title, std::max(30.0, 97.0 - text_width(title) / 2.0), 18.5, kLight, 160);
    }

    // the help line: what the chosen row does, what waits for the next start, or what the key page is doing
    std::string help;
    if (capturing()) help = page() == Page::keys && chosen && chosen->kind == Row::button ? "Press a controller button. Esc: cancel" : "Press a key or mouse button. Esc: cancel";
    else if (!key_note_.empty() && (page() == Page::keys || page() == Page::debug)) help = key_note_;
    else if (chosen && armed_ == p.selected) help = "Press again to confirm.";
    else if (chosen) {
        help = chosen->help;
        // a change that waits for the next start says so on the help line too (the row may have no room left for its note)
        if (chosen->note.find("next start") != std::string::npos) help = "Changed. Used from the next start.";
    }
    c.clip(184, 9.5, 620, 31.5);
    text_fit(c, font_safe(help), 192, 18.5, kLight, 616 - 192);
    c.unclip();

    // the rows
    c.clip(28, 36, 620, 196);
    const int n = static_cast<int>(shown_.size());
    for (int i = p.top; i < std::min(n, p.top + kRowsShown); ++i) {
        const Row &r = shown_[static_cast<std::size_t>(i)];
        const double y = kRowTop + (i - p.top) * kRowStep;
        const bool sel = i == p.selected;
        const std::uint32_t label = !r.enabled ? kGrey : r.kind == Row::action ? (sel ? kLight : kGrey) : kLight;
        if (r.kind == Row::header) {
            text(c, font_safe(r.label), 36, y, kHeading);
            continue;
        }
        if (r.kind == Row::line) {
            text(c, font_safe(r.label), kLabelX, y, kLight);
            continue;
        }
        hits_.push_back({28, 620, static_cast<int>(y - 3), static_cast<int>(y + 10), i, 0});
        text(c, font_safe(r.label), kLabelX, y, label);
        const std::uint32_t on = r.enabled ? kLight : kGrey;
        double x = kValueX;
        if (capturing() && sel) {
            text(c, "...", x, y, kLight);
            continue;
        }
        switch (r.kind) {
        case Row::toggle:
        case Row::choice:
            if (!r.options.empty()) {  // every value side by side, the chosen one light (the game's own way)
                for (std::size_t k = 0; k < r.options.size(); ++k) {
                    const std::string o = font_safe(r.options[k]);
                    text(c, o, x, y, static_cast<int>(k) == r.chosen ? on : kGrey);
                    const int step = static_cast<int>(k) < r.chosen ? -1 : 1;
                    if (static_cast<int>(k) != r.chosen) hits_.push_back({static_cast<int>(x) - 4, static_cast<int>(x) + text_width(o) + 4, static_cast<int>(y - 3), static_cast<int>(y + 10), i, step});
                    x += text_width(o) + 20;
                }
            } else {
                const std::string v = font_safe(r.value);
                text(c, std::string(1, kLeftArrow), x, y, sel ? on : kGrey);
                hits_.push_back({static_cast<int>(x) - 4, static_cast<int>(x) + 14, static_cast<int>(y - 3), static_cast<int>(y + 10), i, -1});
                text(c, v, x + 20, y, on);
                const double right = x + 20 + text_width(v) + 6;
                text(c, std::string(1, kRightArrow), right, y, sel ? on : kGrey);
                hits_.push_back({static_cast<int>(right) - 4, static_cast<int>(right) + 14, static_cast<int>(y - 3), static_cast<int>(y + 10), i, 1});
                x = right + 24;
            }
            break;
        case Row::slider: {
            // the game's gauge: its dark track, then its blue bar as far as the value goes, and the number after it
            const double gx = x, gw = 150, fill = r.most > 0 ? gw * std::clamp(r.index, 0, r.most) / r.most : 0;
            sprite<int>(c, g_assets.icons, 1, 184, 149, 190, gx, y + 1, gx + gw, y + 7, rgba(0x8080807F));
            if (fill > 0) sprite<int>(c, g_assets.icons, 1, 177, 1 + 148 * fill / gw, 181, gx, y + 2, gx + fill, y + 6, rgba(r.enabled ? 0x8080807F : 0x40404060));
            hits_.push_back({static_cast<int>(gx), static_cast<int>(gx + gw / 2), static_cast<int>(y - 3), static_cast<int>(y + 10), i, -1});
            hits_.push_back({static_cast<int>(gx + gw / 2), static_cast<int>(gx + gw), static_cast<int>(y - 3), static_cast<int>(y + 10), i, 1});
            text(c, font_safe(r.value), gx + gw + 14, y, on);
            x = gx + gw + 14 + text_width(r.value) + 12;
            break;
        }
        case Row::cheat: {  // its value between the arrows while it is highlighted (Left / Right go through it)
            if (r.value.empty()) break;
            x = std::min(400.0, std::max(x, kLabelX + text_width(font_safe(r.label)) + 16.0));  // (some of these labels are long)
            const std::string v = font_safe(r.value);
            const double room = 596 - (x + 20) - 20, shown = std::min(room, static_cast<double>(text_width(v)));
            if (sel) {
                text(c, std::string(1, kLeftArrow), x, y, on);
                hits_.push_back({static_cast<int>(x) - 4, static_cast<int>(x) + 14, static_cast<int>(y - 3), static_cast<int>(y + 10), i, -1});
            }
            text_fit(c, v, x + 20, y, on, room);
            const double right = x + 20 + shown + 6;
            if (sel) {
                text(c, std::string(1, kRightArrow), right, y, on);
                hits_.push_back({static_cast<int>(right) - 4, static_cast<int>(right) + 14, static_cast<int>(y - 3), static_cast<int>(y + 10), i, 1});
            }
            x = right + 24;
            break;
        }
        case Row::key:
        case Row::button:
        case Row::page:
        case Row::action:
            if (!r.value.empty()) {
                const std::string v = font_safe(r.value);
                text(c, v, x, y, on);
                x += text_width(v) + 12;
            }
            break;
        case Row::header:
        case Row::line: break;
        }
        if (!r.note.empty() && x < 560) text_fit(c, font_safe(r.note), x, y, kGrey, 616 - x);
    }
    c.unclip();
    // more rows above or below: the font's arrows at the right edge
    const bool more_up = p.top > 0, more_down = p.top + kRowsShown < n;
    if (more_up) text(c, std::string(1, kUpArrow), 600, kRowTop, kLight);
    if (more_down) text(c, std::string(1, kDownArrow), 600, kRowTop + (kRowsShown - 1) * kRowStep, kLight);

    // the prompts, bottom right: the buttons of what is in use (the game's own icons for a controller)
    {
        struct Prompt {
            int icon;  // 0 Square, 1 Triangle, 2 Circle, 3 Cross; -1: a key's name
            std::string key, label;
        };
        std::vector<Prompt> list;
        const bool sides = chosen && (chosen->kind == Row::choice || chosen->kind == Row::toggle || chosen->kind == Row::slider || (chosen->kind == Row::cheat && !chosen->value.empty()));
        if (prompts.device == Device::pad) {
            if (sides) list.push_back({-1, std::string(1, kLeftArrow) + std::string(1, kRightArrow), "Change"});
            list.push_back({3, "", "Select"});
            list.push_back({2, "", "Back"});
        } else if (prompts.device == Device::keyboard) {
            if (sides) list.push_back({-1, std::string(1, kLeftArrow) + std::string(1, kRightArrow), "Change"});
            list.push_back({-1, "Enter", "Select"});
            list.push_back({-1, "Esc", "Back"});
        } else {
            if (sides) list.push_back({-1, "Click " + std::string(1, kLeftArrow) + std::string(1, kRightArrow), "Change"});
            list.push_back({-1, "Left click", "Select"});
            list.push_back({-1, "Right click", "Back"});
        }
        double width = 0;
        for (const Prompt &pr : list) width += (pr.icon >= 0 ? 22 : text_width(pr.key)) + 6 + text_width(pr.label) + 16;
        double x = 612 - width;
        for (const Prompt &pr : list) {
            if (pr.icon >= 0) {
                static const double kU[4] = {1.0, 25.0, 50.2, 73.3};
                sprite<int>(c, icons, kU[pr.icon], 193.8, kU[pr.icon] + 22.1, 215.8, x, kPromptY - 1.5, x + 22, kPromptY + 9.5, rgba(0x8080807F));
                x += 22 + 6;
            } else {
                text(c, pr.key, x, kPromptY, kLight);
                x += text_width(pr.key) + 6;
            }
            text(c, pr.label, x, kPromptY, kLight);
            x += text_width(pr.label) + 16;
        }
    }

    if (chosen && p.selected >= p.top && p.selected < p.top + kRowsShown) bar_y_ = kRowTop + (p.selected - p.top) * kRowStep;
}

std::vector<std::string> wrap(const std::string &text, std::size_t width) {
    std::vector<std::string> lines;
    std::string line, word;
    std::istringstream in(text);
    while (in >> word) {
        while (word.size() > width) {
            if (!line.empty()) lines.push_back(line), line.clear();
            lines.push_back(word.substr(0, width));
            word.erase(0, width);
        }
        if (!line.empty() && line.size() + 1 + word.size() > width) lines.push_back(line), line.clear();
        line += (line.empty() ? "" : " ") + word;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}

}  // namespace gamemenu

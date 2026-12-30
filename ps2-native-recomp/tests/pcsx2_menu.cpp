// Part of ps2-native-recomp, GPL-3.0-or-later.
// No game data: our panel (the quick menu, a message) over the picture PCSX2's renderer presents, the live resolution and 16:9
// (live as in a game). The window is never shown; what is checked is the buffer Windows is handed (present_capture.hpp).
//     ninja ps2pcsx2menutest; ps2pcsx2menutest d3d11|d3d12|vulkan [wide|smooth|effects|fsr|motion]
#include "present_capture.hpp"

#include "gs/backend.hpp"
#include "gs/gif.hpp"
#include "gs/gs.hpp"
#include "gs/pcsx2/pcsx2_gs.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"
#include "ps2/video.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include "hidden_window.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace ps2;

namespace {

int g_failed = 0;

void check(const std::string &what, bool ok, const std::string &more = "") {
    std::printf("%s %s%s\n", ok ? "ok  " : "BAD ", what.c_str(), ok || more.empty() ? "" : (": " + more).c_str());
    g_failed += !ok;
}

struct alignas(16) Quad {
    std::uint64_t d[2];
};

void sprite(int x0, int y0, int x1, int y1, std::uint32_t colour, bool depth = false) {
    const auto xyz = [](int x, int y) { return static_cast<std::uint64_t>(x * 16) | static_cast<std::uint64_t>(y * 16) << 16; };
    const std::vector<Quad> p = {{{10 | 1ull << 15 | 1ull << 60, 0xE}},
                                 {{1, 0x1A}},                                  // PRMODECONT
                                 {{10ull << 16, 0x4C}},                        // FRAME_1: at 0, 640 wide
                                 {{140 | 1ull << 24 | (depth ? 0ull : 1ull << 32), 0x4E}},  // ZBUF_1, depth written (0, as far as can be) or not
                                 {{639ull << 16 | 447ull << 48, 0x40}},        // SCISSOR_1
                                 {{0, 0x18}},                                  // XYOFFSET_1
                                 {{0x30000, 0x47}},                            // TEST_1
                                 {{6, 0x00}},                                  // PRIM
                                 {{colour, 0x01}},
                                 {{xyz(x0, y0), 0x05}},
                                 {{xyz(x1, y1), 0x05}}};
    gif::transfer(3, reinterpret_cast<const std::uint8_t *>(p.data()), static_cast<std::uint32_t>(p.size()));
}

// A 3D triangle: Q is not 1 and it is tested for depth. Its left side goes from 200, 20 to 80, 430.
void triangle() {
    const auto xyz = [](std::uint64_t x, std::uint64_t y) { return x * 16 | y * 16 << 16 | 16ull << 32; };
    const std::uint64_t colour = 0x80E0E0E0ull | 0x3F000000ull << 32;  // Q = 0.5
    const std::vector<Quad> p = {{{7 | 1ull << 15 | 1ull << 60, 0xE}}, {{0x50000, 0x47}}, {{3, 0x00}}, {{colour, 0x01}}, {{0, 0x18}}, {{xyz(200, 20), 0x05}}, {{xyz(80, 430), 0x05}}, {{xyz(600, 300), 0x05}}};
    gif::transfer(3, reinterpret_cast<const std::uint8_t *>(p.data()), static_cast<std::uint32_t>(p.size()));
}

// A 3D valley: two walls of one colour, near (z big) at the sides of the picture and far in its middle; or in stripes from side to side.
bool g_stripes = false;
void valley() {
    const auto xyz = [](std::uint64_t x, std::uint64_t y, std::uint64_t z) { return x * 16 | y * 16 << 16 | z << 32; };
    const std::uint64_t high = g_stripes ? 28 : 448;
    for (std::uint64_t y = 0; y < 448; y += high) {
        const std::uint64_t colour = (y / high % 2 ? 0x80404040ull : 0x80A0A0A0ull) | 0x3F000000ull << 32;  // Q = 0.5
        for (const std::uint64_t side : {0u, 640u}) {
            const std::vector<Quad> p = {{{9 | 1ull << 15 | 1ull << 60, 0xE}}, {{140 | 1ull << 24, 0x4E}}, {{0x50000, 0x47}}, {{4, 0x00}}, {{colour, 0x01}}, {{0, 0x18}},
                                         {{xyz(side, y, 2500000), 0x05}}, {{xyz(320, y, 2000000), 0x05}}, {{xyz(side, y + high, 2500000), 0x05}}, {{xyz(320, y + high, 2000000), 0x05}}};
            gif::transfer(3, reinterpret_cast<const std::uint8_t *>(p.data()), static_cast<std::uint32_t>(p.size()));
        }
    }
}

capture::Picture g_shown;
int g_presents = 0;
bool g_slanted = false;  // "smooth"
bool g_valley = false;   // "effects"
bool g_moving = false;   // "motion"
int g_x = 0;             // where its block is
std::vector<capture::Picture> g_all;  // every present since it was emptied

void draw_game() {
    if (g_moving) {
        sprite(0, 0, 640, 448, 0x80402010);
        sprite(g_x, 100, g_x + 160, 300, 0x80F0F0F0);
        sprite(500, 20, 600, 60, 0x8000C0FF);  // a "text" that stands
        return;
    }
    if (g_slanted || g_valley) {
        sprite(0, 0, 640, 448, 0x80101010, g_valley);
        g_valley ? valley() : triangle();
        for (int i = 0; i < 6; ++i) sprite(330 + i * 20, 180 + i * 7, 340 + i * 20, 240 + i * 7, 0x8000C0FF);  // a "text" over it
        return;
    }
    sprite(0, 0, 640, 448, 0x80402010);
    sprite(100, 100, 300, 300, 0x8000C0FF);
    sprite(320, 50, 620, 400, 0x80F0F0F0);
}

// Frames of a standing picture: an even number, because the two fields of an interlaced game can differ by a line, and eight after a change
// of size, because PCSX2's deinterlacing mixes in the fields before.
void frames(int n) {
    for (int i = 0; i < n; ++i) {
        draw_game();
        gs::present();
        gs::vblank(true);
        gs::vblank(false);
    }
}

using Panel = std::vector<std::uint32_t>;

Panel make_panel(std::uint32_t w, std::uint32_t h, std::uint32_t seed) {
    Panel p(static_cast<std::size_t>(w) * h);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint32_t alpha[] = {255, 128, 0, 215};
            p[y * w + x] = (x * 7 + seed & 0xFF) | (y * 5 & 0xFF) << 8 | (x * y + seed * 3 & 0xFF) << 16 | alpha[x * 2 / w + y * 2 / h * 2] << 24;
        }
    return p;
}

// `now` is `before` with the panel laid over it at x, y; every pixel of the window.
void compare(const std::string &what, const capture::Picture &before, const capture::Picture &now, const Panel &panel, std::uint32_t pw, std::uint32_t ph, std::uint32_t px, std::uint32_t py) {
    if (before.width != now.width || before.height != now.height || now.rgba.empty()) {
        check(what, false, "pictures of another size");
        return;
    }
    std::size_t outside = 0, inside = 0, covered = 0;
    int most = 0;
    for (std::uint32_t y = 0; y < now.height; ++y)
        for (std::uint32_t x = 0; x < now.width; ++x) {
            const std::uint32_t a = before.rgba[y * now.width + x], b = now.rgba[y * now.width + x];
            if (x < px || y < py || x >= px + pw || y >= py + ph) {
                outside += a != b;
                continue;
            }
            ++covered;
            const std::uint32_t c = panel[(y - py) * pw + x - px];
            const double alpha = (c >> 24) / 255.0;
            int off = 0;
            for (int s = 0; s < 24; s += 8) {
                const double want = (c >> s & 0xFF) * alpha + (a >> s & 0xFF) * (1.0 - alpha);
                off = std::max(off, static_cast<int>(std::abs(want - static_cast<double>(b >> s & 0xFF)) + 0.49));
            }
            most = std::max(most, off);
            inside += off > 1;
        }
    char text[160];
    std::snprintf(text, sizeof text, "%zu of %zu panel pixels wrong (largest %d), %zu pixels beside it changed", inside, covered, most, outside);
    check(what, !inside && !outside && (covered || panel.empty()), text);
}

// Where the picture begins and ends in the column at three quarters of the window.
std::string picture_rows(const capture::Picture &p) {
    int first = -1, last = -1;
    for (std::uint32_t y = 0; y < p.height; ++y)
        if (p.rgba[y * p.width + p.width * 3 / 4] & 0xFFFFFF) last = static_cast<int>(y), first = first < 0 ? last : first;
    return "the picture is in rows " + std::to_string(first) + " to " + std::to_string(last);
}

void same(const std::string &what, const capture::Picture &a, const capture::Picture &b) { compare(what, a, b, {}, 0, 0, 0, 0); }

}  // namespace

// How far the triangle's left side (nearly upright) or right side (slanted) is from a straight line, in window pixels: where it is in each row, from the row's brightness.
double steps(const capture::Picture &p, bool right = false) {
    std::vector<double> at;
    const std::uint32_t from = p.width * (right ? 35 : 10) / 100, to = p.width * (right ? 62 : 45) / 100;
    for (std::uint32_t y = p.height * (right ? 30 : 45) / 100; y < p.height * (right ? 60 : 85) / 100; ++y) {
        double dark = 0.0;
        for (std::uint32_t x = from; x < to; ++x) dark += (0xE0 - static_cast<double>(p.rgba[y * p.width + x] & 0xFF)) / (0xE0 - 0x10);
        at.push_back(dark);
    }
    const double n = static_cast<double>(at.size()), middle = (n - 1) / 2;
    double sum = 0.0, slope = 0.0, squares = 0.0, off = 0.0;
    for (std::size_t i = 0; i < at.size(); ++i) sum += at[i], slope += at[i] * (static_cast<double>(i) - middle), squares += (static_cast<double>(i) - middle) * (static_cast<double>(i) - middle);
    slope /= squares;
    for (std::size_t i = 0; i < at.size(); ++i) {
        const double d = at[i] - sum / n - slope * (static_cast<double>(i) - middle);
        off += d * d;
    }
    return std::sqrt(off / n);
}

// How many pixels of the "text" (by its own colour) differ.
std::size_t text_changed(const capture::Picture &a, const capture::Picture &b, std::size_t &all) {
    std::size_t changed = 0;
    all = 0;
    for (std::size_t i = 0; i < a.rgba.size() && i < b.rgba.size(); ++i) {
        const std::uint32_t c = a.rgba[i] & 0xFFFFFF;
        if (c != 0x00C0FF) continue;
        ++all;
        changed += c != (b.rgba[i] & 0xFFFFFF);
    }
    return changed;
}

// The pixels that differ by more than `limit`, without the picture's last rows (it ends in a black border there).
std::size_t changed(const capture::Picture &a, const capture::Picture &b, int limit) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.rgba.size() * 9 / 10 && i < b.rgba.size(); ++i)
        n += std::abs(static_cast<int>(a.rgba[i] & 0xFF) - static_cast<int>(b.rgba[i] & 0xFF)) > limit;
    return n;
}

// "smooth": FXAA and TAA over a standing 3D triangle with a "text" on it, at 1x and 4x.
template <typename Resize>
void smooth(const std::string &api, Resize resize) {
    const auto num = [](double v) { char s[32]; std::snprintf(s, sizeof s, "%.3f", v); return std::string(s); };
    g_slanted = true;
    set_anti_blur(true);
    for (const std::uint32_t scale : {1u, 4u}) {
        set_video_scale(scale);
        set_video_options(0);
        set_video_effects(0);
        frames(8);
        const std::string name = std::to_string(scale) + "x: ";
        const capture::Picture plain = g_shown;
        std::size_t all = 0;
        text_changed(plain, plain, all);
        check(name + "the triangle and the text are there", steps(plain) > 0.0 && all > 500, num(steps(plain)) + ", " + std::to_string(all));
        set_video_options(1);
        frames(8);
        const capture::Picture fxaa = g_shown;
        const std::size_t smoothed = changed(plain, fxaa, 4);
        check(name + "FXAA smooths edges and only them", smoothed > 300 && smoothed < plain.rgba.size() / 50, std::to_string(smoothed) + " pixels");
        check(name + "FXAA makes the slanted side no worse, at 4x straighter", steps(fxaa, true) < steps(plain, true) * (scale == 1 ? 1.05 : 0.95), num(steps(plain, true)) + " to " + num(steps(fxaa, true)));
        set_video_options(0);
        set_video_effects(8);
        frames(48);
        const capture::Picture taa = g_shown;
        if (api != "vulkan") {
            check(name + "TAA is not offered here", !gs::backend_effects());
            same((name + "and changes nothing").c_str(), plain, taa);
        } else {
            check(name + "TAA is offered", gs::backend_effects());
            check(name + "TAA makes the side straighter", steps(taa) < steps(plain) * (scale == 1 ? 0.9 : 0.7), num(steps(plain)) + " to " + num(steps(taa)));
            check(name + "TAA leaves the text", text_changed(plain, taa, all) == 0, std::to_string(text_changed(plain, taa, all)) + " of " + std::to_string(all));
            std::size_t most = 0;
            for (int i = 0; i < 8; ++i) {
                const capture::Picture last = g_shown;
                frames(1);
                most = std::max(most, changed(last, g_shown, 40));
            }
            // (about 1500 without the picture before)
            check(name + "a standing picture stands still with TAA", most < (scale == 1 ? 600u : 100u), std::to_string(most) + " pixels jump");
            const capture::Picture last = g_shown;
            gs::backend()->present_again();
            same((name + "the same picture once more").c_str(), last, g_shown);
            set_video_options(1);
            frames(48);
            check(name + "TAA and FXAA together", steps(g_shown, true) < steps(plain, true) * (scale == 1 ? 1.1 : 0.8), num(steps(plain, true)) + " to " + num(steps(g_shown, true)));
        }
        set_video_options(0);
        set_video_effects(0);
        frames(8);
        same((name + "both off again").c_str(), plain, g_shown);
    }
    // another window size with both on, and back
    const capture::Picture before = g_shown;
    set_video_options(1);
    set_video_effects(8);
    frames(8);
    resize(1000, 400);
    frames(16);
    check("both on: the new window size", g_shown.width == 1000 && g_shown.height == 400 && std::count_if(g_shown.rgba.begin(), g_shown.rgba.end(), [](std::uint32_t c) { return (c & 0xFFFFFF) == 0x00C0FF; }) > 200);
    resize(800, 600);
    frames(16);
    set_video_options(0);
    set_video_effects(0);
    frames(8);
    same("the first size and both off again", before, g_shown);
}

// The mean of the red of a part of the picture, all in hundredths.
double brightness(const capture::Picture &p, std::uint32_t x0, std::uint32_t x1, std::uint32_t y0 = 60, std::uint32_t y1 = 85) {
    double sum = 0.0;
    std::size_t n = 0;
    for (std::uint32_t y = p.height * y0 / 100; y < p.height * y1 / 100; ++y)
        for (std::uint32_t x = p.width * x0 / 100; x < p.width * x1 / 100; ++x) sum += p.rgba[y * p.width + x] & 0xFF, ++n;
    return n ? sum / static_cast<double>(n) : 0.0;
}

// The hardest step from a row to the next in some columns (in hundredths): the edges of the stripes, less where they are blurred.
int hardest(const capture::Picture &p, std::uint32_t x0, std::uint32_t x1) {
    int most = 0;
    for (std::uint32_t y = p.height / 10; y < p.height * 9 / 10; ++y)
        for (std::uint32_t x = p.width * x0 / 100; x < p.width * x1 / 100; ++x)
            most = std::max(most, std::abs(static_cast<int>(p.rgba[y * p.width + x] & 0xFF) - static_cast<int>(p.rgba[(y + 1) * p.width + x] & 0xFF)));
    return most;
}

// "effects": ambient occlusion, depth of field and real-time lighting over the valley with a "text" on it, at 1x and 4x.
template <typename Resize>
void effects(const std::string &api, Resize resize) {
    const auto num = [](double v) { char s[32]; std::snprintf(s, sizeof s, "%.2f", v); return std::string(s); };
    g_valley = true;
    set_anti_blur(true);
    set_video_options(0);
    for (const std::uint32_t scale : {1u, 4u}) {
        set_video_scale(scale);
        set_video_effects(0);
        frames(8);
        const std::string name = std::to_string(scale) + "x: ";
        const capture::Picture plain = g_shown;
        std::size_t all = 0;
        text_changed(plain, plain, all);
        const double wall = brightness(plain, 10, 30);
        check(name + "the valley and the text are there", std::abs(wall - 0xA0) < 1.0 && all > 500, num(wall) + ", " + std::to_string(all));
        const auto text = [&](const std::string &what) { check(name + what, text_changed(plain, g_shown, all) == 0, std::to_string(text_changed(plain, g_shown, all)) + " of " + std::to_string(all)); };

        set_video_effects(1);
        frames(8);
        if (api != "vulkan") {
            check(name + "the effects are not offered here", !gs::backend_effects());
            same(name + "ambient occlusion changes nothing", plain, g_shown);
            set_video_effects(4);
            frames(8);
            same(name + "lighting changes nothing", plain, g_shown);
        } else {
            check(name + "the effects are offered", gs::backend_effects());
            check(name + "ambient occlusion darkens the bottom of the valley", brightness(g_shown, 49, 51) < wall - 5.0, num(brightness(g_shown, 49, 51)));
            check(name + "and not its walls", std::abs(brightness(g_shown, 10, 30) - wall) < 0.5 && std::abs(brightness(g_shown, 70, 90) - wall) < 0.5, num(brightness(g_shown, 10, 30)) + ", " + num(brightness(g_shown, 70, 90)));
            text("ambient occlusion leaves the text");
            set_video_effects(4);
            frames(8);
            const double left = brightness(g_shown, 10, 30), right = brightness(g_shown, 70, 90);
            check(name + "lighting tells the walls apart", left < wall - 1.0 && right > wall + 3.0, num(left) + ", " + num(right));
            text("lighting leaves the text");
            const capture::Picture last = g_shown;
            gs::backend()->present_again();
            same(name + "the same picture once more", last, g_shown);
            set_video_effects(1 | 4 | 8);
            frames(48);
            check(name + "both with TAA", std::abs(brightness(g_shown, 10, 30) - left) < 1.0 && std::abs(brightness(g_shown, 70, 90) - right) < 1.0 && brightness(g_shown, 49, 51) < wall - 3.0,
                  num(brightness(g_shown, 10, 30)) + ", " + num(brightness(g_shown, 49, 51)) + ", " + num(brightness(g_shown, 70, 90)));
            text("both with TAA leave the text");
            // depth of field: the camera looks at the middle, where the valley is far; its near sides are blurred
            g_stripes = true;
            set_video_effects(0);
            frames(8);
            const capture::Picture stripes = g_shown;
            const auto numbers = [&] { return "sides " + std::to_string(hardest(stripes, 2, 12)) + " to " + std::to_string(hardest(g_shown, 2, 12)) + ", middle " + std::to_string(hardest(stripes, 49, 51)) + " to " + std::to_string(hardest(g_shown, 49, 51)); };
            for (const std::uint32_t with : {0u, 6u}) {  // and with FSR
                const std::string what = with ? "depth of field with FSR: " : "depth of field: ";
                set_video_options(with);
                set_video_effects(2);
                frames(8);
                check(name + what + "the near sides are blurred", hardest(g_shown, 2, 12) * 2 < hardest(stripes, 2, 12) && hardest(g_shown, 88, 98) * 2 < hardest(stripes, 88, 98), numbers());
                check(name + what + "the middle stays sharp", hardest(g_shown, 49, 51) >= hardest(stripes, 49, 51), numbers());
                if (!with) text("depth of field leaves the text");
            }
            set_video_options(0);
            g_stripes = false;
        }
        set_video_effects(0);
        frames(8);
        same(name + "all off again", plain, g_shown);
    }
    // another window size with both on, and back
    const capture::Picture before = g_shown;
    set_video_effects(1 | 4);
    frames(4);
    resize(1000, 400);
    frames(8);
    check("both on: the new window size", g_shown.width == 1000 && g_shown.height == 400 && std::count_if(g_shown.rgba.begin(), g_shown.rgba.end(), [](std::uint32_t c) { return (c & 0xFFFFFF) == 0x00C0FF; }) > 200);
    resize(800, 600);
    frames(8);
    set_video_effects(0);
    frames(8);
    same("the first size and both off again", before, g_shown);
}

// "fsr": the slanted triangle and its "text" at 1x, enlarged to the window; at 4x, bigger than the window, FSR has nothing to do.
template <typename Resize>
void fsr(const std::string &api, Resize resize) {
    const auto num = [](double v) { char s[32]; std::snprintf(s, sizeof s, "%.3f", v); return std::string(s); };
    const auto of = [](const capture::Picture &p, std::uint32_t colour) { return std::count_if(p.rgba.begin(), p.rgba.end(), [colour](std::uint32_t c) { return (c & 0xFFFFFF) == colour; }); };
    g_slanted = true;
    set_anti_blur(true);
    set_video_scale(1);
    set_video_options(0);
    set_video_effects(0);
    frames(8);
    const capture::Picture plain = g_shown;
    set_video_options(6);
    frames(8);
    const capture::Picture enlarged = g_shown;
    if (api != "vulkan") {
        check("FSR is not offered here", !gs::backend_effects());
        same("and changes nothing", plain, enlarged);
        return;
    }
    check("FSR is offered", gs::backend_effects());
    check("FSR makes the side straighter", steps(enlarged) < steps(plain) * 0.9, num(steps(plain)) + " to " + num(steps(enlarged)));
    check("the inside of the text keeps its colour", of(enlarged, 0x00C0FF) > of(plain, 0x00C0FF) * 9 / 10, std::to_string(of(plain, 0x00C0FF)) + " to " + std::to_string(of(enlarged, 0x00C0FF)));
    check("so do the triangle and the ground", of(enlarged, 0xE0E0E0) > of(plain, 0xE0E0E0) * 9 / 10 && of(enlarged, 0x101010) > of(plain, 0x101010) * 9 / 10,
          std::to_string(of(enlarged, 0xE0E0E0)) + ", " + std::to_string(of(enlarged, 0x101010)));
    // the sharpening goes past an edge's two colours by a little, as FSR's does, and must not reach black or white
    std::uint32_t low = 255, high = 0;
    for (std::size_t i = 0; i < enlarged.rgba.size() * 9 / 10; ++i) low = std::min(low, enlarged.rgba[i] >> 8 & 0xFF), high = std::max(high, enlarged.rgba[i] >> 8 & 0xFF);
    check("no colour far outside the picture's", low >= 1 && high <= 0xF8, std::to_string(low) + " to " + std::to_string(high));
    frames(1);
    same("a standing picture stands still", enlarged, g_shown);
    gs::backend()->present_again();
    same("the same picture once more", enlarged, g_shown);
    set_video_options(1);
    frames(8);
    const capture::Picture fxaa = g_shown;
    set_video_options(7);
    frames(8);
    check("FSR makes FXAA's side straighter too", steps(g_shown) < steps(fxaa) * 0.9 && steps(g_shown, true) < steps(fxaa, true) * 0.9, num(steps(fxaa)) + " to " + num(steps(g_shown)));
    set_video_options(6);
    set_video_effects(8);
    frames(48);
    check("FSR and TAA together", steps(g_shown) < steps(plain) * 0.9 && of(g_shown, 0x00C0FF) > of(plain, 0x00C0FF) * 9 / 10, num(steps(g_shown)) + ", " + std::to_string(of(g_shown, 0x00C0FF)));
    set_video_effects(0);
    set_anti_blur(false);
    frames(8);
    check("with the game's own frame blur", of(g_shown, 0x00C0FF) > of(plain, 0x00C0FF) * 8 / 10, std::to_string(of(g_shown, 0x00C0FF)));
    set_anti_blur(true);
    resize(1000, 700);
    frames(8);
    check("another window size", g_shown.width == 1000 && g_shown.height == 700 && of(g_shown, 0x00C0FF) > of(plain, 0x00C0FF));
    resize(800, 600);
    set_video_options(0);
    frames(8);
    same("off again", plain, g_shown);
    set_video_scale(4);
    frames(8);
    const capture::Picture big = g_shown;
    set_video_options(6);
    frames(8);
    same("bigger than the window: nothing to enlarge", big, g_shown);
}

// "motion": Smooth motion, one to three pictures in between while a block moves 8 of the GS's pixels a picture, 10 of the window's.
template <typename Resize>
void motion(const std::string &api, Resize resize) {
    g_moving = true;
    g_x = 60;
    set_anti_blur(true);
    set_video_scale(2);
    frames(8);
    // the block's left side in the middle row, to a part of a pixel: how far the row is dark up to it
    const auto side = [](const capture::Picture &p) {
        double x = 0.0;
        for (std::uint32_t i = 0; i < p.width; ++i) {
            const double light = (static_cast<double>(p.rgba[p.height * 45 / 100 * p.width + i] & 0xFF) - 0x10) / (0xF0 - 0x10);
            if (light > 0.98) break;
            x += 1.0 - std::clamp(light, 0.0, 1.0);
        }
        return x;
    };
    const auto step = [&](int by) {  // the next picture; g_all: what was shown for it
        g_x += by;
        g_all.clear();
        frames(1);
    };
    const capture::Picture standing = g_shown;
    step(8);
    const capture::Picture moved = g_shown;
    check("without it one present a picture", g_all.size() == 1, std::to_string(g_all.size()));
    if (api != "vulkan") {
        gs::set_backend_between(1);
        frames(2);
        step(8);
        check("Smooth motion is not offered here and changes nothing", !gs::backend_effects() && g_all.size() == 1, std::to_string(g_all.size()));
        return;
    }
    for (const std::uint32_t taa : {0u, 8u})
        for (const std::uint32_t more : {1u, 2u, 3u}) {
            const std::string name = std::to_string(more) + " in between" + (taa ? ", TAA: " : ": ");
            set_video_effects(taa);
            gs::set_backend_between(more);
            g_x = 60;
            frames(taa ? 32 : 4);
            step(0);
            check(name + "so many presents a picture", g_all.size() == more + 1, std::to_string(g_all.size()));
            bool same_all = true;
            for (const capture::Picture &p : g_all) same_all &= p.rgba == g_all.back().rgba;
            check(name + "a standing picture stands", same_all);
            if (!taa) check(name + "and is the one without it", changed(standing, g_shown, 2) == 0, std::to_string(changed(standing, g_shown, 2)) + " pixels");  // (one row between two of the game's is rounded the other way)
            step(8);
            step(8);
            const double before = side(standing) + 10.0;
            bool right = g_all.size() == more + 1, text = right;
            std::string numbers;
            for (std::size_t k = 0; k < g_all.size(); ++k) {
                const double want = before + 10.0 * static_cast<double>(k + 1) / (more + 1), is = side(g_all[k]);
                right &= std::abs(is - want) < 2.0;  // (what the search tells apart)
                numbers += std::to_string(is) + " for " + std::to_string(want) + "  ";
                const capture::Picture &p = g_all[k];
                for (std::uint32_t y = p.height * 10 / 100; y < p.height * 20 / 100; ++y)
                    for (std::uint32_t x = p.width * 80 / 100; x < p.width * 90 / 100; ++x) text &= (p.rgba[y * p.width + x] & 0xFFFFFF) == 0x00C0FF;
            }
            check(name + "the block is on its way in each", right, numbers);
            check(name + "what stands beside it is left alone", text);
            if (!taa) {
                step(-8);
                check(name + "the game's own picture comes last, unchanged", changed(moved, g_shown, 2) == 0, std::to_string(changed(moved, g_shown, 2)) + " pixels");
            }
        }
    set_video_effects(0);
    gs::set_backend_between(1);
    g_x = 60;
    frames(4);
    // our panel lies over every one of them, unmoved
    const Panel panel = make_panel(120, 80, 5);
    gs::backend()->overlay(panel.data(), 120, 80, 300, 40);
    step(8);
    const std::vector<capture::Picture> with = g_all;
    gs::backend()->overlay(nullptr, 0, 0, 0, 0);
    g_x = 60;
    frames(4);
    step(8);
    for (std::size_t k = 0; k < with.size() && k < g_all.size(); ++k) compare("the panel over present " + std::to_string(k + 1), g_all[k], with[k], panel, 120, 80, 300, 40);
    g_all.clear();
    gs::backend()->present_again();
    check("the same picture once more is one present", g_all.size() == 1, std::to_string(g_all.size()));
    // a cut to something else: no mix of the two
    const capture::Picture old = g_shown;
    g_moving = false;
    step(0);
    std::size_t mixed = 0;
    for (std::size_t i = 0; i < old.rgba.size() && !g_all.empty(); ++i) mixed += g_all[0].rgba[i] != old.rgba[i] && g_all[0].rgba[i] != g_shown.rgba[i];
    check("a cut is not mixed", g_all.size() == 2 && mixed < old.rgba.size() / 50, std::to_string(mixed) + " pixels");
    g_moving = true;
    resize(1000, 400);
    g_x = 60;
    frames(8);
    step(8);
    check("another window size", g_all.size() == 2 && g_shown.width == 1000 && g_shown.height == 400, std::to_string(g_all.size()));
    resize(800, 600);
    gs::set_backend_between(0);
    g_x = 60;
    frames(8);
    step(8);
    check("off again: one present", g_all.size() == 1, std::to_string(g_all.size()));
    same("and the same picture", moved, g_shown);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    const std::string api = argc > 1 ? argv[1] : "d3d11";
#else
    const std::string api = argc > 1 ? argv[1] : "vulkan";
#endif
    g_options.widescreen = argc > 2 && std::string(argv[2]) == "wide";
    os::set_env("PS2_GS", "pcsx2");
    os::set_env("PS2_GS_API", api);
    if (os::env("PS2_GS_CACHE").empty()) os::set_env("PS2_GS_CACHE", "gs-cache-test");
    gs::offer(gs::pcsx2::backend());
    gs::init();
    capture::on_present = [](const capture::Fetch &fetch) {
        ++g_presents;
        capture::Picture p;
        g_shown = fetch(p) ? p : capture::Picture{};
        if (g_all.size() < 8) g_all.push_back(g_shown);
    };
    std::uint32_t w = 640, h = 480;
#ifdef _WIN32
    if (api != "vulkan") check("the swap chain can be read", capture::install_dxgi());
    const HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, static_cast<int>(w), static_cast<int>(h), nullptr, nullptr, nullptr, nullptr);
    check("the renderer takes the window", gs::attach_window(WindowTarget::Win32, nullptr, 0, window, nullptr, w, h));
#else
    HiddenWindow window;
    if (!window.open(static_cast<int>(w), static_cast<int>(h))) return 2;
    check("the renderer takes the window", gs::attach_window(window.wayland ? WindowTarget::Wayland : WindowTarget::X11, window.display, window.window, window.surface, nullptr, w, h));
#endif
    if (api == "vulkan") check("the swap chain can be read", capture::install_vulkan());
    const auto resize = [&](std::uint32_t nw, std::uint32_t nh) {
        w = nw, h = nh;
#ifdef _WIN32
        SetWindowPos(window, nullptr, 0, 0, static_cast<int>(w), static_cast<int>(h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
#else
        window.resize(static_cast<int>(w), static_cast<int>(h));
#endif
        gs::resize_window(w, h);
    };
    resize(800, 600);
    gs::reset();
    gs::write_privileged(0x12000000, 1 | 1 << 2 | 0xFF << 8);                                        // PMODE: circuit 1
    gs::write_privileged(0x12000020, 3);                                                             // SMODE2: interlaced, whole frames
    gs::write_privileged(0x12000070, 10 << 9);                                                       // DISPFB1
    gs::write_privileged(0x12000080, 636 | 50 << 12 | 3 << 23 | 2559ull << 32 | 447ull << 44);       // DISPLAY1
    frames(8);
    const gs::Backend *b = gs::backend();
    if (!b || g_shown.rgba.empty()) {
        check("a picture is presented", false, "none read");
        std::_Exit(1);
    }
    const capture::Picture plain = g_shown;
    const auto at = [](const capture::Picture &p, double x, double y) { return p.rgba[static_cast<std::size_t>(y * p.height) * p.width + static_cast<std::size_t>(x * p.width)] & 0xFFFFFF; };
    check("the window has its size", plain.width == w && plain.height == h);
    check("the game's picture is in it", at(plain, 0.75, 0.5) == 0xF0F0F0 && at(plain, 0.3, 0.45) == 0x00C0FF);

    if (argc > 2 && std::string(argv[2]) == "smooth") {
        smooth(api, resize);
        gs::close_backend();
        std::printf("%s, smooth: %s\n", api.c_str(), g_failed ? "FAILED" : "passed");
        std::fflush(stdout);
        std::_Exit(g_failed ? 1 : 0);
    }

    if (argc > 2 && std::string(argv[2]) == "fsr") {
        fsr(api, resize);
        gs::close_backend();
        std::printf("%s, fsr: %s\n", api.c_str(), g_failed ? "FAILED" : "passed");
        std::fflush(stdout);
        std::_Exit(g_failed ? 1 : 0);
    }

    if (argc > 2 && std::string(argv[2]) == "effects") {
        effects(api, resize);
        gs::close_backend();
        std::printf("%s, effects: %s\n", api.c_str(), g_failed ? "FAILED" : "passed");
        std::fflush(stdout);
        std::_Exit(g_failed ? 1 : 0);
    }

    if (argc > 2 && std::string(argv[2]) == "motion") {
        motion(api, resize);
        gs::close_backend();
        std::printf("%s, motion: %s\n", api.c_str(), g_failed ? "FAILED" : "passed");
        std::fflush(stdout);
        std::_Exit(g_failed ? 1 : 0);
    }

    if (g_options.widescreen) {  // --widescreen: 800 x 450 in the middle of 800 x 600
        check("16:9 with bars above and below", at(plain, 0.75, 0.1) == 0 && at(plain, 0.75, 0.9) == 0 && at(plain, 0.75, 0.35) == 0xF0F0F0, picture_rows(plain));
        gs::close_backend();
        std::printf("%s, 16:9: %s\n", api.c_str(), g_failed ? "FAILED" : "passed");
        std::fflush(stdout);
        std::_Exit(g_failed ? 1 : 0);
    }

    // the panel over a standing picture, as while the menu is open
    const Panel first = make_panel(200, 120, 1), second = make_panel(200, 120, 90), wide = make_panel(501, 303, 7);
    b->overlay(first.data(), 200, 120, 37, 21);
    const int before = g_presents;
    b->present_again();
    check("present_again presents", g_presents == before + 1);
    const capture::Picture standing = g_shown;
    compare("the panel, the game stands still", plain, g_shown, first, 200, 120, 37, 21);
    b->overlay(first.data(), 200, 120, 300, 200);
    b->present_again();
    compare("the same panel in another place", plain, g_shown, first, 200, 120, 300, 200);
    b->overlay(second.data(), 200, 120, 300, 200);
    b->present_again();
    compare("other pixels, the same size", plain, g_shown, second, 200, 120, 300, 200);
    b->overlay(wide.data(), 501, 303, 450, 400);
    b->present_again();
    compare("another size, past the window's edge", plain, g_shown, wide, 501, 303, 450, 400);
    frames(4);
    compare("the panel, the game goes on", plain, g_shown, wide, 501, 303, 450, 400);
    std::vector<std::uint32_t> rgba;
    std::uint32_t pw = 0, ph = 0;
    check("the saved picture does not have the panel", b->picture(rgba, pw, ph) && std::count(rgba.begin(), rgba.end(), 0xFFF0F0F0u) > 0 &&
                                                           (rgba[static_cast<std::size_t>(ph * 0.8) * pw + static_cast<std::size_t>(pw * 0.8)] & 0xFFFFFF) == 0xF0F0F0);
    b->overlay(nullptr, 0, 0, 0, 0);
    b->present_again();
    same("the panel is taken away", plain, g_shown);

    // the resolution while it runs, the way the menu asks for it
    for (const std::uint32_t scale : {2u, 4u, 8u, 1u}) {
        set_video_scale(scale);
        frames(8);
        const std::string name = std::to_string(scale) + "x";
        check(name + ": in force", video_scale() == scale);
        check(name + ": the renderer's picture has the size", b->picture(rgba, pw, ph) && pw >= 600 * scale && pw <= 700 * scale, std::to_string(pw) + " wide");
        const capture::Picture now = g_shown;
        check(name + ": the game's picture is right", at(now, 0.75, 0.5) == 0xF0F0F0 && at(now, 0.3, 0.45) == 0x00C0FF);
        b->overlay(first.data(), 200, 120, 37, 21);
        b->present_again();
        compare(name + ": the panel", now, g_shown, first, 200, 120, 37, 21);
        b->overlay(nullptr, 0, 0, 0, 0);
        if (scale == 1) same("1x again: the picture of the start", plain, now);
    }
    set_video_scale(99);
    frames(2);
    check("a scale over the renderer's limit becomes the limit", video_scale() == b->max_scale);
    set_video_scale(1);
    frames(8);

    // a window of another size with the panel up
    b->overlay(first.data(), 200, 120, 37, 21);
    resize(1000, 400);
    frames(8);
    const capture::Picture with = g_shown;
    b->overlay(nullptr, 0, 0, 0, 0);
    b->present_again();
    check("the new window size", g_shown.width == 1000 && g_shown.height == 400);
    compare("the panel after a resize", g_shown, with, first, 200, 120, 37, 21);
    check("4:3 with bars at the sides", at(g_shown, 0.1, 0.5) == 0 && at(g_shown, 0.9, 0.5) == 0 && at(g_shown, 0.25, 0.5) != 0);
    g_options.widescreen = true;  // the quick menu's widescreen row
    frames(2);
    check("16:9 while the game runs", at(g_shown, 0.1, 0.5) == 0 && at(g_shown, 0.9, 0.5) == 0 && at(g_shown, 0.17, 0.5) != 0);
    set_display_aspect(64.0f / 27.0f);
    frames(2);
    check("21:9 while the game runs", at(g_shown, 0.01, 0.5) == 0 && at(g_shown, 0.99, 0.5) == 0 && at(g_shown, 0.05, 0.5) != 0);
    set_display_aspect(16.0f / 9.0f);
    g_options.widescreen = false;
    frames(2);
    check("and 4:3 again", at(g_shown, 0.17, 0.5) == 0 && at(g_shown, 0.25, 0.5) != 0);
    const double busy = gpu_busy_ms();
    check("the chip's time is counted", busy > 0.0);
    gs::close_backend();
    std::printf("%s: %s (chip %.2f ms for %d presents)\n", api.c_str(), g_failed ? "FAILED" : "passed", busy, g_presents);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);
}

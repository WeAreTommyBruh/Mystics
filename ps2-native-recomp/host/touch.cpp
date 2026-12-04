#include "touch.hpp"

#include "ps2/os.hpp"

#include <algorithm>
#include <cmath>
#include <map>

namespace touch {
namespace {

// the console's button bits, as host/window.cpp's Button
enum : std::uint16_t {
    kSelect = 1u << 0, kStart = 1u << 3, kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7,
    kL2 = 1u << 8, kR2 = 1u << 9, kL1 = 1u << 10, kR1 = 1u << 11,
    kTriangle = 1u << 12, kCircle = 1u << 13, kCross = 1u << 14, kSquare = 1u << 15,
};

constexpr std::uint32_t rgba(int r, int g, int b, int a) {
    return static_cast<std::uint32_t>(r) | static_cast<std::uint32_t>(g) << 8 | static_cast<std::uint32_t>(b) << 16 | static_cast<std::uint32_t>(a) << 24;
}
constexpr std::uint32_t kBase = rgba(16, 16, 20, 105), kBaseHeld = rgba(235, 235, 240, 135), kEdge = rgba(255, 255, 255, 80),
                        kLabel = rgba(255, 255, 255, 190);

enum class Zone { none, dpad, face, pill };

// a pill-shaped button (shoulders, Select, Start, Menu): its box in window pixels
struct Pill {
    float x, y, w, h;
    std::uint16_t bit;  // 0: the Menu button
    const char *label;
};

struct Finger {
    Zone zone = Zone::none;
    int pill = -1;
    std::uint16_t bits = 0;
    float sx = 0, sy = 0;  // the D-pad's push, -1 .. 1
};

struct Layout {
    int width = 0, height = 0;
    float u = 0;                // a hundredth of the shorter side
    float dpad_x = 0, dpad_y = 0, dpad_r = 0;
    float face_x = 0, face_y = 0, face_r = 0, face_gap = 0;  // the cluster's middle, one button's radius, a button's distance from the middle
    Pill pills[7]{};
} g_layout;

std::map<SDL_FingerID, Finger> g_fingers;
bool g_hidden = false;  // a controller was used since the last touch
bool g_menu_tap = false;
bool g_dirty = true;
std::uint16_t g_painted_bits = 0xFFFF;
bool g_painted_visible = false;

bool on_this_device() {
    static const int on = [] {
        const std::string v = ps2::os::env("PS2_TOUCH");
        if (!v.empty()) return v != "0" ? 1 : 0;
#ifdef __ANDROID__
        return 1;
#else
        return 0;
#endif
    }();
    return on != 0;
}

void layout(int width, int height) {
    if (g_layout.width == width && g_layout.height == height) return;
    Layout &l = g_layout;
    l.width = width;
    l.height = height;
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const float u = l.u = std::min(w, h) / 100.0f;
    l.dpad_r = 19 * u;
    l.dpad_x = 6 * u + l.dpad_r;
    l.dpad_y = h - 7 * u - l.dpad_r;
    l.face_r = 8 * u;
    l.face_gap = 12 * u;
    l.face_x = w - 6 * u - l.face_gap - l.face_r;
    l.face_y = h - 7 * u - l.face_gap - l.face_r;
    const float pw = 21 * u, ph = 10 * u;
    l.pills[0] = {4 * u, 4 * u, pw, ph, kL2, "L2"};
    l.pills[1] = {4 * u, 16 * u, pw, ph, kL1, "L1"};
    l.pills[2] = {w - 4 * u - pw, 4 * u, pw, ph, kR2, "R2"};
    l.pills[3] = {w - 4 * u - pw, 16 * u, pw, ph, kR1, "R1"};
    l.pills[4] = {w / 2 - 25 * u, h - 4 * u - 8 * u, 22 * u, 8 * u, kSelect, "SELECT"};
    l.pills[5] = {w / 2 + 3 * u, h - 4 * u - 8 * u, 22 * u, 8 * u, kStart, "START"};
    l.pills[6] = {w / 2 - 10 * u, 3 * u, 20 * u, 8 * u, 0, "MENU"};
    g_dirty = true;
}

int pill_at(float x, float y) {
    const float pad = 2 * g_layout.u;  // a little more than the drawn box: fingers are wide
    for (int i = 0; i < 7; ++i) {
        const Pill &p = g_layout.pills[i];
        if (x >= p.x - pad && x <= p.x + p.w + pad && y >= p.y - pad && y <= p.y + p.h + pad) return i;
    }
    return -1;
}

// The D-pad: eight ways, by the angle of the finger from its middle; past a small dead zone. It pushes the left stick the same way.
void dpad_at(float x, float y, Finger &f) {
    const Layout &l = g_layout;
    const float dx = x - l.dpad_x, dy = y - l.dpad_y, d = std::hypot(dx, dy);
    f.bits = 0;
    f.sx = f.sy = 0;
    if (d < 0.22f * l.dpad_r) return;
    const float angle = std::atan2(dy, dx);  // 0 right, pi/2 down
    const int sector = static_cast<int>(std::lround(angle / (3.14159265f / 4))) & 7;
    static const std::uint16_t kWays[8] = {kRight, kRight | kDown, kDown, kDown | kLeft, kLeft, kLeft | kUp, kUp, kUp | kRight};
    f.bits = kWays[sector];
    // full push from 60 % of the radius out: walking at half speed by accident is worse than no slow walk
    const float push = std::clamp((d - 0.22f * l.dpad_r) / (0.38f * l.dpad_r), 0.0f, 1.0f);
    f.sx = std::cos(angle) * push;
    f.sy = std::sin(angle) * push;
}

// The face buttons: the nearest one, or the two nearest when the finger is about as close to both (a slide between them presses both).
void face_at(float x, float y, Finger &f) {
    const Layout &l = g_layout;
    static const struct {
        float dx, dy;
        std::uint16_t bit;
    } kFace[4] = {{0, -1, kTriangle}, {1, 0, kCircle}, {0, 1, kCross}, {-1, 0, kSquare}};
    float best = 1e9f, second = 1e9f;
    int b = -1, s = -1;
    for (int i = 0; i < 4; ++i) {
        const float d = std::hypot(x - (l.face_x + kFace[i].dx * l.face_gap), y - (l.face_y + kFace[i].dy * l.face_gap));
        if (d < best) { second = best; s = b; best = d; b = i; }
        else if (d < second) { second = d; s = i; }
    }
    f.bits = 0;
    if (best > l.face_r * 1.8f) return;
    f.bits = kFace[b].bit;
    if (s >= 0 && second - best < 0.35f * l.face_r) f.bits |= kFace[s].bit;
}

// where a new finger lands: a pill, the face cluster, the D-pad, or nothing (the game's picture)
void touch_down(float x, float y, Finger &f) {
    const Layout &l = g_layout;
    if ((f.pill = pill_at(x, y)) >= 0) {
        f.zone = Zone::pill;
        f.bits = l.pills[f.pill].bit;
    } else if (std::hypot(x - l.face_x, y - l.face_y) < l.face_gap + l.face_r * 1.8f) {
        f.zone = Zone::face;
        face_at(x, y, f);
    } else if (std::hypot(x - l.dpad_x, y - l.dpad_y) < l.dpad_r * 1.5f) {
        f.zone = Zone::dpad;
        dpad_at(x, y, f);
    }
}

std::uint16_t held_bits() {
    std::uint16_t bits = 0;
    for (const auto &[id, f] : g_fingers) bits |= f.bits;
    return bits;
}

// --- drawing: straight alpha, each shape written over what is below (no blending: the overlay itself is blended over the game) ---

struct Painter {
    quickmenu::Picture &p;
    void put(int x, int y, std::uint32_t c) {
        if (x >= 0 && y >= 0 && x < p.width && y < p.height) p.rgba[static_cast<std::size_t>(y) * p.width + x] = c;
    }
    template <class Inside>
    void shape(float x0, float y0, float x1, float y1, std::uint32_t c, Inside inside) {
        const int ax = std::max(0, static_cast<int>(x0)), ay = std::max(0, static_cast<int>(y0));
        const int bx = std::min(p.width - 1, static_cast<int>(x1) + 1), by = std::min(p.height - 1, static_cast<int>(y1) + 1);
        for (int y = ay; y <= by; ++y)
            for (int x = ax; x <= bx; ++x)
                if (inside(x + 0.5f, y + 0.5f)) p.rgba[static_cast<std::size_t>(y) * p.width + x] = c;
    }
    void disc(float cx, float cy, float r, std::uint32_t c) {
        shape(cx - r, cy - r, cx + r, cy + r, c, [&](float x, float y) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r; });
    }
    void ring(float cx, float cy, float r, float t, std::uint32_t c) {
        shape(cx - r - t, cy - r - t, cx + r + t, cy + r + t, c, [&](float x, float y) { return std::fabs(std::hypot(x - cx, y - cy) - r) <= t / 2; });
    }
    void segment(float x0, float y0, float x1, float y1, float t, std::uint32_t c) {
        const float vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy;
        shape(std::min(x0, x1) - t, std::min(y0, y1) - t, std::max(x0, x1) + t, std::max(y0, y1) + t, c, [&](float x, float y) {
            const float k = std::clamp(((x - x0) * vx + (y - y0) * vy) / len2, 0.0f, 1.0f);
            return std::hypot(x - x0 - k * vx, y - y0 - k * vy) <= t / 2;
        });
    }
    // a box with round ends (radius: half its height)
    void pill(float x, float y, float w, float h, std::uint32_t c) {
        const float r = h / 2;
        shape(x, y, x + w, y + h, c, [&](float px, float py) {
            const float cx = std::clamp(px, x + r, x + w - r);
            return std::hypot(px - cx, py - (y + r)) <= r;
        });
    }
};

void draw(quickmenu::Picture &out, std::uint16_t held) {
    const Layout &l = g_layout;
    Painter pt{out};
    const float u = l.u;
    const int text_scale = std::max(1, static_cast<int>(u * 0.42f));

    // the D-pad: a round base, and a cross whose held arms are light
    pt.disc(l.dpad_x, l.dpad_y, l.dpad_r, kBase);
    pt.ring(l.dpad_x, l.dpad_y, l.dpad_r, std::max(1.5f, 0.3f * u), kEdge);
    const float arm = 0.62f * l.dpad_r, half = 0.2f * l.dpad_r;
    static const struct {
        float dx, dy;
        std::uint16_t bit;
    } kArms[4] = {{0, -1, kUp}, {1, 0, kRight}, {0, 1, kDown}, {-1, 0, kLeft}};
    // each arm from the middle out; the held ones last so their light is whole, then the middle square in the plain colour
    const std::uint32_t kArm = rgba(255, 255, 255, 60);
    for (const bool lit : {false, true})
        for (const auto &a : kArms) {
            if (((held & a.bit) != 0) != lit) continue;
            const float x0 = l.dpad_x + (a.dx ? 0 : -half), x1 = l.dpad_x + (a.dx ? a.dx * arm : half);
            const float y0 = l.dpad_y + (a.dy ? 0 : -half), y1 = l.dpad_y + (a.dy ? a.dy * arm : half);
            pt.shape(std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1), lit ? kBaseHeld : kArm, [](float, float) { return true; });
        }
    pt.shape(l.dpad_x - half, l.dpad_y - half, l.dpad_x + half, l.dpad_y + half, kArm, [](float, float) { return true; });

    // the face buttons with the console's own symbols and colours
    const float r = l.face_r, t = std::max(2.0f, 0.13f * r);
    struct Face {
        float dx, dy;
        std::uint16_t bit;
        std::uint32_t color;
    };
    static const Face kFaces[4] = {{0, -1, kTriangle, rgba(64, 226, 170, 235)}, {1, 0, kCircle, rgba(255, 104, 104, 235)},
                                   {0, 1, kCross, rgba(130, 180, 240, 235)},    {-1, 0, kSquare, rgba(226, 140, 220, 235)}};
    for (const Face &f : kFaces) {
        const float cx = l.face_x + f.dx * l.face_gap, cy = l.face_y + f.dy * l.face_gap;
        pt.disc(cx, cy, r, held & f.bit ? kBaseHeld : kBase);
        pt.ring(cx, cy, r, std::max(1.5f, 0.3f * u), kEdge);
        const float s = 0.42f * r;
        switch (f.bit) {
        case kTriangle:
            pt.segment(cx, cy - s, cx + s * 0.95f, cy + s * 0.65f, t, f.color);
            pt.segment(cx + s * 0.95f, cy + s * 0.65f, cx - s * 0.95f, cy + s * 0.65f, t, f.color);
            pt.segment(cx - s * 0.95f, cy + s * 0.65f, cx, cy - s, t, f.color);
            break;
        case kCircle: pt.ring(cx, cy, s, t, f.color); break;
        case kCross:
            pt.segment(cx - s, cy - s, cx + s, cy + s, t, f.color);
            pt.segment(cx + s, cy - s, cx - s, cy + s, t, f.color);
            break;
        default: {
            const float q = s * 0.85f;
            pt.segment(cx - q, cy - q, cx + q, cy - q, t, f.color);
            pt.segment(cx + q, cy - q, cx + q, cy + q, t, f.color);
            pt.segment(cx + q, cy + q, cx - q, cy + q, t, f.color);
            pt.segment(cx - q, cy + q, cx - q, cy - q, t, f.color);
        }
        }
    }

    // the pills and their names
    for (int i = 0; i < 7; ++i) {
        const Pill &p = l.pills[i];
        const bool down = p.bit ? (held & p.bit) != 0 : std::any_of(g_fingers.begin(), g_fingers.end(), [&](const auto &f) { return f.second.pill == i; });
        pt.pill(p.x, p.y, p.w, p.h, down ? kBaseHeld : kBase);
        const int tw = quickmenu::text_width(p.label, text_scale);
        quickmenu::draw_text(out, static_cast<int>(p.x + (p.w - tw) / 2), static_cast<int>(p.y + (p.h - 7 * text_scale) / 2), text_scale, p.label, kLabel);
    }
}

}  // namespace

bool visible() { return on_this_device() && !g_hidden; }

bool event(const SDL_Event &e, int width, int height) {
    if (!on_this_device()) return false;
    switch (e.type) {
    case SDL_CONTROLLERBUTTONDOWN:
        // a controller in the hands: the screen is the game's alone until it is touched again
        if (!g_hidden) {
            g_hidden = true;
            release_all();
        }
        return false;
    case SDL_FINGERDOWN: case SDL_FINGERMOTION: case SDL_FINGERUP: break;
    default: return false;
    }
    layout(width, height);
    if (g_hidden) {
        g_hidden = false;
        g_dirty = true;
    }
    const float x = e.tfinger.x * static_cast<float>(width), y = e.tfinger.y * static_cast<float>(height);
    const SDL_FingerID id = e.tfinger.fingerId;
    if (e.type == SDL_FINGERDOWN) {
        Finger f;
        touch_down(x, y, f);
        if (f.zone != Zone::none) g_fingers[id] = f;
    } else if (e.type == SDL_FINGERMOTION) {
        const auto it = g_fingers.find(id);
        if (it == g_fingers.end()) return true;
        Finger &f = it->second;
        if (f.zone == Zone::dpad) dpad_at(x, y, f);
        else if (f.zone == Zone::face) face_at(x, y, f);
    } else {
        const auto it = g_fingers.find(id);
        if (it == g_fingers.end()) return true;
        if (it->second.zone == Zone::pill && !g_layout.pills[it->second.pill].bit && pill_at(x, y) == it->second.pill) g_menu_tap = true;
        g_fingers.erase(it);
        g_dirty = true;  // a Menu press shows as held while the finger is down; its picture has no button bit to compare
    }
    return true;
}

void read(std::uint16_t &pressed, std::uint8_t &lx, std::uint8_t &ly) {
    if (!visible()) return;
    pressed |= held_bits();
    for (const auto &[id, f] : g_fingers)
        if (f.zone == Zone::dpad && (f.sx || f.sy)) {
            if (lx == 0x80) lx = static_cast<std::uint8_t>(std::clamp(128.0f + f.sx * 127.0f, 0.0f, 255.0f));
            if (ly == 0x80) ly = static_cast<std::uint8_t>(std::clamp(128.0f + f.sy * 127.0f, 0.0f, 255.0f));
        }
}

bool take_menu_tap() {
    const bool tapped = g_menu_tap;
    g_menu_tap = false;
    return tapped;
}

void release_all() {
    g_fingers.clear();
    g_dirty = true;
}

bool paint(int width, int height, quickmenu::Picture &out) {
    layout(width, height);
    const bool show = visible();
    const std::uint16_t held = held_bits();
    if (!g_dirty && show == g_painted_visible && held == g_painted_bits && out.width == width && out.height == height) return false;
    g_dirty = false;
    g_painted_visible = show;
    g_painted_bits = held;
    out.x = out.y = 0;
    out.width = width;
    out.height = height;
    out.rgba.assign(static_cast<std::size_t>(width) * height, 0);
    if (show) draw(out, held);
    return true;
}

}  // namespace touch

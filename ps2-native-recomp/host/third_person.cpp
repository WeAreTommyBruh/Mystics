#include "third_person.hpp"

#include "cheats.hpp"
#include "ps2/legaia.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace third_person {
namespace {

// The game's memory. Lengths are the game's own (a character is about 10000 high), y points down, angles turn about y.
using ps2::legaia::Address;  // by their USA addresses
constexpr Address kPlayerIndex{0x4A3D98}, kPlayerCount{0x4A3F5C}, kPlayers{0x61CEC0};  // (gp-0x14D8, gp-0x1314)
constexpr std::uint32_t kPlayerSize = 0x70;  // [entry]: unit, [unit]: actor
constexpr std::uint32_t kActorPosition = 0x20, kActorHeading = 0x44;
constexpr Address kGameView{0x41C840};               // 4 x 4 floats, row vectors: the columns are right, down and forward
constexpr std::uint32_t kOurView = 0x8000, kSwitch = 0x1001C;
constexpr Address kWorld{0x41C790};                  // -> the field's collision: [0] the area, [0xC] a list of [0x10] moving things
constexpr std::uint32_t kThingOn = 0x11C, kThingSolid = 0x11E, kThingToLocal = 0x90, kThingMesh = 0x13C;

constexpr float kPi = 3.14159265f;
constexpr float kPitchUp = -0.45f, kPitchDown = 1.0f;       // how far the view looks up and down (down is positive)
constexpr float kRadius = 1200.0f;                          // room kept between the camera and a wall
constexpr float kSmall = 14000.0f;                         // a thing no longer and no wider than this is looked past
constexpr float kNearest = 9500.0f;                         // the camera comes no closer to the shoulder than this
constexpr float kJump = 40000.0f;                           // the player moved this far in one frame: another place, no way between

struct Shape {
    float distance = 30000, height = 8500, side = 5000, pitch = 0.10f;
    float yaw = 0;  // tests: turned this far from behind the player
} g_shape;

struct Vec {
    float x = 0, y = 0, z = 0;
    Vec operator+(Vec o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec operator-(Vec o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec operator*(float f) const { return {x * f, y * f, z * f}; }
};
float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(Vec a) { return std::sqrt(dot(a, a)); }
Vec unit(Vec a) {
    const float l = length(a);
    return l > 1e-6f ? a * (1 / l) : Vec{0, 0, 1};
}
bool sane(Vec a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z) && std::fabs(a.x) < 1e8f && std::fabs(a.y) < 1e8f && std::fabs(a.z) < 1e8f; }
float turn(float a) { return std::remainder(a, 2 * kPi); }  // into -pi .. pi

template <class T> T read(std::uint32_t address) {
    T v{};
    ps2::read_ee(address, &v, sizeof v);
    return v;
}
bool pointer(std::uint32_t a) { return (a & 0x1FFFFFFFu) >= 0x100000u && (a & 0x1FFFFFFFu) < 0x2000000u - 0x200u; }

std::atomic<bool> g_enabled{false}, g_held{false}, g_active{false};
std::atomic<float> g_look_yaw{0}, g_look_pitch{0};      // turned by the player, not yet used
std::atomic<float> g_stick_turn{0};                     // our view's yaw less the game camera's: the left stick is turned by it
std::atomic<bool> g_walking{false};

// ---- walls ----------------------------------------------------------------------------------------------------------------------------------

struct Triangle {
    Vec v[3], n;
    float d;
};
std::vector<Triangle> g_walls;

// The solid triangles of one mesh that come near `from` (within `reach`), as the game's own wall test reads them (0x15C308, 0x15C830): +0x04
// corners (16 bytes each), +0x08 planes (normal, distance), +0x0C two counts (floors, walls), +0x14 / +0x18 their triangles (three corners and
// a plane, 16 bits each).
void add_mesh(std::uint32_t thing, bool moved, Vec from, float reach) {
    const std::uint32_t mesh = read<std::uint32_t>(thing + kThingMesh);
    if (!pointer(mesh)) return;
    std::uint32_t head[7];
    if (!ps2::read_ee(mesh, head, sizeof head) || !pointer(head[1]) || !pointer(head[2])) return;
    // a moved thing's corners are in its own space: +0x90 leads into it, and as it only turns and moves, its transpose leads out
    float m[16];
    if (moved && !ps2::read_ee(thing + kThingToLocal, m, sizeof m)) return;
    const auto out = [&](Vec p, bool direction) {
        if (!moved) return p;
        if (!direction) p = p - Vec{m[12], m[13], m[14]};
        return Vec{dot(p, {m[0], m[1], m[2]}), dot(p, {m[4], m[5], m[6]}), dot(p, {m[8], m[9], m[10]})};
    };
    const std::uint32_t counts[2] = {head[3] & 0xFFFFu, head[3] >> 16}, lists[2] = {head[5], head[6]};
    for (int kind = 0; kind < 2; ++kind) {
        if (!counts[kind] || !pointer(lists[kind])) continue;
        for (std::uint32_t i = 0; i < counts[kind]; ++i) {
            std::uint16_t at[4];
            if (!ps2::read_ee(lists[kind] + 8 * i, at, sizeof at)) return;
            Triangle t;
            bool near = false;
            for (int k = 0; k < 3; ++k) {
                t.v[k] = out(read<Vec>(head[1] + 16u * at[k]), false);
                if (!sane(t.v[k])) return;
            }
            const auto spans = [&](float a, float b, float c, float p) { return std::min({a, b, c}) <= p + reach && std::max({a, b, c}) >= p - reach; };
            near = spans(t.v[0].x, t.v[1].x, t.v[2].x, from.x) && spans(t.v[0].y, t.v[1].y, t.v[2].y, from.y) && spans(t.v[0].z, t.v[1].z, t.v[2].z, from.z);
            if (!near) continue;
            t.n = unit(out(read<Vec>(head[2] + 16u * at[3]), true));
            t.d = dot(t.n, t.v[0]);
            g_walls.push_back(t);
        }
    }
}

void find_walls(Vec from, float reach) {
    g_walls.clear();
    const std::uint32_t world = read<std::uint32_t>(kWorld);
    if (!pointer(world)) return;
    if (const std::uint32_t area = read<std::uint32_t>(world); pointer(area)) add_mesh(area, false, from, reach);
    const std::uint32_t list = read<std::uint32_t>(world + 0xC), count = read<std::uint32_t>(world + 0x10);
    if (!pointer(list) || count > 256) return;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t thing = read<std::uint32_t>(list + 4 * i);
        if (pointer(thing) && read<std::uint16_t>(thing + kThingOn) && read<std::uint16_t>(thing + kThingSolid)) add_mesh(thing, true, from, reach);
    }
}

// Every wall from -> to crosses, nearest first: how far along (0 to 1), and whether it leads out of something solid (the walls' normals point to
// where one may walk).
struct Crossing {
    float at;
    bool out;
};
void crossings(Vec from, Vec to, std::vector<Crossing> &found) {
    found.clear();
    const Vec way = to - from;
    for (const Triangle &t : g_walls) {
        const float along = dot(t.n, way);
        if (std::fabs(along) < 1e-3f) continue;
        const float at = (t.d - dot(t.n, from)) / along;
        if (!(at >= 0 && at <= 1)) continue;
        const Vec p = from + way * at;
        int left = 0, right = 0;
        for (int k = 0; k < 3; ++k) (dot(cross(t.v[(k + 1) % 3] - t.v[k], p - t.v[k]), t.n) < 0 ? left : right)++;
        if (!left || !right) found.push_back({at, along > 0});
    }
    std::sort(found.begin(), found.end(), [](const Crossing &a, const Crossing &b) { return a.at < b.at; });
}

// How far along from -> to (0 to 1) the view may go. Something small on the way (a campfire, a post) does not count: it is passed over when the
// ray comes out of it again soon and it is no wider than that either, so the view does not jump in and out as the player walks by.
float first_wall(Vec from, Vec to, bool may_end_inside = false) {
    static std::vector<Crossing> found, sides;  // (the game's thread only)
    crossings(from, to, found);
    const Vec way = to - from, across = unit(cross({0, 1, 0}, way)) * kSmall;
    const float whole = length(way);
    for (std::size_t i = 0; i < found.size(); ++i) {
        if (found[i].out) continue;  // out of something the ray began in
        std::size_t end = i + 1;
        while (end < found.size() && !found[end].out) ++end;
        const bool inside = end == found.size();
        const float leaves = inside ? 1.0f : found[end].at;
        if ((inside && !may_end_inside) || (leaves - found[i].at) * whole > kSmall) return found[i].at;
        const Vec middle = from + way * ((found[i].at + leaves) * 0.5f);
        float width = 0;
        for (const float side : {-1.0f, 1.0f}) {
            crossings(middle, middle + across * side, sides);
            const auto edge = std::find_if(sides.begin(), sides.end(), [](const Crossing &c) { return c.out; });
            width += edge == sides.end() ? 1.0f : edge->at;
        }
        if (width > 1.0f) return found[i].at;
        i = end;
    }
    return 1;
}

// How far a small ball goes from -> to before it meets a wall: the middle and four points around it
float room(Vec from, Vec to) {
    const Vec way = to - from;
    const float whole = length(way);
    if (whole < 1) return 0;
    const Vec forward = way * (1 / whole), side = unit(cross({0, 1, 0}, forward)), up = cross(forward, side);
    const Vec past = forward * kRadius;
    float best = whole;
    for (const Vec o : {Vec{}, side * kRadius, side * -kRadius, up * kRadius, up * -kRadius}) {
        if ((o.x || o.y || o.z) && first_wall(from, from + o, true) < 1) continue;  // in the wall next to the player already: the others tell
        best = std::min(best, first_wall(from + o, to + o + past) * (whole + kRadius) - kRadius);
    }
    return std::max(0.0f, best);
}

// ---- the camera -----------------------------------------------------------------------------------------------------------------------------

struct Camera {
    bool on = false;         // the view is ours this frame
    bool placed = false;     // yaw and pitch are from a walk before (a talk or a menu between keeps them)
    float yaw = 0, pitch = 0;            // where the player wants to look
    float shown_yaw = 0, shown_pitch = 0;  // where the view is (follows quickly)
    float back = 0, side = 0;            // the room the view has now
    float blend = 1;                     // 0 the game's camera, 1 ours
    int still = 0;                       // frames since the player last turned the view
    Vec player, pivot;
} g_camera;

void leave() {
    // (a state saved with this camera on comes back with the switch set)
    if (!g_camera.on && (g_held.load(std::memory_order_relaxed) || !read<std::uint16_t>(kSwitch))) return;
    const std::uint8_t off[2] = {};
    ps2::write_ee_now(kSwitch, off, sizeof off);
    g_camera.on = false;
    g_active.store(false, std::memory_order_relaxed);
}

std::uint32_t player_actor() {
    std::uint32_t index = read<std::uint32_t>(kPlayerIndex);
    if (index >= read<std::uint32_t>(kPlayerCount)) index = 0;
    if (index > 16) return 0;
    const std::uint32_t entry = read<std::uint32_t>(kPlayers + index * kPlayerSize);
    if (!pointer(entry)) return 0;
    const std::uint32_t actor = read<std::uint32_t>(entry);
    return pointer(actor) ? actor : 0;
}

// Once per frame on the game's thread, at the vertical blank: what is read here is one moment of the game, and the view written is whole.
void frame() {
    const float turn_yaw = g_look_yaw.exchange(0, std::memory_order_relaxed), turn_pitch = g_look_pitch.exchange(0, std::memory_order_relaxed);
    if (!g_enabled.load(std::memory_order_relaxed) || g_held.load(std::memory_order_relaxed)) {
        if (g_camera.on && g_held.load(std::memory_order_relaxed)) g_camera.on = false, g_active.store(false, std::memory_order_relaxed);  // the switch is the free camera's now
        leave();
        g_camera.placed = g_camera.placed && g_held.load(std::memory_order_relaxed);
        return;
    }
    const std::uint32_t actor = cheats::on_field() ? player_actor() : 0;
    if (!actor) return leave();
    const Vec player = read<Vec>(actor + kActorPosition);
    const float heading = read<float>(actor + kActorHeading);
    float view[16];
    if (!sane(player) || !std::isfinite(heading) || !ps2::read_ee(kGameView, view, sizeof view)) return leave();
    const Vec game_forward{view[2], view[6], view[10]};
    if (std::fabs(length(game_forward) - 1) > 0.01f) return leave();  // the game has no camera yet (an area is being set up)

    Camera &c = g_camera;
    const bool jumped = length(player - c.player) > kJump;
    const float behind = turn(heading + kPi);  // heading 0 looks towards -z
    if (!c.placed || jumped) {
        c.yaw = c.shown_yaw = turn(behind + g_shape.yaw);
        c.pitch = c.shown_pitch = g_shape.pitch;
        c.placed = true;
        c.still = 0;
    }
    if (!c.on || jumped) {
        c.blend = jumped ? 1.0f : 0.0f;  // over from the game's camera in a third of a second; at once in a new place
        c.back = g_shape.distance;
        c.side = g_shape.side;
        c.pivot = player - Vec{0, g_shape.height, 0};
    }
    const bool walking = length(player - c.player) > 20 && !jumped;
    c.player = player;

    // the player's turns; walking without touching the view for a second lets it swing gently behind the player
    if (turn_yaw || turn_pitch) c.still = 0;
    else ++c.still;
    c.yaw = turn(c.yaw + turn_yaw);
    c.pitch = std::clamp(c.pitch - turn_pitch, kPitchUp, kPitchDown);
    if (walking && c.still > 60) {
        const float off = turn(behind - c.yaw), ease = std::min(1.0f, (c.still - 60) / 60.0f);
        c.yaw = turn(c.yaw + std::sin(off) * 0.012f * ease);  // none when coming straight at the camera, so walking back never spins it
    }
    c.shown_yaw = turn(c.shown_yaw + turn(c.yaw - c.shown_yaw) * 0.45f);
    c.shown_pitch += (c.pitch - c.shown_pitch) * 0.45f;

    const float cy = std::cos(c.shown_yaw), sy = std::sin(c.shown_yaw), cp = std::cos(c.shown_pitch), sp = std::sin(c.shown_pitch);
    const Vec forward{sy * cp, sp, cy * cp}, right{cy, 0, -sy};

    // the point the view turns about: over the player, steps and slopes eased
    const Vec over = player - Vec{0, g_shape.height, 0};
    c.pivot = {over.x, c.pivot.y + (over.y - c.pivot.y) * 0.25f, over.z};
    find_walls(c.pivot, g_shape.distance + g_shape.side + 2 * kRadius);
    const float side_room = std::max(0.0f, first_wall(c.pivot, c.pivot + right * (g_shape.side + kRadius), true) * (g_shape.side + kRadius) - kRadius);
    c.side = side_room < c.side ? c.side + (side_room - c.side) * 0.5f : c.side + (side_room - c.side) * 0.08f;
    const Vec shoulder = c.pivot + right * c.side;
    // towards a wall within two or three frames, away from it slowly
    const Vec far = shoulder - forward * g_shape.distance;
    const float back_room = std::max(kNearest, room(shoulder, far));
    c.back = back_room < c.back ? c.back + (back_room - c.back) * 0.6f : c.back + (back_room - c.back) * 0.06f;
    static const bool log = std::getenv("PS2_THIRD_PERSON_LOG") != nullptr;
    if (log && ps2::frame_count() % 10 == 0)
        std::fprintf(stderr, "[camera] frame %llu yaw %.2f side %.0f back %.0f (room %.0f) walls near %zu, first %.0f\n", static_cast<unsigned long long>(ps2::frame_count()), c.shown_yaw,
                     c.side, c.back, room(shoulder, far), g_walls.size(), first_wall(shoulder, far) * g_shape.distance);
    // with a wall close behind the view rises and looks down over the player, who would else fill it or be behind it
    const float squeeze = 1 - std::clamp((c.back - kNearest) / (18000.0f - kNearest), 0.0f, 1.0f), close = squeeze * squeeze * (3 - 2 * squeeze);
    Vec eye = c.pivot + right * (c.side * (1 - 0.6f * close)) - forward * c.back - Vec{0, 6000.0f * close, 0};
    Vec aim = unit(forward * (1 - close) + unit(player + forward * 6000.0f - Vec{0, 6500, 0} - eye) * close);

    if (c.blend < 1) {
        c.blend = std::min(1.0f, c.blend + 1.0f / 20);
        const float s = c.blend * c.blend * (3 - 2 * c.blend);
        const Vec game_eye{-(view[12] * view[0] + view[13] * view[1] + view[14] * view[2]), -(view[12] * view[4] + view[13] * view[5] + view[14] * view[6]),
                           -(view[12] * view[8] + view[13] * view[9] + view[14] * view[10])};
        eye = game_eye + (eye - game_eye) * s;
        aim = unit(game_forward + (aim - game_forward) * s);
    }
    const Vec r = unit(cross({0, 1, 0}, aim)), down = cross(aim, r);
    const float ours[16] = {r.x, down.x, aim.x, 0, r.y, down.y, aim.y, 0, r.z, down.z, aim.z, 0, -dot(eye, r), -dot(eye, down), -dot(eye, aim), 1};
    ps2::write_ee_now(kOurView, ours, sizeof ours);
    const std::uint8_t on[2] = {1, 0};
    ps2::write_ee_now(kSwitch, on, sizeof on);
    c.on = true;
    g_stick_turn.store(turn(c.shown_yaw - std::atan2(game_forward.x, game_forward.z)), std::memory_order_relaxed);
    g_active.store(true, std::memory_order_relaxed);
}

// The game turns the left stick by its own camera: turned by the difference first, up is where our view looks. The d-pad walks as the stick does.
bool stick(std::uint16_t &buttons, std::uint8_t *axes) {
    if (!g_active.load(std::memory_order_relaxed)) return false;
    float x = (axes[2] - 128) / 127.0f, y = (axes[3] - 128) / 127.0f;
    constexpr std::uint16_t kUp = 0x10, kRight = 0x20, kDown = 0x40, kLeft = 0x80;
    if (buttons & (kUp | kRight | kDown | kLeft)) {
        x = (buttons & kRight ? 1.0f : 0.0f) - (buttons & kLeft ? 1.0f : 0.0f);
        y = (buttons & kDown ? 1.0f : 0.0f) - (buttons & kUp ? 1.0f : 0.0f);
        buttons = static_cast<std::uint16_t>(buttons & ~(kUp | kRight | kDown | kLeft));
    }
    const float push = std::min(1.0f, std::hypot(x, y));
    if (push < 0.05f) axes[2] = axes[3] = 0x80;
    else {
        const float angle = std::atan2(x, -y) + g_stick_turn.load(std::memory_order_relaxed);
        axes[2] = static_cast<std::uint8_t>(std::clamp(128.0f + 127.0f * push * std::sin(angle), 0.0f, 255.0f));
        axes[3] = static_cast<std::uint8_t>(std::clamp(128.0f - 127.0f * push * std::cos(angle), 0.0f, 255.0f));
    }
    axes[0] = axes[1] = 0x80;  // the right stick turns our view
    return true;
}

}

void start() {
    // PS2_THIRD_PERSON=1, or distance,height,side,pitch,yaw to try other places
    if (const char *spec = std::getenv("PS2_THIRD_PERSON"); spec && *spec && std::strcmp(spec, "0") != 0) {
        Shape s;
        if (std::sscanf(spec, "%f,%f,%f,%f,%f", &s.distance, &s.height, &s.side, &s.pitch, &s.yaw) >= 3) g_shape = s;
        g_enabled.store(true, std::memory_order_relaxed);
    }
    ps2::set_frame_hook(&frame);
    ps2::set_stick_hook(&stick);
}

void set_enabled(bool on) { g_enabled.store(on, std::memory_order_relaxed); }
void hold(bool on) { g_held.store(on, std::memory_order_relaxed); }
bool active() { return g_active.load(std::memory_order_relaxed); }

void look(float yaw, float pitch) {
    g_look_yaw.fetch_add(yaw, std::memory_order_relaxed);
    g_look_pitch.fetch_add(pitch, std::memory_order_relaxed);
}

}

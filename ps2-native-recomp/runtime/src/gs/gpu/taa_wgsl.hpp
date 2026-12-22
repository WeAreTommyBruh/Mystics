#pragma once

// The shaders of the temporal anti-aliasing (taa.inc): the motion found at 1/4 size made exact on the full picture (compute), and the picture
// blended with the ones before it (render).
namespace taa_wgsl {

constexpr const char *kRefineShader = R"(
struct P { w: u32, h: u32, w1: u32, h1: u32, w2: u32, h2: u32, t: f32, pad: u32, off: vec2<f32>, pad2: vec2<f32> };

@group(0) @binding(0) var now: texture_2d<f32>;
@group(0) @binding(1) var last: texture_2d<f32>;
@group(0) @binding(2) var smp: sampler;
@group(0) @binding(3) var<storage, read> motion: array<vec4<f32>>;
@group(0) @binding(4) var<storage, read_write> exact: array<vec4<f32>>;
@group(0) @binding(5) var<uniform> p: P;

fn luma(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.299, 0.587, 0.114)); }

// The search's shifts belong to the places half way between the two pictures: from a place of this one, half a shift further on
fn motion_near(q: vec2<f32>) -> vec2<f32> {
    let c = vec2<u32>(clamp(round(q), vec2<f32>(0.0), vec2<f32>(f32(p.w1 - 1u), f32(p.h1 - 1u))));
    return motion[c.y * p.w1 + c.x].xy;
}

var<private> patch_now: array<f32, 16>;
var<private> centre: vec2<f32>;

// how badly the last picture, d pixels away, matches this one over the 8 x 8 pixels around the cell. The two were drawn a part of a pixel off
// their places on purpose (p.off: the last one's shift less this one's); d is the movement without it.
fn cost(d: vec2<f32>) -> f32 {
    let size = vec2<f32>(f32(p.w), f32(p.h));
    var s = 0.0;
    for (var i = 0u; i < 16u; i++) {
        let o = vec2<f32>(f32(i & 3u), f32(i >> 2u)) * 2.0 - 3.0;
        s += abs(luma(textureSampleLevel(last, smp, (centre + o + d + p.off) / size, 0.0).rgb) - patch_now[i]);
    }
    return s / 16.0;
}

@compute @workgroup_size(8, 8)
fn refine(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= p.w1 || id.y >= p.h1) { return; }
    centre = vec2<f32>(id.xy * 4u) + 2.5;
    for (var i = 0u; i < 16u; i++) {
        let q = vec2<i32>(centre + vec2<f32>(f32(i & 3u), f32(i >> 2u)) * 2.0 - 3.0);
        patch_now[i] = luma(textureLoad(now, clamp(q, vec2<i32>(0), vec2<i32>(i32(p.w) - 1, i32(p.h) - 1)), 0).rgb);
    }
    let q = vec2<f32>(id.xy);
    let still = cost(vec2<f32>(0.0));
    var best = vec3<f32>(0.0, 0.0, still);
    let own = motion_near(q);
    var tries = array<vec2<f32>, 6>(own, motion_near(q + own * 0.5), motion_near(q + vec2<f32>(2.0, 0.0)), motion_near(q - vec2<f32>(2.0, 0.0)),
                                    motion_near(q + vec2<f32>(0.0, 2.0)), motion_near(q - vec2<f32>(0.0, 2.0)));
    for (var i = 0u; i < 6u; i++) {
        let d = tries[i] * 4.0 - p.off;
        let k = cost(d);
        if (k < best.z) { best = vec3<f32>(d, k); }
    }
    // what stands still stays exactly still: noise and shimmer must not make it creep
    if (still > best.z * 1.15 + 0.002 || still > 0.012) {
        for (var s = 1.0; s > 0.2; s *= 0.5) {
            let source = best.xy;
            for (var y = -1; y <= 1; y++) {
                for (var x = -1; x <= 1; x++) {
                    if (x == 0 && y == 0) { continue; }
                    let d = source + vec2<f32>(f32(x), f32(y)) * s;
                    let k = cost(d);
                    if (k < best.z) { best = vec3<f32>(d, k); }
                }
            }
        }
    } else {
        best = vec3<f32>(0.0, 0.0, still);
    }
    exact[id.y * p.w1 + id.x] = vec4<f32>(best, 0.0);
}
)";

constexpr const char *kResolveShader = R"(
struct P { w: u32, h: u32, w1: u32, h1: u32, w2: u32, h2: u32, t: f32, pad: u32, off: vec2<f32>, pad2: vec2<f32> };

@group(0) @binding(0) var now: texture_2d<f32>;      // this picture; alpha 0 where the game's 2D (text, menus) lies over it
@group(0) @binding(1) var history: texture_2d<f32>;  // what this pass made of the last one
@group(0) @binding(2) var smp: sampler;
@group(0) @binding(3) var<storage, read> exact: array<vec4<f32>>;
@group(0) @binding(4) var<uniform> p: P;

@vertex
fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    let v = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    return vec4<f32>(v * 2.0 - 1.0, 0.0, 1.0);
}

// brightness and two colour differences: a range of colours is a tight box in it
fn to_ycocg(c: vec3<f32>) -> vec3<f32> { return vec3<f32>(dot(c, vec3<f32>(0.25, 0.5, 0.25)), 0.5 * (c.r - c.b), dot(c, vec3<f32>(-0.25, 0.5, -0.25))); }
fn from_ycocg(c: vec3<f32>) -> vec3<f32> { return vec3<f32>(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// Catmull-Rom from five blended reads: a plain blend would soften the history a little more every frame
fn history_at(pos: vec2<f32>) -> vec4<f32> {
    let size = vec2<f32>(f32(p.w), f32(p.h));
    let c = floor(pos - 0.5) + 0.5;
    let f = pos - c;
    let w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    let w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    let w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    let w3 = f * f * (-0.5 + 0.5 * f);
    let w12 = w1 + w2;
    let t0 = (c - 1.0) / size;
    let t3 = (c + 2.0) / size;
    let t12 = (c + w2 / w12) / size;
    let a = w12.x * w0.y;
    let b = w0.x * w12.y;
    let m = w12.x * w12.y;
    let d = w3.x * w12.y;
    let e = w12.x * w3.y;
    var s = textureSampleLevel(history, smp, vec2<f32>(t12.x, t0.y), 0.0) * a;
    s += textureSampleLevel(history, smp, vec2<f32>(t0.x, t12.y), 0.0) * b;
    s += textureSampleLevel(history, smp, t12, 0.0) * m;
    s += textureSampleLevel(history, smp, vec2<f32>(t3.x, t12.y), 0.0) * d;
    s += textureSampleLevel(history, smp, vec2<f32>(t12.x, t3.y), 0.0) * e;
    return s / (a + b + m + d + e);
}

@fragment
fn fs(@builtin(position) at: vec4<f32>) -> @location(0) vec4<f32> {
    let size = vec2<f32>(f32(p.w), f32(p.h));
    let q = vec2<i32>(at.xy);
    let c = textureLoad(now, q, 0);
    if (p.t < 0.5 || c.a < 0.5) { return c; }  // no history yet, or 2D: as it is

    // the shift of the neighbouring cell that fits best: a moving thing's edge moves with it, not with the background
    let cell = at.xy / 4.0 - 0.5;
    var m = vec4<f32>(0.0, 0.0, 1.0e9, 0.0);
    for (var i = 0u; i < 4u; i++) {
        let k = vec2<u32>(clamp(floor(cell) + vec2<f32>(f32(i & 1u), f32(i >> 1u)), vec2<f32>(0.0), vec2<f32>(f32(p.w1 - 1u), f32(p.h1 - 1u))));
        let e = exact[k.y * p.w1 + k.x];
        if (e.z < m.z) { m = e; }
    }
    let source = at.xy + m.xy;
    if (any(source < vec2<f32>(0.0)) || any(source > size)) { return c; }  // it was outside the picture

    // the colours around this place now: history outside them is of something no longer there
    let here = to_ycocg(c.rgb);
    var sum = here;
    var squares = here * here;
    var low = here;
    var high = here;
    var n = 1.0;
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            if (x == 0 && y == 0) { continue; }
            let t = textureLoad(now, clamp(q + vec2<i32>(x, y), vec2<i32>(0), vec2<i32>(i32(p.w) - 1, i32(p.h) - 1)), 0);
            if (t.a < 0.5) { continue; }
            let k = to_ycocg(t.rgb);
            sum += k;
            squares += k * k;
            low = min(low, k);
            high = max(high, k);
            n += 1.0;
        }
    }
    let mean = sum / n;
    let spread = sqrt(max(squares / n - mean * mean, vec3<f32>(0.0))) * 1.25;
    let box_low = max(low, mean - spread);
    let box_high = min(high, mean + spread);
    let h = history_at(source);
    if (h.a < 0.6) { return c; }  // 2D was here in the last picture
    let old = to_ycocg(h.rgb);
    // towards the middle of the colours until it is among them
    let middle = 0.5 * (box_low + box_high);
    let reach = 0.5 * (box_high - box_low) + 0.0015;
    let off = old - middle;
    let over = max(max(abs(off.x) / reach.x, abs(off.y) / reach.y), abs(off.z) / reach.z);
    let kept = middle + off / max(over, 1.0);

    // how much of the past stays: most while it fits, less with fast movement (the match is less sure), none after a cut
    var stay = mix(0.9, 0.78, clamp(length(m.xy) / 24.0, 0.0, 1.0));
    stay *= 1.0 - 0.5 * smoothstep(1.0, 4.0, over);
    stay *= 1.0 - smoothstep(0.03, 0.09, m.z);
    return vec4<f32>(clamp(from_ycocg(mix(here, kept, stay)), vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}
)";

constexpr const char *kCopyShader = R"(
@group(0) @binding(0) var picture: texture_2d<f32>;
@group(0) @binding(1) var smp: sampler;
struct Out { @builtin(position) position: vec4<f32>, @location(0) uv: vec2<f32> };
@vertex
fn vs(@builtin(vertex_index) i: u32) -> Out {
    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    var o: Out;
    o.position = vec4<f32>(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2<f32>(p.x, 1.0 - p.y);
    return o;
}
@fragment
fn fs(in: Out) -> @location(0) vec4<f32> { return vec4<f32>(textureSampleLevel(picture, smp, in.uv, 0.0).rgb, 1.0); }
)";

}  // namespace taa_wgsl

#pragma once

// The shaders of the frame interpolation (frame_interp.inc): the motion search (compute) and the in-between picture (render).
namespace frame_interp_wgsl {

constexpr const char *kShader = R"(
struct P { w: u32, h: u32, w1: u32, h1: u32, w2: u32, h2: u32, t: f32, pad: u32 };

@group(0) @binding(0) var frame: texture_2d<f32>;
@group(0) @binding(1) var<storage, read> prev1: array<f32>;
@group(0) @binding(2) var<storage, read_write> cur1: array<f32>;
@group(0) @binding(3) var<storage, read> prev2: array<f32>;
@group(0) @binding(4) var<storage, read_write> cur2: array<f32>;
@group(0) @binding(5) var<storage, read_write> motion2: array<vec4<f32>>;
@group(0) @binding(6) var<storage, read_write> motion1: array<vec4<f32>>;
@group(0) @binding(7) var<storage, read_write> motion: array<vec4<f32>>;
@group(0) @binding(8) var<uniform> p: P;

fn luma(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.299, 0.587, 0.114)); }

@compute @workgroup_size(8, 8)
fn reduce1(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= p.w1 || id.y >= p.h1) { return; }
    var s = 0.0;
    for (var y = 0u; y < 4u; y++) {
        for (var x = 0u; x < 4u; x++) {
            let q = min(id.xy * 4u + vec2<u32>(x, y), vec2<u32>(p.w - 1u, p.h - 1u));
            s += luma(textureLoad(frame, vec2<i32>(q), 0).rgb);
        }
    }
    cur1[id.y * p.w1 + id.x] = s / 16.0;
}

@compute @workgroup_size(8, 8)
fn reduce2(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= p.w2 || id.y >= p.h2) { return; }
    var s = 0.0;
    for (var y = 0u; y < 2u; y++) {
        for (var x = 0u; x < 2u; x++) {
            let q = min(id.xy * 2u + vec2<u32>(x, y), vec2<u32>(p.w1 - 1u, p.h1 - 1u));
            s += cur1[q.y * p.w1 + q.x];
        }
    }
    cur2[id.y * p.w2 + id.x] = s / 4.0;
}

fn prev2_at(q: vec2<i32>) -> f32 {
    let c = clamp(q, vec2<i32>(0), vec2<i32>(i32(p.w2) - 1, i32(p.h2) - 1));
    return prev2[u32(c.y) * p.w2 + u32(c.x)];
}
fn cur2_at(q: vec2<i32>) -> f32 {
    let c = clamp(q, vec2<i32>(0), vec2<i32>(i32(p.w2) - 1, i32(p.h2) - 1));
    return cur2[u32(c.y) * p.w2 + u32(c.x)];
}
// bilinear, at 1/4 size
fn prev1_at(q: vec2<f32>) -> f32 {
    let c = clamp(q, vec2<f32>(0.0), vec2<f32>(f32(p.w1 - 1u), f32(p.h1 - 1u)));
    let i = vec2<u32>(c);
    let f = c - floor(c);
    let j = min(i + 1u, vec2<u32>(p.w1 - 1u, p.h1 - 1u));
    return mix(mix(prev1[i.y * p.w1 + i.x], prev1[i.y * p.w1 + j.x], f.x), mix(prev1[j.y * p.w1 + i.x], prev1[j.y * p.w1 + j.x], f.x), f.y);
}
fn cur1_at(q: vec2<f32>) -> f32 {
    let c = clamp(q, vec2<f32>(0.0), vec2<f32>(f32(p.w1 - 1u), f32(p.h1 - 1u)));
    let i = vec2<u32>(c);
    let f = c - floor(c);
    let j = min(i + 1u, vec2<u32>(p.w1 - 1u, p.h1 - 1u));
    return mix(mix(cur1[i.y * p.w1 + i.x], cur1[i.y * p.w1 + j.x], f.x), mix(cur1[j.y * p.w1 + i.x], cur1[j.y * p.w1 + j.x], f.x), f.y);
}

// the match of this picture at q with the last one shifted by d (1/8 size, whole places)
fn cost2(q: vec2<i32>, d: vec2<i32>) -> f32 {
    var s = 0.0;
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            let o = q + vec2<i32>(x, y);
            s += abs(prev2_at(o + d) - cur2_at(o));
        }
    }
    return s / 9.0;
}
// the symmetric match at 1/4 size: the last picture at q + d/2, this one at q - d/2
fn cost1(q: vec2<f32>, d: vec2<f32>) -> f32 {
    var s = 0.0;
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            let o = q + vec2<f32>(f32(x), f32(y));
            s += abs(prev1_at(o + d * 0.5) - cur1_at(o - d * 0.5));
        }
    }
    return s / 9.0 + 0.0015 * length(d);  // a little in favour of less movement (flat areas match anything)
}

@compute @workgroup_size(8, 8)
fn search2(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= p.w2 || id.y >= p.h2) { return; }
    let q = vec2<i32>(id.xy);
    var best = vec3<f32>(0.0, 0.0, cost2(q, vec2<i32>(0)));
    for (var y = -6; y <= 6; y++) {
        for (var x = -6; x <= 6; x++) {
            let d = vec2<i32>(x, y);
            let c = cost2(q, d) + 0.002 * length(vec2<f32>(d));
            if (c < best.z) { best = vec3<f32>(vec2<f32>(d), c); }
        }
    }
    motion2[id.y * p.w2 + id.x] = vec4<f32>(best.xy, best.z, 0.0);
}

@compute @workgroup_size(8, 8)
fn refine1(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= p.w1 || id.y >= p.h1) { return; }
    let q = vec2<f32>(id.xy);
    let cell = vec2<i32>(id.xy / 2u);
    var best = vec3<f32>(0.0, 0.0, cost1(q, vec2<f32>(0.0)));
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            let c = clamp(cell + vec2<i32>(x, y), vec2<i32>(0), vec2<i32>(i32(p.w2) - 1, i32(p.h2) - 1));
            let d = motion2[u32(c.y) * p.w2 + u32(c.x)].xy * 2.0;
            let k = cost1(q, d);
            if (k < best.z) { best = vec3<f32>(d, k); }
        }
    }
    for (var step = 0; step < 2; step++) {
        let s = select(0.5, 1.0, step == 0);
        let centre = best.xy;
        for (var y = -1; y <= 1; y++) {
            for (var x = -1; x <= 1; x++) {
                if (x == 0 && y == 0) { continue; }
                let d = centre + vec2<f32>(f32(x), f32(y)) * s;
                let k = cost1(q, d);
                if (k < best.z) { best = vec3<f32>(d, k); }
            }
        }
    }
    motion1[id.y * p.w1 + id.x] = vec4<f32>(best.xy, best.z, 0.0);
}

@compute @workgroup_size(8, 8)
fn smooth1(@builtin(global_invocation_id) id: vec3<u32>) {
    if (id.x >= p.w1 || id.y >= p.h1) { return; }
    let q = vec2<f32>(id.xy);
    let own = motion1[id.y * p.w1 + id.x];
    var best = vec3<f32>(own.xy, own.z * 0.97);
    for (var y = -1; y <= 1; y++) {
        for (var x = -1; x <= 1; x++) {
            if (x == 0 && y == 0) { continue; }
            let c = clamp(vec2<i32>(id.xy) + vec2<i32>(x, y), vec2<i32>(0), vec2<i32>(i32(p.w1) - 1, i32(p.h1) - 1));
            let d = motion1[u32(c.y) * p.w1 + u32(c.x)].xy;
            let k = cost1(q, d);
            if (k < best.z) { best = vec3<f32>(d, k); }
        }
    }
    motion[id.y * p.w1 + id.x] = vec4<f32>(best.xy, best.z, 0.0);
}
)";

constexpr const char *kShowShader = R"(
struct P { w: u32, h: u32, w1: u32, h1: u32, w2: u32, h2: u32, t: f32, pad: u32 };

@group(0) @binding(0) var last: texture_2d<f32>;
@group(0) @binding(1) var now: texture_2d<f32>;
@group(0) @binding(2) var smp: sampler;
@group(0) @binding(3) var<storage, read> motion: array<vec4<f32>>;
@group(0) @binding(4) var<uniform> p: P;

@vertex
fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {
    let v = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    return vec4<f32>(v * 2.0 - 1.0, 0.0, 1.0);
}

fn motion_at(q: vec2<f32>) -> vec4<f32> {
    let c = clamp(q, vec2<f32>(0.0), vec2<f32>(f32(p.w1 - 1u), f32(p.h1 - 1u)));
    let i = vec2<u32>(c);
    let f = c - floor(c);
    let j = min(i + 1u, vec2<u32>(p.w1 - 1u, p.h1 - 1u));
    return mix(mix(motion[i.y * p.w1 + i.x], motion[i.y * p.w1 + j.x], f.x), mix(motion[j.y * p.w1 + i.x], motion[j.y * p.w1 + j.x], f.x), f.y);
}

@fragment
fn fs(@builtin(position) pos: vec4<f32>) -> @location(0) vec4<f32> {
    let size = vec2<f32>(f32(p.w), f32(p.h));
    let x = pos.xy;
    if (p.t >= 0.999) { return vec4<f32>(textureSampleLevel(now, smp, x / size, 0.0).rgb, 1.0); }
    let m = motion_at(x / 4.0 - 0.5);
    let d = m.xy * 4.0;  // window pixels
    let a = textureSampleLevel(last, smp, (x + p.t * d) / size, 0.0).rgb;
    let b = textureSampleLevel(now, smp, (x - (1.0 - p.t) * d) / size, 0.0).rgb;
    let blended = mix(a, b, p.t);
    let near = select(textureSampleLevel(last, smp, x / size, 0.0).rgb, textureSampleLevel(now, smp, x / size, 0.0).rgb, p.t >= 0.5);
    let poor = max(smoothstep(0.035, 0.1, m.z), smoothstep(0.12, 0.35, length(a - b)));
    return vec4<f32>(mix(blended, near, poor), 1.0);
}
)";

}  // namespace frame_interp_wgsl

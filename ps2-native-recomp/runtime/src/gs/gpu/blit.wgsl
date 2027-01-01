const SHARPNESS: f32 = 0.14;
// Smooth edges: how slanted an edge must be (smaller direction part / larger one) and how far along it the blend may reach.
const EDGE_SLANT: f32 = 0.04;
const EDGE_REACH: f32 = 6.0;

struct Blit {
    width: u32,
    height: u32,
    current: u32,
    previous: u32,
    blend: u32,
    out_width: u32,
    out_height: u32,
    options: u32,
    depth: u32,    // where the game's depth buffer under this picture is in `pixels` (0xFFFFFFFF: none)
    effects: u32,  // ps2::video_effects: bit 0 ambient occlusion, bit 1 depth of field, bit 2 real-time lighting, bit 3 temporal AA, bit 4 the small depth
    zpsm: u32,     // the depth buffer's format (0x30 32-bit, 0x31 24-bit, 0x32 and 0x3A 16-bit)
    halved: u32,   // 1: the game drew half the lines and the picture holds each one twice (rows 2n and 2n + 1)
}

@group(0) @binding(0) var<storage, read> pixels: array<u32>;
@group(0) @binding(1) var<uniform> blit: Blit;

struct VertexOut {
    @builtin(position) position: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn vs(@builtin(vertex_index) i: u32) -> VertexOut {
    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    var o: VertexOut;
    o.position = vec4<f32>(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2<f32>(p.x, 1.0 - p.y);
    return o;
}

// Three ways to enlarge the picture to the window (bit 2 below). Sharp (the default of bit 1 = 0): every PS2 pixel stays a hard square and only
// its border blends, the way an emulator shows it. Soft (bit 1): a plain smooth blend between neighbouring pixels everywhere,
// which is closest to what a TV did to the picture. Sharp (bit 2): see sharp_scene.
fn sample(base: u32, uv: vec2<f32>) -> vec4<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let t = uv * size;
    var p: vec2<f32>;
    if ((blit.options & 6u) != 0u) {
        p = t - 0.5;
    } else {
        let scale = max(floor(vec2<f32>(f32(blit.out_width), f32(blit.out_height)) / size), vec2<f32>(1.0));
        let d = fract(t) - 0.5;
        let region = 0.5 - 0.5 / scale;
        p = floor(t) + (d - clamp(d, -region, region)) * scale;
    }
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    // Precompute the two clamped columns and two clamped row bases once instead of repeating them per tap.
    let max_x = i32(blit.width) - 1;
    let max_y = i32(blit.height) - 1;
    let x0 = u32(clamp(x, 0, max_x));
    let x1 = u32(clamp(x + 1, 0, max_x));
    let r0 = base + u32(clamp(y, 0, max_y)) * blit.width;
    let r1 = base + u32(clamp(y + 1, 0, max_y)) * blit.width;
    let top = mix(unpack4x8unorm(pixels[r0 + x0]), unpack4x8unorm(pixels[r0 + x1]), f.x);
    let bottom = mix(unpack4x8unorm(pixels[r1 + x0]), unpack4x8unorm(pixels[r1 + x1]), f.x);
    return mix(top, bottom, f.y);
}

// one source pixel, its position clamped to the picture (the FSR pass reads them one by one)
fn texel(base: u32, x: i32, y: i32) -> vec4<f32> {
    let cx = u32(clamp(x, 0, i32(blit.width) - 1));
    let cy = u32(clamp(y, 0, i32(blit.height) - 1));
    return unpack4x8unorm(pixels[base + cy * blit.width + cx]);
}

// How many rows of the picture hold one line the game drew, for the FSR pass. The display step copies line n to rows 2n and 2n + 1 from
// the picture's first row on, whichever line of memory it starts at, so the pairs always begin at row 0. Two fields blended have more
// lines than one of them: those are read row by row.
fn line_rows() -> i32 {
    return select(1, 2, blit.halved != 0u && blit.blend == 0u);
}

// one pixel of the picture, y in the game's own lines (rows: line_rows()), its position clamped to the picture
fn scene_texel(x: i32, line: i32, rows: i32) -> vec3<f32> {
    let y = clamp(line, 0, (i32(blit.height) - 1) / rows) * rows;
    var c = texel(blit.current, x, y).rgb;
    if (blit.blend != 0u) { c = (c + texel(blit.previous, x, y).rgb) * 0.5; }
    return c;
}

fn scene(uv: vec2<f32>) -> vec3<f32> {
    var c = sample(blit.current, uv).rgb;
    if (blit.blend != 0u) { c = (c + sample(blit.previous, uv).rgb) * 0.5; }
    return c;
}

// Catmull-Rom weights (the cubic that passes through every source pixel and has a little overshoot at edges) for the four source
// pixels at offsets -1, 0, 1, 2 around a position with fraction f. Published in 1974; this is the textbook polynomial.
fn catmull_rom(f: f32) -> vec4<f32> {
    let f2 = f * f;
    let f3 = f2 * f;
    return vec4<f32>(-0.5 * f3 + f2 - 0.5 * f, 1.5 * f3 - 2.5 * f2 + 1.0, -1.5 * f3 + 2.0 * f2 + 0.5 * f, 0.5 * f3 - 0.5 * f2);
}

// Bilinear weights over the four source columns (or rows) -1, 0, 1, 2 around the pixel at floor(p), for a position u (in pixels
// from floor(p), between -1 and 2).
fn linear_weights(u: f32) -> vec4<f32> {
    let b = floor(u);
    let t = u - b;
    if (b < 0.0) { return vec4<f32>(1.0 - t, t, 0.0, 0.0); }
    if (b < 1.0) { return vec4<f32>(0.0, 1.0 - t, t, 0.0); }
    return vec4<f32>(0.0, 0.0, 1.0 - t, t);
}

fn row4(a: vec3<f32>, b: vec3<f32>, c: vec3<f32>, d: vec3<f32>, w: vec4<f32>) -> vec3<f32> {
    return a * w.x + b * w.y + c * w.z + d * w.w;
}

// Sharp look: a Catmull-Rom cubic enlargement (text and the health bar keep their edges, unlike a plain blend), then a light
// contrast-adaptive sharpening: the pixel is pushed away from the average of its four neighbours on the screen, less where the
// neighbourhood is already near black or white (so that edges do not get halos). Written from the public description of the idea
// (the amount follows how much room there is to the nearest of 0 and 1), not from any source code.
// The 4x4 source pixels around the position are read once (16 reads; the soft look reads 4) into named variables (an array that is
// indexed while running was slower on the Intel chip), and the cubic and the four neighbour blends are all taken from them.
// With `edges` the edge smoothing follows (edge_aa), and the five source pixels its test reads, which always lie in this 4x4 block,
// are taken from these reads: the same values, without reading them again.
fn sharp_scene(uv: vec2<f32>, edges: bool) -> vec3<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let p = uv * size - 0.5;
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    // Precompute the 4 clamped X indices and 4 clamped Y row bases once instead of 16 times, and hoist the
    // interlace blend branch out of the 16 reads so non-interlaced frames skip 16 uniform branches and
    // interlaced frames coalesce reads per field buffer.
    let max_x = i32(blit.width) - 1;
    let max_y = i32(blit.height) - 1;
    let x0 = u32(clamp(x - 1, 0, max_x));
    let x1 = u32(clamp(x, 0, max_x));
    let x2 = u32(clamp(x + 1, 0, max_x));
    let x3 = u32(clamp(x + 2, 0, max_x));
    let y0 = u32(clamp(y - 1, 0, max_y)) * blit.width;
    let y1 = u32(clamp(y, 0, max_y)) * blit.width;
    let y2 = u32(clamp(y + 1, 0, max_y)) * blit.width;
    let y3 = u32(clamp(y + 2, 0, max_y)) * blit.width;
    let cur = blit.current;
    var t00 = unpack4x8unorm(pixels[cur + y0 + x0]).rgb;
    var t01 = unpack4x8unorm(pixels[cur + y0 + x1]).rgb;
    var t02 = unpack4x8unorm(pixels[cur + y0 + x2]).rgb;
    var t03 = unpack4x8unorm(pixels[cur + y0 + x3]).rgb;
    var t10 = unpack4x8unorm(pixels[cur + y1 + x0]).rgb;
    var t11 = unpack4x8unorm(pixels[cur + y1 + x1]).rgb;
    var t12 = unpack4x8unorm(pixels[cur + y1 + x2]).rgb;
    var t13 = unpack4x8unorm(pixels[cur + y1 + x3]).rgb;
    var t20 = unpack4x8unorm(pixels[cur + y2 + x0]).rgb;
    var t21 = unpack4x8unorm(pixels[cur + y2 + x1]).rgb;
    var t22 = unpack4x8unorm(pixels[cur + y2 + x2]).rgb;
    var t23 = unpack4x8unorm(pixels[cur + y2 + x3]).rgb;
    var t30 = unpack4x8unorm(pixels[cur + y3 + x0]).rgb;
    var t31 = unpack4x8unorm(pixels[cur + y3 + x1]).rgb;
    var t32 = unpack4x8unorm(pixels[cur + y3 + x2]).rgb;
    var t33 = unpack4x8unorm(pixels[cur + y3 + x3]).rgb;
    if (blit.blend != 0u) {
        let prev = blit.previous;
        t00 = (t00 + unpack4x8unorm(pixels[prev + y0 + x0]).rgb) * 0.5;
        t01 = (t01 + unpack4x8unorm(pixels[prev + y0 + x1]).rgb) * 0.5;
        t02 = (t02 + unpack4x8unorm(pixels[prev + y0 + x2]).rgb) * 0.5;
        t03 = (t03 + unpack4x8unorm(pixels[prev + y0 + x3]).rgb) * 0.5;
        t10 = (t10 + unpack4x8unorm(pixels[prev + y1 + x0]).rgb) * 0.5;
        t11 = (t11 + unpack4x8unorm(pixels[prev + y1 + x1]).rgb) * 0.5;
        t12 = (t12 + unpack4x8unorm(pixels[prev + y1 + x2]).rgb) * 0.5;
        t13 = (t13 + unpack4x8unorm(pixels[prev + y1 + x3]).rgb) * 0.5;
        t20 = (t20 + unpack4x8unorm(pixels[prev + y2 + x0]).rgb) * 0.5;
        t21 = (t21 + unpack4x8unorm(pixels[prev + y2 + x1]).rgb) * 0.5;
        t22 = (t22 + unpack4x8unorm(pixels[prev + y2 + x2]).rgb) * 0.5;
        t23 = (t23 + unpack4x8unorm(pixels[prev + y2 + x3]).rgb) * 0.5;
        t30 = (t30 + unpack4x8unorm(pixels[prev + y3 + x0]).rgb) * 0.5;
        t31 = (t31 + unpack4x8unorm(pixels[prev + y3 + x1]).rgb) * 0.5;
        t32 = (t32 + unpack4x8unorm(pixels[prev + y3 + x2]).rgb) * 0.5;
        t33 = (t33 + unpack4x8unorm(pixels[prev + y3 + x3]).rgb) * 0.5;
    }
    // one screen pixel in source pixels (at most one source pixel, so the neighbours stay inside the 4x4 block)
    let d = clamp(size / vec2<f32>(f32(blit.out_width), f32(blit.out_height)), vec2<f32>(0.0), vec2<f32>(0.99));
    let cx = catmull_rom(f.x);
    let cy = catmull_rom(f.y);
    let lx = linear_weights(f.x);
    let ly = linear_weights(f.y);
    let wxm = linear_weights(f.x - d.x);
    let wxp = linear_weights(f.x + d.x);
    let wyn = linear_weights(f.y - d.y);
    let wys = linear_weights(f.y + d.y);
    let c = row4(t00, t01, t02, t03, cx) * cy.x + row4(t10, t11, t12, t13, cx) * cy.y + row4(t20, t21, t22, t23, cx) * cy.z + row4(t30, t31, t32, t33, cx) * cy.w;
    // Share the four horizontal linear blends between the north and south neighbours (identical arithmetic, half the row4s).
    let r0_lx = row4(t00, t01, t02, t03, lx);
    let r1_lx = row4(t10, t11, t12, t13, lx);
    let r2_lx = row4(t20, t21, t22, t23, lx);
    let r3_lx = row4(t30, t31, t32, t33, lx);
    let n = r0_lx * wyn.x + r1_lx * wyn.y + r2_lx * wyn.z + r3_lx * wyn.w;
    let s = r0_lx * wys.x + r1_lx * wys.y + r2_lx * wys.z + r3_lx * wys.w;
    let w = row4(t00, t01, t02, t03, wxm) * ly.x + row4(t10, t11, t12, t13, wxm) * ly.y + row4(t20, t21, t22, t23, wxm) * ly.z + row4(t30, t31, t32, t33, wxm) * ly.w;
    let e = row4(t00, t01, t02, t03, wxp) * ly.x + row4(t10, t11, t12, t13, wxp) * ly.y + row4(t20, t21, t22, t23, wxp) * ly.z + row4(t30, t31, t32, t33, wxp) * ly.w;
    let mn = min(min(min(n, s), min(w, e)), c);
    let mx = max(max(max(n, s), max(w, e)), c);
    let amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3<f32>(0.0001)), vec3<f32>(0.0), vec3<f32>(1.0)));
    let k = -amp * SHARPNESS;
    let sharp = (c + (n + s + w + e) * k) / (1.0 + 4.0 * k);
    if (!edges) { return sharp; }
    // edge_aa's source pixel (the one uv falls in) is the block's (1, 1) or (2, 2) or a mix of the two per axis
    let at = vec2<i32>(floor(uv * size));
    let dx = at.x - x;
    let dy = at.y - y;
    if (dx < 0 || dx > 1 || dy < 0 || dy > 1) { return edge_aa(uv, sharp); }
    let xl = dx == 1;
    let yl = dy == 1;
    // the corners of the 3x3 around it and its middle: block columns dx, dx + 1, dx + 2 and rows dy, dy + 1, dy + 2
    let nw = luma(select(select(t00, t01, xl), select(t10, t11, xl), yl));
    let ne = luma(select(select(t02, t03, xl), select(t12, t13, xl), yl));
    let sw = luma(select(select(t20, t21, xl), select(t30, t31, xl), yl));
    let se = luma(select(select(t22, t23, xl), select(t32, t33, xl), yl));
    let m = luma(select(select(t11, t12, xl), select(t21, t22, xl), yl));
    // (edge_tail reads the plain blend scene(uv) again: the same blend from the block's middle four gave a few window pixels one step
    // apart, PS2_BLIT_CHECK, since the compiler rounds the position's arithmetic differently there)
    return edge_tail(uv, sharp, nw, ne, sw, se, m);
}

fn luma(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.299, 0.587, 0.114)); }

fn edge_aa(uv: vec2<f32>, center: vec3<f32>) -> vec3<f32> {
    // Fast approximate edge AA, evaluated in image space. Flat regions return
    // unchanged, while edge direction controls subpixel reconstruction.
    // The edge test reads the five source pixels around this one (one read each, instead of a smooth
    // blend per neighbour): most of the picture is flat and stops here, so this is what the picture costs.
    let c = vec2<i32>(floor(uv * vec2<f32>(f32(blit.width), f32(blit.height))));
    // Precompute the 3 clamped columns and 3 clamped row bases once, and hoist blit.blend out of the 5 reads.
    let max_x = i32(blit.width) - 1;
    let max_y = i32(blit.height) - 1;
    let xm = u32(clamp(c.x - 1, 0, max_x));
    let x0 = u32(clamp(c.x, 0, max_x));
    let xp = u32(clamp(c.x + 1, 0, max_x));
    let ym = u32(clamp(c.y - 1, 0, max_y)) * blit.width;
    let y0 = u32(clamp(c.y, 0, max_y)) * blit.width;
    let yp = u32(clamp(c.y + 1, 0, max_y)) * blit.width;
    let cur = blit.current;
    var cnw = unpack4x8unorm(pixels[cur + ym + xm]).rgb;
    var cne = unpack4x8unorm(pixels[cur + ym + xp]).rgb;
    var csw = unpack4x8unorm(pixels[cur + yp + xm]).rgb;
    var cse = unpack4x8unorm(pixels[cur + yp + xp]).rgb;
    var cm = unpack4x8unorm(pixels[cur + y0 + x0]).rgb;
    if (blit.blend != 0u) {
        let prev = blit.previous;
        cnw = (cnw + unpack4x8unorm(pixels[prev + ym + xm]).rgb) * 0.5;
        cne = (cne + unpack4x8unorm(pixels[prev + ym + xp]).rgb) * 0.5;
        csw = (csw + unpack4x8unorm(pixels[prev + yp + xm]).rgb) * 0.5;
        cse = (cse + unpack4x8unorm(pixels[prev + yp + xp]).rgb) * 0.5;
        cm = (cm + unpack4x8unorm(pixels[prev + y0 + x0]).rgb) * 0.5;
    }
    let nw = luma(cnw);
    let ne = luma(cne);
    let sw = luma(csw);
    let se = luma(cse);
    let m = luma(cm);
    return edge_tail(uv, center, nw, ne, sw, se, m);
}

// The rest of edge_aa from the brightness of the five source pixels.
fn edge_tail(uv: vec2<f32>, center: vec3<f32>, nw: f32, ne: f32, sw: f32, se: f32, m: f32) -> vec3<f32> {
    let texel_step = 1.0 / vec2<f32>(f32(blit.width), f32(blit.height));
    let low = min(m, min(min(nw, ne), min(sw, se)));
    let high = max(m, max(max(nw, ne), max(sw, se)));
    if (high - low < max(0.0312, high * 0.125)) { return center; }
    var direction = vec2<f32>(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
    let reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    // The dotted noise the first version left along hard edges (health bar ends, text) came from here: an edge that is nearly
    // straight up/down or left/right got a direction of up to 8 source pixels, so the blend reached far along the edge and pulled in
    // unrelated dark and bright pixels as dots and ticks. A straight edge has no stairs to smooth, so it is left alone, and the
    // reach along a slanted one is at most EDGE_REACH source pixels.
    let ax = abs(direction.x);
    let ay = abs(direction.y);
    if (min(ax, ay) < max(max(ax, ay) * EDGE_SLANT, reduce)) { return center; }
    direction = clamp(direction / (min(ax, ay) + reduce), vec2<f32>(-EDGE_REACH), vec2<f32>(EDGE_REACH)) * texel_step;
    // The blends along the edge are taken from the plain smooth blend (4 reads each; the cubic would cost 16 each), and what they change
    // against the plain blend at this pixel is added to `center`. For the soft and crisp looks `center` is that blend itself, so the
    // result is the blend along the edge; for Sharp the cubic and the sharpening stay (text stays crisp) and the stairs are smoothed on top.
    let plain = scene(uv);
    let a = 0.5 * (scene(uv - direction / 6.0) + scene(uv + direction / 6.0));
    let b = a * 0.5 + 0.25 * (scene(uv - direction * 0.5) + scene(uv + direction * 0.5));
    let lb = luma(b);
    return center + (select(b, a, lb < low || lb > high) - plain);
}

// A plain smooth blend of the four source pixels around p (in source pixels, from the corner of the first).
fn smooth_at(p: vec2<f32>) -> vec3<f32> {
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    // Precompute the two clamped columns and two clamped row bases once, and hoist blit.blend out of the 4 reads.
    let max_x = i32(blit.width) - 1;
    let max_y = i32(blit.height) - 1;
    let x0 = u32(clamp(x, 0, max_x));
    let x1 = u32(clamp(x + 1, 0, max_x));
    let y0 = u32(clamp(y, 0, max_y)) * blit.width;
    let y1 = u32(clamp(y + 1, 0, max_y)) * blit.width;
    let cur = blit.current;
    var s00 = unpack4x8unorm(pixels[cur + y0 + x0]).rgb;
    var s01 = unpack4x8unorm(pixels[cur + y0 + x1]).rgb;
    var s10 = unpack4x8unorm(pixels[cur + y1 + x0]).rgb;
    var s11 = unpack4x8unorm(pixels[cur + y1 + x1]).rgb;
    if (blit.blend != 0u) {
        let prev = blit.previous;
        s00 = (s00 + unpack4x8unorm(pixels[prev + y0 + x0]).rgb) * 0.5;
        s01 = (s01 + unpack4x8unorm(pixels[prev + y0 + x1]).rgb) * 0.5;
        s10 = (s10 + unpack4x8unorm(pixels[prev + y1 + x0]).rgb) * 0.5;
        s11 = (s11 + unpack4x8unorm(pixels[prev + y1 + x1]).rgb) * 0.5;
    }
    let top = mix(s00, s01, f.x);
    let bottom = mix(s10, s11, f.x);
    return mix(top, bottom, f.y);
}

// One source pixel, the two fields averaged when they are blended.
fn source_color(x: i32, y: i32) -> vec3<f32> {
    var c = texel(blit.current, x, y).rgb;
    if (blit.blend != 0u) { c = (c + texel(blit.previous, x, y).rgb) * 0.5; }
    return c;
}

// What a plain smooth blend at position p (0 to below 3) takes of the source pixels 0 to 3.
fn tent4(p: f32) -> vec4<f32> {
    return max(vec4<f32>(0.0), 1.0 - abs(vec4<f32>(0.0, 1.0, 2.0, 3.0) - p));
}

// A picture bigger than the window (an upscaled one in a smaller window): the looks above enlarge, and reading a few source pixels
// per screen pixel skips the rest, which put jagged steps along thin edges such as text. Here every screen pixel is the average of
// the source area it covers (2 to 6 smooth reads each way), the clean reduction that supersampling is for.
fn reduced_scene(uv: vec2<f32>) -> vec3<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let footprint = size / vec2<f32>(f32(blit.out_width), f32(blit.out_height));
    let n = vec2<i32>(clamp(ceil(footprint) + 1.0, vec2<f32>(2.0), vec2<f32>(6.0)));
    let centre = uv * size - 0.5;
    let low = centre + (0.5 / vec2<f32>(n) - 0.5) * footprint;  // the first of the smooth reads
    if (all(footprint * (1.0 - 1.0 / vec2<f32>(n)) <= vec2<f32>(2.0))) {
        // The reads then share at most 4 x 4 source pixels, so each pixel is read once and weighted by all of them together (4x in a 1080p
        // window: 16 reads in place of 36).
        let origin = floor(low);
        var wx = vec4<f32>(0.0);
        var wy = vec4<f32>(0.0);
        for (var i = 0; i < n.x; i = i + 1) { wx += tent4(low.x + f32(i) * footprint.x / f32(n.x) - origin.x); }
        for (var j = 0; j < n.y; j = j + 1) { wy += tent4(low.y + f32(j) * footprint.y / f32(n.y) - origin.y); }
        var sum = vec3<f32>(0.0);
        for (var j = 0; j < 4; j = j + 1) {
            if (wy[j] == 0.0) { continue; }
            let y = i32(origin.y) + j;
            let x = i32(origin.x);
            sum += wy[j] * (wx.x * source_color(x, y) + wx.y * source_color(x + 1, y) + wx.z * source_color(x + 2, y) + wx.w * source_color(x + 3, y));
        }
        return sum / f32(n.x * n.y);
    }
    var sum = vec3<f32>(0.0);
    for (var j = 0; j < n.y; j = j + 1) {
        for (var i = 0; i < n.x; i = i + 1) {
            let offset = ((vec2<f32>(f32(i), f32(j)) + 0.5) / vec2<f32>(n) - 0.5) * footprint;
            sum = sum + smooth_at(centre + offset);
        }
    }
    return sum / f32(n.x * n.y);
}

// FSR 1 (bits 1 and 2 together): AMD FidelityFX Super Resolution 1, its two passes in one. EASU enlarges with a 12-tap kernel (a
// Lanczos-like lobe) stretched along the edge it finds from the brightness of the source pixels around the position, clamped to the
// four nearest so it does not ring; RCAS then sharpens, by an amount limited so that no colour leaves the range of its neighbours. The
// algorithm follows AMD's published FSR 1 (ffx_fsr1.h, MIT licence), written again here for one shader: RCAS reads its four
// neighbours as EASU results one screen pixel away (the separate RCAS pass of the original reads them from EASU's picture).
fn fsr_luma(c: vec3<f32>) -> f32 { return c.b * 0.5 + (c.r * 0.5 + c.g); }

// one quarter of EASU's direction and length analysis, around the source pixel with luma lc (la above, lb left, ld right, le below)
fn easu_set(dir: ptr<function, vec2<f32>>, len: ptr<function, f32>, w: f32, la: f32, lb: f32, lc: f32, ld: f32, le: f32) {
    let dc = ld - lc;
    let cb = lc - lb;
    var lx = max(abs(dc), abs(cb));
    lx = select(1.0 / lx, 0.0, lx == 0.0);
    let dir_x = ld - lb;
    lx = clamp(abs(dir_x) * lx, 0.0, 1.0);
    let ec = le - lc;
    let ca = lc - la;
    var ly = max(abs(ec), abs(ca));
    ly = select(1.0 / ly, 0.0, ly == 0.0);
    let dir_y = le - la;
    ly = clamp(abs(dir_y) * ly, 0.0, 1.0);
    *dir = *dir + vec2<f32>(dir_x, dir_y) * w;
    *len = *len + (lx * lx + ly * ly) * w;
}

fn easu_tap(acc: ptr<function, vec4<f32>>, off: vec2<f32>, dir: vec2<f32>, len2: vec2<f32>, lob: f32, clp: f32, c: vec3<f32>) {
    var v = vec2<f32>(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x) * len2;
    let d2 = min(v.x * v.x + v.y * v.y, clp);
    var wb = 0.4 * d2 - 1.0;
    var wa = lob * d2 - 1.0;
    wb = wb * wb;
    wa = wa * wa;
    wb = 1.5625 * wb - 0.5625;
    let w = wb * wa;
    *acc = *acc + vec4<f32>(c * w, w);
}

// The picture is read by the lines the game drew: with every line there twice, the edge analysis saw flat pairs with a step between them,
// and slanted edges and soft ground got fine horizontal streaks.
fn easu(uv: vec2<f32>) -> vec3<f32> {
    let rows = line_rows();
    let size = vec2<f32>(f32(blit.width), f32(blit.height) / f32(rows));
    let p = uv * size - 0.5;
    let fp = floor(p);
    let pp = p - fp;
    let x = i32(fp.x);
    let y = i32(fp.y);
    let b = scene_texel(x, y - 1, rows);
    let c = scene_texel(x + 1, y - 1, rows);
    let e = scene_texel(x - 1, y, rows);
    let f = scene_texel(x, y, rows);
    let g = scene_texel(x + 1, y, rows);
    let h = scene_texel(x + 2, y, rows);
    let i = scene_texel(x - 1, y + 1, rows);
    let j = scene_texel(x, y + 1, rows);
    let k = scene_texel(x + 1, y + 1, rows);
    let l = scene_texel(x + 2, y + 1, rows);
    let n = scene_texel(x, y + 2, rows);
    let o = scene_texel(x + 1, y + 2, rows);
    let bl = fsr_luma(b); let cl = fsr_luma(c); let el = fsr_luma(e); let fl = fsr_luma(f); let gl = fsr_luma(g); let hl = fsr_luma(h);
    let il = fsr_luma(i); let jl = fsr_luma(j); let kl = fsr_luma(k); let ll = fsr_luma(l); let nl = fsr_luma(n); let ol = fsr_luma(o);
    var dir = vec2<f32>(0.0);
    var len = 0.0;
    easu_set(&dir, &len, (1.0 - pp.x) * (1.0 - pp.y), bl, el, fl, gl, jl);
    easu_set(&dir, &len, pp.x * (1.0 - pp.y), cl, fl, gl, hl, kl);
    easu_set(&dir, &len, (1.0 - pp.x) * pp.y, fl, il, jl, kl, nl);
    easu_set(&dir, &len, pp.x * pp.y, gl, jl, kl, ll, ol);
    let dir2 = dir * dir;
    var dir_r = dir2.x + dir2.y;
    let flat = dir_r < 1.0 / 32768.0;
    dir_r = select(inverseSqrt(dir_r), 1.0, flat);
    dir = select(dir * dir_r, vec2<f32>(1.0, 0.0), flat);
    len = len * 0.5;
    len = len * len;
    let stretch = (dir.x * dir.x + dir.y * dir.y) / max(abs(dir.x), abs(dir.y));
    let len2 = vec2<f32>(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    let lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    let clp = 1.0 / lob;
    var acc = vec4<f32>(0.0);
    easu_tap(&acc, vec2<f32>(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    easu_tap(&acc, vec2<f32>(1.0, -1.0) - pp, dir, len2, lob, clp, c);
    easu_tap(&acc, vec2<f32>(-1.0, 1.0) - pp, dir, len2, lob, clp, i);
    easu_tap(&acc, vec2<f32>(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    easu_tap(&acc, vec2<f32>(0.0, 0.0) - pp, dir, len2, lob, clp, f);
    easu_tap(&acc, vec2<f32>(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    easu_tap(&acc, vec2<f32>(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    easu_tap(&acc, vec2<f32>(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    easu_tap(&acc, vec2<f32>(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    easu_tap(&acc, vec2<f32>(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    easu_tap(&acc, vec2<f32>(1.0, 2.0) - pp, dir, len2, lob, clp, o);
    easu_tap(&acc, vec2<f32>(0.0, 2.0) - pp, dir, len2, lob, clp, n);
    let lo = min(min(f, g), min(j, k));
    let hi = max(max(f, g), max(j, k));
    return min(hi, max(lo, acc.rgb / max(acc.a, 1e-6)));
}

// RCAS: the sharpening FSR 1 follows EASU with, at its usual strength (0.2 stops)
const RCAS_SHARPNESS: f32 = 0.2;
fn fsr_scene(uv: vec2<f32>) -> vec3<f32> {
    let px = 1.0 / vec2<f32>(f32(blit.out_width), f32(blit.out_height));
    let e = easu(uv);
    let b = easu(uv - vec2<f32>(0.0, px.y));
    let d = easu(uv - vec2<f32>(px.x, 0.0));
    let f = easu(uv + vec2<f32>(px.x, 0.0));
    let h = easu(uv + vec2<f32>(0.0, px.y));
    let mn4 = min(min(b, d), min(f, h));
    let mx4 = max(max(b, d), max(f, h));
    let hit_min = mn4 / max(4.0 * mx4, vec3<f32>(1e-6));
    let hit_max = (1.0 - mx4) / min(4.0 * mn4 - 4.0, vec3<f32>(-1e-6));
    let lobe3 = max(-hit_min, hit_max);
    let lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * exp2(-RCAS_SHARPNESS);
    return (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
}

// ---- Effects from the game's depth buffer (ps2::video_effects). The PS2 keeps a larger depth value for what is nearer, about as
// 1 / distance; the effects work on its log2, so a step means the same at any distance. A view spans little of it (Hunter's Wood:
// -11.4 at the top of the picture, -10.95 at the bottom; a battle -11.2 to -9.6), so the thresholds are small. The present writes the
// nearest depth (log2 0) for 2D overlays and composited layers whose depth does not represent their visible surface.
const kSky: f32 = -64.0;  // nothing drawn with depth (sky, backdrop): as far as can be

// (the display step of gs.wgsl keeps it as log2, kSky for none, in squares of 4 x 4)
fn log_depth(x: i32, y: i32) -> f32 {
    let cx = u32(clamp(x, 0, i32(blit.width) - 1));
    let cy = u32(clamp(y, 0, i32(blit.height) - 1));
    return bitcast<f32>(pixels[blit.depth + (cy / 4u) * ((blit.width + 3u) & 0xFFFFFFFCu) * 4u + (cx / 4u) * 16u + (cy % 4u) * 4u + cx % 4u]);
}

// The small copy of the depth, which follows the full one: the first pixel of every square of 4 x 4, row by row (effects bit 4: it is there).
fn small_size() -> vec2<i32> {
    return (vec2<i32>(i32(blit.width), i32(blit.height)) + 3) / 4;
}

fn small_depth(at: vec2<i32>, size: vec2<i32>) -> f32 {
    let p = vec2<u32>(clamp(at, vec2<i32>(0), size - 1));
    return bitcast<f32>(pixels[blit.depth + u32(size.x * size.y) * 16u + p.y * u32(size.x) + p.x]);
}

// One step of the stored depth at log depth d, in log2: far away the value is small and one step is a large ratio (Legaia 2's battle
// backdrops sit at a few hundred of the 24-bit range), so the stairs of a smooth far surface look like creases.
fn depth_unit(d: f32) -> f32 {
    var full = 65535.0;
    if (blit.zpsm == 0x30u) { full = 4294967295.0; }
    if (blit.zpsm == 0x31u) { full = 16777215.0; }
    return 1.4427 / max(exp2(d) * full, 1.0);
}

fn depth_masked(d: f32) -> bool {
    return d > -0.02;
}

fn source_pixel(uv: vec2<f32>) -> vec2<i32> {
    return vec2<i32>(uv * vec2<f32>(f32(blit.width), f32(blit.height)));
}

// Estimate the slope on this surface. At a silhouette, use the side whose depth is closer
// to the centre. Sky and HUD samples do not contribute to the normal.
fn lighting_slope(low: f32, center: f32, high: f32, depth_step: f32) -> f32 {
    let a = select(center - low, 64.0, low == kSky || depth_masked(low));
    let b = select(high - center, 64.0, high == kSky || depth_masked(high));
    let one_sided = select(a, b, abs(b) < abs(a));
    let tolerance = max(0.012, 3.0 * depth_step);
    let agreement = 1.0 - smoothstep(tolerance, 3.0 * tolerance, abs(a - b));
    let confidence = 1.0 - smoothstep(0.025, 0.06, abs(one_sided));  // steep: a silhouette, not a slope
    return mix(one_sided, 0.5 * (a + b), agreement) * confidence;
}

fn directional_lighting(uv: vec2<f32>) -> f32 {
    let p = source_pixel(uv);
    let center = log_depth(p.x, p.y);
    if (center == kSky || depth_masked(center)) { return 1.0; }

    // Keep the tap spacing in screen proportions across internal render scales.
    let height = f32(blit.height);
    let width = f32(blit.width);
    let aspect = f32(blit.out_width) / max(f32(blit.out_height), 1.0);
    let dy = max(1, i32(round(height / 220.0)));
    let dx = max(1, i32(round(width / (220.0 * max(aspect, 1.0)))));
    let depth_step = depth_unit(center);
    let sx = lighting_slope(log_depth(p.x - dx, p.y), center, log_depth(p.x + dx, p.y), depth_step);
    let sy = lighting_slope(log_depth(p.x, p.y + dy), center, log_depth(p.x, p.y - dy), depth_step);
    // A plane has a linear reciprocal depth in projected coordinates. Convert the local
    // log-depth slopes to relative reciprocal-depth slopes and recover its view-space normal.
    let projection = vec2<f32>(aspect, 1.0) * 1.3;
    let slope = vec2<f32>(sx, sy) * 0.693147 / (projection * vec2<f32>(f32(dx) / width, f32(dy) / height));
    let ray = (uv - 0.5) * vec2<f32>(projection.x, -projection.y);
    let normal = normalize(vec3<f32>(-slope, 1.0 - dot(ray, slope)));
    let light = normalize(vec3<f32>(-0.54, 0.63, 0.55));
    let diffuse = max(dot(normal, light), 0.0);
    // Fade distant, coarsely quantized surfaces to avoid bands. A front-facing plane is neutral. The backdrop is left alone: Legaia 2's
    // battle clouds sit at log depth about -15 (a step of 0.0028) and showed as grey patches in the sky, while the scene itself is
    // nearer than about -13 (Hunter's Wood's far edge -11.4, a step of 0.0002).
    let stability = 1.0 - smoothstep(0.0008, 0.002, depth_step);
    // The game's textures are already shaded: a face turned from this light is darkened half as much as a lit one is brightened, else
    // the stump sides and ledges showed as dark outlines (Hunter's Wood, 2026-12-16).
    let shade = diffuse - light.z;
    return 1.0 + 0.43 * stability * select(shade, 0.5 * shade, shade < 0.0);
}

// Ambient occlusion: a pixel is in a crease when the two neighbours on opposite sides of it are, on average, nearer than it is
// (a plane, however sloped, has them average to its own depth). Pairs at three distances and four directions; a pair much nearer
// is another object in front, not a crease (a character standing before the ground): past 0.05 (log2 of depth) it does not count,
// which keeps the shade at its feet but not in a ring around it. Returns the darkening factor (1: open).
//
// The pairs of the two wide rings lie up to 94 pixels away at 4x, in another direction for every pixel: read from the full depth, they went
// past the chip's first cache nearly every time, and that was most of the whole present. They read the small copy, where the same ring is 16
// times smaller. Their offsets are whole steps of it, so the two of a pair stay opposite each other, and they are compared with the small
// copy's own depth here when that is the same surface: a slope still cancels out. At 1x and 2x a step would be too coarse for the rings.
const AO_TURN = vec2<f32>(0.8660254, 0.5);  // 30 degrees, from one direction to the next
fn ambient(uv: vec2<f32>) -> f32 {
    let p = source_pixel(uv);
    let dc = log_depth(p.x, p.y);
    if (dc < -63.0 || depth_masked(dc)) { return 1.0; }
    let unit = max(1.0, f32(blit.height) / 360.0);
    // a crease must be deeper than the stairs of the stored depth (two steps): else every step of a far, smooth surface is a dark line
    let stairs = 2.0 * depth_unit(dc);
    // The pairs' directions turn from pixel to pixel (interleaved gradient noise) and their distance varies a little: with the same few
    // fixed directions everywhere, a figure in front of the floor left sharp copies of its outline beside it, one per direction
    // (a second pair of legs next to Lang's), instead of a soft shadow around it.
    let noise = fract(52.9829189 * fract(0.06711056 * f32(p.x) + 0.00583715 * f32(p.y)));
    let spin = noise * 0.523599;  // up to one step between directions (pi / 6)
    let reach = 0.75 + 0.5 * fract(noise * 7.31);
    let small = (blit.effects & 16u) != 0u && unit >= 3.5;
    let size = small_size();
    let own = p / 4;
    var wide_center = dc;
    if (small) {
        let d = small_depth(own, size);
        if (abs(d - dc) < 0.005) { wide_center = d; }
    }
    var occlusion = 0.0;
    for (var ring = 1u; ring <= 3u; ring = ring + 1u) {
        let r = unit * f32(ring * ring + 1u) * 1.5 * reach;  // about 3, 7.5, 15 picture lines at 360
        let wide = small && ring != 1u;
        let center = select(dc, wide_center, wide);
        let first = spin + f32(ring) * 0.33 * 0.523599;
        var turn = vec2<f32>(cos(first), sin(first));
        for (var k = 0u; k < 6u; k = k + 1u) {
            var da: f32;
            var db: f32;
            if (wide) {
                let o = vec2<i32>(round(turn * r * 0.25));
                da = small_depth(own + o, size);
                db = small_depth(own - o, size);
            } else {
                let o = vec2<i32>(turn * r);
                da = log_depth(p.x + o.x, p.y + o.y);
                db = log_depth(p.x - o.x, p.y - o.y);
            }
            turn = vec2<f32>(turn.x * AO_TURN.x - turn.y * AO_TURN.y, turn.y * AO_TURN.x + turn.x * AO_TURN.y);
            if (depth_masked(da) || depth_masked(db)) { continue; }
            let crease = (da + db) * 0.5 - center - stairs;  // > 0: the pair stands in front of this pixel
            let near = max(da, db) - center;
            // a crease must be clearly deeper than the low plants and ground detail the forests lay a little above the ground: shallower bumps
            // left dark blotches over open ground (Hunter's Wood, 2026-12-16)
            occlusion += smoothstep(0.005, 0.03, crease) * (1.0 - smoothstep(0.02, 0.05, near));
        }
    }
    return 1.0 - 0.55 * clamp(occlusion / 12.0, 0.0, 1.0);
}

// The 3D depth at a point of the picture (kSky for none or 2D), and the mean over a row of points around (x, y) given in 1/20ths.
fn scene_depth(x20: i32, y20: i32) -> f32 {
    let d = log_depth(i32(blit.width) * x20 / 20, i32(blit.height) * y20 / 20);
    return select(d, kSky, depth_masked(d));
}

fn mean_depth(xs: i32, xe: i32, ys: i32, ye: i32, step: i32) -> f32 {
    var sum = 0.0;
    var n = 0.0;
    for (var y = ys; y <= ye; y = y + 1) {
        for (var x = xs; x <= xe; x = x + step) {
            let d = scene_depth(x, y);
            if (d > -63.0) { sum += d; n += 1.0; }
        }
    }
    return select(kSky, sum / max(n, 1.0), n > 0.0);
}

// Depth of field: the camera looks at what is around the middle of the picture, where the player stands. How far a pixel's depth is
// from that one is measured against the depth the whole view spans (top to bottom), so a close battle camera and a high field one
// blur alike: the characters stay sharp, the far ground and what is right in front of the camera soften.
struct Focus {
    depth: f32,
    span: f32,
}

fn focus() -> Focus {
    var f: Focus;
    // (worked out again by every pixel: 16 reads)
    f.depth = mean_depth(9, 11, 10, 11, 1);
    let top = mean_depth(4, 16, 1, 1, 3);
    let bottom = mean_depth(4, 16, 18, 18, 3);
    f.span = 0.5;
    if (top > -63.0 && bottom > -63.0) { f.span = max(abs(bottom - top), 0.15); }
    return f;
}

fn blur_radius(d: f32, f: Focus) -> f32 {
    if (f.depth < -63.0 || depth_masked(d)) { return 0.0; }
    let amount = smoothstep(0.18, 0.55, abs(d - f.depth) / f.span);
    return amount * max(2.0, f32(blit.height) / 120.0);
}

fn depth_of_field(uv: vec2<f32>, c: vec3<f32>) -> vec3<f32> {
    let f = focus();
    let p = source_pixel(uv);
    let radius = blur_radius(log_depth(p.x, p.y), f);
    if (radius < 0.5) { return c; }
    let px = 1.0 / vec2<f32>(f32(blit.width), f32(blit.height));
    var sum = c;
    var weight = 1.0;
    for (var i = 0u; i < 16u; i = i + 1u) {
        let angle = f32(i) * 2.39996;  // the golden angle: the taps spread evenly over the disc
        let off = vec2<f32>(cos(angle), sin(angle)) * radius * sqrt((f32(i) + 0.5) / 16.0);
        let q = p + vec2<i32>(off);
        // a sharp thing in front (or 2D) does not smear over a blurred one behind it: a tap counts as far as its own blur reaches
        let w = clamp(blur_radius(log_depth(q.x, q.y), f) / max(length(off), 0.5), 0.0, 1.0);
        sum += scene(uv + off * px) * w;
        weight += w;
    }
    return sum / weight;
}

@fragment
fn fs(in: VertexOut) -> @location(0) vec4<f32> {
    // Optional overscan crop (bits 8..10 of blit.options: 0=off, 1=3%, 2=5%, 3=7%, 4=10%)
    // trims CRT overscan margins so the active picture fills the viewport edge-to-edge.
    let crop_idx = (blit.options >> 8u) & 7u;
    var crop = 0.0;
    if (crop_idx == 1u) { crop = 0.03; }
    else if (crop_idx == 2u) { crop = 0.05; }
    else if (crop_idx == 3u) { crop = 0.07; }
    else if (crop_idx == 4u) { crop = 0.10; }
    let uv = in.uv * (1.0 - 2.0 * crop) + vec2<f32>(crop, crop);
    var c: vec3<f32>;
    if (blit.width > blit.out_width + blit.out_width / 16u || blit.height > blit.out_height + blit.out_height / 16u) {
        c = reduced_scene(uv);
        if ((blit.options & 1u) != 0u) {
            let plain = scene(uv);
            c += edge_aa(uv, plain) - plain;
        }
    } else if ((blit.options & 6u) == 6u) {
        c = fsr_scene(uv);
        if ((blit.options & 1u) != 0u) { c = c + (edge_aa(uv, scene(uv)) - scene(uv)); }
    } else if ((blit.options & 4u) != 0u) {
        c = sharp_scene(uv, (blit.options & 1u) != 0u);
    } else {
        c = scene(uv);
        if ((blit.options & 1u) != 0u) { c = edge_aa(uv, c); }
    }
    if (blit.depth != 0xFFFFFFFFu && blit.effects != 0u) {
        if ((blit.effects & 2u) != 0u) { c = depth_of_field(uv, c); }
        if ((blit.effects & 1u) != 0u) { c *= ambient(uv); }
        if ((blit.effects & 4u) != 0u) { c *= directional_lighting(uv); }
    }
    // the temporal AA leaves the game's 2D alone: it is told by alpha 0 (taa.inc; this picture then goes to a texture, not to the window)
    var scene_here = 1.0;
    if (blit.depth != 0xFFFFFFFFu && (blit.effects & 8u) != 0u) {
        let p = source_pixel(uv);
        if (depth_masked(log_depth(p.x, p.y))) { scene_here = 0.0; }
    }
    return vec4<f32>(clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)), scene_here);
}

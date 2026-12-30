#pragma once
// Part of ps2-native-recomp, GPL-3.0-or-later.
// The shaders of taa.cpp: the ones of runtime/src/gs/gpu/taa_wgsl.hpp and frame_interp_wgsl.hpp (motion search) in GLSL, all as compute passes.
// One text; PASS_... picks the pass. Ambient occlusion, depth of field and real-time lighting, in `take`, are the ones of runtime/src/gs/gpu/blit.wgsl, and so is
// FSR 1, but in its two passes: AMD's published algorithm (ffx_fsr1.h, MIT licence) written again.
namespace ps2_taa {

constexpr const char* kShader = R"(
layout(push_constant) uniform P {
	uint w, h, w1, h1, w2, h2;
	float have_last;
	uint options;   // taa.cpp: 1 ambient occlusion, 2 depth of field, 4 real-time lighting, 16 four reads, 32 and 64 the copies before the 2D and the water are there,
	                // 128 `now` is enlarged by FSR, 256 the picture has every row twice
	vec2 off;       // the last picture's shift less this one's, window pixels
	vec2 grain;     // a pixel of the game's picture in window pixels
	vec4 source;    // the place in the picture before (0 to 1): xy + zw * (place in the window)
	vec4 native;    // the place in the frame buffer, the same way
	float scale;    // of the frame buffer
	uint depth_format; // PSM, 0x100: each line is shown twice
	float t;        // of an in-between picture: 0 the last one, 1 this one
} p;

layout(set = 0, binding = 0) uniform sampler2D now;
layout(set = 0, binding = 1) uniform sampler2D last;
#ifdef PASS_resolve
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D target;
#else
layout(set = 0, binding = 2, rgba8) uniform writeonly image2D target;
#endif
#ifdef PASS_focus
layout(std430, set = 0, binding = 3) buffer B3 { uint flat_places[]; };
#else
layout(std430, set = 0, binding = 3) readonly buffer B3 { uint flat_places[]; };
#endif
layout(std430, set = 0, binding = 4) buffer B4 { float prev1[]; };
layout(std430, set = 0, binding = 5) buffer B5 { float cur1[]; };
layout(std430, set = 0, binding = 6) buffer B6 { float prev2[]; };
layout(std430, set = 0, binding = 7) buffer B7 { float cur2[]; };
layout(std430, set = 0, binding = 8) buffer B8 { vec4 motion2[]; };
layout(std430, set = 0, binding = 9) buffer B9 { vec4 motion1[]; };
layout(std430, set = 0, binding = 10) buffer B10 { vec4 motion[]; };
layout(std430, set = 0, binding = 11) buffer B11 { vec4 exact_motion[]; };

layout(local_size_x = 8, local_size_y = 8) in;

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

#ifdef PASS_enlarge
// EASU: 12 reads with a lobe that is stretched along the edge found from the brightness around the place, kept within the four nearest
// so that it does not ring. A picture with every row twice is read by its real rows.
vec3 texel(ivec2 q)
{
	int rows = (p.options & 256u) != 0u ? 2 : 1;
	vec2 size = vec2(textureSize(now, 0)) / vec2(1.0, float(rows));
	ivec2 low = ivec2(floor(p.source.xy * size + 0.01)), high = ivec2(ceil((p.source.xy + p.source.zw) * size - 0.01)) - 1;
	q = clamp(q, low, high);
	return texelFetch(now, ivec2(q.x, q.y * rows), 0).rgb;
}

float fsr_luma(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }

void easu_set(inout vec2 dir, inout float len, float w, float la, float lb, float lc, float ld, float le)
{
	float lx = max(abs(ld - lc), abs(lc - lb)), ly = max(abs(le - lc), abs(lc - la));
	vec2 d = vec2(ld - lb, le - la);
	lx = lx == 0.0 ? 0.0 : clamp(abs(d.x) / lx, 0.0, 1.0);
	ly = ly == 0.0 ? 0.0 : clamp(abs(d.y) / ly, 0.0, 1.0);
	dir += d * w;
	len += (lx * lx + ly * ly) * w;
}

void easu_tap(inout vec4 acc, vec2 off, vec2 dir, vec2 len2, float lob, float clp, vec3 c)
{
	vec2 v = vec2(off.x * dir.x + off.y * dir.y, off.x * -dir.y + off.y * dir.x) * len2;
	float d2 = min(dot(v, v), clp);
	float wb = 0.4 * d2 - 1.0, wa = lob * d2 - 1.0;
	float w = (1.5625 * wb * wb - 0.5625) * (wa * wa);
	acc += vec4(c * w, w);
}

void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w || id.y >= p.h) return;
	vec2 at = (vec2(id) + 0.5) / vec2(p.w, p.h);
	vec2 size = vec2(textureSize(now, 0)) / vec2(1.0, (p.options & 256u) != 0u ? 2.0 : 1.0);
	vec2 pos = (p.source.xy + p.source.zw * at) * size - 0.5;
	vec2 fp = floor(pos);
	vec2 pp = pos - fp;
	ivec2 q = ivec2(fp);
	vec3 b = texel(q + ivec2(0, -1)), c = texel(q + ivec2(1, -1));
	vec3 e = texel(q + ivec2(-1, 0)), f = texel(q), g = texel(q + ivec2(1, 0)), h = texel(q + ivec2(2, 0));
	vec3 i = texel(q + ivec2(-1, 1)), j = texel(q + ivec2(0, 1)), k = texel(q + ivec2(1, 1)), l = texel(q + ivec2(2, 1));
	vec3 n = texel(q + ivec2(0, 2)), o = texel(q + ivec2(1, 2));
	float bl = fsr_luma(b), cl = fsr_luma(c), el = fsr_luma(e), fl = fsr_luma(f), gl = fsr_luma(g), hl = fsr_luma(h);
	float il = fsr_luma(i), jl = fsr_luma(j), kl = fsr_luma(k), ll = fsr_luma(l), nl = fsr_luma(n), ol = fsr_luma(o);
	vec2 dir = vec2(0.0);
	float len = 0.0;
	easu_set(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bl, el, fl, gl, jl);
	easu_set(dir, len, pp.x * (1.0 - pp.y), cl, fl, gl, hl, kl);
	easu_set(dir, len, (1.0 - pp.x) * pp.y, fl, il, jl, kl, nl);
	easu_set(dir, len, pp.x * pp.y, gl, jl, kl, ll, ol);
	float dir_r = dot(dir, dir);
	dir = dir_r < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir * inversesqrt(dir_r);
	len *= 0.5;
	len *= len;
	float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
	vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
	float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
	float clp = 1.0 / lob;
	vec4 acc = vec4(0.0);
	easu_tap(acc, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, b);
	easu_tap(acc, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, c);
	easu_tap(acc, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, i);
	easu_tap(acc, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j);
	easu_tap(acc, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, f);
	easu_tap(acc, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
	easu_tap(acc, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k);
	easu_tap(acc, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, l);
	easu_tap(acc, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, h);
	easu_tap(acc, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g);
	easu_tap(acc, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, o);
	easu_tap(acc, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, n);
	vec3 lo = min(min(f, g), min(j, k)), hi = max(max(f, g), max(j, k));
	imageStore(target, ivec2(id), vec4(min(hi, max(lo, acc.rgb / max(acc.a, 1e-6))), 1.0));
}
#endif

#if defined(PASS_take) || defined(PASS_focus)
layout(set = 0, binding = 12) uniform sampler2D scene_depth;  // the depth of the 3D
layout(set = 0, binding = 13) uniform sampler2D drawn;        // the frame buffer as it is shown,
layout(set = 0, binding = 14) uniform sampler2D before_2d;    // before its first 2D
layout(set = 0, binding = 15) uniform sampler2D before_water; // and before its first water

const uint kPlane = 512u * 32u; // words of one plane of flat_places: 2D, water, left out; after them what PASS_focus found

bool marked(uint plane, ivec2 q)
{
	return q.x >= 0 && q.y >= 0 && q.x < 1024 && q.y < 512 && (flat_places[plane * kPlane + uint(q.y * 32 + (q.x >> 5))] & (1u << uint(q.x & 31))) != 0u;
}

const float kSky = -64.0; // nothing drawn with depth
const float kMarked = 0.0; // 2D, water: neither shaded nor asked for its depth

float depth_full()
{
	uint f = p.depth_format & 0xFFu;
	return f == 0x30u ? 4294967295.0 : f == 0x31u ? 16777215.0 : 65535.0;
}

// log2 of the depth (0 to 1, near is big) at a pixel of the picture, lines shown twice counted twice
float log_depth(ivec2 at)
{
	ivec2 size = textureSize(scene_depth, 0);
	ivec2 lines = ivec2(1, (p.depth_format & 0x100u) != 0u ? 2 : 1);
	vec2 low = p.native.xy * p.scale, high = (p.native.xy + p.native.zw) * p.scale;
	ivec2 t = clamp(ivec2(floor(low)) + at / lines, ivec2(floor(low)), ivec2(ceil(high)) - 1);
	t = clamp(t, ivec2(0), size - 1);
	ivec2 q = ivec2(floor((vec2(t) + 0.5) / p.scale));
	if (marked(2u, q)) return kMarked;
	if (marked(0u, q) && ((p.options & 32u) == 0u || any(notEqual(texelFetch(drawn, t, 0).rgb, texelFetch(before_2d, t, 0).rgb)))) return kMarked;
	if (marked(1u, q) && ((p.options & 64u) == 0u || any(notEqual(texelFetch(drawn, t, 0).rgb, texelFetch(before_water, t, 0).rgb)))) return kMarked;
	float z = texelFetch(scene_depth, t, 0).r * (4294967296.0 / depth_full());
	return z <= 0.0 ? kSky : min(log2(z), kMarked);
}

// one step of the stored depth, in log2
float depth_unit(float d) { return 1.4427 / max(exp2(d) * depth_full(), 1.0); }

bool depth_masked(float d) { return d > -0.02; }

// the picture's size in its own pixels
vec2 picture_size() { return p.native.zw * p.scale * vec2(1.0, (p.depth_format & 0x100u) != 0u ? 2.0 : 1.0); }

#endif

#ifdef PASS_take
// RCAS: FSR's sharpening, at its usual strength (0.2 stops), less where a colour would reach black or white
vec3 sharpened(ivec2 q)
{
	ivec2 most = ivec2(int(p.w) - 1, int(p.h) - 1);
	vec3 e = texelFetch(now, q, 0).rgb;
	vec3 b = texelFetch(now, clamp(q - ivec2(0, 1), ivec2(0), most), 0).rgb, d = texelFetch(now, clamp(q - ivec2(1, 0), ivec2(0), most), 0).rgb;
	vec3 f = texelFetch(now, clamp(q + ivec2(1, 0), ivec2(0), most), 0).rgb, h = texelFetch(now, clamp(q + ivec2(0, 1), ivec2(0), most), 0).rgb;
	vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));
	vec3 hit_min = mn4 / max(4.0 * mx4, vec3(1e-6));
	vec3 hit_max = (1.0 - mx4) / min(4.0 * mn4 - 4.0, vec3(-1e-6));
	vec3 lobe3 = max(-hit_min, hit_max);
	float lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * exp2(-0.2);
	return clamp((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), vec3(0.0), vec3(1.0));
}

float lighting_slope(float low, float center, float high, float depth_step)
{
	float a = low == kSky || depth_masked(low) ? 64.0 : center - low;
	float b = high == kSky || depth_masked(high) ? 64.0 : high - center;
	float one_sided = abs(b) < abs(a) ? b : a;
	float tolerance = max(0.012, 3.0 * depth_step);
	float agreement = 1.0 - smoothstep(tolerance, 3.0 * tolerance, abs(a - b));
	float confidence = 1.0 - smoothstep(0.025, 0.06, abs(one_sided)); // steep: a silhouette, not a slope
	return mix(one_sided, 0.5 * (a + b), agreement) * confidence;
}

float directional_lighting(vec2 uv, ivec2 at, vec2 size, float center)
{
	float aspect = float(p.w) / max(float(p.h), 1.0);
	int dy = max(1, int(round(size.y / 220.0)));
	int dx = max(1, int(round(size.x / (220.0 * max(aspect, 1.0)))));
	float depth_step = depth_unit(center);
	float sx = lighting_slope(log_depth(at - ivec2(dx, 0)), center, log_depth(at + ivec2(dx, 0)), depth_step);
	float sy = lighting_slope(log_depth(at + ivec2(0, dy)), center, log_depth(at - ivec2(0, dy)), depth_step);
	vec2 projection = vec2(aspect, 1.0) * 1.3;
	vec2 slope = vec2(sx, sy) * 0.693147 / (projection * vec2(float(dx) / size.x, float(dy) / size.y));
	vec2 ray = (uv - 0.5) * vec2(projection.x, -projection.y);
	vec3 normal = normalize(vec3(-slope, 1.0 - dot(ray, slope)));
	vec3 light = normalize(vec3(-0.54, 0.63, 0.55));
	float stability = 1.0 - smoothstep(0.0008, 0.002, depth_step);
	float shade = max(dot(normal, light), 0.0) - light.z;
	return 1.0 + 0.43 * stability * (shade < 0.0 ? 0.5 * shade : shade);
}

float ambient(ivec2 at, vec2 size, float dc)
{
	float unit = max(1.0, size.y / 360.0);
	float stairs = 2.0 * depth_unit(dc);
	float noise = fract(52.9829189 * fract(0.06711056 * float(at.x) + 0.00583715 * float(at.y)));
	float spin = noise * 0.523599;
	float reach = 0.75 + 0.5 * fract(noise * 7.31);
	float occlusion = 0.0;
	for (uint ring = 1u; ring <= 3u; ring++)
	{
		float r = unit * float(ring * ring + 1u) * 1.5 * reach;
		for (uint k = 0u; k < 6u; k++)
		{
			float angle = spin + (float(k) + float(ring) * 0.33) * 0.523599;
			ivec2 o = ivec2(vec2(cos(angle), sin(angle)) * r);
			float da = log_depth(at + o), db = log_depth(at - o);
			if (depth_masked(da) || depth_masked(db)) continue;
			float crease = (da + db) * 0.5 - dc - stairs;
			float near = max(da, db) - dc;
			occlusion += smoothstep(0.005, 0.03, crease) * (1.0 - smoothstep(0.02, 0.05, near));
		}
	}
	return 1.0 - 0.55 * clamp(occlusion / 12.0, 0.0, 1.0);
}

// How far a pixel's depth is from what the camera looks at (PASS_focus), in parts of what the view spans: the radius of its blur
float blur_radius(float d, vec2 focus, vec2 size)
{
	if (focus.x < -63.0 || depth_masked(d)) return 0.0;
	return smoothstep(0.18, 0.55, abs(d - focus.x) / focus.y) * max(2.0, size.y / 120.0);
}

vec3 depth_of_field(vec2 at, ivec2 pixel, vec2 size, float d, vec3 c)
{
	vec2 focus = vec2(uintBitsToFloat(flat_places[3u * kPlane]), uintBitsToFloat(flat_places[3u * kPlane + 1u]));
	float radius = blur_radius(d, focus, size);
	if (radius < 0.5) return c;
	vec3 sum = c;
	float weight = 1.0;
	for (uint i = 0u; i < 16u; i++)
	{
		float angle = float(i) * 2.39996; // the golden angle: the taps spread evenly over the disc
		vec2 off = vec2(cos(angle), sin(angle)) * radius * sqrt((float(i) + 0.5) / 16.0);
		// a sharp thing in front (or 2D) does not smear over a blurred one behind it: a tap counts as far as its own blur reaches
		float w = clamp(blur_radius(log_depth(pixel + ivec2(off)), focus, size) / max(length(off), 0.5), 0.0, 1.0);
		vec2 there = at + off / size;
		if ((p.options & 128u) == 0u) there = p.source.xy + p.source.zw * there; // (what FSR enlarged is the picture in the window)
		sum += textureLod(now, there, 0.0).rgb * w;
		weight += w;
	}
	return sum / weight;
}

// The picture at the size it has in the window, with the effects; alpha 0 where the game's 2D (text, menus) lies over it
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w || id.y >= p.h) return;
	vec2 at = (vec2(id) + 0.5) / vec2(p.w, p.h);
	float scene = marked(0u, ivec2(floor(p.native.xy + p.native.zw * at))) ? 0.0 : 1.0;
	vec2 uv = p.source.xy + p.source.zw * at;
	vec2 step = p.source.zw / vec2(p.w, p.h);
	vec2 texels = step * vec2(textureSize(now, 0));
	vec3 c;
	if ((p.options & 128u) != 0u)
		c = sharpened(ivec2(id));
	else if ((p.options & 16u) != 0u && scene > 0.5 && max(texels.x, texels.y) > 1.0625) // drawn bigger than the window: the 3D from four places of the pixel, the 2D stays crisp
	{
		c = textureLod(now, uv + step * vec2(-0.25, -0.25), 0.0).rgb + textureLod(now, uv + step * vec2(0.25, -0.25), 0.0).rgb;
		c = (c + textureLod(now, uv + step * vec2(-0.25, 0.25), 0.0).rgb + textureLod(now, uv + step * vec2(0.25, 0.25), 0.0).rgb) * 0.25;
	}
	else
		c = textureLod(now, uv, 0.0).rgb;
	if ((p.options & 7u) != 0u)
	{
		vec2 size = picture_size();
		ivec2 pixel = ivec2(at * size);
		float d = log_depth(pixel);
		if ((p.options & 2u) != 0u) c = depth_of_field(at, pixel, size, d, c);
		if (d != kSky && !depth_masked(d))
		{
			if ((p.options & 1u) != 0u) c *= ambient(pixel, size, d);
			if ((p.options & 4u) != 0u) c *= directional_lighting(at, pixel, size, d);
		}
	}
	imageStore(target, ivec2(id), vec4(c, scene));
}
#endif

#ifdef PASS_focus
// Depth of field: the camera looks at what is around the middle of the picture, where the player stands. The rest is measured against the
// depth the whole view spans (top to bottom), so a close battle camera and a high field one blur alike.
float mean_depth(int xs, int xe, int ys, int ye, int step) // in 1/20ths of the picture
{
	ivec2 size = ivec2(picture_size());
	float sum = 0.0, n = 0.0;
	for (int y = ys; y <= ye; y++)
		for (int x = xs; x <= xe; x += step)
		{
			float d = log_depth(size * ivec2(x, y) / 20);
			if (d > -63.0 && !depth_masked(d)) { sum += d; n += 1.0; }
		}
	return n > 0.0 ? sum / n : kSky;
}
void main()
{
	if (gl_GlobalInvocationID.xy != uvec2(0u)) return;
	float top = mean_depth(4, 16, 1, 1, 3), bottom = mean_depth(4, 16, 18, 18, 3);
	flat_places[3u * kPlane] = floatBitsToUint(mean_depth(9, 11, 10, 11, 1));
	flat_places[3u * kPlane + 1u] = floatBitsToUint(top > -63.0 && bottom > -63.0 ? max(abs(bottom - top), 0.15) : 0.5);
}
#endif

#ifdef PASS_reduce1
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w1 || id.y >= p.h1) return;
	float s = 0.0;
	for (uint y = 0u; y < 4u; y++)
		for (uint x = 0u; x < 4u; x++)
			s += luma(texelFetch(now, ivec2(min(id * 4u + uvec2(x, y), uvec2(p.w - 1u, p.h - 1u))), 0).rgb);
	cur1[id.y * p.w1 + id.x] = s / 16.0;
}
#endif

#ifdef PASS_reduce2
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w2 || id.y >= p.h2) return;
	float s = 0.0;
	for (uint y = 0u; y < 2u; y++)
		for (uint x = 0u; x < 2u; x++)
		{
			uvec2 q = min(id * 2u + uvec2(x, y), uvec2(p.w1 - 1u, p.h1 - 1u));
			s += cur1[q.y * p.w1 + q.x];
		}
	cur2[id.y * p.w2 + id.x] = s / 4.0;
}
#endif

#ifdef PASS_search2
uint at2(ivec2 q)
{
	ivec2 c = clamp(q, ivec2(0), ivec2(int(p.w2) - 1, int(p.h2) - 1));
	return uint(c.y) * p.w2 + uint(c.x);
}
// the match of this picture at q with the last one shifted by d (1/8 size, whole places)
float cost2(ivec2 q, ivec2 d)
{
	float s = 0.0;
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
			s += abs(prev2[at2(q + ivec2(x, y) + d)] - cur2[at2(q + ivec2(x, y))]);
	return s / 9.0;
}
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w2 || id.y >= p.h2) return;
	ivec2 q = ivec2(id);
	vec3 best = vec3(0.0, 0.0, cost2(q, ivec2(0)));
	for (int y = -6; y <= 6; y++)
		for (int x = -6; x <= 6; x++)
		{
			float c = cost2(q, ivec2(x, y)) + 0.002 * length(vec2(x, y));
			if (c < best.z) best = vec3(float(x), float(y), c);
		}
	motion2[id.y * p.w2 + id.x] = vec4(best, 0.0);
}
#endif

#if defined(PASS_refine1) || defined(PASS_smooth1)
// bilinear, at 1/4 size
float prev1_at(vec2 q)
{
	vec2 c = clamp(q, vec2(0.0), vec2(float(p.w1 - 1u), float(p.h1 - 1u)));
	uvec2 i = uvec2(c);
	vec2 f = c - floor(c);
	uvec2 j = min(i + 1u, uvec2(p.w1 - 1u, p.h1 - 1u));
	return mix(mix(prev1[i.y * p.w1 + i.x], prev1[i.y * p.w1 + j.x], f.x), mix(prev1[j.y * p.w1 + i.x], prev1[j.y * p.w1 + j.x], f.x), f.y);
}
float cur1_at(vec2 q)
{
	vec2 c = clamp(q, vec2(0.0), vec2(float(p.w1 - 1u), float(p.h1 - 1u)));
	uvec2 i = uvec2(c);
	vec2 f = c - floor(c);
	uvec2 j = min(i + 1u, uvec2(p.w1 - 1u, p.h1 - 1u));
	return mix(mix(cur1[i.y * p.w1 + i.x], cur1[i.y * p.w1 + j.x], f.x), mix(cur1[j.y * p.w1 + i.x], cur1[j.y * p.w1 + j.x], f.x), f.y);
}
// the symmetric match at 1/4 size: the last picture at q + d/2, this one at q - d/2
float cost1(vec2 q, vec2 d)
{
	float s = 0.0;
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			vec2 o = q + vec2(float(x), float(y));
			s += abs(prev1_at(o + d * 0.5) - cur1_at(o - d * 0.5));
		}
	return s / 9.0 + 0.0015 * length(d); // a little in favour of less movement (flat areas match anything)
}
#endif

#ifdef PASS_refine1
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w1 || id.y >= p.h1) return;
	vec2 q = vec2(id);
	ivec2 cell = ivec2(id / 2u);
	vec3 best = vec3(0.0, 0.0, cost1(q, vec2(0.0)));
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			ivec2 c = clamp(cell + ivec2(x, y), ivec2(0), ivec2(int(p.w2) - 1, int(p.h2) - 1));
			vec2 d = motion2[uint(c.y) * p.w2 + uint(c.x)].xy * 2.0;
			float k = cost1(q, d);
			if (k < best.z) best = vec3(d, k);
		}
	for (int n = 0; n < 2; n++)
	{
		float s = n == 0 ? 1.0 : 0.5;
		vec2 centre = best.xy;
		for (int y = -1; y <= 1; y++)
			for (int x = -1; x <= 1; x++)
			{
				if (x == 0 && y == 0) continue;
				vec2 d = centre + vec2(float(x), float(y)) * s;
				float k = cost1(q, d);
				if (k < best.z) best = vec3(d, k);
			}
	}
	motion1[id.y * p.w1 + id.x] = vec4(best, 0.0);
}
#endif

#ifdef PASS_smooth1
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w1 || id.y >= p.h1) return;
	vec2 q = vec2(id);
	vec4 own = motion1[id.y * p.w1 + id.x];
	vec3 best = vec3(own.xy, own.z * 0.97);
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			if (x == 0 && y == 0) continue;
			ivec2 c = clamp(ivec2(id) + ivec2(x, y), ivec2(0), ivec2(int(p.w1) - 1, int(p.h1) - 1));
			vec2 d = motion1[uint(c.y) * p.w1 + uint(c.x)].xy;
			float k = cost1(q, d);
			if (k < best.z) best = vec3(d, k);
		}
	motion[id.y * p.w1 + id.x] = vec4(best, 0.0);
}
#endif

#ifdef PASS_between
// Smooth motion: the picture at the time t between two shown ones, both moved along the motion between them and blended; where the match is poor or
// the two disagree, the nearer one as it is (no smear)
vec4 motion_at(vec2 q)
{
	vec2 c = clamp(q, vec2(0.0), vec2(float(p.w1 - 1u), float(p.h1 - 1u)));
	uvec2 i = uvec2(c);
	vec2 f = c - floor(c);
	uvec2 j = min(i + 1u, uvec2(p.w1 - 1u, p.h1 - 1u));
	return mix(mix(motion[i.y * p.w1 + i.x], motion[i.y * p.w1 + j.x], f.x), mix(motion[j.y * p.w1 + i.x], motion[j.y * p.w1 + j.x], f.x), f.y);
}
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w || id.y >= p.h) return;
	vec2 size = vec2(p.w, p.h);
	vec2 x = vec2(id) + 0.5;
	vec4 m = motion_at(x / 4.0 - 0.5);
	vec2 d = m.xy * 4.0; // window pixels
	vec3 a = textureLod(last, (x + p.t * d) / size, 0.0).rgb;
	vec3 b = textureLod(now, (x - (1.0 - p.t) * d) / size, 0.0).rgb;
	vec3 near = p.t >= 0.5 ? textureLod(now, x / size, 0.0).rgb : textureLod(last, x / size, 0.0).rgb;
	float poor = max(smoothstep(0.035, 0.1, m.z), smoothstep(0.12, 0.35, length(a - b)));
	imageStore(target, ivec2(id), vec4(mix(mix(a, b, p.t), near, poor), 1.0));
}
#endif

#ifdef PASS_refine
// The search's shifts belong to the places half way between the two pictures: from a place of this one, half a shift further on
vec2 motion_near(vec2 q)
{
	uvec2 c = uvec2(clamp(round(q), vec2(0.0), vec2(float(p.w1 - 1u), float(p.h1 - 1u))));
	return motion[c.y * p.w1 + c.x].xy;
}
const float EDGE_STILL = 0.4;
float patch_now[16];
// Every second pixel, each other row and column one further: a hard edge would pass between the reads of a straight grid unseen
vec2 place(uint i) { return vec2(float(i & 3u), float(i >> 2u)) * 2.0 - 3.0 + vec2(float((i >> 2u) & 1u), float(i & 1u)); }
vec2 centre;
// how badly the last picture, d pixels away, matches this one over the 8 x 8 pixels around the cell. The two were drawn a part of a pixel off
// their places on purpose (p.off); d is the movement without it. Each is read half of that away: read between its pixels a picture gets softer, and
// with only one of them softer hard edges would never match.
float cost(vec2 d)
{
	vec2 size = vec2(p.w, p.h);
	float s = 0.0;
	for (uint i = 0u; i < 16u; i++)
	{
		vec2 o = place(i);
		s += abs(luma(textureLod(last, (centre + o + d + p.off * 0.5) / size, 0.0).rgb) - patch_now[i]);
	}
	return s / 16.0;
}
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w1 || id.y >= p.h1) return;
	centre = vec2(id * 4u) + 2.5;
	for (uint i = 0u; i < 16u; i++)
	{
		patch_now[i] = luma(textureLod(now, (centre + place(i) - p.off * 0.5) / vec2(p.w, p.h), 0.0).rgb);
	}
	vec2 q = vec2(id);
	float still = cost(vec2(0.0));
	vec3 best = vec3(0.0, 0.0, still);
	vec2 own = motion_near(q);
	vec2 tries[6] = vec2[6](own, motion_near(q + own * 0.5), motion_near(q + vec2(2.0, 0.0)), motion_near(q - vec2(2.0, 0.0)),
		motion_near(q + vec2(0.0, 2.0)), motion_near(q - vec2(0.0, 2.0)));
	for (int i = 0; i < 6; i++)
	{
		vec2 d = tries[i] * 4.0 - p.off;
		float k = cost(d);
		if (k < best.z) best = vec3(d, k);
	}
	// a hard edge drawn a part of a pixel off has its steps in other places: up to so much of a difference is the edge's own, not a movement
	float across = 0.0, down = 0.0;
	for (uint i = 0u; i < 16u; i++)
	{
		if ((i & 3u) != 3u) across += abs(patch_now[i + 1u] - patch_now[i]);
		if (i < 12u) down += abs(patch_now[i + 4u] - patch_now[i]);
	}
	float edge = EDGE_STILL * max(across, down) / 24.0; // for one pixel (the reads are two apart, 12 pairs)
	// what stands still stays exactly still: noise and shimmer must not make it creep
	if (still > best.z * 1.15 + 0.002 + edge || still > 0.012 + edge)
	{
		for (float s = 1.0; s > 0.2; s *= 0.5)
		{
			vec2 source = best.xy;
			for (int y = -1; y <= 1; y++)
				for (int x = -1; x <= 1; x++)
				{
					if (x == 0 && y == 0) continue;
					vec2 d = source + vec2(float(x), float(y)) * s;
					float k = cost(d);
					if (k < best.z) best = vec3(d, k);
				}
		}
	}
	else
		best = vec3(0.0, 0.0, still);
	exact_motion[id.y * p.w1 + id.x] = vec4(best, 0.0);
}
#endif

#ifdef PASS_resolve
// here `last` is what this pass made of the last picture
// brightness and two colour differences: a range of colours is a tight box in it
vec3 to_ycocg(vec3 c) { return vec3(dot(c, vec3(0.25, 0.5, 0.25)), 0.5 * (c.r - c.b), dot(c, vec3(-0.25, 0.5, -0.25))); }
vec3 from_ycocg(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// Catmull-Rom from five blended reads: a plain blend would soften the history a little more every frame
vec4 history_at(vec2 pos)
{
	vec2 size = vec2(p.w, p.h);
	vec2 c = floor(pos - 0.5) + 0.5;
	vec2 f = pos - c;
	vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3 = f * f * (-0.5 + 0.5 * f);
	vec2 w12 = w1 + w2;
	vec2 t0 = (c - 1.0) / size;
	vec2 t3 = (c + 2.0) / size;
	vec2 t12 = (c + w2 / w12) / size;
	float a = w12.x * w0.y;
	float b = w0.x * w12.y;
	float m = w12.x * w12.y;
	float d = w3.x * w12.y;
	float e = w12.x * w3.y;
	vec4 s = textureLod(last, vec2(t12.x, t0.y), 0.0) * a;
	s += textureLod(last, vec2(t0.x, t12.y), 0.0) * b;
	s += textureLod(last, t12, 0.0) * m;
	s += textureLod(last, vec2(t3.x, t12.y), 0.0) * d;
	s += textureLod(last, vec2(t12.x, t3.y), 0.0) * e;
	return s / (a + b + m + d + e);
}

vec4 blended(ivec2 q)
{
	vec2 at = vec2(q) + 0.5;
	vec2 size = vec2(p.w, p.h);
	vec4 c = texelFetch(now, q, 0);
	if (p.have_last < 0.5 || c.a < 0.5) return c; // no history yet, or 2D: as it is

	// the shift of the neighbouring cell that fits best: a moving thing's edge moves with it, not with the background
	vec2 cell = at / 4.0 - 0.5;
	vec4 m = vec4(0.0, 0.0, 1.0e9, 0.0);
	for (uint i = 0u; i < 4u; i++)
	{
		uvec2 k = uvec2(clamp(floor(cell) + vec2(float(i & 1u), float(i >> 1u)), vec2(0.0), vec2(float(p.w1 - 1u), float(p.h1 - 1u))));
		vec4 e = exact_motion[k.y * p.w1 + k.x];
		if (e.z < m.z) m = e;
	}
	vec2 source = at + m.xy;
	if (any(lessThan(source, vec2(0.0))) || any(greaterThan(source, size))) return c; // it was outside the picture

	// the colours around this place now: history outside them is of something no longer there
	vec3 here = to_ycocg(c.rgb);
	vec3 sum = here, squares = here * here, low = here, high = here;
	float n = 1.0;
	vec2 far = max(p.grain, vec2(1.0)); // a pixel of the game's picture, where that is bigger than one of the window
	for (int y = -1; y <= 1; y++)
		for (int x = -1; x <= 1; x++)
		{
			if (x == 0 && y == 0) continue;
			vec4 t = texelFetch(now, clamp(q + ivec2(round(vec2(x, y) * far)), ivec2(0), ivec2(int(p.w) - 1, int(p.h) - 1)), 0);
			if (t.a < 0.5) continue;
			vec3 k = to_ycocg(t.rgb);
			sum += k;
			squares += k * k;
			low = min(low, k);
			high = max(high, k);
			n += 1.0;
		}
	vec3 mean = sum / n;
	vec3 spread = sqrt(max(squares / n - mean * mean, vec3(0.0))) * 1.25;
	if (m.x == 0.0 && m.y == 0.0) spread = high - low; // standing still: a hard edge needs all of them, or it would flicker with the picture's shifts
	vec3 box_low = max(low, mean - spread);
	vec3 box_high = min(high, mean + spread);
	vec4 h = history_at(source);
	if (h.a < 0.6) return c; // 2D was here in the last picture
	vec3 old = to_ycocg(h.rgb);
	// towards the middle of the colours until it is among them
	vec3 middle = 0.5 * (box_low + box_high);
	vec3 reach = 0.5 * (box_high - box_low) + 0.0015;
	vec3 off = old - middle;
	float over = max(max(abs(off.x) / reach.x, abs(off.y) / reach.y), abs(off.z) / reach.z);
	vec3 kept = middle + off / max(over, 1.0);

	// how much of the past stays: most while it fits, less with fast movement (the match is less sure), none after a cut
	float stay = mix(0.9, 0.78, clamp(length(m.xy) / 24.0, 0.0, 1.0));
	stay *= 1.0 - 0.5 * smoothstep(1.0, 4.0, over);
	stay *= 1.0 - smoothstep(0.03, 0.09, m.z);
	return vec4(clamp(from_ycocg(mix(here, kept, stay)), vec3(0.0), vec3(1.0)), 1.0);
}
void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	if (id.x >= p.w || id.y >= p.h) return;
	imageStore(target, ivec2(id), blended(ivec2(id)));
}
#endif
)";

} // namespace ps2_taa

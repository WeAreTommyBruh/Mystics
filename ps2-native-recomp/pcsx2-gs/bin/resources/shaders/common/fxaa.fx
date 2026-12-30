// Part of ps2-native-recomp, GPL-3.0-or-later. Not PCSX2's file of this name (its terms are unclear, CHANGES.txt).
// Smooths the stairs of slanted edges in the finished picture: edge_aa and edge_tail of runtime/src/gs/gpu/blit.wgsl, the usual renderer's
// "smooth edges", at the picture's own size. Flat places and edges that run straight up or across stay as they are.

#ifdef FXAA_HLSL
Texture2D Texture : register(t0);
SamplerState TextureSampler : register(s0);
#define vec2 float2
#define vec3 float3
#define vec4 float4
vec3 scene(vec2 uv) { return Texture.SampleLevel(TextureSampler, uv, 0.0f).rgb; }
#else
layout(set = 0, binding = 0) uniform sampler2D samp0;
layout(location = 0) in vec2 v_tex;
layout(location = 0) out vec4 o_col0;
vec3 scene(vec2 uv) { return textureLod(samp0, uv, 0.0).rgb; }
#endif

#define EDGE_SLANT 0.04
#define EDGE_REACH 6.0

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// uv: the place in the picture, whose own pixels can be bigger than the ones drawn to; texel: one pixel of the picture
vec3 smooth_edges(vec2 uv, vec2 texel)
{
	vec2 q = (floor(uv / texel) + 0.5) * texel;
	vec3 center = scene(q);
	float m = luma(center);
	float nw = luma(scene(q + vec2(-texel.x, -texel.y)));
	float ne = luma(scene(q + vec2(texel.x, -texel.y)));
	float sw = luma(scene(q + vec2(-texel.x, texel.y)));
	float se = luma(scene(q + texel));
	float low = min(m, min(min(nw, ne), min(sw, se)));
	float high = max(m, max(max(nw, ne), max(sw, se)));
	if (high - low < max(0.0312, high * 0.125))
		return center;
	vec2 direction = vec2(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
	float reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
	float ax = abs(direction.x);
	float ay = abs(direction.y);
	float smaller = min(ax, ay);
	if (smaller < max(max(ax, ay) * EDGE_SLANT, reduce))
		return center;
	direction = clamp(direction / (smaller + reduce), vec2(-EDGE_REACH, -EDGE_REACH), vec2(EDGE_REACH, EDGE_REACH)) * texel;
	vec3 a = 0.5 * (scene(uv - direction / 6.0) + scene(uv + direction / 6.0));
	vec3 b = a * 0.5 + 0.25 * (scene(uv - direction * 0.5) + scene(uv + direction * 0.5));
	float lb = luma(b);
	return (lb < low || lb > high) ? a : b;
}

#ifdef FXAA_HLSL
struct PS_INPUT
{
	float4 p : SV_Position;
	float2 t : TEXCOORD0;
};
float4 main(PS_INPUT input) : SV_Target0
{
	float2 size;
	Texture.GetDimensions(size.x, size.y);
	return float4(smooth_edges(input.t, 1.0 / size), 1.0);
}
#else
void main() { o_col0 = vec4(smooth_edges(v_tex, 1.0 / vec2(textureSize(samp0, 0))), 1.0); }
#endif

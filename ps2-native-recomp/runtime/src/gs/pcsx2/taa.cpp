// Part of ps2-native-recomp, GPL-3.0-or-later.
// Temporal anti-aliasing for PCSX2's renderer (Settings > Graphics > Anti-aliasing: TAA): the painter's (runtime/src/gs/gpu/taa.inc and gpu.cpp
// jitter), with Vulkan compute passes. Three parts:
//   shapes()  the 3D of every picture is drawn a part of a window pixel off, each time elsewhere; the places of the 2D are noted
//   shown()   the picture at the window's size is blended with what was made of the last one, moved along the motion found between the two
//   again()   the same picture once more
//   between() Smooth motion (GAME_PATCHES.md W6): a picture between the last two shown, for a screen faster than the game
// The past is dropped as a whole when the size changes, and place by place where the match is poor (a camera cut, a new scene, a thing coming out
// from behind another), so nothing has to tell it about cuts.
//
// Ambient occlusion, depth of field and real-time lighting (GAME_PATCHES.md W7, W8) are done in the first of those passes, alone or before the blending. They need
// the depth of the scene in the picture shown. Both frame buffers share one depth buffer, so it is copied before the next picture draws over it.
// The 2D mostly writes no depth, so the depth does not tell it: a pixel is 2D where a 2D shape was drawn (a bit for each pixel of the GS) and the
// picture is not what it was before the first of them (a copy): the see-through places of a letter or a pointer are still the scene. Water is
// found the same way. What was drawn without a depth test, and 2D from before the 3D, is left out as a whole.
//
// FSR 1 (AMD FidelityFX Super Resolution 1) enlarges a picture that is drawn smaller than the window: `enlarge` is its first pass (EASU), and `take`
// does the second (RCAS, the sharpening) as it reads the result, before the effects and the blending.
#include "ps2_taa.h"

#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSVertex.h"
#ifdef ENABLE_VULKAN
#include "GS/Renderers/HW/GSTextureCache.h"
#include "GS/Renderers/Vulkan/GSDeviceVK.h"
#include "GS/Renderers/Vulkan/VKBuilders.h"
#include "GS/Renderers/Vulkan/VKShaderCache.h"
#include "gs/pcsx2/taa_glsl.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

extern bool g_ps2_rows_twice; // shim.cpp

namespace ps2_taa {

bool g_on = false;
std::uint32_t g_effects = 0;
bool g_fsr = false;
std::uint32_t g_between = 0;
float g_shift_x = 0.0f, g_shift_y = 0.0f;

namespace {

// ---- Where the picture's 2D is, and how far off its 3D was drawn ----

constexpr int kWide = 1024, kHigh = 512; // one bit for each of the GS's pixels: 64 KB, what one vkCmdUpdateBuffer takes

enum Plane
{
	flat,  // 2D
	water,
	bare,  // nothing for the effects here, whatever the picture has
	kPlanes
};
using Bits = std::uint32_t[kHigh][kWide / 32];

// A frame buffer that was shown: the game draws the next picture into one while the other is on the screen
struct Buffer
{
	std::uint32_t block = ~0u, blocks = 0;
	float x = 0.0f, y = 0.0f; // the shift of its 3D, window pixels
	bool begun = false;       // drawn into since it was shown
	bool any[kPlanes] = {};   // a bit is set
	// for the effects
	bool scene = false;                       // it has 3D
	bool depth_new = false, has_depth = false; // the 3D's depth is still to be copied; is in `depth`
	bool has_before[2] = {};
	std::uint32_t width = 0, depth_block = ~0u, depth_format = 0;
	GSTexture* depth = nullptr;               // copies, kept from picture to picture
	GSTexture* before[2] = {};                // the picture before its first 2D, before its first water
	Bits bits[kPlanes] = {};
};
Buffer g_buffers[2];
int g_newest = 0;
Buffer* g_last_drawn = nullptr; // whose 3D the depth buffer holds
std::uint32_t g_place = 0;
float g_now_x = 0.0f, g_now_y = 0.0f;   // window pixels
float g_unit_x = 0.0f, g_unit_y = 0.0f; // the GS's pixels in one of the window's

float halton(std::uint32_t i, std::uint32_t base)
{
	float f = 1.0f, r = 0.0f;
	for (; i; i /= base)
		r += (f /= static_cast<float>(base)) * static_cast<float>(i % base);
	return r;
}

Buffer* buffer_of(std::uint32_t block)
{
	for (Buffer& b : g_buffers)
		if (b.block == block)
			return &b;
	return nullptr;
}

// A new picture in it. The bits stay: the game clears the picture with a shape (mark_all), or draws over what is there.
void begin(Buffer& b)
{
	b.begun = true;
	b.scene = b.depth_new = b.has_depth = b.has_before[0] = b.has_before[1] = false;
}

void drop_copies(Buffer& b)
{
	for (GSTexture** t : {&b.depth, &b.before[0], &b.before[1]})
	{
		if (*t && g_gs_device)
			g_gs_device->Recycle(*t);
		*t = nullptr;
	}
	b.has_depth = b.has_before[0] = b.has_before[1] = false;
}

void reset(Buffer& b)
{
	drop_copies(b);
	b = {};
	if (g_last_drawn == &b)
		g_last_drawn = nullptr;
}

// what is drawn in the frame or depth buffer at this place, as it is now
bool copy(GSTexture*& to, std::uint32_t block, std::uint32_t width, bool depth)
{
#ifdef ENABLE_VULKAN
	GSTextureCache::Target* const t = g_texture_cache ? g_texture_cache->GetExactTarget(block, width, depth ? GSTextureCache::DepthStencil : GSTextureCache::RenderTarget, 0) : nullptr;
	GSTexture* const from = t && t->m_TEX0.TBP0 == block && t->GetScale() == GSConfig.UpscaleMultiplier ? t->GetTexture() : nullptr;
	if (!from)
		return false;
	if (to && (to->GetWidth() != from->GetWidth() || to->GetHeight() != from->GetHeight() || to->GetFormat() != from->GetFormat()))
	{
		g_gs_device->Recycle(to);
		to = nullptr;
	}
	if (!to)
		to = g_gs_device->CreateCompatible(from, false);
	if (!to)
		return false;
	g_gs_device->CopyRect(from, to, GSVector4i(0, 0, from->GetWidth(), from->GetHeight()), 0, 0);
	return true;
#else
	return false;
#endif
}

void keep_depth(Buffer& b)
{
	b.has_depth = copy(b.depth, b.depth_block, b.width, true);
	b.depth_new = false;
}

// the pixels from x0 up to x1 of a row, x1 not included
void mark_row(Bits& to, int y, int x0, int x1, bool set)
{
	for (int x = x0; x < x1;)
	{
		const int n = std::min(32 - (x & 31), x1 - x);
		const std::uint32_t bits = (n == 32 ? ~0u : (1u << n) - 1) << (x & 31);
		std::uint32_t& word = to[y][x >> 5];
		word = set ? word | bits : word & ~bits;
		x += n;
	}
}

void mark_all(Buffer& b, Plane plane, bool set)
{
	if (set || b.any[plane])
		std::memset(b.bits[plane], set ? 0xFF : 0, sizeof(Bits));
	b.any[plane] = set;
}

struct Point
{
	float x, y;
};

void mark_triangle(Bits& to, const Point (&v)[3], const Shapes& s, bool set)
{
	const auto low = [](float a, float c, float d) { return std::min(a, std::min(c, d)); };
	const auto high = [](float a, float c, float d) { return std::max(a, std::max(c, d)); };
	const int top = std::max(s.top, static_cast<int>(std::floor(low(v[0].y, v[1].y, v[2].y))));
	const int bottom = std::min(s.bottom, static_cast<int>(std::ceil(high(v[0].y, v[1].y, v[2].y))));
	for (int y = top; y < bottom; y++)
	{
		// the part of each edge that lies in this row
		float left = 1e9f, right = -1e9f;
		const float y0 = static_cast<float>(y), y1 = y0 + 1.0f;
		for (int i = 0; i < 3; i++)
		{
			Point a = v[i], c = v[(i + 1) % 3];
			if (a.y > c.y)
				std::swap(a, c);
			if (c.y < y0 || a.y > y1)
				continue;
			const float slope = c.y > a.y ? (c.x - a.x) / (c.y - a.y) : 0.0f;
			const float xa = a.y < y0 ? a.x + (y0 - a.y) * slope : a.x, xc = c.y > y1 ? a.x + (y1 - a.y) * slope : c.x;
			left = std::min(left, std::min(xa, xc));
			right = std::max(right, std::max(xa, xc));
		}
		if (left <= right)
			mark_row(to, y, std::max(s.left, static_cast<int>(std::floor(left))), std::min(s.right, static_cast<int>(std::ceil(right))), set);
	}
}

void mark(Buffer& b, Plane plane, const Shapes& s, bool set)
{
	Bits& to = b.bits[plane];
	const auto point = [&](std::uint32_t i) {
		const GSVertex& v = s.vertices[s.indices[i]];
		return Point{static_cast<float>(static_cast<int>(v.XYZ.X) - s.offset_x) / 16.0f, static_cast<float>(static_cast<int>(v.XYZ.Y) - s.offset_y) / 16.0f};
	};
	if (s.sprites)
	{
		for (std::uint32_t i = 0; i + 1 < s.count; i += 2)
		{
			const Point a = point(i), c = point(i + 1);
			const int x0 = std::max(s.left, static_cast<int>(std::floor(std::min(a.x, c.x)))), x1 = std::min(s.right, static_cast<int>(std::ceil(std::max(a.x, c.x))));
			const int y0 = std::max(s.top, static_cast<int>(std::floor(std::min(a.y, c.y)))), y1 = std::min(s.bottom, static_cast<int>(std::ceil(std::max(a.y, c.y))));
			for (int y = y0; y < y1; y++)
				mark_row(to, y, x0, x1, set);
		}
	}
	else
	{
		for (std::uint32_t i = 0; i + 2 < s.count; i += 3)
			mark_triangle(to, {point(i), point(i + 1), point(i + 2)}, s, set);
	}
	b.any[plane] |= set;
}

} // namespace

// 3D: triangles with perspective, or at least a depth of their own at each corner (the shadows under Legaia 2's characters are in screen
// coordinates), and a real depth test. The 2D stays in place, also where it is drawn as triangles with a depth test but no perspective (Q 1 at every
// corner: the AP gauges in battle).
void shapes(const Shapes& in)
{
	g_shift_x = g_shift_y = 0.0f;
	if (!watching() || !in.count)
		return;
	if (g_effects && g_last_drawn && g_last_drawn->depth_new && g_last_drawn->block != in.block &&
		((in.writes_depth && in.depth_block == g_last_drawn->depth_block) || in.block == g_last_drawn->depth_block))
		keep_depth(*g_last_drawn); // the next picture is about to draw over it
	if (!in.writes_colour)
		return;
	Buffer* const b = buffer_of(in.block);
	if (b && !b->begun)
	{ // a new picture: the 3D's next place
		begin(*b);
		g_place = g_place % 8 + 1;
		g_now_x = g_on ? halton(g_place, 2) - 0.5f : 0.0f;
		g_now_y = g_on ? halton(g_place, 3) - 0.5f : 0.0f;
		b->x = b->y = 0.0f;
	}
	const auto corner = [&](std::uint32_t i) -> const GSVertex& { return in.vertices[in.indices[i]]; };
	// (2D has no fog; a glow in the world is added on, tested for depth and placed as 3D is)
	bool plain = !in.fog && !(in.blended && in.adds && in.depth_test && !in.writes_depth && !in.screen_coordinates);
	if (plain && !in.screen_coordinates)
	{
		for (std::uint32_t i = 0; i < in.count && plain; i++)
			plain = corner(i).RGBAQ.Q == 1.0f;
	}
	if (in.triangles)
	{
		for (std::uint32_t i = 0; i + 2 < in.count && plain; i += 3)
			plain = corner(i).XYZ.Z == corner(i + 1).XYZ.Z && corner(i).XYZ.Z == corner(i + 2).XYZ.Z;
	}
	Shapes s = in;
	s.left = std::max(s.left, 0);
	s.top = std::max(s.top, 0);
	s.right = std::min(s.right, kWide);
	s.bottom = std::min(s.bottom, kHigh);
	if (s.triangles && !plain && s.depth_test)
	{
		if (!b)
			return; // not a picture that is shown: nothing would know of its shift
		g_shift_x = g_now_x * g_unit_x;
		g_shift_y = g_now_y * g_unit_y;
		b->x = g_now_x;
		b->y = g_now_y;
		b->scene = true;
		if (s.writes_depth)
		{
			b->width = s.width;
			b->depth_block = s.depth_block;
			b->depth_format = s.depth_format;
			b->depth_new = true;
			g_last_drawn = b;
		}
		if (s.layered && g_effects)
		{
			if (!b->has_before[1])
				b->has_before[1] = copy(b->before[1], s.block, s.width, false);
			mark(*b, water, s, true);
		}
		else if (s.writes_depth)
		{ // it lies over what was drawn before
			for (const Plane plane : {flat, water, bare})
				if (b->any[plane])
					mark(*b, plane, s, false);
		}
		return;
	}
	// (a glow in the world, a sprite placed in 3D: neither moved nor noted)
	if (!b || !(s.sprites || s.triangles) || !(plain || !s.depth_test))
		return;
	bool whole = false;
	if (s.sprites && s.count == 2)
	{
		const GSVertex &v0 = corner(0), &v1 = corner(1);
		const float w = std::abs(static_cast<float>(v1.XYZ.X) - static_cast<float>(v0.XYZ.X)) / 16.0f, h = std::abs(static_cast<float>(v1.XYZ.Y) - static_cast<float>(v0.XYZ.Y)) / 16.0f;
		whole = w * 10.0f >= static_cast<float>(in.right - in.left) * 9.0f && h * 10.0f >= static_cast<float>(in.bottom - in.top) * 9.0f;
	}
	if (whole && s.blended)
		return; // over the whole picture: blended it is a fade or the game's own blur, plain colour clears the picture, a texture is a film or a drawing
	if (whole)
	{
		for (const Plane plane : {flat, water, bare})
			mark_all(*b, plane, s.textured && plane != water);
		if (!s.textured)
			b->scene = false;
		return;
	}
	if (g_effects)
	{
		if (plain && b->scene && !b->has_before[0])
			b->has_before[0] = copy(b->before[0], s.block, s.width, false);
		if (!plain || !b->has_before[0])
			mark(*b, bare, s, true);
	}
	mark(*b, flat, s, true);
}

void written(std::uint32_t block)
{
	if (!watching())
		return;
	for (Buffer& b : g_buffers)
		if (b.block != ~0u && block >= b.block && block < b.block + b.blocks && !b.begun)
			begin(b);
}

#ifdef ENABLE_VULKAN

// ---- The passes ----

namespace {

enum Pass
{
	enlarge,
	focus,
	take,
	reduce1,
	reduce2,
	search2,
	refine1,
	smooth1,
	refine,
	resolve,
	middle,
	kPasses
};
constexpr const char* kPassNames[kPasses] = {"enlarge", "focus", "take", "reduce1", "reduce2", "search2", "refine1", "smooth1", "refine", "resolve", "between"};

struct Params
{
	std::uint32_t w, h, w1, h1, w2, h2;
	float have_last;
	std::uint32_t options; // kFourReads and the effects
	float off[2], grain[2];
	float source[4], native[4];
	float scale;                 // of the GS's pixels
	std::uint32_t depth_format;  // its PSM, bit 8: the lines are shown twice
	float t;                     // of an in-between picture
};
static_assert(sizeof(Params) <= 128); // what every Vulkan driver has

enum : std::uint32_t
{
	kOcclusion = 1,
	kBlur = 2,         // depth of field
	kLighting = 4,
	kFourReads = 16,   // for the temporal anti-aliasing
	kBefore2D = 32,    // the copies are there
	kBeforeWater = 64,
	kEnlarged = 128,   // by FSR: `take` reads what `enlarge` made
	kRowsTwice = 256,  // the picture has every row twice
	kKept = 512,       // for Smooth motion, which needs the picture in a texture of its own
};
constexpr std::uint32_t kBindings = 16, kMemories = 9;

struct Memory
{
	VkBuffer buffer = VK_NULL_HANDLE;
	VmaAllocation allocation = VK_NULL_HANDLE;
};

struct Resources
{
	bool made = false, failed = false;
	VkDescriptorSetLayout set = VK_NULL_HANDLE;
	VkPipelineLayout layout = VK_NULL_HANDLE;
	VkPipeline pipelines[kPasses] = {};
	Memory flat;
	// sized to the picture in the window
	std::uint32_t w = 0, h = 0, w1 = 0, h1 = 0, w2 = 0, h2 = 0;
	std::unique_ptr<GSTextureVK> picture[2], result[2], enlarged; // enlarged: made at its first use
	Memory luma1[2], luma2[2], motion2, motion1, motion, exact;
	int now = 0;
	bool have_last = false;
	float last_x = 0.0f, last_y = 0.0f; // the shift of the last picture's 3D
	std::uint32_t last_block = ~0u, last_options = 0;
	bool have_picture = false; // of last_block and last_options, in `result` with the temporal anti-aliasing, else in `picture`
	// Smooth motion: its search is one of its own, on the pictures as they are shown (the anti-aliasing's is on the ones before it); made at its first use
	Memory shown1[2], shown2[2];
	std::unique_ptr<GSTextureVK> middle;
	bool have_shown = false, shown_on = false; // the brightness of the last picture is there; it was one with (without) temporal anti-aliasing
	enum { nothing, still, moving } motion_state = nothing; // between the last two pictures
	Params params = {};
} g_res;

// nothing of the past counts
void lose()
{
	g_res.have_last = g_res.have_picture = g_res.have_shown = false;
	g_res.motion_state = Resources::nothing;
}

GSDeviceVK& device() { return *GSDeviceVK::GetInstance(); }

bool make(Memory& m, VkDeviceSize size)
{
	const VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
	VmaAllocationCreateInfo ai = {};
	ai.usage = VMA_MEMORY_USAGE_GPU_ONLY;
	return vmaCreateBuffer(device().GetAllocator(), &bi, &ai, &m.buffer, &m.allocation, nullptr) == VK_SUCCESS;
}

void drop(Memory& m)
{
	if (m.buffer != VK_NULL_HANDLE)
		device().DeferBufferDestruction(m.buffer, m.allocation);
	m = {};
}

void release_sized()
{
	Resources& r = g_res;
	for (int i = 0; i < 2; i++)
	{
		r.picture[i].reset();
		r.result[i].reset();
		drop(r.luma1[i]);
		drop(r.luma2[i]);
		drop(r.shown1[i]);
		drop(r.shown2[i]);
	}
	r.enlarged.reset();
	r.middle.reset();
	for (Memory* m : {&r.motion2, &r.motion1, &r.motion, &r.exact})
		drop(*m);
	r.w = r.h = 0;
	lose();
}

bool make_pipelines()
{
	Resources& r = g_res;
	const VkDevice dev = device().GetDevice();
	Vulkan::DescriptorSetLayoutBuilder slb;
	slb.SetPushFlag();
	for (std::uint32_t i = 0; i < kBindings; i++)
		slb.AddBinding(i, i < 2 || i >= 3 + kMemories ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
	r.set = slb.Create(dev);
	if (r.set != VK_NULL_HANDLE)
	{
		Vulkan::PipelineLayoutBuilder plb;
		plb.AddPushConstants(VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Params));
		plb.AddDescriptorSet(r.set);
		r.layout = plb.Create(dev);
	}
	r.made = r.layout != VK_NULL_HANDLE && make(r.flat, sizeof g_buffers[0].bits + 16); // and two numbers `focus` finds
	for (int i = 0; i < kPasses && r.made; i++)
	{
		const std::string text = "#version 460 core\n#define PASS_" + std::string(kPassNames[i]) + " 1\n" + kShader;
		const VkShaderModule module = g_vulkan_shader_cache->GetComputeShader(text);
		if (module != VK_NULL_HANDLE)
		{
			Vulkan::ComputePipelineBuilder cpb;
			cpb.SetPipelineLayout(r.layout);
			cpb.SetShader(module, "main");
			r.pipelines[i] = cpb.Create(dev, g_vulkan_shader_cache->GetPipelineCache(true), false);
			vkDestroyShaderModule(dev, module, nullptr);
		}
		r.made = r.pipelines[i] != VK_NULL_HANDLE;
	}
	if (!r.made)
	{
		r.failed = true;
		std::fprintf(stderr, "[gs] temporal anti-aliasing and effects: their shaders could not be made; they stay off\n");
	}
	return r.made;
}

bool fit(std::uint32_t w, std::uint32_t h)
{
	Resources& r = g_res;
	if (w < 64 || h < 64 || w > device().GetMaxTextureSize() || h > device().GetMaxTextureSize())
		return false;
	if (r.failed || (!r.made && !make_pipelines()))
		return false;
	if (r.w == w && r.h == h)
		return true;
	release_sized();
	r.w1 = (w + 3) / 4;
	r.h1 = (h + 3) / 4;
	r.w2 = (r.w1 + 1) / 2;
	r.h2 = (r.h1 + 1) / 2;
	const VkDeviceSize n1 = VkDeviceSize{r.w1} * r.h1, n2 = VkDeviceSize{r.w2} * r.h2;
	bool ok = true;
	for (int i = 0; i < 2 && ok; i++)
	{
		r.picture[i] = GSTextureVK::Create(GSTexture::ShaderWriteTexture, GSTexture::Format::Color, static_cast<int>(w), static_cast<int>(h), 1);
		r.result[i] = GSTextureVK::Create(GSTexture::ShaderWriteTexture, GSTexture::Format::ColorHDR, static_cast<int>(w), static_cast<int>(h), 1); // 8 bits would stop the slow blend short of its goal
		ok = r.picture[i] && r.result[i] && make(r.luma1[i], n1 * 4) && make(r.luma2[i], n2 * 4);
	}
	ok = ok && make(r.motion2, n2 * 16) && make(r.motion1, n1 * 16) && make(r.motion, n1 * 16) && make(r.exact, n1 * 16);
	if (!ok)
	{
		release_sized();
		r.failed = true;
		std::fprintf(stderr, "[gs] temporal anti-aliasing and effects: not enough graphics memory; they stay off\n");
		return false;
	}
	r.w = w;
	r.h = h;
	std::fprintf(stderr, "[gs] temporal anti-aliasing and effects at %ux%u\n", w, h);
	return true;
}

bool fit_smooth()
{
	Resources& r = g_res;
	if (r.middle)
		return true;
	bool ok = true;
	for (int i = 0; i < 2 && ok; i++)
		ok = make(r.shown1[i], VkDeviceSize{r.w1} * r.h1 * 4) && make(r.shown2[i], VkDeviceSize{r.w2} * r.h2 * 4);
	if (ok)
		r.middle = GSTextureVK::Create(GSTexture::ShaderWriteTexture, GSTexture::Format::Color, static_cast<int>(r.w), static_cast<int>(r.h), 1);
	if (r.middle)
		return true;
	for (int i = 0; i < 2; i++)
	{
		drop(r.shown1[i]);
		drop(r.shown2[i]);
	}
	return false;
}

void wait_for(VkCommandBuffer cmd, VkPipelineStageFlags before, VkAccessFlags wrote)
{
	const VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, wrote, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
	vkCmdPipelineBarrier(cmd, before, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// scene: for `take`, the depth, the frame buffer as shown, and as it was before the 2D and before the water; smooth_motion: with its own brightness
void run(VkCommandBuffer cmd, Pass pass, const Params& p, GSTextureVK* now, GSTextureVK* last, GSTextureVK* target, std::uint32_t w, std::uint32_t h, GSTextureVK* const* scene = nullptr, bool smooth_motion = false)
{
	Resources& r = g_res;
	const int i = r.now;
	const VkSampler smooth = device().GetLinearSampler();
	const VkDescriptorImageInfo images[3] = {{smooth, now->GetView(), now->GetVkLayout()}, {smooth, last->GetView(), last->GetVkLayout()}, {VK_NULL_HANDLE, target->GetView(), target->GetVkLayout()}};
	const Memory *const one = smooth_motion ? r.shown1 : r.luma1, *const two = smooth_motion ? r.shown2 : r.luma2;
	const Memory* const memory[kMemories] = {&r.flat, &one[1 - i], &one[i], &two[1 - i], &two[i], &r.motion2, &r.motion1, &r.motion, &r.exact};
	VkDescriptorBufferInfo buffers[kMemories];
	VkDescriptorImageInfo scenes[4];
	VkWriteDescriptorSet writes[kBindings];
	std::uint32_t count = 0;
	const auto add = [&](std::uint32_t binding, VkDescriptorType type, const VkDescriptorImageInfo* image, const VkDescriptorBufferInfo* buffer) {
		writes[count++] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, binding, 0, 1, type, image, buffer, nullptr};
	};
	add(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[0], nullptr);
	add(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &images[1], nullptr);
	if (pass == enlarge || pass == take || pass == resolve || pass == middle)
		add(2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &images[2], nullptr);
	for (std::uint32_t k = 0; k < 4 && scene; k++)
	{
		scenes[k] = {device().GetPointSampler(), scene[k]->GetView(), scene[k]->GetVkLayout()};
		add(3 + kMemories + k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &scenes[k], nullptr);
	}
	for (std::uint32_t b = 0; b < kMemories; b++)
	{
		buffers[b] = {memory[b]->buffer, 0, VK_WHOLE_SIZE};
		add(3 + b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffers[b]);
	}
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, r.pipelines[pass]);
	vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, r.layout, 0, count, writes);
	vkCmdPushConstants(cmd, r.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
	vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
	wait_for(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
}

// PS2_PRESENT_DUMP=<folder> with PS2_PRESENT_DUMP_AT=<first>[:<count>]: these pictures (counted from the first with TAA, FSR or an effect) as the window
// gets them, present_<n>.ppm, with TAA before it, plain_<n>.ppm, and Smooth motion's k-th one before it, between<k>_<n>.ppm
void dump(GSTexture* texture, const char* name, std::uint32_t n)
{
	const int w = texture->GetWidth(), h = texture->GetHeight();
	GSTexture* const plain = g_gs_device->CreateRenderTarget(w, h, GSTexture::Format::Color, false);
	if (!plain)
		return;
	g_gs_device->StretchRect(texture, GSVector4(0.0f, 0.0f, 1.0f, 1.0f), plain, GSVector4(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h)), ShaderConvert::COPY, Nearest);
	const auto copy = g_gs_device->CreateDownloadTexture(static_cast<u32>(w), static_cast<u32>(h), GSTexture::Format::Color);
	const GSVector4i all(0, 0, w, h);
	if (copy)
	{
		copy->CopyFromTexture(all, plain, all, 0);
		copy->Flush();
		std::vector<std::uint32_t> pixels(static_cast<std::size_t>(w) * h);
		if (copy->ReadTexels(all, pixels.data(), static_cast<u32>(w) * 4))
		{
			const std::string path = std::string(std::getenv("PS2_PRESENT_DUMP")) + "/" + name + "_" + std::to_string(n) + ".ppm";
			if (std::FILE* f = std::fopen(path.c_str(), "wb"))
			{
				std::fprintf(f, "P6\n%d %d\n255\n", w, h);
				for (const std::uint32_t c : pixels)
				{
					const unsigned char rgb[3] = {static_cast<unsigned char>(c), static_cast<unsigned char>(c >> 8), static_cast<unsigned char>(c >> 16)};
					std::fwrite(rgb, 1, 3, f);
				}
				std::fclose(f);
			}
		}
	}
	g_gs_device->Recycle(plain);
}

std::uint32_t g_pictures = 0;

bool dump_this()
{
	static const char* const folder = std::getenv("PS2_PRESENT_DUMP");
	if (!folder) [[likely]]
		return false;
	static const std::uint32_t first = [] { const char* at = std::getenv("PS2_PRESENT_DUMP_AT"); return at ? static_cast<std::uint32_t>(std::atoi(at)) : 1u; }();
	static const std::uint32_t count = [] { const char* at = std::getenv("PS2_PRESENT_DUMP_AT"); at = at ? std::strchr(at, ':') : nullptr; return at ? static_cast<std::uint32_t>(std::atoi(at + 1)) : 1u; }();
	return g_pictures >= first && g_pictures < first + count;
}

void dump_wanted()
{
	const std::uint32_t n = ++g_pictures;
	if (!dump_this()) [[likely]]
		return;
	std::fprintf(stderr, "[gs] taa picture %u: its 3D is %.3f, %.3f window pixels off\n", n, static_cast<double>(g_res.last_x), static_cast<double>(g_res.last_y));
	dump((g_on ? g_res.result : g_res.picture)[g_res.now].get(), "present", n);
	if (g_on)
		dump(g_res.picture[g_res.now].get(), "plain", n);
}

// whole window pixels: half a pixel off would soften the result once more
GSVector4 whole(const GSVector4& window)
{
	const float x = std::floor(window.x + 0.5f), y = std::floor(window.y + 0.5f);
	return GSVector4(x, y, x + std::floor(window.z - window.x + 0.5f), y + std::floor(window.w - window.y + 0.5f));
}

} // namespace

bool possible() { return g_gs_device && g_gs_device->GetRenderAPI() == RenderAPI::Vulkan && !g_res.failed; }

GSTexture* shown(GSTexture* picture, const Picture& p, GSVector4& uv, GSVector4& window)
{
	Resources& r = g_res;
	const GSVector4 place = whole(window);
	const float w = place.z - place.x, h = place.w - place.y;
	if (!wanted() || !fit(static_cast<std::uint32_t>(std::max(w, 0.0f)), static_cast<std::uint32_t>(std::max(h, 0.0f))))
	{
		lose();
		g_unit_x = g_unit_y = 0.0f;
		return picture;
	}
	const GSVector4 size = p.from.zwxy() - p.from, part = p.to.zwxy() - p.to; // xy: how large
	if (!(size.x > 0.0f && size.y > 0.0f && part.x > 0.0f && part.y > 0.0f))
	{
		lose();
		return picture;
	}
	Buffer* b = buffer_of(p.block);
	if (!b)
	{ // a buffer not seen lately takes the place of the one shown longest ago
		b = &g_buffers[1 - g_newest];
		reset(*b);
		b->block = p.block;
		b->begun = true;
	}
	g_newest = static_cast<int>(b - g_buffers);
	b->blocks = p.blocks;
	// the frame buffer's place for a place in the window: through the part of the picture that is shown and the rectangle the buffer has in it
	const float per_x = size.x / part.x, per_y = size.y / part.y;
	const float native[4] = {p.from.x + (uv.x - p.to.x) * per_x, p.from.y + (uv.y - p.to.y) * per_y, (uv.z - uv.x) * per_x, (uv.w - uv.y) * per_y};
	g_unit_x = native[2] / w;
	g_unit_y = native[3] / h;

	// what the effects need of the scene in this picture
	std::uint32_t options = g_on ? kFourReads : 0;
	GSTextureVK* scene[4];
	std::fill(std::begin(scene), std::end(scene), static_cast<GSTextureVK*>(picture));
	if (g_effects && b->scene)
	{
		if (b->depth_new)
			keep_depth(*b);
		GSTextureCache::Target* const t = b->has_depth ? g_texture_cache->GetExactTarget(b->block, b->width, GSTextureCache::RenderTarget, 0) : nullptr;
		if (t && t->m_TEX0.TBP0 == b->block && t->GetTexture() && t->GetScale() == GSConfig.UpscaleMultiplier)
		{
			options |= g_effects;
			scene[0] = static_cast<GSTextureVK*>(b->depth);
			scene[1] = static_cast<GSTextureVK*>(t->GetTexture());
			for (int i = 0; i < 2; i++)
			{
				if (!b->has_before[i])
					continue;
				options |= i ? kBeforeWater : kBefore2D;
				scene[2 + i] = static_cast<GSTextureVK*>(b->before[i]);
			}
		}
	}
	if (!g_on)
		r.have_last = false;
	const GSVector4 source = uv;
	// FSR, as the painter does it: not for a picture that is clearly bigger than its place in the window
	if (g_fsr && (source.z - source.x) * picture->GetWidth() <= w + std::floor(w / 16.0f) && (source.w - source.y) * picture->GetHeight() <= h + std::floor(h / 16.0f))
	{
		if (!r.enlarged)
			r.enlarged = GSTextureVK::Create(GSTexture::ShaderWriteTexture, GSTexture::Format::Color, static_cast<int>(r.w), static_cast<int>(r.h), 1);
		if (r.enlarged)
			options |= kEnlarged | (g_ps2_rows_twice ? kRowsTwice : 0);
	}
	const bool smooth_motion = g_between && fit_smooth();
	if (smooth_motion)
		options |= kKept;
	else
		r.have_shown = false;
	r.motion_state = Resources::nothing;
	if (!options)
	{ // no temporal anti-aliasing, nothing to enlarge, no 3D in the picture and no Smooth motion
		b->begun = false;
		r.have_picture = false;
		return picture;
	}
	// (what is drawn is only followed for the temporal anti-aliasing and the effects)
	const bool same = watching() && r.have_picture && !b->begun && !p.fields && r.last_block == p.block && r.last_options == options;
	uv = GSVector4(0.0f, 0.0f, 1.0f, 1.0f);
	window = place;
	if (same)
	{
		if (smooth_motion)
			r.motion_state = Resources::still;
		return (g_on ? r.result : r.picture)[r.now].get();
	}
	r.now ^= 1;
	r.last_block = p.block;
	r.last_options = options;
	b->begun = false;

	GSDeviceVK& d = device();
	d.EndRenderPass();
	const VkCommandBuffer cmd = d.GetCurrentCommandBuffer();
	GSTextureVK* const from = static_cast<GSTextureVK*>(picture);
	GSTextureVK *const now = r.picture[r.now].get(), *const last = r.picture[1 - r.now].get(), *const made = r.result[r.now].get(), *const before = r.result[1 - r.now].get();
	for (GSTextureVK* t : {from, now, last, made, before, scene[0], scene[1], scene[2], scene[3]})
		t->SetUseFenceCounter(d.GetCurrentFenceCounter());
	for (GSTextureVK* t : {from, scene[0], scene[1], scene[2], scene[3]})
	{
		t->CommitClear();
		t->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
	}
	last->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
	before->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
	now->TransitionToLayout(cmd, GSTextureVK::Layout::ComputeReadWriteImage);
	made->TransitionToLayout(cmd, GSTextureVK::Layout::ComputeReadWriteImage);
	const VkMemoryBarrier upload = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT};
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &upload, 0, nullptr, 0, nullptr);
	for (int plane = 0; plane < (options & g_effects ? kPlanes : 1); plane++)
		vkCmdUpdateBuffer(cmd, r.flat.buffer, sizeof(Bits) * plane, sizeof(Bits), b->bits[plane]);
	wait_for(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);

	const auto grain = [](float unit) { return std::clamp(1.0f / std::max(unit * GSConfig.UpscaleMultiplier, 0.01f), 1.0f, 8.0f); };
	const Params q = {r.w, r.h, r.w1, r.h1, r.w2, r.h2, r.have_last ? 1.0f : 0.0f, options, {r.last_x - b->x, r.last_y - b->y}, {grain(g_unit_x), grain(g_unit_y)},
		{source.x, source.y, source.z - source.x, source.w - source.y}, {native[0], native[1], native[2], native[3]},
		GSConfig.UpscaleMultiplier, b->depth_format | (p.doubled ? 0x100u : 0u), 1.0f};
	r.last_x = b->x;
	r.last_y = b->y;
	GSTextureVK* read = from;
	if (options & kEnlarged)
	{
		read = r.enlarged.get();
		read->SetUseFenceCounter(d.GetCurrentFenceCounter());
		read->TransitionToLayout(cmd, GSTextureVK::Layout::ComputeReadWriteImage);
		run(cmd, enlarge, q, from, last, read, r.w, r.h);
		read->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
		wait_for(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);
		read->SetState(GSTexture::State::Dirty);
	}
	if (options & kBlur)
		run(cmd, focus, q, read, last, now, 1, 1, scene);
	run(cmd, take, q, read, last, now, r.w, r.h, scene);
	now->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
	wait_for(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);
	now->SetState(GSTexture::State::Dirty);
	r.have_picture = true;
	// as the last thing: the motion from the last picture shown to this one
	const auto done = [&](GSTextureVK* picture, GSTextureVK* old) {
		if (smooth_motion)
		{
			run(cmd, reduce1, q, picture, old, picture, r.w1, r.h1, nullptr, true);
			run(cmd, reduce2, q, picture, old, picture, r.w2, r.h2, nullptr, true);
			if (r.have_shown && r.shown_on == g_on)
			{
				run(cmd, search2, q, picture, old, picture, r.w2, r.h2, nullptr, true);
				run(cmd, refine1, q, picture, old, picture, r.w1, r.h1, nullptr, true);
				run(cmd, smooth1, q, picture, old, picture, r.w1, r.h1, nullptr, true);
				r.motion_state = Resources::moving;
			}
			r.params = q;
			r.have_shown = true;
			r.shown_on = g_on;
		}
		d.InvalidateCachedState();
		dump_wanted();
		return picture;
	};
	if (!g_on)
		return done(now, last);
	run(cmd, reduce1, q, now, last, made, r.w1, r.h1);
	run(cmd, reduce2, q, now, last, made, r.w2, r.h2);
	if (r.have_last)
	{
		run(cmd, search2, q, now, last, made, r.w2, r.h2);
		run(cmd, refine1, q, now, last, made, r.w1, r.h1);
		run(cmd, smooth1, q, now, last, made, r.w1, r.h1);
		run(cmd, refine, q, now, last, made, r.w1, r.h1);
	}
	run(cmd, resolve, q, now, before, made, r.w, r.h);
	made->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
	wait_for(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT);
	made->SetState(GSTexture::State::Dirty);
	r.have_last = true;
	return done(made, before);
}

GSTexture* between(std::uint32_t k)
{
	Resources& r = g_res;
	if (r.motion_state == Resources::nothing || k < 1 || k > g_between)
		return nullptr;
	const auto& pictures = g_on ? r.result : r.picture;
	GSTextureVK *const now = pictures[r.now].get(), *const last = pictures[1 - r.now].get(), *const made = r.middle.get();
	if (r.motion_state == Resources::still)
		return now;
	GSDeviceVK& d = device();
	d.EndRenderPass();
	const VkCommandBuffer cmd = d.GetCurrentCommandBuffer();
	for (GSTextureVK* t : {now, last, made})
		t->SetUseFenceCounter(d.GetCurrentFenceCounter());
	made->TransitionToLayout(cmd, GSTextureVK::Layout::ComputeReadWriteImage);
	Params q = r.params;
	q.t = static_cast<float>(k) / static_cast<float>(g_between + 1);
	run(cmd, middle, q, now, last, made, r.w, r.h, nullptr, true);
	made->TransitionToLayout(cmd, GSTextureVK::Layout::ShaderReadOnly);
	made->SetState(GSTexture::State::Dirty);
	d.InvalidateCachedState();
	if (dump_this()) [[unlikely]]
		dump(made, ("between" + std::to_string(k)).c_str(), g_pictures);
	return made;
}

GSTexture* latest() { return g_res.have_picture ? (g_on ? g_res.result : g_res.picture)[g_res.now].get() : nullptr; }

GSTexture* again(GSTexture* picture, GSVector4& uv, GSVector4& window)
{
	Resources& r = g_res;
	const GSVector4 place = whole(window);
	if (!wanted() || !r.have_picture || (g_on && !r.have_last) || place.z - place.x != static_cast<float>(r.w) || place.w - place.y != static_cast<float>(r.h))
		return picture;
	uv = GSVector4(0.0f, 0.0f, 1.0f, 1.0f);
	window = place;
	return (g_on ? r.result : r.picture)[r.now].get();
}

void forget()
{
	for (Buffer& b : g_buffers)
		reset(b);
	lose();
}

void close()
{
	forget();
	Resources& r = g_res;
	if (r.set != VK_NULL_HANDLE)
	{
		const VkDevice dev = device().GetDevice();
		release_sized();
		drop(r.flat);
		device().EndRenderPass();
		device().ExecuteCommandBuffer(true);
		device().WaitForGPUIdle();
		for (VkPipeline& p : r.pipelines)
			if (p != VK_NULL_HANDLE)
				vkDestroyPipeline(dev, p, nullptr);
		if (r.layout != VK_NULL_HANDLE)
			vkDestroyPipelineLayout(dev, r.layout, nullptr);
		vkDestroyDescriptorSetLayout(dev, r.set, nullptr);
	}
	r = {};
}

#else

bool possible() { return false; }
GSTexture* shown(GSTexture* picture, const Picture&, GSVector4&, GSVector4&) { return picture; }
GSTexture* again(GSTexture* picture, GSVector4&, GSVector4&) { return picture; }
GSTexture* between(std::uint32_t) { return nullptr; }
GSTexture* latest() { return nullptr; }
void forget() {}
void close() {}

#endif

} // namespace ps2_taa

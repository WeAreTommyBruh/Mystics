#pragma once
// Part of ps2-native-recomp, GPL-3.0-or-later.
// What PCSX2's texture cache calls for the player's HD textures and those of mods (runtime/src/gs/pcsx2/textures.cpp).

#include "GS/Renderers/HW/GSTextureCache.h"

#include <cstdint>
#include <utility>

namespace ps2::gs {
struct TexIndex;
}

namespace ps2_textures {

extern bool g_any; // there are any; if not, nothing below is called

struct File;

// A texture that has a file, or the part of it that is asked for.
struct Wanted
{
	File* file;
	GSTextureCache::SourceRegion region;
	int width, height; // of the whole texture
	int levels;        // so many mipmap levels, the first included
	std::uint64_t salt;

	// Its number in the cache, made of the one of its texels.
	std::uint64_t Key(std::uint64_t texels) const;
};

void open(ps2::gs::TexIndex* index); // nullptr: none
bool find(const GIFRegTEX0& TEX0, GSTextureCache::SourceRegion region, int levels, Wanted& wanted);
GSTexture* texture(const Wanted& wanted, const GSTextureCache::HashCacheKey& key, std::pair<u8, u8>* alpha); // nullptr: later, by frame()
void frame();
std::uint32_t clut_entry(const GIFRegTEX0& TEX0, std::uint32_t k); // wire.cpp

} // namespace ps2_textures

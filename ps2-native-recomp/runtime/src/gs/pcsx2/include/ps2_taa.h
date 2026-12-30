#pragma once
// Part of ps2-native-recomp, GPL-3.0-or-later.
// What PCSX2's renderer calls for the temporal anti-aliasing (runtime/src/gs/pcsx2/taa.cpp).

#include "GS/GSVector.h"

#include <cstdint>

class GSTexture;
struct GSVertex;

namespace ps2_taa {

extern bool g_on;                     // the player's choice (wire.cpp set_player), only where possible() says so
extern float g_shift_x, g_shift_y;    // how far the shape being drawn is moved, in the GS's pixels

bool possible();  // the open device can do it (Vulkan)

// One batch of shapes before it is drawn. Sets the shift for it: 3D is drawn a part of a window pixel off, each picture elsewhere; 2D is not,
// and its places are kept, for the picture before to be left out there.
struct Shapes
{
	const GSVertex* vertices;
	const std::uint16_t* indices;
	std::uint32_t count;
	bool sprites, triangles, screen_coordinates, blended, textured, depth_test, writes_depth, writes_colour;
	std::uint32_t block;  // of the frame buffer
	int offset_x, offset_y;  // XYOFFSET, 1/16 pixels
	int left, top, right, bottom;  // the scissor, right and bottom not included
};
void shapes(const Shapes& s);

void written(std::uint32_t block);  // data came into memory without a shape

// The picture about to be shown. Gives back what to show in its place, and where.
struct Picture
{
	std::uint32_t block, blocks;  // the frame buffer shown
	GSVector4 from, to;           // its rectangle in the frame buffer, and that rectangle's in the picture (0 to 1)
	bool fields;                  // put together of two fields: another picture each time
};
GSTexture* shown(GSTexture* picture, const Picture& p, GSVector4& uv, GSVector4& window);
GSTexture* again(GSTexture* picture, GSVector4& uv, GSVector4& window);  // the same picture once more

void forget();  // a reset or another state: nothing of the past counts
void close();   // before the device goes

}  // namespace ps2_taa

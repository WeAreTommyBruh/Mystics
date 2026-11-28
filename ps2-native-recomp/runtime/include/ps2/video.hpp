#pragma once
#include <cstdint>

namespace ps2 {
// Display-only options, independent of emulated GS state and save states.
// bit 0: edge antialiasing.
// bit 2: sharp enlargement (cubic plus light contrast-adaptive sharpening), the other two bits are not used with it.
// bit 1: soft enlargement (a smooth blend everywhere) instead of the sharp one (hard pixels, only their borders blend).
void set_video_options(std::uint32_t options);
std::uint32_t video_options();
void set_video_scale(std::uint32_t scale);
std::uint32_t video_scale();
// Anti-blur: the GS leaves out the draws games make to soften their picture for a TV (gs.cpp, frame_blend): a full-screen sprite that
// blends another whole frame (usually the one shown before) over the new one with a fixed alpha. Display-only, like the options above:
// the game's state and save states are the same either way; changes at once. PS2_ANTI_BLUR=1 turns it on at the start.
void set_anti_blur(bool on);
bool anti_blur();
}

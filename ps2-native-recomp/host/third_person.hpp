#pragma once

// Gameplay > Camera: Third person (Legaia 2, SLUS-20414). A close camera over the player's right shoulder while walking about, in place of the
// game's own high one. The game goes on running its camera: only the view matrix the scene is drawn with is ours, through the same code toggle
// the free camera uses (port/legaia2.toggles 0x2B0588: with the halfword at 0x1001C set, the view is read from 0x8000).

#include <cstdint>

namespace third_person {

// Hooks into the game's frame. Call once, before the game runs. PS2_THIRD_PERSON=1 turns the camera on without the setting (tests).
void start();
void set_enabled(bool on);  // the setting; any thread
void hold(bool on);         // the free camera (F6) has the view: ours stays away; any thread
bool active();              // the picture is drawn with this camera now (walking about); any thread
void look(float yaw, float pitch);  // turns the view by these angles (radians; right and up are positive); any thread

}

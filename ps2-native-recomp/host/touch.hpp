#pragma once

// The on-screen controller of a phone or tablet: a D-pad, the four face buttons, L1 L2 R1 R2, Select, Start and a Menu button (the
// settings menu) drawn over the game's picture. host/window.cpp feeds it SDL's finger events and merges what it holds into the first
// controller port, as it does the keyboard. A game controller's button hides it until the next touch of the screen.
//
// Built on every platform (it is plain SDL), shown by default only on Android; PS2_TOUCH=1 shows it on a PC for testing with a
// touch screen, PS2_TOUCH=0 hides it everywhere.

#include "quickmenu.hpp"

#include <SDL.h>

#include <cstdint>

namespace touch {

// shown on this device (Android, or PS2_TOUCH=1) and not hidden by a controller that was used since the last touch
bool visible();
// SDL_FINGERDOWN / MOTION / UP, and a controller's buttons (which hide the controls). True when the event was the touch controls'.
// width and height: the window in pixels, which the finger's 0..1 coordinates are scaled to.
bool event(const SDL_Event &e, int width, int height);
// the buttons held (the console's bit order, as host/window.cpp's Button) and the left stick, which the D-pad pushes too
void read(std::uint16_t &pressed, std::uint8_t &lx, std::uint8_t &ly);
// the Menu button was tapped since the last call
bool take_menu_tap();
// all fingers let go (the settings menu opens: the game must not keep a held button)
void release_all();
// The controls' picture for a window of this size into `out` (the whole window, transparent between the buttons). True when the
// picture changed since the last call and must be handed to the overlay again.
bool paint(int width, int height, quickmenu::Picture &out);

}  // namespace touch

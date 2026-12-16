#pragma once

// RetroAchievements (retroachievements.org) through its official client library, third_party/rcheevos. Softcore only for now.
//
// The account is read from retroachievements.ini in the user folder (pcsettings::standalone().user_dir):
//     username = <name>
//     password = <password>    only until the first sign-in: it is replaced by the token the server gives back
//     token = <token>          written by the program; with it the password is no longer needed
//     enabled = on             off: no sign-in, nothing sent
// With no such file (or no name) nothing happens and nothing is sent. The disc is identified by RetroAchievements' own PS2 hash
// of the ISO (an image file only: a folder or a bundle is not hashed).

#include <string>

namespace achievements {

// Signs in and identifies the disc, in the background. Call once, after the settings are read.
void start(const std::string &user_dir, const std::string &disc_path);
// The emulation thread, once per emulated frame (between frames, so the game's memory is steady).
void frame();
// The window thread, every pass: retries, pings while the game is held.
void idle();
// The window thread: the next line to show as a note ("Achievement unlocked: ..."), false when there is none.
bool next_note(std::string &text);
// One line for the settings and the log: signed in or not, the game, how many are unlocked.
std::string status();
void stop();

// Tests: PS2_RA_SET=<saved set JSON> checks the set offline in any run (see achievements.cpp); false when not set.
bool start_offline();
void offline_frame();

}  // namespace achievements

#pragma once

#include <string>

namespace undub {

// Japanese voices (Settings > Gameplay > Voices, GAME_PATCHES.md G10): the game plays the voice files of the player's own Japanese disc
// (Legaia Duel Saga, SCPS_150.20) in place of the English ones. Call once the US disc is open, with "" for the English voices (a loaded
// state's voice files are then still made this run's). True when the Japanese voices are on.
bool start(const std::string &japanese_iso);

}  // namespace undub

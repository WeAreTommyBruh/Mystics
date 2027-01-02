#pragma once

#include <functional>
#include <string>
#include <vector>

namespace undub {

// Japanese voices (Settings > Gameplay > Voices, GAME_PATCHES.md G10): the game plays the voice files of the player's own Japanese disc
// (Legaia Duel Saga, SCPS_150.20) in place of the English ones. Call once the US disc is open, with "" for the English voices (a loaded
// state's voice files are then still made this run's). True when the Japanese voices are on.
// `usa_times`: the PAL version at 60 pictures a second, whose voices must come at the USA version's times (host/palvoice.hpp); `usa_iso` is the player's
// USA disc, or "".
bool start(const std::string &japanese_iso, bool usa_times = false, const std::string &usa_iso = {});

// Mods' game files (host/mods.hpp, docs/MODDING.md "Replace game files"), given before start(): each served in place of the disc's file
// of that name, over a Japanese voice of the same name. The same rewrite of FS.DIR as the voices': nothing on the disc changes.
struct FileOverride {
    std::string folder, file;  // as tools/legaia2_files.py names them (file~2: the second of that name in the folder)
    std::string path;          // a file of the mod's, or
    std::string alias;         // another of the game's files, folder/file
    std::string mod;           // the mod's id
};
// report(mod, why): a file the disc does not have, or one that cannot be read (the mod is marked failed on the Mods page)
void set_files(std::vector<FileOverride> files, std::function<void(const std::string &mod, const std::string &why)> report);

}  // namespace undub

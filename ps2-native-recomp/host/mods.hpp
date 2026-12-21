#pragma once
// Mods (docs/MODDING.md): folders under <user dir>/mods, each with an optional mod.ini manifest and any of
//   textures_index.tsv + images   texture replacements (the GPU renderer's override index)
//   patches.txt                    EE RAM writes at boot or every frame
//   files/<folder>/<file>          game files served in place of the disc's (FS.DIR / FS.BIN: models, sounds, music, voices, text, data)
//   mod.ini [files] / [settings]   one game file served as another; gameplay settings for the session
// enabled.txt lists the enabled folders, highest priority first. Nothing of the game or the player's files is changed: a mod is
// read at start, and removing it (or its line) puts everything back at the next start.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mods {

struct Dependency {
    std::string id, min_version;  // min_version empty: any
};

struct GameFile {
    std::string folder, file;  // as tools/legaia2_files.py prints them
    std::string path;          // a file of the mod's, or empty for an alias
    std::string alias_folder, alias_file;  // an original game file served in its place
    std::string mod;           // the mod's id (for messages)
};

struct Mod {
    std::string id;  // the folder's name
    std::string name, author, version, description, game, min_mystics, max_mystics;
    std::vector<Dependency> needs;  // mod.ini requires
    std::vector<std::string> conflicts;
    std::vector<std::pair<std::string, std::string>> settings;  // [settings] key = value
    bool manifest = false;           // a mod.ini was read
    bool has_textures = false, has_patches = false;
    std::size_t files = 0;           // game files it replaces
    bool enabled = false;            // listed in enabled.txt now
    bool active = false;             // loaded in this run
    enum State { ok, invalid, incompatible, missing_dependency, conflict, failed } status = ok;
    std::string problem;             // why, in a line, for the Mods page and the log
    std::string what() const;        // "textures, 3 game files, patches", for the page
};

// Reads every mod folder (fast: manifests and file lists only) and works out which enabled ones can load: called at start by load()
// and by the Mods page's Refresh. The list is sorted with enabled mods first, in their priority order.
std::vector<Mod> scan(const std::filesystem::path &root);

// At start: loads the enabled mods that can load (textures, patches, settings, game files for files()); the rest are skipped with a
// message in the log. Remembers the result for the Mods page.
void load(const std::filesystem::path &root);
const std::filesystem::path &root();

// the mods' game files, highest priority first, for host/undub.cpp to serve once the disc is open
const std::vector<GameFile> &game_files();
// a game file a mod names that the disc does not have, or a mod file that cannot be read: the mod is marked failed for the page
void report(const std::string &mod, const std::string &problem);

// the gameplay settings the loaded mods set (key = value as in [settings]); the highest-priority mod's value wins
bool setting(const std::string &key, std::string &value);

// the Mods page: what this run loaded, and enabling a mod for the next start (enabled.txt is rewritten, its comments kept)
const std::vector<Mod> &loaded();
const std::vector<Mod> &refresh();  // the Mods page's Refresh: the folders read again (what is loaded stays until the next start)
bool set_enabled(const std::string &id, bool on, std::string &error);

// the version of Mystics this build is (standalone.ini source_tag, "" for a build between releases: every version range fits it)
std::string mystics_version();
// a < b for versions like 1.2.10 (a leading "v" is ignored; missing parts count as 0)
int compare_versions(const std::string &a, const std::string &b);

}  // namespace mods

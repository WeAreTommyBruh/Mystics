// The replacement textures of a player: HD texture packs and the textures of mods. Each folder has a textures_index.tsv with the number of a
// texture (tex_key.hpp), its size, the time and size its file had when it was written out, and the file's name.
// PS2_TEX_OVERRIDES=<index or folder>, PS2_TEX_OVERRIDE_DIR=<folder>, ps2::g_options.mod_texture_indexes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace ps2::gs {

struct TexCandidateFile {
    std::string png_path;
    std::uint64_t orig_mtime_ns = 0, orig_size = 0;
    bool force = false;
};

struct TexIndexEntry {
    std::uint32_t orig_w = 0, orig_h = 0;
    std::vector<TexCandidateFile> files;
    std::string active_path;
    std::uint32_t cached_dec = 0xFFFFFFFFu;  // the painter's number for it (Override in gpu/gpu.cpp)
    std::uint64_t disk_mtime_sec = 0, disk_size = 0;
    bool tracked = false;
    bool modified = false;  // there is a file to draw: active_path
    bool dirty = false;     // and it has to be read (again)
};

struct TexIndex {
    std::unordered_map<std::uint64_t, TexIndexEntry> entries;
    bool sizes[11][11] = {};    // [log2 width][log2 height]: the sizes in the index
    bool override_all = false;  // PS2_TEX_OVERRIDE_ALL=1: unchanged files count too
    bool hot_reload = false;    // PS2_TEX_HOT_RELOAD=1: look at the files again now and then
    const char *who = "gpu";    // for the messages

    TexIndex() = default;
    virtual ~TexIndex();

    std::size_t load(const std::filesystem::path &tsv, bool mod = false);
    // All the player asked for, from nothing. True: there are textures to look for (or, while textures are written out, there will be).
    bool load_configured(bool dumping);
    void note_size(std::uint32_t w, std::uint32_t h);

    // Virtual: PCSX2's renderer gets the index through BackendOptions and is also linked without this file.
    virtual void check(TexIndexEntry &entry) const;  // looks at the files on the disk
    virtual bool read(const std::string &path, std::uint32_t &w, std::uint32_t &h, std::vector<std::uint32_t> &words) const;  // any thread
};

// An 8-bit PNG as the GS has its colours: red in the low byte, 128 is opaque.
bool decode_png_rgba_ps2(const std::string &path, std::uint32_t &out_w, std::uint32_t &out_h, std::vector<std::uint32_t> &out_words);

}  // namespace ps2::gs

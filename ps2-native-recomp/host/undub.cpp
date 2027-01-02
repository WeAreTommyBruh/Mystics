#include "undub.hpp"

#include "palvoice.hpp"

#include "ps2/disc.hpp"
#include "ps2/legaia.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2/os.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <map>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Legaia 2 finds every file through FS.DIR, an index of the archives FS.BIN, FS1.BIN and FS2.BIN, which lie one after the other on the disc
// (GAME_PATCHES.md G10). The Japanese disc has the same index, with Japanese voices in four folders: the voice clips (voicar01), the
// battle shouts (se_sp01), each character's battle sound bank (snd_at) and the story scenes' voices (evena). When the game reads FS.DIR
// this gives it one in which each English file of those folders points past the end of the US disc instead, at the size of its
// Japanese file, and the reads there come from the Japanese image. Nothing of the Japanese disc is copied: the player's own image is read.
//
// The PAL version at 60 pictures a second needs some of its voice files with the USA version's times (host/palvoice.hpp). They go the same way: the
// USA disc's files when the player has that disc too, else the PAL disc's own, made over as the game reads them.
//
// FS.DIR: a 16-byte header, a table of 4-byte file types, then 16-byte rows: name (4 bytes), type, 0, size in sectors (16 bits), sector
// from the start of FS.BIN (32 bits), name (4 more bytes). A folder's row (type 0) is followed by its rows; its size field counts them.
// The game scrambles everything after the header (SLUS_204.14 0x18986C): word ^= key, key = key * 5 + 1, starting at
// 0x6E6B7270 * (halfword 4 ^ halfword 6). The Japanese program uses the same key.

namespace undub {

namespace {

constexpr std::uint32_t kSector = ps2::disc::kSector;
constexpr std::uint32_t kSeed = 0x6E6B7270;  // SLUS_204.14 0x4A0C30

std::uint16_t u16(const std::uint8_t *p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }
std::uint32_t u32(const std::uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
void put16(std::uint8_t *p, std::uint32_t v) { p[0] = static_cast<std::uint8_t>(v), p[1] = static_cast<std::uint8_t>(v >> 8); }
void put32(std::uint8_t *p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i)); }

// scrambles and unscrambles (the same XOR)
void scramble(std::vector<std::uint8_t> &dir) {
    if (dir.size() < 16) return;
    std::uint32_t key = kSeed * (u16(&dir[4]) ^ u16(&dir[6]));
    for (std::size_t at = 16; at + 4 <= dir.size(); at += 4) {
        put32(&dir[at], u32(&dir[at]) ^ key);
        key = key * 5 + 1;
    }
}

struct Index {
    std::vector<std::uint8_t> bytes;  // unscrambled
    std::size_t root = 0;             // where the rows start
    std::size_t rows() const { return (bytes.size() - root) / 16; }
    std::uint8_t *row(std::size_t i) { return &bytes[root + i * 16]; }
    std::string type(std::size_t i) {  // the file type's name, as stored (its letters backwards); "" for none
        const std::size_t t = row(i)[4], at = 16 + t * 4;
        return at + 4 <= root ? std::string(reinterpret_cast<const char *>(&bytes[at]), 4) : std::string();
    }
    bool same_name(std::size_t i, Index &other, std::size_t j) {
        return std::memcmp(row(i), other.row(j), 4) == 0 && std::memcmp(row(i) + 12, other.row(j) + 12, 4) == 0 && type(i) == other.type(j);
    }
    // a folder by its name as stored (8 bytes: the row's first 4 and last 4): its first row and how many rows it has
    std::optional<std::pair<std::size_t, std::size_t>> folder(const char *name) {
        for (std::size_t i = 0; i < rows(); ++i) {
            const std::uint8_t *r = row(i);
            if (std::memcmp(r, name, 4) == 0 && std::memcmp(r + 12, name + 4, 4) == 0 && r[4] == 0 && u16(r + 6) && i + 1 + u16(r + 6) <= rows())
                return std::make_pair(i + 1, std::size_t{u16(r + 6)});
        }
        return std::nullopt;
    }
};

std::optional<Index> parse(std::vector<std::uint8_t> raw) {
    scramble(raw);
    Index index{std::move(raw)};
    for (std::size_t at = 16; at + 16 <= index.bytes.size(); at += 4)
        if (std::memcmp(&index.bytes[at], "TOOR", 4) == 0 && index.bytes[at + 4] == 1) {  // the first row, "ROOT"
            index.root = at;
            return index;
        }
    return std::nullopt;
}

// the Japanese image: its file, and the files of its root folder
struct Image {
    std::FILE *file = nullptr;
    bool read(std::uint64_t sector, std::uint32_t count, std::uint8_t *out) {
#if defined(_WIN32)
        if (_fseeki64(file, static_cast<long long>(sector * kSector), SEEK_SET) != 0) return false;
#else
        if (fseeko(file, static_cast<off_t>(sector * kSector), SEEK_SET) != 0) return false;
#endif
        return std::fread(out, kSector, count, file) == count;
    }
    // a file of the root folder: its first sector and its size in bytes
    std::optional<std::pair<std::uint32_t, std::uint32_t>> find(const char *name) {
        std::uint8_t pvd[kSector];
        if (!read(16, 1, pvd) || std::memcmp(pvd, "\x01" "CD001", 6) != 0) return std::nullopt;
        const std::uint32_t root = u32(pvd + 156 + 2), size = std::min<std::uint32_t>(u32(pvd + 156 + 10), 64 * kSector);
        std::vector<std::uint8_t> dir((size + kSector - 1) / kSector * kSector);
        if (dir.empty() || !read(root, static_cast<std::uint32_t>(dir.size() / kSector), dir.data())) return std::nullopt;
        for (std::size_t at = 0; at + 33 < dir.size();) {
            const std::size_t length = dir[at];
            if (length == 0) {
                at = (at / kSector + 1) * kSector;
                continue;
            }
            const std::size_t name_length = dir[at + 32];
            if (at + 33 + name_length > dir.size()) break;
            std::string found(reinterpret_cast<const char *>(&dir[at + 33]), name_length);
            found = found.substr(0, found.find(';'));
            if (found == name) return std::make_pair(u32(&dir[at + 2]), u32(&dir[at + 10]));
            at += length;
        }
        return std::nullopt;
    }
};

// Where a replaced file's sectors come from: the Japanese image, a mod's file, another of the game's own files (an alias), the USA image, or the PAL
// disc's own file with its sounds moved
struct Source {
    enum Kind { japanese, file, game, usa, moved } kind = japanese;
    std::uint32_t sector = 0;  // all but file: the first sector of the file there
    std::string path;          // file
    std::uint64_t bytes = 0;   // file: its size
    std::string mod;           // file, game: the mod's id (messages)
    std::uint32_t sectors = 0, usa_sectors = 0;  // moved: the size on the PAL disc and the USA one's
};

struct Span {
    std::uint32_t from, count;  // sectors past the end of the US disc
    std::size_t source;         // State::sources
};

struct State {
    Image image;  // the Japanese image (Japanese voices), or none
    Image usa;    // the USA image (the PAL version's voices at 60 pictures a second), or none
    std::vector<std::pair<std::size_t, std::unique_ptr<palvoice::Retimed>>> moved;  // the files being made over, by their source: the last ones read
    std::mutex lock;
    std::uint32_t dir_sector = 0;
    std::vector<std::uint8_t> dir;  // FS.DIR's sectors as the game gets them
    std::uint32_t first = 0;        // the first sector past the US disc's end
    std::vector<Span> spans;        // in order of from
    std::vector<Source> sources;
    std::FILE *open_file = nullptr;  // the mod file read last (kept open: a file is read a few sectors at a time)
    std::size_t open_source = SIZE_MAX;
};

std::unique_ptr<State> g_state;
std::vector<FileOverride> g_files;
std::function<void(const std::string &, const std::string &)> g_report;

bool read_source(State &s, std::size_t index, std::uint64_t at, std::uint32_t count, std::uint8_t *out) {
    const Source &src = s.sources[index];
    switch (src.kind) {
    case Source::japanese: return s.image.read(src.sector + at, count, out);
    case Source::game: return ps2::disc::read(static_cast<std::uint32_t>(src.sector + at), count, out);
    case Source::usa: return s.usa.read(src.sector + at, count, out);
    case Source::moved: {
        auto it = std::find_if(s.moved.begin(), s.moved.end(), [&](const auto &m) { return m.first == index; });
        if (it == s.moved.end()) {
            if (s.moved.size() >= 4) s.moved.erase(s.moved.begin());
            const auto read = [first = src.sector](std::uint32_t sector, std::uint32_t n, std::uint8_t *to) { return ps2::disc::read(first + sector, n, to); };
            s.moved.emplace_back(index, std::make_unique<palvoice::Retimed>(read, src.sectors, src.usa_sectors));
            it = std::prev(s.moved.end());
        }
        it->second->sectors(static_cast<std::uint32_t>(at), count, out);
        return true;
    }
    case Source::file: {
        if (s.open_source != index) {
            if (s.open_file) std::fclose(s.open_file);
            s.open_file = ps2::os::open(src.path, "rb"), s.open_source = index;
        }
        std::memset(out, 0, std::size_t{count} * kSector);  // past the file's end: zeros, as a sector's unused end on the disc
        if (!s.open_file) return false;
#if defined(_WIN32)
        if (_fseeki64(s.open_file, static_cast<long long>(at * kSector), SEEK_SET) != 0) return false;
#else
        if (fseeko(s.open_file, static_cast<off_t>(at * kSector), SEEK_SET) != 0) return false;
#endif
        std::fread(out, 1, std::size_t{count} * kSector, s.open_file);
        return true;
    }
    }
    return false;
}

thread_local bool t_in_patch = false;  // an alias's sectors are read through ps2::disc::read, which calls patch() again: that read is the disc's own

bool patch(std::uint32_t sector, std::uint32_t count, std::uint8_t *out) {
    if (t_in_patch) return false;
    State &s = *g_state;
    const std::uint64_t end = std::uint64_t{sector} + count;
    const std::uint32_t dir_sectors = static_cast<std::uint32_t>(s.dir.size() / kSector);
    for (std::uint64_t at = std::max(sector, s.dir_sector); at < std::min<std::uint64_t>(end, s.dir_sector + dir_sectors); ++at)
        std::memcpy(out + (at - sector) * kSector, &s.dir[(at - s.dir_sector) * kSector], kSector);
    if (end <= s.first) return false;
    bool served = false, japanese = false;
    std::lock_guard<std::mutex> hold(s.lock);
    t_in_patch = true;
    struct Leave {
        ~Leave() { t_in_patch = false; }
    } leave;
    auto it = std::upper_bound(s.spans.begin(), s.spans.end(), sector, [](std::uint32_t v, const Span &x) { return v < x.from; });
    if (it != s.spans.begin()) --it;
    for (; it != s.spans.end() && it->from < end; ++it) {
        const std::uint64_t from = std::max<std::uint64_t>(sector, it->from), to = std::min<std::uint64_t>(end, std::uint64_t{it->from} + it->count);
        if (from >= to) continue;
        const bool ok = read_source(s, it->source, from - it->from, static_cast<std::uint32_t>(to - from), out + (from - sector) * kSector);
        served |= ok;
        japanese |= ok && s.sources[it->source].kind == Source::japanese;
        static int said_mod = 0;
        if (ok && !s.sources[it->source].mod.empty() && said_mod < 20 && from == it->from) {
            ++said_mod;
            std::fprintf(stderr, "[mods] the game reads a file of %s (%u sectors)\n", s.sources[it->source].mod.c_str(), it->count);
        }
    }
    static bool said = false;
    if (japanese && !said) said = true, std::fprintf(stderr, "[undub] the game reads its first Japanese voice (sector %u, %u sectors)\n", sector, count);
    return served;
}

// The game keeps FS.DIR unscrambled in its RAM (0x588880) from the start on, so a loaded state has the index of the run that saved it:
// English voice rows from a run without Japanese voices, or rows past the disc's end from one with them. After each state is loaded
// the rows are put back to this run's (all of them: the voice folders are spread over the index).
struct Keeper {
    std::vector<std::uint8_t> head;  // the index up to its first row and that row: what finds it in RAM
    std::size_t rows_at = 0;         // where the rows are in the index
    std::vector<std::uint8_t> rows;  // and what they are in this run
};

Keeper g_keeper;

void fix_ram() {
    const std::uint32_t kUsual = ps2::legaia::Address{0x588880};
    const Keeper &k = g_keeper;
    std::uint8_t *const ram = ps2::g_ram;
    const std::size_t need = k.rows_at + k.rows.size();
    std::uint8_t *at = nullptr;
    if (kUsual + need <= ps2::kRamSize && std::memcmp(ram + kUsual, k.head.data(), k.head.size()) == 0) at = ram + kUsual;
    else {
        const auto found = std::search(ram, ram + ps2::kRamSize, k.head.begin(), k.head.end());
        if (found != ram + ps2::kRamSize && static_cast<std::size_t>(ram + ps2::kRamSize - found) >= need) at = found;
    }
    if (!at) return;  // not loaded yet: the game reads it from the disc (patch)
    if (std::memcmp(at + k.rows_at, k.rows.data(), k.rows.size()) == 0) return;
    std::memcpy(at + k.rows_at, k.rows.data(), k.rows.size());
    std::fprintf(stderr, "[undub] the loaded state's voice files are now this run's (index at 0x%X)\n", static_cast<unsigned>(at - ram));
}

}  // namespace

void set_files(std::vector<FileOverride> files, std::function<void(const std::string &, const std::string &)> report) {
    g_files = std::move(files);
    g_report = std::move(report);
}

namespace {

// a row's name as tools/legaia2_files.py prints it: each 4-byte half backwards, without its zero bytes, in lower case
std::string row_name(const std::uint8_t *r) {
    std::string name;
    for (int part : {0, 12}) {
        std::string h;
        for (int i = 3; i >= 0; --i)
            if (r[part + i]) h += static_cast<char>(std::tolower(r[part + i]));
        name += h;
    }
    return name;
}

// every file of the index by folder/file (a name repeated in a folder: the later ones file~2, file~3): its rows (a folder name can
// occur more than once)
std::map<std::string, std::vector<std::size_t>> file_rows(Index &index) {
    std::map<std::string, std::vector<std::size_t>> rows;
    for (std::size_t i = 1; i < index.rows();) {
        const std::uint8_t *r = index.row(i);
        // the last folder (systra) counts more rows than FS.DIR has: its files are the rows there are
        const std::size_t count = std::min<std::size_t>(u16(r + 6), index.rows() - i - 1);
        if (r[4] != 0 || !count) {
            ++i;
            continue;
        }
        const std::string folder = row_name(r);
        std::map<std::string, int> seen;
        for (std::size_t j = i + 1; j < i + 1 + count; ++j) {
            const std::string file = row_name(index.row(j));
            const int n = ++seen[file];
            rows[folder + "/" + file + (n > 1 ? "~" + std::to_string(n) : "")].push_back(j);
        }
        i += 1 + count;
    }
    return rows;
}

}  // namespace

bool start(const std::string &japanese_iso, bool usa_times, const std::string &usa_iso) {
    // the US index: what the voice rows are without the Japanese voices
    const auto us_dir = ps2::disc::find("FS.DIR"), us_bin = ps2::disc::find("FS.BIN");
    if (!us_dir || !us_bin || us_dir->size > (1u << 20) || us_dir->size < 16) return false;  // not Legaia 2
    std::vector<std::uint8_t> us_raw((us_dir->size + kSector - 1) / kSector * kSector);
    if (!ps2::disc::read(us_dir->sector, static_cast<std::uint32_t>(us_raw.size() / kSector), us_raw.data())) return false;
    std::vector<std::uint8_t> tail(us_raw.begin() + us_dir->size, us_raw.end());  // the rest of FS.DIR's last sector
    us_raw.resize(us_dir->size);
    auto us = parse(us_raw);
    // the folders with voices, by their names as FS.DIR stores them (see the comment at the top)
    static const char *const kFolders[] = {"ciov" "10ra", "\0\0es" "10ps", "\0dns" "\0\0ta", "neve" "\0\0\0a"};
    static const char *const kFolderNames[] = {"voicar01", "se_sp01", "snd_at", "evena"};
    if (!us || !us->folder(kFolders[0])) return false;
    g_keeper.head.assign(us->bytes.begin(), us->bytes.begin() + static_cast<std::ptrdiff_t>(us->root + 16));
    g_keeper.rows_at = us->root;
    const auto keep_rows = [&] {
        g_keeper.rows.assign(us->bytes.begin() + static_cast<std::ptrdiff_t>(g_keeper.rows_at),
                             us->bytes.begin() + static_cast<std::ptrdiff_t>(g_keeper.rows_at + us->rows() * 16));
        ps2::on_state_loaded(fix_ram);
    };
    keep_rows();
    if (japanese_iso.empty() && g_files.empty() && !usa_times) return false;
    const std::vector<std::uint8_t> original = us->bytes;  // the disc's own rows: what an alias points at, whatever is replaced

    auto state = std::make_unique<State>();
    state->first = static_cast<std::uint32_t>((ps2::disc::sector_count() + 15) / 16 * 16);
    std::uint32_t next = state->first;
    // a row's file served from a source: its size and sector point past the US disc's end, where patch() serves the source
    const auto serve = [&](std::size_t row, std::uint32_t count, Source src) {
        state->sources.push_back(std::move(src));
        state->spans.push_back({next, count, state->sources.size() - 1});
        put16(us->row(row) + 6, count);
        put32(us->row(row) + 8, next - us_bin->sector);
        next += count;
    };
    // the PAL version's voices at 60 pictures a second
    std::size_t timed = 0;
    if (usa_times) {
        std::optional<Index> other;
        std::uint32_t other_bin = 0;
        if (!usa_iso.empty()) [&] {
            state->usa.file = ps2::os::open(usa_iso, "rb");
            if (!state->usa.file) return;
            const auto dir = state->usa.find("FS.DIR"), bin = state->usa.find("FS.BIN");
            if (!dir || !bin || dir->second > (1u << 20)) return;
            std::vector<std::uint8_t> raw((dir->second + kSector - 1) / kSector * kSector);
            if (!state->usa.read(dir->first, static_cast<std::uint32_t>(raw.size() / kSector), raw.data())) return;
            raw.resize(dir->second);
            other = parse(raw);
            other_bin = bin->first;
        }();
        std::map<std::string, std::vector<std::size_t>> theirs;
        if (other) theirs = file_rows(*other);
        for (const auto &[name, rows] : file_rows(*us)) {
            const std::size_t slash = name.find('/');
            const std::uint32_t size = palvoice::usa_sectors(std::string_view(name).substr(0, slash), std::string_view(name).substr(slash + 1));
            if (!size) continue;
            const auto match = theirs.find(name);
            for (const std::size_t row : rows) {
                const std::uint32_t sector = u32(us->row(row) + 8), sectors = u16(us->row(row) + 6);
                if (match != theirs.end() && u16(other->row(match->second.front()) + 6) == size)
                    serve(row, size, Source{Source::usa, other_bin + u32(other->row(match->second.front()) + 8), {}, 0, {}});
                else
                    serve(row, size, Source{Source::moved, us_bin->sector + sector, {}, 0, {}, sectors, size});
                ++timed;
            }
        }
        std::fprintf(stderr, "[voices] %zu of the PAL version's voice files have the USA version's times, %s\n", timed,
                     other ? ("from " + usa_iso).c_str() : "made from the PAL disc's own (no USA disc found)");
    }
    bool japanese = false;
    if (!japanese_iso.empty()) [&] {
        auto fail = [&](const char *why) {
            std::fprintf(stderr, "[undub] no Japanese voices: %s (%s)\n", why, japanese_iso.c_str());
            if (state->image.file) std::fclose(state->image.file);
            state->image.file = nullptr;
        };
        state->image.file = ps2::os::open(japanese_iso, "rb");
        if (!state->image.file) return fail("cannot open the image");
        const auto jp_dir = state->image.find("FS.DIR"), jp_bin = state->image.find("FS.BIN");
        if (!jp_dir || !jp_bin || jp_dir->second > (1u << 20)) return fail("no FS.DIR and FS.BIN");
        std::vector<std::uint8_t> jp_raw((jp_dir->second + kSector - 1) / kSector * kSector);
        if (!state->image.read(jp_dir->first, static_cast<std::uint32_t>(jp_raw.size() / kSector), jp_raw.data())) return fail("cannot read FS.DIR");
        jp_raw.resize(jp_dir->second);
        auto jp = parse(jp_raw);
        if (!jp || !jp->folder(kFolders[0])) return fail("FS.DIR not understood");
        // each English file of the voice folders with a Japanese one of the same name: its Japanese sectors, past the US disc's end
        std::size_t matched = 0, total = 0;
        std::string counts;
        for (std::size_t f = 0; f < std::size(kFolders); ++f) {
            const auto us_folder = us->folder(kFolders[f]), jp_folder = jp->folder(kFolders[f]);
            if (!us_folder || !jp_folder) {
                std::fprintf(stderr, "[undub] no folder %s on %s\n", kFolderNames[f], us_folder ? "the Japanese disc" : "the US disc");
                continue;
            }
            std::size_t here = 0;
            for (std::size_t i = us_folder->first; i < us_folder->first + us_folder->second; ++i)
                for (std::size_t j = jp_folder->first; j < jp_folder->first + jp_folder->second; ++j) {
                    if (!us->same_name(i, *jp, j)) continue;
                    serve(i, u16(jp->row(j) + 6), Source{Source::japanese, jp_bin->first + u32(jp->row(j) + 8), {}, 0, {}});
                    ++here;
                    break;
                }
            matched += here;
            total += us_folder->second;
            counts += std::string(counts.empty() ? "" : ", ") + kFolderNames[f] + " " + std::to_string(here) + "/" + std::to_string(us_folder->second);
        }
        if (!matched) return fail("no voice files in common");
        japanese = true;
        std::fprintf(stderr, "[undub] Japanese voices: %zu of %zu files (%s) from %s\n", matched, total, counts.c_str(), japanese_iso.c_str());
    }();
    if (!japanese && state->image.file) std::fclose(state->image.file), state->image.file = nullptr;

    // the mods' game files (host/mods.cpp, highest priority first: each file once), served over the Japanese ones
    std::size_t modded = 0;
    if (!g_files.empty()) {
        const auto rows = file_rows(*us);
        if (ps2::os::env("PS2_MODS_LIST_FILES") == "1") for (const auto &[k, v] : rows) std::fprintf(stderr, "[mods] file %s (%zu)\n", k.c_str(), v.size());
        const auto report = [&](const FileOverride &o, const std::string &why) {
            if (g_report) g_report(o.mod, why);
            else std::fprintf(stderr, "[mods] %s: %s\n", o.mod.c_str(), why.c_str());
        };
        for (const FileOverride &o : g_files) {
            const auto at = rows.find(o.folder + "/" + o.file);
            if (at == rows.end()) {
                report(o, o.folder + "/" + o.file + " is not a file of the game (tools/legaia2_files.py list)");
                continue;
            }
            Source src;
            src.mod = o.mod;
            std::uint32_t count = 0;
            if (!o.alias.empty()) {
                const auto from = rows.find(o.alias);
                if (from == rows.end()) {
                    report(o, o.alias + " is not a file of the game");
                    continue;
                }
                const std::uint8_t *r = &original[us->root + from->second.front() * 16];
                src.kind = Source::game, src.sector = us_bin->sector + u32(r + 8), count = u16(r + 6);
            } else {
                std::error_code ec;
                const std::uint64_t bytes = std::filesystem::file_size(ps2::os::path(o.path), ec);
                if (ec || bytes == 0 || bytes > 0xFFFFull * kSector) {
                    report(o, o.path + (ec ? " cannot be read" : bytes == 0 ? " is empty" : " is too large (128 MB at most)"));
                    continue;
                }
                src.kind = Source::file, src.path = o.path, src.bytes = bytes, count = static_cast<std::uint32_t>((bytes + kSector - 1) / kSector);
            }
            for (std::size_t row : at->second) serve(row, count, src);
            ++modded;
        }
        if (modded) std::fprintf(stderr, "[mods] %zu game files replaced by mods\n", modded);
    }
    if (!japanese && !modded && !timed) return false;

    keep_rows();  // this run's rows
    scramble(us->bytes);
    state->dir = std::move(us->bytes);
    state->dir.insert(state->dir.end(), tail.begin(), tail.end());
    state->dir_sector = us_dir->sector;
    g_state = std::move(state);
    ps2::disc::set_patch(patch);
    return japanese;
}

}  // namespace undub

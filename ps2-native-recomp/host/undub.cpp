#include "undub.hpp"

#include "ps2/disc.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2/os.hpp"

#include <algorithm>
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

struct Span {
    std::uint32_t from, count, japanese;  // sectors past the end of the US disc, and where they are on the Japanese one
};

struct State {
    Image image;
    std::mutex lock;
    std::uint32_t dir_sector = 0;
    std::vector<std::uint8_t> dir;  // FS.DIR's sectors as the game gets them
    std::uint32_t first = 0;        // the first sector past the US disc's end
    std::vector<Span> spans;        // in order of from
};

std::unique_ptr<State> g_state;

bool patch(std::uint32_t sector, std::uint32_t count, std::uint8_t *out) {
    State &s = *g_state;
    const std::uint64_t end = std::uint64_t{sector} + count;
    const std::uint32_t dir_sectors = static_cast<std::uint32_t>(s.dir.size() / kSector);
    for (std::uint64_t at = std::max(sector, s.dir_sector); at < std::min<std::uint64_t>(end, s.dir_sector + dir_sectors); ++at)
        std::memcpy(out + (at - sector) * kSector, &s.dir[(at - s.dir_sector) * kSector], kSector);
    if (end <= s.first) return false;
    bool served = false;
    std::lock_guard<std::mutex> hold(s.lock);
    auto it = std::upper_bound(s.spans.begin(), s.spans.end(), sector, [](std::uint32_t v, const Span &x) { return v < x.from; });
    if (it != s.spans.begin()) --it;
    for (; it != s.spans.end() && it->from < end; ++it) {
        const std::uint64_t from = std::max<std::uint64_t>(sector, it->from), to = std::min<std::uint64_t>(end, std::uint64_t{it->from} + it->count);
        if (from >= to) continue;
        served |= s.image.read(it->japanese + (from - it->from), static_cast<std::uint32_t>(to - from), out + (from - sector) * kSector);
    }
    static bool said = false;
    if (served && !said) said = true, std::fprintf(stderr, "[undub] the game reads its first Japanese voice (sector %u, %u sectors)\n", sector, count);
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
    constexpr std::uint32_t kUsual = 0x588880;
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
    std::fprintf(stderr, "[undub] the loaded state's voice files are now this run's (%s, index at 0x%X)\n", g_state ? "Japanese" : "English",
                 static_cast<unsigned>(at - ram));
}

}  // namespace

bool start(const std::string &japanese_iso) {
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
    if (japanese_iso.empty()) return false;

    auto state = std::make_unique<State>();
    auto fail = [&](const char *why) {
        std::fprintf(stderr, "[undub] no Japanese voices: %s (%s)\n", why, japanese_iso.c_str());
        if (state->image.file) std::fclose(state->image.file);
        return false;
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
    state->first = static_cast<std::uint32_t>((ps2::disc::sector_count() + 15) / 16 * 16);
    std::uint32_t next = state->first;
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
                const std::uint32_t count = u16(jp->row(j) + 6);
                state->spans.push_back({next, count, jp_bin->first + u32(jp->row(j) + 8)});
                put16(us->row(i) + 6, count);
                put32(us->row(i) + 8, next - us_bin->sector);
                next += count;
                ++here;
                break;
            }
        matched += here;
        total += us_folder->second;
        counts += std::string(counts.empty() ? "" : ", ") + kFolderNames[f] + " " + std::to_string(here) + "/" + std::to_string(us_folder->second);
    }
    if (!matched) return fail("no voice files in common");

    keep_rows();  // the Japanese rows
    scramble(us->bytes);
    state->dir = std::move(us->bytes);
    state->dir.insert(state->dir.end(), tail.begin(), tail.end());
    state->dir_sector = us_dir->sector;
    std::fprintf(stderr, "[undub] Japanese voices: %zu of %zu files (%s) from %s\n", matched, total, counts.c_str(), japanese_iso.c_str());
    g_state = std::move(state);
    ps2::disc::set_patch(patch);
    return true;
}

}  // namespace undub

// Legaia 2 slot files beside the memory card: see save_slots.hpp, and docs/SAVE_FORMAT.md in the Mystics repository for the
// layout of a slot and its checksum. The card rules used here (superblock, indirect FAT, FAT, directory entries, ECC) are the ones
// scripts/mcformat.py and scripts/mcfs.py document with their sources; only files that are already on the card are read or
// overwritten in place (same length, same clusters), which is all a game's own save does once its folder exists.
#include "save_slots.hpp"

#include "ps2/os.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace mystics::save_slots {

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kPage = 512, kRawPage = 528, kPages = 16384, kCardBytes = kRawPage * kPages, kCluster = 1024;
constexpr std::uint32_t kAllocated = 0x80000000u, kChainEnd = 0xFFFFFFFFu;
constexpr std::uint16_t kExists = 0x8000, kDir = 0x0020;
constexpr std::size_t kSlotBytes = 0x3F94, kChecked = 0x2E00, kBlock = 0xB8, kChecksumAt = 0x2EB0;
constexpr int kSlots = 12;
const char *const kSystemFiles[] = {"icon.sys", "lega2.ico"};

bool enabled() {
    const std::string v = ps2::os::env("PS2_SAVE_SLOTS");
    return v != "0" && v != "off";
}

std::uint32_t u32(const std::uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
std::uint16_t u16(const std::uint8_t *p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }

// ---- ECC (the same as runtime/src/iop/sio2.cpp chunk_ecc; mcformat.py has the sources) ----
void chunk_ecc(const std::uint8_t *chunk, std::uint8_t *ecc) {
    struct Tables {
        std::uint8_t parity[256], column[256];
    };
    static const Tables t = [] {
        Tables made{};
        static const std::uint8_t kMasks[7] = {0x55, 0x33, 0x0F, 0x00, 0xAA, 0xCC, 0xF0};
        for (int b = 0; b < 256; ++b) {
            int bits = 0;
            for (int v = b; v; v >>= 1) bits ^= v & 1;
            made.parity[b] = static_cast<std::uint8_t>(bits);
        }
        for (int b = 0; b < 256; ++b)
            for (int i = 0; i < 7; ++i) made.column[b] |= static_cast<std::uint8_t>(made.parity[b & kMasks[i]] << i);
        return made;
    }();
    std::uint8_t column = 0x77, line0 = 0x7F, line1 = 0x7F;
    for (int i = 0; i < 128; ++i) {
        column ^= t.column[chunk[i]];
        if (t.parity[chunk[i]]) {
            line0 ^= static_cast<std::uint8_t>(~i);
            line1 ^= static_cast<std::uint8_t>(i);
        }
    }
    ecc[0] = column;
    ecc[1] = line0 & 0x7F;
    ecc[2] = line1 & 0x7F;
}

void page_ecc(const std::uint8_t *data, std::uint8_t *spare) {
    for (int i = 0; i < 4; ++i) chunk_ecc(data + i * 128, spare + i * 3);
    std::memset(spare + 12, 0, 4);
}

// ---- the card's file system, read only except for overwriting a file's own clusters ----
struct File {
    std::uint32_t length = 0;
    std::vector<std::uint32_t> chain;  // relative to alloc_offset
};

struct Card {
    Bytes raw;
    std::uint32_t alloc_offset = 0, alloc_end = 0;
    std::vector<std::uint32_t> fat;
    std::string problem;

    std::uint8_t *page(std::size_t n) { return raw.data() + n * kRawPage; }
    Bytes cluster(std::uint32_t absolute) {
        Bytes out(kCluster);
        for (int i = 0; i < 2; ++i) std::memcpy(out.data() + i * kPage, page(absolute * 2 + i), kPage);
        return out;
    }
    void put_cluster(std::uint32_t absolute, const std::uint8_t *data) {
        for (int i = 0; i < 2; ++i) {
            std::uint8_t *p = page(absolute * 2 + i);
            std::memcpy(p, data + i * kPage, kPage);
            page_ecc(p, p + kPage);
        }
    }
    bool chain(std::uint32_t first, std::vector<std::uint32_t> &out) {
        out.clear();
        for (std::uint32_t c = first;;) {
            if (c >= fat.size() || out.size() > fat.size() || !(fat[c] & kAllocated)) return false;
            out.push_back(c);
            if (fat[c] == kChainEnd) return true;
            c = fat[c] & ~kAllocated;
        }
    }
    Bytes read(const std::vector<std::uint32_t> &clusters, std::size_t length) {
        Bytes out;
        for (std::uint32_t c : clusters) {
            const Bytes b = cluster(alloc_offset + c);
            out.insert(out.end(), b.begin(), b.end());
        }
        out.resize(std::min(out.size(), length));
        return out;
    }
    void write(const File &f, const Bytes &data) {
        Bytes padded(data);
        padded.resize(f.chain.size() * kCluster, 0);
        for (std::size_t i = 0; i < f.chain.size(); ++i) put_cluster(alloc_offset + f.chain[i], padded.data() + i * kCluster);
    }

    // every page that is not erased fits its ECC exactly (a damaged card is left to the runner, which goes back to a backup)
    bool whole() {
        std::uint8_t spare[16];
        for (std::size_t n = 0; n < kPages; ++n) {
            std::uint8_t *p = page(n);
            if (p[kPage + 15] == 0xFF) continue;
            page_ecc(p, spare);
            if (std::memcmp(spare, p + kPage, 12) != 0) return false;
        }
        return true;
    }

    bool open() {
        if (raw.size() != kCardBytes) return fail("the file is not an 8 MB card");
        const std::uint8_t *sb = page(0);
        if (std::memcmp(sb, "Sony PS2 Memory Card Format ", 28) != 0) return fail("the card is not formatted");
        if (u16(sb + 0x28) != kPage || u16(sb + 0x2A) != 2) return fail("not a card with 512-byte pages and 2 pages per cluster");
        alloc_offset = u32(sb + 0x34);
        alloc_end = u32(sb + 0x38);
        std::vector<std::uint32_t> fat_clusters;
        for (int i = 0; i < 32; ++i) {
            const std::uint32_t ifc = u32(sb + 0x50 + i * 4);
            if (!ifc) continue;
            if (ifc >= alloc_offset) return fail("the indirect FAT is outside the table area");
            const Bytes b = cluster(ifc);
            for (std::size_t k = 0; k < kCluster; k += 4)
                if (const std::uint32_t c = u32(b.data() + k); c != kChainEnd) fat_clusters.push_back(c);
        }
        for (std::uint32_t c : fat_clusters) {
            if (c >= alloc_offset) return fail("the FAT is outside the table area");
            const Bytes b = cluster(c);
            for (std::size_t k = 0; k < kCluster; k += 4) fat.push_back(u32(b.data() + k));
        }
        fat.resize(std::min<std::size_t>(fat.size(), alloc_end));
        return true;
    }
    bool fail(const char *why) {
        problem = why;
        return false;
    }

    // the files of the top-level folder `name`, by file name; false when there is no such folder
    bool folder(const std::string &name, std::map<std::string, File> &files) {
        files.clear();
        std::vector<std::uint32_t> root_chain, dir_chain;
        if (!chain(0, root_chain)) return fail("the root directory's chain is broken");
        const Bytes head = read(root_chain, 512);
        const Bytes root = read(root_chain, std::size_t(u32(head.data() + 4)) * 512);
        for (std::size_t at = 2 * 512; at + 512 <= root.size(); at += 512) {
            const std::uint8_t *e = root.data() + at;
            if ((u16(e) & (kExists | kDir)) != (kExists | kDir)) continue;
            if (std::strncmp(reinterpret_cast<const char *>(e + 0x40), name.c_str(), 32) != 0) continue;
            // a folder's own "." holds no count: the folder's entry in the root has it ([mymc] dir_open)
            if (!chain(u32(e + 0x10), dir_chain)) return fail("the save folder's chain is broken");
            const Bytes dir = read(dir_chain, std::size_t(u32(e + 4)) * 512);
            for (std::size_t k = 2 * 512; k + 512 <= dir.size(); k += 512) {
                const std::uint8_t *f = dir.data() + k;
                if ((u16(f) & (kExists | kDir)) != kExists) continue;
                File file;
                file.length = u32(f + 4);
                if (file.length && !chain(u32(f + 0x10), file.chain)) return fail("a save file's chain is broken");
                if (file.chain.size() * kCluster < file.length) return fail("a save file is longer than its chain");
                char text[33] = {};
                std::memcpy(text, f + 0x40, 32);
                files[text] = std::move(file);
            }
            return true;
        }
        return false;
    }
};

// ---- small file helpers ----
bool read_file(const fs::path &p, Bytes &out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

std::uint64_t hash(const Bytes &b) {  // FNV-1a, 64 bits: only to tell "the bytes Mystics wrote" from anything else
    std::uint64_t h = 14695981039346656037ull;
    for (std::uint8_t c : b) h = (h ^ c) * 1099511628211ull;
    return h;
}

std::string now_text() {
    const std::time_t t = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%d_%H-%M-%S", &local);
    return text;
}

std::string slot_name(int slot) {
    char text[16];
    std::snprintf(text, sizeof text, "slot_%02d.sav", slot + 1);
    return text;
}

std::string card_file_name(int slot) {
    char text[16];
    std::snprintf(text, sizeof text, "lega2save%02d", slot);
    return text;
}

// The record of what Mystics last wrote to each file of the slot folder: "<file> <hash>" lines.
struct State {
    std::map<std::string, std::uint64_t> written;
    fs::path file;

    void load(const fs::path &dir) {
        file = dir / "sync-state.txt";
        std::ifstream in(file);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream words(line);
            std::string name, value;
            if (words >> name >> value && name != "folder") written[name] = std::strtoull(value.c_str(), nullptr, 16);
        }
    }
    void save(const std::string &folder) const {
        std::ostringstream out;
        out << "# Mystics writes this file to tell the slot files it wrote itself from slot files that were edited (docs/SAVE_FORMAT.md).\n"
               "# Deleting it is safe: every slot file that differs from the card is then taken as edited the next time the game starts.\n"
            << "folder " << folder << "\n";
        for (const auto &[name, h] : written) {
            char text[24];
            std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(h));
            out << name << " " << text << "\n";
        }
        const std::string text = out.str();
        ps2::os::replace_file(ps2::os::utf8(file), text.data(), text.size());
    }
};

// Writes a file of the slot folder. A file there that holds bytes Mystics did not write (an edit that was not imported) is copied
// to "<file>.<date>_<time>.bak" first.
bool put_host(const fs::path &p, const Bytes &data, State &state) {
    const std::string name = ps2::os::utf8(p.filename());
    Bytes old;
    if (read_file(p, old)) {
        if (old == data) {
            state.written[name] = hash(data);
            return true;
        }
        const auto known = state.written.find(name);
        if (known == state.written.end() || known->second != hash(old)) {
            const std::string bak = ps2::os::utf8(p) + "." + now_text() + ".bak";
            if (ps2::os::replace_file(bak, old.data(), old.size()))
                std::fprintf(stderr, "[slots] %s had changes that are not on the card; they are kept in %s\n", name.c_str(), bak.c_str());
        }
    }
    std::string why;
    if (!ps2::os::replace_file(ps2::os::utf8(p), data.data(), data.size(), &why)) {
        std::fprintf(stderr, "[slots] cannot write %s: %s\n", ps2::os::utf8(p).c_str(), why.c_str());
        return false;
    }
    state.written[name] = hash(data);
    return true;
}

// a copy of the card file in its backups folder, named as the runner names its own ("<name>.backups/<name>_<date>_<time>.ps2")
bool back_up_card(const std::string &card, const Bytes &data) {
    const fs::path p = ps2::os::path(card);
    const std::string stem = ps2::os::utf8(p.stem());
    const fs::path dir = p.parent_path() / (stem + ".backups");
    std::error_code error;
    fs::create_directories(dir, error);
    const std::string target = ps2::os::utf8(dir / (stem + "_" + now_text() + ".ps2"));
    if (!ps2::os::replace_file(target, data.data(), data.size())) return false;
    std::fprintf(stderr, "[slots] the card as it was is kept in %s\n", target.c_str());
    return true;
}

bool open_card(const std::string &card, const std::string &folder, Card &c, std::map<std::string, File> &files, bool quiet) {
    if (!read_file(ps2::os::path(card), c.raw) || c.raw.empty()) return false;  // no card yet: the game makes one when it saves
    if (!c.open()) {
        if (!quiet) std::fprintf(stderr, "[slots] the card %s cannot be read (%s); the slot files are left as they are\n", card.c_str(), c.problem.c_str());
        return false;
    }
    if (!c.folder(folder, files)) {
        if (!c.problem.empty() && !quiet) std::fprintf(stderr, "[slots] the card %s cannot be read (%s); the slot files are left as they are\n", card.c_str(), c.problem.c_str());
        return false;
    }
    return true;
}

}  // namespace

std::string folder_for_serial(const std::string &serial) {
    if (serial == "SLUS-20414") return "BASLUS-20414";
    if (serial == "SLES-50891") return "BESLES-50891";
    return {};
}

std::string slots_dir(const std::string &card) {
    const fs::path p = ps2::os::path(card);
    return ps2::os::utf8(p.parent_path() / (ps2::os::utf8(p.stem()) + "-slots"));
}

bool repair_checksum(unsigned char *data, std::size_t size) {
    if (size != kSlotBytes) return false;
    bool right = true;
    for (std::size_t b = 0; b < kChecked / kBlock; ++b) {
        int sum = 0;
        for (std::size_t i = 0; i < kBlock; ++i) sum += static_cast<std::int8_t>(data[b * kBlock + i]);  // the game adds them signed (lb)
        const std::uint8_t want = static_cast<std::uint8_t>(sum);
        if (data[kChecksumAt + b] != want) right = false;
        data[kChecksumAt + b] = want;
    }
    return right;
}

void sync_at_start(const std::string &card, const std::string &folder) {
    if (folder.empty() || card.empty() || !enabled()) return;
    const fs::path dir = ps2::os::path(slots_dir(card));
    ps2::os::FileLock lock;  // the runner takes it again when the game first reads the card
    bool busy = false;
    std::string why;
    if (!lock.take(card + ".lock", busy, why) && busy) return;  // another run has the card: it says so itself
    Card c;
    std::map<std::string, File> files;
    if (!open_card(card, folder, c, files, false)) return;
    std::error_code error;
    fs::create_directories(dir, error);
    State state;
    state.load(dir);
    const Bytes before = c.raw;
    bool card_changed = false, whole_checked = false, whole = true;
    int imported = 0, exported = 0;
    for (int slot = 0; slot < kSlots; ++slot) {
        const auto found = files.find(card_file_name(slot));
        if (found == files.end() || found->second.length != kSlotBytes) continue;
        const File &f = found->second;
        const Bytes on_card = c.read(f.chain, f.length);
        const std::string name = slot_name(slot);
        const fs::path host = dir / name;
        Bytes edited;
        if (!read_file(host, edited) || edited == on_card) {
            exported += edited != on_card;
            put_host(host, on_card, state);
            continue;
        }
        const auto known = state.written.find(name);
        if (known != state.written.end() && known->second == hash(edited)) {
            // the file is what Mystics wrote last; the card changed since (another emulator, a card tool): the card is newer
            put_host(host, on_card, state);
            ++exported;
            continue;
        }
        if (edited.size() != kSlotBytes) {
            std::fprintf(stderr, "[slots] warning: %s is %zu bytes, a Legaia 2 slot is %zu; it is not put on the card\n", name.c_str(), edited.size(), kSlotBytes);
            continue;
        }
        if (!whole_checked) {
            whole_checked = true;
            whole = c.whole();
            if (!whole) std::fprintf(stderr, "[slots] warning: the card %s has pages that do not fit their error-check bytes; edited slot files are not put on it now\n", card.c_str());
        }
        if (!whole) continue;
        Bytes good = edited;
        if (!repair_checksum(good.data(), good.size()))
            std::fprintf(stderr, "[slots] warning: %s was changed outside the game and its checksum did not match (the game would call the save damaged); the checksum is fixed\n", name.c_str());
        std::fprintf(stderr, "[slots] %s was changed outside the game: it goes into slot %d of the card\n", name.c_str(), slot + 1);
        c.write(f, good);
        card_changed = true;
        ++imported;
        if (good != edited) {  // the slot file gets the fixed table too; what was there is kept as .bak
            const std::string bak = ps2::os::utf8(host) + "." + now_text() + ".bak";
            ps2::os::replace_file(bak, edited.data(), edited.size());
            std::fprintf(stderr, "[slots] %s as edited is kept in %s\n", name.c_str(), bak.c_str());
            ps2::os::replace_file(ps2::os::utf8(host), good.data(), good.size());
        }
        state.written[name] = hash(good);
    }
    for (const char *name : kSystemFiles)
        if (const auto found = files.find(name); found != files.end()) put_host(dir / name, c.read(found->second.chain, found->second.length), state);
    if (const auto found = files.find(folder); found != files.end()) put_host(dir / folder, c.read(found->second.chain, found->second.length), state);
    if (card_changed) {
        if (!back_up_card(card, before)) {
            std::fprintf(stderr, "[slots] warning: no backup of the card could be made, so the edited slot files are not put on it\n");
            return;
        }
        if (!ps2::os::replace_file(card, c.raw.data(), c.raw.size(), &why)) {
            std::fprintf(stderr, "[slots] warning: cannot write the card %s (%s); the edited slot files are not on it\n", card.c_str(), why.c_str());
            return;
        }
    }
    state.save(folder);
    std::fprintf(stderr, "[slots] save slots as files: %s (%d put on the card, %d updated from it)\n", ps2::os::utf8(dir).c_str(), imported, exported);
}

void sync_after_save(const std::string &card, const std::string &folder) {
    if (folder.empty() || card.empty() || !enabled()) return;
    Card c;
    std::map<std::string, File> files;
    if (!open_card(card, folder, c, files, true)) return;
    const fs::path dir = ps2::os::path(slots_dir(card));
    std::error_code error;
    fs::create_directories(dir, error);
    State state;
    state.load(dir);
    int written = 0;
    for (int slot = 0; slot < kSlots; ++slot) {
        const auto found = files.find(card_file_name(slot));
        if (found == files.end()) continue;
        const Bytes on_card = c.read(found->second.chain, found->second.length);
        Bytes host;
        if (read_file(dir / slot_name(slot), host) && host == on_card) continue;
        if (put_host(dir / slot_name(slot), on_card, state)) ++written;
    }
    for (const char *name : kSystemFiles)
        if (const auto found = files.find(name); found != files.end()) put_host(dir / name, c.read(found->second.chain, found->second.length), state);
    if (const auto found = files.find(folder); found != files.end()) put_host(dir / folder, c.read(found->second.chain, found->second.length), state);
    state.save(folder);
    if (written) std::fprintf(stderr, "[slots] %d slot file(s) updated in %s\n", written, ps2::os::utf8(dir).c_str());
}

}  // namespace mystics::save_slots

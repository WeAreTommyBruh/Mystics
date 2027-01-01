#include "cheats.hpp"

#include "ps2/legaia.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace cheats {
namespace {

using ps2::legaia::Address;

// --- Legaia 2: where things are in EE RAM (GAME_PATCHES.md G11), by their USA addresses (ps2/legaia.hpp has the PAL program's) ---
constexpr Address kGp{0x4A5270};           // the game's gp, for its own routines
constexpr Address kFieldState{0x49E8A4};   // gp-0x69CC: the field's state; 0xF walking about, 0xE (re)load the area
constexpr Address kAreaPath{0x4222A8};     // the area file the field loads ("data/field/aa_pam/<area>.pam", lower case)
constexpr Address kLoadFlags{0x4A3FDC};    // gp-0x1294: bit 0x40 is set by the game's area loader (0x2A24A0) before it loads
constexpr Address kMapIndex{0x5F6E9C};     // the map of the area: an index into the area file's ARF list
constexpr Address kLoadCamera{0x41ECA4};   // three floats the debug MAP CHANGE sets (0, -2000, 0) before a load
constexpr Address kAreaArchive{0x41C750};  // the loaded area file in RAM ("EV" archive; its ARF chunk lists the maps)
constexpr Address kStats{0x3FB7B0};
constexpr std::uint32_t kStatsStride = 0x48;  // per character: +0x20 max HP, +0x22 HP, +0x24 max MP, +0x26 MP, +0x28.. stats
constexpr Address kNames{0x3FDE54};
constexpr std::uint32_t kNamesStride = 0x1D8;  // the party records' names (standalone.ini party_names)
constexpr Address kGame{0x3FC3B8};          // +0 money; +0x174 the item slots' ids (1200 halfwords), +0xAD4 their counts (bytes)
constexpr Address kItemIds{0x3FC3B8 + 0x174}, kItemCounts{0x3FC3B8 + 0xAD4};
constexpr std::uint32_t kItemSlots = 1200;
constexpr Address kItemTable{0x3E13D0};
constexpr std::uint32_t kItemTableEntries = 29;  // {records, extra, first id, last id}, 12 bytes each
constexpr Address kAddItem{0x254D00};       // the game's AddItem(id): one more of an item (99 at most), the menu's order rebuilt
constexpr unsigned kFieldWalking = 0xF, kFieldLoadArea = 0xE, kFieldBattle = 0xA;
// A battle (GAME_PATCHES.md G11): the field fills these when a roaming enemy is touched, then sets kFieldState to kFieldBattle.
constexpr Address kEnemyList{0x3147C8};    // four words: the enemies' monster ids (-1 for none), read by the battle's setup (0x117BC8)
constexpr Address kPartyList{0x314808};    // four words: the party (the order bytes kPartyOrder as words; 0x2A4D18)
constexpr Address kPartyOrder{0x3FDC9C};   // the party order (standalone.ini party_order): character numbers, -1 for none
constexpr Address kBattleFlags{0x422D24};  // bit 0x200: back to the field after the battle (without it the game opens a debug program)
constexpr Address kFieldFlags{0x4A4120};   // gp-0x1150: the touch sets bits 0x404
// Cutscenes (GAME_PATCHES.md G11): the game's main loop runs "sequences" (the boot logos, the movie, the title) from a list it fills at
// boot (0x216820). Setting kFieldState to 0 with a sequence request in kNextSequence makes the main loop leave the field and start
// that sequence (0x216620, jump table 0x452FC0), as the boot logos' last step (0x215FC8) does to play the movie. After the movie the
// game goes to its title screen; Start skips the movie, as at boot.
constexpr Address kNextSequence{0x49EB10};   // gp-0x6760: the sequence the main loop starts next (2 the movie)
constexpr Address kSequenceList{0x5E5E10};   // seven words: each sequence's first step (0x3C03F0 logos, 0x3C05B0 movie, ...)
constexpr unsigned kFieldSequence = 0;               // kFieldState: leave for the sequence kNextSequence asks for

constexpr unsigned kMaxHp = 9999, kMaxMp = 999, kMaxStat = 999, kMaxMoney = 9999999;

// The areas (the game's area files, data/field/aa_pam/*.pam), roughly in the order the story visits them. The names are the game's own
// place names where it has one; a few areas the save screen never names show their file's name.
struct Area {
    const char *file, *name;
};
constexpr Area kAreas[] = {
    {"nor", "Nohl"},
    {"nor_2", "Nohl (later)"},
    {"nor_3", "Nohl (end)"},
    {"kariba", "Hunter's Wood"},
    {"kariba_2", "Hunter's Wood (later)"},
    {"keikoku", "Gale Canyon"},
    {"drakin", "Darakin Citadel"},
    {"drakin_2", "Darakin Citadel (later)"},
    {"drakin_3", "Darakin Citadel (end)"},
    {"doplin", "Doplin Castle"},
    {"doplin_1", "Doplin Castle 2"},
    {"doplin_2", "Doplin Castle 3"},
    {"doplin_3", "Doplin Castle 4"},
    {"gesui", "The Sewers"},
    {"gabel", "Mt. Gabel"},
    {"syugyoba", "Training grounds"},
    {"jinga", "Hill of Giants, Jinga"},
    {"mori", "The Forest Maze"},
    {"yuno", "Forgotten Village, Yuno"},
    {"krvia", "Freecity, Kravia"},
    {"krv_kako", "Kravia (the past)"},
    {"tanza", "Port Town, Tanza"},
    {"tanza_in", "Tanza (inside)"},
    {"azito", "Pirate's Hideout"},
    {"volcano", "Volcanic Isle, Drokonia"},
    {"volcano2", "Volcanic Isle 2"},
    {"goodrich", "Phorchoon, Goodrich"},
    {"goodmain", "Phorchoon (main)"},
    {"goodaren", "Phorchoon (arena)"},
    {"goodauch", "Phorchoon (auction)"},
    {"goodcasi", "Phorchoon (casino)"},
    {"kaze", "Wind Tower, Ellsworth"},
    {"labyrins", "Underground Labyrinth"},
    {"keikoku2", "The Thunder Mine"},
    {"keikoku3", "The Thunder Mine 2"},
    {"lake", "lake"},
    {"hundred", "hundred"},
    {"barrack", "barrack"},
    {"dome", "dome"},
    {"takara", "takara"},
    {"qkyoku", "qkyoku"},
    {"last", "Demiurge Tower"},
    {"last_2", "Demiurge Tower 2"},
    {"world", "World map"},
    {"camp", "Camp"},
};
constexpr int kAreaCount = static_cast<int>(sizeof kAreas / sizeof kAreas[0]);

// The item groups the page offers, by item id (the game's own id ranges, kItemTable)
struct Group {
    const char *name;
    unsigned first, last;
};
constexpr Group kGroups[] = {
    {"Accessories", 1, 100},         {"Lang's weapons", 301, 350}, {"Lang's armor", 351, 440},  {"Maya's equipment", 441, 502},
    {"Kazan's equipment", 503, 564}, {"Sharon's equipment", 565, 654}, {"Ayne's equipment", 655, 695}, {"Items", 700, 949},
    {"Special items", 950, 1049},   {"Materials", 1050, 1249},    {"Origin stones", 1250, 1349}, {"Food", 1400, 1599},
    {"Seeds", 1600, 1659},           {"Key items", 1660, 1729},
};
constexpr int kGroupCount = static_cast<int>(sizeof kGroups / sizeof kGroups[0]);

// The bosses: every monster the game's own boss check (0x255CF8: byte +0x9E of its battle record above 8) counts as one, found by
// starting a battle with each monster id. Ids whose HP is 1 or 9999999 (scripted fights that cannot be played out) are left out. In
// the game's id order; the HP tells apart a boss met more than once (0 for the party's own members, whose HP is the save's).
struct Boss {
    int id;
    const char *name;
    unsigned hp;
};
constexpr Boss kBosses[] = {
    {13, "Gather Crab", 1288},
    {57, "Gold Eyes", 40960},
    {58, "Velna", 46016},
    {62, "Elfin", 2347},
    {63, "Mighty Balken", 1775},
    {65, "Elliott", 1193},
    {83, "Mountain Morg", 896},
    {84, "Bubba", 56064},
    {89, "Marienne", 1445},
    {100, "Slogar", 16763},
    {107, "Raynof the Brave", 28067},
    {111, "Black Swordsman", 84041},
    {112, "Zoan Stoara", 27338},
    {114, "Elliott", 78239},
    {115, "Marienne", 91040},
    {119, "Vestra", 98880},
    {136, "Inferno", 13246},
    {147, "Val Kenus", 86028},
    {151, "Maya", 0},
    {152, "Var Zelph", 142273},
    {154, "Var Kurtz", 52217},
    {155, "Storm Idol", 45248},
    {156, "Vixon the Great", 81683},
    {161, "Wicked Crystal", 60808},
    {162, "Wicked Crystal", 60808},
    {163, "Wicked Crystal", 60808},
    {170, "Kazan", 0},
    {171, "Avalon", 257088},
    {172, "Infinite One", 365856},
    {173, "Rauss", 220297},
    {175, "Lang", 0},
    {176, "Maya", 0},
    {177, "Kazan", 0},
    {178, "Sharon", 0},
    {179, "Ayne", 0},
    {180, "Dark Jackal", 16009},
    {181, "Dangerous Zone", 13962},
    {182, "Wasteland Outlaw", 14005},
    {183, "Gormekila", 12000},
    {184, "Helhound", 22500},
    {185, "Beefcake", 30289},
    {186, "Dark Executioner", 25000},
    {187, "Gorva", 50000},
    {188, "Doplin Knight", 10570},
    {189, "Vixon the Great", 55000},
    {190, "Bubba", 100000},
    {191, "Stiel", 260000},
    {192, "Lyps Master", 15072},
    {195, "Direwolf", 15021},
    {196, "Baki Knight", 18352},
    {197, "Salamander", 14016},
    {200, "Gust Raven", 16059},
    {201, "Deep Invader", 17028},
    {202, "Abyss Servant", 11988},
    {205, "Gorva", 50000},
    {206, "Luo de Nash", 16120},
    {207, "Mythical Giant", 44640},
    {210, "Mortarhead", 9720},
    {211, "Hellspawn", 80257},
    {212, "Goa Munk", 16601},
    {213, "Ram Demon", 160968},
    {220, "Bakinator", 15029},
    {221, "Gnasher", 16394},
    {222, "Doplin Warrior", 15000},
    {223, "Spicy Pudding", 6003},
    {224, "Dino Rex", 7052},
    {225, "Hyde Servant", 20713},
    {226, "Twin Jaws", 24780},
    {227, "Ajazworg", 33570},
    {228, "Hectonkeires", 80000},
    {229, "Zoan Digre", 150000},
    {235, "Sloaga", 50467},
    {236, "Zoan Stora", 40027},
    {237, "Val Kenus", 71980},
    {238, "Arzel Gos", 53792},
    {239, "Marienne", 60000},
    {240, "Elliott", 80000},
    {241, "Mighty Balken", 30063},
    {242, "Raynof the Brave", 48899},
    {243, "Vixon the Great", 81683},
    {244, "Mighty Balken", 40000},
    {245, "Raynof the Brave", 50000},
    {246, "Vixon the Great", 90515},
    {247, "Avalon", 666048},
    {248, "Stiel", 1080000},
    {249, "Rauss", 140265},
    {250, "Bubba", 140000},
    {251, "Velna", 140000},
    {252, "Vestra", 80735},
    {255, "Subterranean", 44132},
    {256, "Nightspawn", 30389},
    {257, "Steel Beast", 50489},
    {258, "Dark Warrior", 20011},
    {259, "Avenging Spirit", 32691},
    {260, "Demon Dog", 20012},
    {261, "Death Dealer", 36104},
    {262, "Fatal Sorceror", 50296},
    {263, "Wings of Death", 70459},
    {264, "Nether Demon", 56000},
    {265, "Prancing Jester", 20480},
    {266, "Death Guardian", 181284},
    {267, "Bloody Idol", 260577},
    {268, "Underground King", 60030},
    {269, "Earthlord", 600000},
    {275, "Lyps", 16800},
    {276, "Gorgoneon", 140260},
    {277, "Gauraze", 180524},
    {278, "Zahatule", 10024},
    {279, "Latulgus", 220571},
    {280, "Stiel", 200371},
    {281, "Lava Beast", 40525},
    {282, "Dimension Key", 60808},
    {283, "Nogartaris", 120256},
    {284, "Ruglionaut", 337568},
    {285, "Warmonger", 32107},
    {286, "Zahatule", 100123},
    {287, "Maid of Mayhem", 200290},
    {291, "Avalon", 69760},
    {306, "Rauss", 10185},
};
constexpr int kBossCount = static_cast<int>(sizeof kBosses / sizeof kBosses[0]);

struct Stat {
    const char *name;
    std::uint32_t offset;
};
constexpr Stat kStatRows[] = {{"STR", 0x28}, {"DEF (high)", 0x2A}, {"DEF (low)", 0x2C}, {"INT", 0x2E}, {"MEN", 0x30}, {"AGL", 0x32}, {"CHA", 0x34}};
constexpr int kStatCount = static_cast<int>(sizeof kStatRows / sizeof kStatRows[0]);

enum RowId { kTeleport, kMap, kBoss, kCutscene, kCharacter, kHp, kMp, kFirstStat, kMaxOut = kFirstStat + kStatCount, kRestore, kMoney, kGroup, kItem, kAmount, kGiveGroup, kRows };

constexpr int kAmounts[] = {1, 10, 99};

// The cutscenes the debug page can play: the disc has one movie (MOVIE.PSS, the opening); the story's other scenes are the field's own
// scripts and need their place in the story. `list` is the sequence's index in kSequenceList and `first_step` the step it must hold
// there (a check that the list is the one this table was made from), `request` the value kNextSequence takes for it.
struct Cutscene {
    const char *name;
    unsigned list, request;
    Address first_step;
};
constexpr Cutscene kCutscenes[] = {{"Opening movie", 1, 2, {0x3C05B0}}};
constexpr int kCutsceneCount = static_cast<int>(sizeof kCutscenes / sizeof kCutscenes[0]);

int g_area = 0, g_map = -1, g_boss = 0, g_cutscene = 0, g_character = 0, g_group = 0, g_item = 0, g_amount = 1;

// Writes wait for the next vertical blank (ps2::write_ee_later), and the menu holds the game before it: what is written is kept here
// too, laid over what is read, until the game has run a couple of frames.
struct Pending {
    std::uint32_t address;
    std::vector<std::uint8_t> bytes;
    std::uint64_t frame;
};
std::vector<Pending> g_pending;

void write(std::uint32_t address, std::vector<std::uint8_t> bytes) {
    g_pending.push_back({address, bytes, ps2::frames_run()});
    ps2::write_ee_later(address, std::move(bytes));
}

bool read(std::uint32_t address, void *out, std::size_t size) {
    if (!ps2::read_ee(address, out, size)) return false;
    const std::uint64_t now = ps2::frames_run();
    std::erase_if(g_pending, [now](const Pending &p) { return now > p.frame + 2; });
    for (const Pending &p : g_pending)
        for (std::size_t i = 0; i < p.bytes.size(); ++i)
            if (p.address + i >= address && p.address + i < address + size) static_cast<std::uint8_t *>(out)[p.address + i - address] = p.bytes[i];
    return true;
}

std::uint32_t read32(std::uint32_t address) {
    std::uint32_t v = 0;
    read(address, &v, sizeof v);
    return v;
}
unsigned read16(std::uint32_t address) {
    std::uint16_t v = 0;
    read(address, &v, sizeof v);
    return v;
}
void write16(std::uint32_t address, unsigned v) { write(address, {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8)}); }
void write32(std::uint32_t address, std::uint32_t v) {
    write(address, {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 24)});
}

std::string read_text(std::uint32_t address, std::size_t most) {
    std::string s(most, '\0');
    if (!read(address, s.data(), most)) return "";
    s.resize(std::strlen(s.c_str()));
    return s;
}

bool game_loaded() { return read16(kStats + 0x20) > 0 && read16(kStats + 0x20) <= kMaxHp; }
std::uint32_t character_base() { return kStats + static_cast<std::uint32_t>(g_character) * kStatsStride; }

std::string character_name(int n) {
    std::string name = read_text(kNames + static_cast<std::uint32_t>(n) * kNamesStride, 8);
    static const char *const kDefault[] = {"Lang", "Maya", "Kazan", "Sharon", "Ayne"};
    return name.empty() ? kDefault[n] : name;
}

// --- items: names from the game's own tables (a record per id, its name pointer first; 0x20 bytes for the four kinds of equipment,
// 0x14 for accessories, 0x18 for the rest). Ids whose name is not plain English (unused, Japanese placeholders) or "None" are left out.
std::string item_name(unsigned id) {
    for (std::uint32_t e = 0; e < kItemTableEntries; ++e) {
        const std::uint32_t at = kItemTable + e * 12;
        const std::uint32_t records = read32(at);
        const unsigned first = read16(at + 8), last = read16(at + 10);
        if (id < first || id > last || !records) continue;
        std::uint8_t kind = 0;
        read(records + 0xA, &kind, 1);
        kind &= 0x1F;
        const std::uint32_t size = kind < 4 ? 0x20 : kind == 4 ? 0x14 : 0x18;
        const std::string name = read_text(read32(records + (id - first) * size), 40);
        if (name.empty() || name == "None") return "";
        for (unsigned char c : name)
            if (c < 32 || c > 126) return "";
        return name;
    }
    return "";
}

struct Item {
    unsigned id;
    std::string name;
};
std::vector<Item> g_items;  // the chosen group's
int g_items_group = -1;

const std::vector<Item> &items() {
    if (g_items_group != g_group) {
        g_items.clear();
        for (unsigned id = kGroups[g_group].first; id <= kGroups[g_group].last; ++id)
            if (std::string name = item_name(id); !name.empty()) g_items.push_back({id, std::move(name)});
        g_items_group = g_group;
        g_item = 0;
    }
    return g_items;
}

unsigned item_count(unsigned id) {
    std::uint16_t ids[kItemSlots];
    std::uint8_t counts[kItemSlots];
    if (!read(kItemIds, ids, sizeof ids) || !read(kItemCounts, counts, sizeof counts)) return 0;
    // Equipment can occupy several separate slots with the same item ID.
    unsigned total = 0;
    for (std::uint32_t i = 0; i < kItemSlots; ++i)
        if (ids[i] == id) total += counts[i];
    return total;
}

void give(unsigned id, int amount) {
    for (int i = 0; i < amount; ++i) ps2::call_ee_later(kAddItem, kGp, id);
}

// --- the maps of the area the field has loaded: the ARF chunk of the area file ("EV", its size, then chunks: tag, data offset, count,
// count offsets from the file's start), each a path such as "data/field/last/sou12.pac"
std::vector<std::string> area_maps() {
    std::vector<std::string> maps;
    const std::uint32_t base = read32(kAreaArchive) & 0x1FFFFFFF;
    char magic[2] = {};
    if (!read(base, magic, 2) || magic[0] != 'E' || magic[1] != 'V') return maps;
    const std::uint32_t size = std::min<std::uint32_t>(read32(base + 4), 0x80000);
    std::vector<std::uint8_t> file(size);
    if (size < 16 || !read(base, file.data(), size)) return maps;
    for (std::uint32_t p = 8; p + 12 <= size; p += 4) {
        if (std::memcmp(&file[p], "ARF\x01", 4) != 0) continue;
        std::uint32_t count = 0;
        std::memcpy(&count, &file[p + 8], 4);
        if (count == 0 || count > 200 || p + 12 + count * 4 > size) continue;
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t offset = 0;
            std::memcpy(&offset, &file[p + 12 + i * 4], 4);
            std::string path = offset < size ? std::string(reinterpret_cast<const char *>(&file[offset]), strnlen(reinterpret_cast<const char *>(&file[offset]), size - offset)) : "";
            if (const std::size_t slash = path.rfind('/'); slash != std::string::npos) path = path.substr(slash + 1);
            if (path.size() > 4 && path.compare(path.size() - 4, 4, ".pac") == 0) path.resize(path.size() - 4);
            maps.push_back(path);
        }
        break;
    }
    return maps;
}

std::string current_area_file() {
    std::string path = read_text(kAreaPath, 64);
    const std::size_t slash = path.rfind('/');
    if (slash != std::string::npos) path = path.substr(slash + 1);
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".pam") == 0) path.resize(path.size() - 4);
    return path;
}

std::string teleport(const std::string &area_file, unsigned map) {
    if (!game_loaded()) return "Load a save first";
    if (read32(kFieldState) != kFieldWalking) return "Only while walking about (not in a battle, menu or scene)";
    std::string path = "data/field/aa_pam/" + area_file + ".pam";
    std::vector<std::uint8_t> text(path.begin(), path.end());
    text.push_back(0);
    write(kAreaPath, text);
    write(kMapIndex, {static_cast<std::uint8_t>(map), 0, 0, 0});
    write(kLoadCamera, {0, 0, 0, 0, 0, 0, 0xFA, 0xC4, 0, 0, 0, 0});  // 0, -2000.0f, 0
    write32(kLoadFlags, read32(kLoadFlags) | 0x40);
    write32(kFieldState, kFieldLoadArea);  // the field loads the area at its next pass (0x2AFBB0), as the debug MAP CHANGE does
    std::fprintf(stderr, "[cheats] teleport to %s, map %u\n", path.c_str(), map);
    return "";
}

std::string boss_label(const Boss &b) {
    if (!b.hp) return b.name;
    std::string hp = std::to_string(b.hp);
    for (int i = static_cast<int>(hp.size()) - 3; i > 0; i -= 3) hp.insert(static_cast<std::size_t>(i), ",");
    return std::string(b.name) + "  (" + hp + " HP)";
}

// Starts a battle against one boss where the party stands, as a roaming enemy's touch does (0x2BC814 / 0x2A4FC0): the enemy and party
// lists, the touch's flags, then the field's battle state. The battle takes the place's own background and music.
std::string fight(const Boss &b) {
    if (!game_loaded()) return "Load a save first";
    if (read32(kFieldState) != kFieldWalking) return "Only while walking about (not in a battle, menu or scene)";
    std::int8_t order[4] = {};
    read(kPartyOrder, order, sizeof order);
    if (order[0] < 0) return "No party";
    std::vector<std::uint8_t> party, enemies;
    const auto word = [](std::vector<std::uint8_t> &out, std::int32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(static_cast<std::uint32_t>(v) >> (8 * i)));
    };
    // Settings > Gameplay > Party size, as the touch's code toggles do it (GAME_PATCHES G13): the members past it sit out
    for (int i = 0; i < 4; ++i) word(party, i > 0 && i < 3 && i >= static_cast<int>(ps2::party_size()) ? -1 : order[i]);
    word(enemies, b.id);
    for (int i = 0; i < 3; ++i) word(enemies, -1);
    write(kEnemyList, enemies);
    write(kPartyList, party);
    write32(kBattleFlags, read32(kBattleFlags) | 0x200);
    write32(kFieldFlags, read32(kFieldFlags) | 0x404);
    write32(kFieldState, kFieldBattle);
    std::fprintf(stderr, "[cheats] boss fight: monster %d (%s)\n", b.id, b.name);
    return "";
}

// Plays a cutscene with the game's own sequence player (kNextSequence above): only from the field while walking about, as the other
// lines that change where the game is, and only when the game's sequence list holds the step this table expects.
std::string play_cutscene(int index) {
    if (index < 0 || index >= kCutsceneCount) return "No such cutscene";
    const Cutscene &c = kCutscenes[index];
    if (read32(kFieldState) != kFieldWalking) return "Only while walking about (not in a battle, menu or scene)";
    if (read32(kSequenceList + 4 * c.list) != c.first_step) return std::string(c.name) + " is not available on this disc";
    write32(kNextSequence, c.request);
    write32(kFieldState, kFieldSequence);
    std::fprintf(stderr, "[cheats] cutscene: %s (sequence %u)\n", c.name, c.list);
    return "";
}

// The stats at kStats are worked out again (0x252748: on loading a save, on changing equipment and after every battle) from floats in the
// character's party record (+0xA4 max HP, +0xA8 HP, +0xAC max MP, +0xB0 MP, +0xB4.. the stats in kStats' order from +0x28, one float
// each), which are saved, plus battle-only bonuses (+0xF8..) that a battle's end clears, plus the equipment. A changed value moves that
// float by as much, so the next working out gives it again; the value itself is written too, for now.
constexpr Address kRecords{0x3FDCA8};
constexpr std::uint32_t kRecordStride = 0x1D8;
void set_stat_value(std::uint32_t offset, unsigned value) {
    const std::uint32_t base = character_base();
    const std::uint32_t float_at = kRecords + static_cast<std::uint32_t>(g_character) * kRecordStride +
                                   (offset < 0x28 ? 0xA4u + (offset - 0x20) * 2 : 0xB4u + (offset - 0x28) * 2);
    const int delta = static_cast<int>(value) - static_cast<int>(read16(base + offset));
    std::uint32_t bits = read32(float_at);
    float f;
    std::memcpy(&f, &bits, 4);
    f = std::max(0.0f, f + static_cast<float>(delta));
    std::memcpy(&bits, &f, 4);
    write32(float_at, bits);
    write16(base + offset, value);
}

std::string change_stat(std::uint32_t offset, int step, unsigned most) {
    const unsigned now = read16(character_base() + offset);
    set_stat_value(offset, static_cast<unsigned>(std::clamp(static_cast<int>(now) + step, 0, static_cast<int>(most))));
    return "";
}

// HP and MP: changing the maximum also fills the current value.
void set_pool(std::uint32_t max_offset, unsigned value) {
    set_stat_value(max_offset, value);
    set_stat_value(max_offset + 2, value);
}

std::string change_pool(std::uint32_t max_offset, int step, unsigned most) {
    const unsigned now = read16(character_base() + max_offset);
    const unsigned to = static_cast<unsigned>(std::clamp(static_cast<int>(now) + step, 1, static_cast<int>(most)));
    set_pool(max_offset, to);
    return "";
}

void restore_party() {
    for (std::uint32_t n = 0; n < 5; ++n) {
        const std::uint32_t base = kStats + n * kStatsStride;
        write16(base + 0x22, read16(base + 0x20));
        write16(base + 0x26, read16(base + 0x24));
    }
}

}  // namespace

bool available(const std::string &serial) { return ps2::legaia::is_usa(serial) || ps2::legaia::is_pal(serial); }

// The field's own test before it reads the player's buttons (0x2BBA20-0x2BBAC8, where Circle opens the field menu): the flags word
// gp-0x1150 must have none of 0x1, 0x4, 0x8 (its menu is open), 0x10, 0x40, 0x80 (other times the field takes no buttons). The title screen walks the
// field too: its state word 0x422F7C is 100-102 there.
constexpr std::uint32_t kFieldBusy = 0x1 | 0x4 | 0x8 | 0x10 | 0x40 | 0x80;  // (kFieldFlags: the word)
constexpr Address kTitleState{0x422F7C};
bool on_field() {
    const std::uint32_t title = read32(kTitleState);
    return game_loaded() && read32(kFieldState) == kFieldWalking && (read32(kFieldFlags) & kFieldBusy) == 0 && !(title >= 100 && title <= 102);
}

bool battle_action() {
    if (!game_loaded()) return false;
    const std::uint32_t state = read32(kFieldState);
    return (state == kFieldBattle || state == kFieldBattle + 1) && read32(Address{0x4A3C98}) == 0;
}

int skip_part() {
    if (!scene_playing()) return 0;
    const std::uint32_t state = read32(kFieldState);
    if (state != kFieldBattle && state != kFieldBattle + 1) return 1;
    // The battle's step: 2 to 9 commands are chosen, 10 and 11 one fighter's turn, 12 it is over (then 10 for the next), 14 won
    const std::uint32_t step = read32(Address{0x4A4388});
    if (step == 10 || step == 11) return 2;
    if (step == 12) return 3;
    return battle_action() ? 4 + static_cast<int>(step & 0xFFFF) : 0;
}

bool scene_playing() {
    if (!game_loaded()) return false;
    const std::uint32_t title = read32(kTitleState);
    if (title >= 100 && title <= 102) return false;
    const std::uint32_t flags = read32(kFieldFlags);
    if (flags & (0x4 | 0x8)) return false;  // the field menu (Circle sets 0x8)
    // 0x1 / 0x2: a story script has the field (a new game's opening holds 0x103 until Lang walks at frame ~7560)
    return read32(kFieldState) != kFieldWalking || (flags & (0x1 | 0x2 | 0x10 | 0x40 | 0x80)) != 0;
}

std::vector<Row> rows() {
    std::vector<Row> r(kRows);
    const bool loaded = game_loaded();
    r[kTeleport] = {"Teleport to", std::string(kAreas[g_area].name), "Travel"};
    {
        const std::vector<std::string> maps = loaded ? area_maps() : std::vector<std::string>{};
        static std::string area_seen;
        if (const std::string area = current_area_file(); area != area_seen) area_seen = area, g_map = -1;  // a new area: start at its map now
        if (maps.empty()) r[kMap] = {"Map in this area", "-"};
        else {
            if (g_map < 0 || g_map >= static_cast<int>(maps.size())) g_map = std::clamp(static_cast<int>(read32(kMapIndex)), 0, static_cast<int>(maps.size()) - 1);
            r[kMap] = {"Map in this area (" + current_area_file() + ")", maps[static_cast<std::size_t>(g_map)] + "  " + std::to_string(g_map + 1) + "/" + std::to_string(maps.size())};
        }
    }
    r[kBoss] = {"Boss fight", boss_label(kBosses[g_boss]), "Battle"};
    g_cutscene = std::clamp(g_cutscene, 0, kCutsceneCount - 1);
    r[kCutscene] = {"Play cutscene", kCutscenes[g_cutscene].name, "Cutscenes"};
    r[kCharacter] = {"Character", character_name(g_character), "Characters"};
    const std::uint32_t base = character_base();
    const auto number = [&](std::uint32_t offset) { return loaded ? std::to_string(read16(base + offset)) : std::string("-"); };
    r[kHp] = {"HP", loaded ? number(0x22) + " / " + number(0x20) : "-"};
    r[kMp] = {"MP", loaded ? number(0x26) + " / " + number(0x24) : "-"};
    for (int i = 0; i < kStatCount; ++i) r[kFirstStat + i] = {kStatRows[i].name, number(kStatRows[i].offset)};
    r[kMaxOut] = {"Max out " + character_name(g_character), ""};
    r[kRestore] = {"Restore the party's HP and MP", ""};
    r[kMoney] = {"Money", loaded ? std::to_string(read32(kGame)) + " G" : "-", "Money and items"};
    r[kGroup] = {"Item group", kGroups[g_group].name};
    const std::vector<Item> &list = loaded ? items() : g_items;
    if (list.empty()) r[kItem] = {"Give item", "-"};
    else {
        g_item = std::clamp(g_item, 0, static_cast<int>(list.size()) - 1);
        const Item &it = list[static_cast<std::size_t>(g_item)];
        r[kItem] = {"Give item (have " + std::to_string(item_count(it.id)) + ")", it.name};
    }
    r[kAmount] = {"How many", std::to_string(g_amount)};
    r[kGiveGroup] = {"Give every item in this group", ""};
    return r;
}

std::string help(int row) {
    switch (row) {
    case kTeleport: return "Enter: go there. The story stays where it is";
    case kMap: return "Enter: go to this map of the area you are in";
    case kBoss: return "< > choose   Enter: fight it alone, here";
    case kCutscene: return "Enter: play. Ends on the title: save first";
    case kCharacter: return "The character the lines below change";
    case kHp: case kMp: return "Type a number to set and fill the maximum   Enter: max";
    case kMaxOut: return "HP 9999, MP 999 and every stat 999";
    case kMoney: return "Type a number   < > 10000 G   Enter: max";
    case kAmount: return "Type 1 to 99   < > choose a preset";
    case kItem: return "< > choose   Enter: give (when the game goes on)";
    case kGiveGroup: return "Gives \"How many\" of each item in the group";
    default: return row >= kFirstStat && row < kFirstStat + kStatCount ? "Type a number   < > 10   Enter: max" : "";
    }
}

unsigned number_limit(int row) {
    if (row == kAmount) return 99;
    if (row == kHp) return kMaxHp;
    if (row == kMp) return kMaxMp;
    if (row == kMoney) return kMaxMoney;
    if (row >= kFirstStat && row < kFirstStat + kStatCount) return kMaxStat;
    return 0;
}

std::string set_number(int row, unsigned value) {
    const unsigned max = number_limit(row);
    if (!max) return "Choose a numeric row";
    const unsigned min = (row == kHp || row == kMp || row == kAmount) ? 1 : 0;
    if (value < min || value > max) return "Enter a value from " + std::to_string(min) + " to " + std::to_string(max);
    if (row != kAmount && !game_loaded()) return "Load a save first";
    switch (row) {
    case kHp: set_pool(0x20, value); break;
    case kMp: set_pool(0x24, value); break;
    case kMoney: write32(kGame, value); break;
    case kAmount: g_amount = static_cast<int>(value); break;
    default: set_stat_value(kStatRows[row - kFirstStat].offset, value); break;
    }
    return {};
}

std::string side(int row, int step) {
    const auto cycle = [step](int value, int count) { return count > 0 ? (value + step % count + count) % count : 0; };
    if (!game_loaded() && row != kTeleport && row != kBoss && row != kCutscene && row != kGroup && row != kAmount && row != kCharacter) return "Load a save first";
    switch (row) {
    case kTeleport: g_area = cycle(g_area, kAreaCount); return "";
    case kMap: g_map = cycle(g_map, static_cast<int>(area_maps().size())); return "";
    case kBoss: g_boss = cycle(g_boss, kBossCount); return "";
    case kCutscene: g_cutscene = cycle(g_cutscene, kCutsceneCount); return "";
    case kCharacter: g_character = cycle(g_character, 5); return "";
    case kHp: return change_pool(0x20, step * 100, kMaxHp);
    case kMp: return change_pool(0x24, step * 10, kMaxMp);
    case kMoney: {
        const std::int64_t to = std::clamp<std::int64_t>(static_cast<std::int64_t>(read32(kGame)) + step * 10000, 0, kMaxMoney);
        write32(kGame, static_cast<std::uint32_t>(to));
        return "";
    }
    case kGroup: g_group = cycle(g_group, kGroupCount); return "";
    case kItem: g_item = cycle(g_item, static_cast<int>(items().size())); return "";
    case kAmount: {
        const auto first = std::begin(kAmounts), last = std::end(kAmounts);
        const auto next = step > 0 ? std::upper_bound(first, last, g_amount) : std::lower_bound(first, last, g_amount);
        g_amount = step > 0 ? (next == last ? *first : *next) : (next == first ? *(last - 1) : *(next - 1));
        return "";
    }
    default:
        if (row >= kFirstStat && row < kFirstStat + kStatCount) return change_stat(kStatRows[row - kFirstStat].offset, step * 10, kMaxStat);
        return "";
    }
}

std::string choose(int row, bool &close) {
    close = false;
    if (row == kCharacter || row == kGroup || row == kAmount) return side(row, 1);
    if (!game_loaded()) return "Load a save first";
    switch (row) {
    case kTeleport: {
        const std::string why = teleport(kAreas[g_area].file, 0);
        close = why.empty();
        return why.empty() ? std::string("Teleported to ") + kAreas[g_area].name : why;
    }
    case kMap: {
        const std::vector<std::string> maps = area_maps();
        if (maps.empty() || g_map < 0) return "No map list here";
        const std::string why = teleport(current_area_file(), static_cast<unsigned>(g_map));
        close = why.empty();
        return why.empty() ? "Teleported to " + maps[static_cast<std::size_t>(g_map)] : why;
    }
    case kBoss: {
        const std::string why = fight(kBosses[g_boss]);
        close = why.empty();
        return why.empty() ? std::string("Fighting ") + kBosses[g_boss].name : why;
    }
    case kCutscene: {
        const std::string why = play_cutscene(g_cutscene);
        close = why.empty();
        return why.empty() ? std::string("Playing ") + kCutscenes[g_cutscene].name : why;
    }
    case kHp: change_pool(0x20, kMaxHp, kMaxHp); return "HP " + std::to_string(kMaxHp);
    case kMp: change_pool(0x24, kMaxMp, kMaxMp); return "MP " + std::to_string(kMaxMp);
    case kMaxOut:
        change_pool(0x20, kMaxHp, kMaxHp);
        change_pool(0x24, kMaxMp, kMaxMp);
        for (const Stat &s : kStatRows) set_stat_value(s.offset, kMaxStat);
        return character_name(g_character) + " maxed out";
    case kRestore: restore_party(); return "HP and MP restored";
    case kMoney: write32(kGame, kMaxMoney); return "Money " + std::to_string(kMaxMoney) + " G";
    case kItem: {
        const std::vector<Item> &list = items();
        if (list.empty()) return "";
        const Item &it = list[static_cast<std::size_t>(std::clamp(g_item, 0, static_cast<int>(list.size()) - 1))];
        give(it.id, g_amount);
        std::fprintf(stderr, "[cheats] give %d x item %u (%s)\n", g_amount, it.id, it.name.c_str());
        return "Gave " + std::to_string(g_amount) + " x " + it.name;
    }
    case kGiveGroup: {
        const std::vector<Item> &list = items();
        for (const Item &it : list) give(it.id, g_amount);
        std::fprintf(stderr, "[cheats] give %d x each of %zu items (%s)\n", g_amount, list.size(), kGroups[g_group].name);
        return "Gave " + std::to_string(list.size()) + " items x " + std::to_string(g_amount);
    }
    default:
        if (row >= kFirstStat && row < kFirstStat + kStatCount) {
            set_stat_value(kStatRows[row - kFirstStat].offset, kMaxStat);
            return std::string(kStatRows[row - kFirstStat].name) + " " + std::to_string(kMaxStat);
        }
        return "";
    }
}

std::string fight_monster(int id) {
    for (const Boss &b : kBosses)
        if (b.id == id) return fight(b);
    return "No such boss";
}

}  // namespace cheats

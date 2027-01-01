#pragma once
// Legaia 2: Duel Saga came out as two programs Mystics can build: USA (SLUS-20414) and Europe / PAL (SLES-50891). They are the same program but
// for a few small changes, so the same things are in memory, some bytes further on in the PAL one. The source names every place by its
// address in the USA program, as GAME_PATCHES.md does; Address gives the one in the program that runs.
#include <cstdint>
#include <string>

namespace ps2::legaia {

inline bool g_pal = false;  // the PAL program runs (set once, before the game starts)

// "SLES_508.91", "SLES-50891"
inline bool is_pal(const std::string &serial) { return serial == "SLES_508.91" || serial == "SLES-50891"; }
inline bool is_usa(const std::string &serial) { return serial == "SLUS_204.14" || serial == "SLUS-20414"; }

// How far a place of the USA program is moved in the PAL one. Found by lining the two programs up instruction by instruction and comparing the
// addresses they use. Routines move one by one, so those the host calls are listed themselves; the data moved in blocks. An
// address that is in none of them is 0: nothing may be read or written there by guess.
constexpr std::uint32_t pal_address(std::uint32_t usa) {
    struct Block {
        std::uint32_t first, last;
        std::int32_t moved;
    };
    constexpr Block kBlocks[] = {
        {0x12AB60, 0x12AB60, 0x90},     // forget the motions read ahead (system.cpp party_switch)
        {0x16BEA8, 0x16BEA8, 0x90},     // the slot machine's update
        {0x254D00, 0x254D00, -0x370},   // AddItem
        {0x314720, 0x319260, 0x500},    {0x3201D0, 0x33EBE8, 0x2760}, {0x340880, 0x3BFFF0, 0x2780}, {0x3C0590, 0x40CD80, 0x27F0},
        {0x4170A8, 0x4238F0, 0x27F0},   {0x428E40, 0x43E298, 0x2850}, {0x49D280, 0x49EBEC, 0x2A00}, {0x49EC20, 0x4A0D48, 0x2A08},
        {0x4A3B70, 0x4A414C, 0x2A20},   {0x4A4180, 0x5A8900, 0x2A00}, {0x5A9380, 0x63489C, 0x2780},
    };
    for (const Block &b : kBlocks)
        if (usa >= b.first && usa <= b.last) return usa + static_cast<std::uint32_t>(b.moved);
    return 0;
}

// constexpr Address kMoney{0x3FC3B8}; used as a number it is the address in the program that runs.
struct Address {
    std::uint32_t usa;
    operator std::uint32_t() const { return g_pal ? pal_address(usa) : usa; }
};

}  // namespace ps2::legaia

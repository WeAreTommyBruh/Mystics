#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ps2::disc {

inline constexpr std::uint32_t kSector = 2048;

struct Entry {
    std::uint32_t sector;
    std::uint32_t size;
    bool directory;
};

using Reader = std::function<std::size_t(std::uint64_t offset, void *out, std::size_t size)>;
using Probe = std::function<bool(std::uint64_t offset, std::size_t size)>;

bool open(const std::string &path);
bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe = {});
bool is_open();
bool read(std::uint32_t sector, std::uint32_t count, void *out);
// A change to what the game reads (Legaia 2's host/undub.cpp): called after every read with the sectors read, which it may change; it may
// also serve sectors past the end of the image (they read as zeros otherwise). Returns true when it served any of them.
using Patch = std::function<bool(std::uint32_t sector, std::uint32_t count, std::uint8_t *out)>;
void set_patch(Patch patch);
bool ready(std::uint32_t sector, std::uint32_t count);

// Native loading (Settings > System > Native loading; PS2_NATIVE_LOADING=0/1 wins over the setting). On: a disc read takes the game's clock only
// what a fast PC drive needs, not the console drive's 8 to 10 MB/s. Off: the drive's pace as before.
void set_native_loading(bool on);
bool native_loading();
// How long a read of `sectors` takes on the game's clock, in microseconds; `per_sector` is the emulated drive's own figure.
std::uint64_t read_usec(std::uint32_t sectors, std::uint32_t per_sector);
// Streaming: a worker thread reads the image ahead of the game, ready() answers false while a read is still on its way, and the game goes on
// meanwhile (its read ends a little later) instead of the whole program waiting for the drive. Only for runs in a window: how fast the PC's
// drive answers then moves the game's clock a little, so a repeatable headless run leaves it off. PS2_DISC_STREAM=0/1 wins.
void set_streaming(bool on);
std::optional<Entry> find(const std::string &path);  // layer 0's file system first, as cdvdman's sceCdSearchFile
std::optional<Entry> find(const std::string &path, int layer);  // sceCdLayerSearchFile: layer 1's entry when it has one
std::uint32_t layer1_start();
std::uint64_t sector_count();

// Read SYSTEM.CNF's BOOT2 file from the open ISO without extracting it. Returns its guest path and exact ELF bytes.
// Host allocation limits: 64 KiB for SYSTEM.CNF and 128 MiB for the ELF (including non-loadable/debug data).
// On failure outputs are cleared and why explains the problem.
bool read_boot_elf(std::string &program, std::vector<std::uint8_t> &elf, std::string &why);

}

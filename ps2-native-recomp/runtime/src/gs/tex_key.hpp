// The number a texture is known by in an index of replacement textures (tex_pack.hpp). Both renderers have to find the same one for the same
// texture, so that a pack made with one works in the other: the painter (gpu/gpu.cpp) and PCSX2's (pcsx2/textures.cpp) compute it here.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ps2::gs {

inline std::uint64_t mix64(std::uint64_t a, std::uint64_t b) {
    std::uint64_t z = a ^ (b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2));
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// The number of n bytes, of which it looks at 64 places or so. read(i, count): the count (up to 8) bytes from i on, the first lowest.
template <typename Read>
inline std::uint64_t content_key_of(std::size_t n, const Read &read) {
    std::uint64_t h = static_cast<std::uint64_t>(n) * 0x9E3779B97F4A7C15ull;
    const auto mix = [&h](std::uint64_t v) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h *= 0xBF58476D1CE4E5B9ull;
    };
    const std::size_t step = std::max<std::size_t>(8, (n / 64) & ~static_cast<std::size_t>(7));
    for (std::size_t i = 0; i + 8 <= n; i += step) mix(read(i, std::size_t{8}));
    const std::size_t rest = std::min<std::size_t>(n, 8);
    mix(read(n - rest, rest));
    return h;
}

inline std::uint64_t content_key(const std::uint8_t *p, std::size_t n) {
    return content_key_of(n, [p](std::size_t i, std::size_t count) {
        std::uint64_t v = 0;
        std::memcpy(&v, p + i, count);
        return v;
    });
}

// The number of a texture with its colour table: entry(k) is entry k of the 16 or 256 it has, as the table holds it (16 bits for a 16-bit
// colour, the alpha left out of a 24-bit one). 0 and 1 are no numbers.
template <typename Entry>
inline std::uint64_t palette_key(std::uint64_t base_key, std::uint32_t entries, const Entry &entry) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (std::uint32_t k = 0; k < entries; ++k) {
        h ^= static_cast<std::uint32_t>(entry(k));
        h *= 0x100000001b3ull;
    }
    const std::uint64_t combined = mix64(base_key, h);
    return combined > 1 ? combined : base_key;
}

}  // namespace ps2::gs

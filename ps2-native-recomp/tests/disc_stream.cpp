// The disc image read ahead on a worker thread (runtime/src/disc_stream.hpp): whatever the order of the reads, the bytes are the file's own; reads
// that cannot come from it are refused, so the caller reads the file itself; an image that ends early is noticed instead of waited for.
#include "../runtime/src/disc_stream.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <random>

namespace {
int g_failed = 0;
void check(bool ok, const char *what) {
    if (!ok) ++g_failed;
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
}
std::uint8_t byte_at(std::uint64_t i) { return static_cast<std::uint8_t>((i * 0x9E3779B97F4A7C15ull) >> 56 ^ (i >> 13)); }
bool wait_ready(ps2::disc::Stream &s, std::uint64_t offset, std::size_t bytes) {
    for (int i = 0; i < 20000; ++i) {
        if (s.ready(offset, bytes)) return true;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return false;
}
}

int main() {
    using ps2::disc::Stream;
    const auto path = std::filesystem::temp_directory_path() / "ps2_disc_stream_test.bin";
    const std::uint64_t size = (96ull << 20) + 2048 * 3;  // more than is kept in memory, and no whole number of chunks
    {
        std::FILE *f = std::fopen(path.string().c_str(), "wb");
        if (!f) return 1;
        std::vector<std::uint8_t> block(1 << 20);
        for (std::uint64_t at = 0; at < size; at += block.size()) {
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(block.size(), size - at));
            for (std::size_t i = 0; i < n; ++i) block[i] = byte_at(at + i);
            std::fwrite(block.data(), 1, n, f);
        }
        std::fclose(f);
    }
    std::vector<std::uint8_t> out;
    const auto same = [&](Stream &s, std::uint64_t offset, std::size_t bytes) {
        out.assign(bytes, 0);
        if (!s.read(offset, out.data(), bytes)) return false;
        for (std::size_t i = 0; i < bytes; ++i)
            if (out[i] != byte_at(offset + i)) return false;
        return true;
    };
    {
        Stream s(path.string(), size);
        out.resize(2048);
        check(!s.read(0, out.data(), 2048), "a read nobody asked for ahead is refused");
        bool good = true;
        for (std::uint64_t at = 0; at + 65536 <= size && good; at += 65536) good = wait_ready(s, at, 65536) && same(s, at, 65536);
        check(good, "front to back, the whole image");
        std::mt19937_64 random(1);
        for (int i = 0; i < 3000 && good; ++i) {
            const std::size_t bytes = 2048 * (1 + random() % 600);
            const std::uint64_t at = random() % ((size - bytes) / 2048) * 2048;
            good = wait_ready(s, at, bytes) && same(s, at, bytes);
        }
        check(good, "3000 reads all over it, with chunks dropped and read again");
        good = true;
        for (int i = 0; i < 500 && good; ++i) {  // read() right after ready() said no: it waits
            const std::uint64_t at = random() % ((size - 300000) / 2048) * 2048;
            s.ready(at, 300000);
            good = same(s, at, 300000);
        }
        check(good, "a read that is still on its way is waited for");
        check(wait_ready(s, size - 2048, 2048) && same(s, size - 2048, 2048), "the last sector");
        check(s.ready(size - 2048, 4096) && !s.read(size - 2048, out.data(), 4096), "past the end: left to the caller");
    }
    {
        Stream s(path.string(), size * 2);  // says it is longer than it is
        check(wait_ready(s, size + (4u << 20), 2048), "a drive that fails is not waited for");
        out.resize(2048);
        check(!s.read(size + (4u << 20), out.data(), 2048), "and its read is left to the caller");
    }
    std::filesystem::remove(path);
    return g_failed ? 1 : 0;
}

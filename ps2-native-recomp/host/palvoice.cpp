#include "palvoice.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace palvoice {

namespace {

// The files are PS2 ADPCM at 48000 Hz: blocks of 16 bytes with 28 samples, 64 blocks (1024 bytes) of the left channel, then 64 of the right
constexpr std::size_t kBlock = 16, kRun = 1024, kSamples = 28, kSector = 2048;
constexpr std::size_t kSectorSamples = kRun / kBlock * kSamples;  // 1792 a channel
constexpr std::size_t kStep = 480;                                // the sound is made 10 ms at a time
constexpr std::size_t kFade = 384;                                // one place goes over into another in 8 ms
constexpr std::size_t kLate = 48000 / 50;                         // 20 ms late: time to leave something out
constexpr std::size_t kLatest = 48000 / 4;                        // 250 ms late: as fast as it gets
constexpr int kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

struct File {
    const char *name;
    std::uint16_t sectors;
};
#include "palvoice_files.inc"

int predicted(int filter, const int (&last)[2]) { return (last[0] * kFilter[filter][0] + last[1] * kFilter[filter][1]) / 64; }

void decode_block(const std::uint8_t *p, int (&last)[2], std::int16_t *out) {
    const int shift = p[0] & 15, filter = std::min(p[0] >> 4, 4);
    for (std::size_t i = 0; i < kSamples; ++i) {
        int nibble = p[2 + i / 2] >> (i & 1 ? 4 : 0) & 15;
        if (nibble > 7) nibble -= 16;
        const int v = std::clamp(((nibble * 4096) >> shift) + predicted(filter, last), -32768, 32767);
        last[1] = last[0], last[0] = v;
        out[i] = static_cast<std::int16_t>(v);
    }
}

void encode_block(const std::int16_t *in, int (&last)[2], std::uint8_t *p) {
    // the filter that leaves the least to write, by the samples as they are
    int best = 0, least = INT32_MAX;
    for (int filter = 0; filter < 5; ++filter) {
        int h[2] = {last[0], last[1]}, most = 0;
        for (std::size_t i = 0; i < kSamples; ++i) {
            most = std::max(most, std::abs(in[i] - predicted(filter, h)));
            h[1] = h[0], h[0] = in[i];
        }
        if (most < least) least = most, best = filter;
    }
    int shift = 12;
    while (shift > 0 && (7 * 4096 >> shift) < least) --shift;
    p[0] = static_cast<std::uint8_t>(best << 4 | shift), p[1] = 2;
    std::memset(p + 2, 0, kBlock - 2);
    for (std::size_t i = 0; i < kSamples; ++i) {
        const int guess = predicted(best, last), unit = 4096 >> shift;
        const int rest = in[i] - guess, nibble = std::clamp((rest + (rest >= 0 ? unit / 2 : -unit / 2)) / unit, -8, 7);
        p[2 + i / 2] |= static_cast<std::uint8_t>((nibble & 15) << (i & 1 ? 4 : 0));
        last[1] = last[0], last[0] = std::clamp(((nibble * 4096) >> shift) + guess, -32768, 32767);
    }
}

}  // namespace

std::uint32_t usa_sectors(std::string_view folder, std::string_view file) {
    const auto in = [&](const auto &files) -> std::uint32_t {
        for (const File &f : files)
            if (file == f.name) return f.sectors;
        return 0;
    };
    if (folder == "evena") return in(kScenes);
    if (folder == "sesp01") return in(kShouts);
    if (folder == "voicar01") return in(kClips);
    return 0;
}

Retimed::Retimed(Read read, std::uint32_t pal_sectors, std::uint32_t usa_sectors) : read_(std::move(read)), pal_sectors_(pal_sectors), usa_sectors_(usa_sectors) {}

void Retimed::decode_to(std::size_t sample) {
    while (in_[0].size() < sample) {
        constexpr std::uint32_t kAtOnce = 32;
        std::uint8_t bytes[kAtOnce * kSector] = {};
        const std::uint32_t count = std::min(kAtOnce, pal_sectors_ - read_sectors_);
        const std::size_t from = in_[0].size();
        for (auto &channel : in_) channel.resize(from + kAtOnce * kSectorSamples);
        if (!count || !read_(read_sectors_, count, bytes)) {
            read_sectors_ = pal_sectors_;  // after its end: silence
            continue;
        }
        read_sectors_ += count;
        for (std::size_t s = 0; s < count; ++s)
            for (std::size_t c = 0; c < 2; ++c)
                for (std::size_t b = 0; b < kRun / kBlock; ++b)
                    decode_block(&bytes[s * kSector + c * kRun + b * kBlock], decoded_[c], &in_[c][from + s * kSectorSamples + b * kSamples]);
    }
}

// Is the 10 ms from here on far below what was heard lately?
bool Retimed::quiet(std::size_t at) {
    float sum = 0;
    for (std::size_t i = 0; i < kStep; ++i) sum += static_cast<float>(in_[0][at + i]) * in_[0][at + i] + static_cast<float>(in_[1][at + i]) * in_[1][at + i];
    const float now = std::sqrt(sum / (2 * kStep));
    loud_ = std::max(loud_ * 0.996f, now);  // forgets half of it in 1.7 s
    return now < 60.0f || now < loud_ * 0.08f;
}

// How well the sound at b would go on from the one at a: 1 the same shape, 0 nothing in common
float Retimed::likeness(std::size_t a, std::size_t b) const {
    float both = 0, one = 1, other = 1;
    for (std::size_t i = 0; i < kFade; i += 4) {
        const float x = static_cast<float>(in_[0][a + i]) + in_[1][a + i], y = static_cast<float>(in_[0][b + i]) + in_[1][b + i];
        both += x * y, one += x * x, other += y * y;
    }
    return both / std::sqrt(one * other);
}

void Retimed::more() {
    const std::size_t made = out_[0].size(), due = made * 6 / 5;  // where in the PAL file the sound of this moment is
    decode_to(std::max(due, at_) + 4 * 48000 / 10);
    std::size_t to = at_;  // where the sound goes on from: here, or later
    if (due > at_ + kLate) {
        const std::size_t late = due - at_;
        // Quiet: all of it at once. The quiet must last: a sound that starts in between is not to lose its start
        bool skip = quiet(at_);
        std::size_t end = at_ + kStep;
        if (skip) {
            const float loud = loud_;
            while (end < due && quiet(end)) end += kStep;
            loud_ = loud;
        }
        if (skip && end > at_ + kStep) to = std::min(end - kStep / 2, due);
        else if (made / kStep % 5 == 0) {
            // Not quiet: 5 to 13 ms of every 50, the piece that fits best, more the later it is
            const std::size_t want = 240 + 400 * std::min(late, kLatest) / kLatest;
            if (late > kLatest / 4) {
                float best = -2;
                std::size_t found = want;
                for (std::size_t by = want - 200; by <= want + 200; by += 4)
                    if (const float l = likeness(at_, at_ + by); l > best) best = l, found = by;
                to = at_ + found;
            }
        }
    } else {
        quiet(at_);
    }
    for (std::size_t c = 0; c < 2; ++c) {
        out_[c].resize(made + kStep);
        std::int16_t *out = &out_[c][made];
        for (std::size_t i = 0; i < kStep; ++i) {
            const float in = to == at_ ? 1.0f : std::min(1.0f, static_cast<float>(i) / kFade);
            out[i] = static_cast<std::int16_t>(std::lround(in_[c][to + i] * in + in_[c][at_ + i] * (1 - in)));
        }
    }
    at_ = to + kStep;
}

void Retimed::encode() {
    const std::size_t sector = file_.size() / kSector, first = sector * kSectorSamples;
    while (out_[0].size() < first + kSectorSamples) more();
    file_.resize(file_.size() + kSector);
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t b = 0; b < kRun / kBlock; ++b) encode_block(&out_[c][first + b * kSamples], encoded_[c], &file_[sector * kSector + c * kRun + b * kBlock]);
}

void Retimed::sectors(std::uint32_t at, std::uint32_t count, std::uint8_t *out) {
    const std::uint32_t end = std::min(at + count, usa_sectors_);
    while (file_.size() < std::size_t{end} * kSector) encode();
    std::memset(out, 0, std::size_t{count} * kSector);
    if (at < end) std::memcpy(out, &file_[std::size_t{at} * kSector], std::size_t{end - at} * kSector);
}

}  // namespace palvoice

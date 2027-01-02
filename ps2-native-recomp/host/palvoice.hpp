#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

// Legaia 2's PAL version at 60 pictures a second (GAME_PATCHES.md, "The PAL version"). The PAL disc's story scenes, battle shouts and some voice clips
// have the same lines as the USA disc's, each at its own speed, but 1.2 times as late, to fit the pictures at 50 a second. At 60 they must
// come when they do in the USA version. host/undub.cpp takes those files from the player's USA disc when there is one, and from here otherwise.
namespace palvoice {

// The size in sectors of the USA disc's file of this name ("evena", "s05_b"), or 0 when the PAL file is not one of those: the same as the USA one, or
// another recording.
std::uint32_t usa_sectors(std::string_view folder, std::string_view file);

// A PAL file with its sounds moved to 5/6 of their times. Where it is quiet, time is left out; where it is not, a sound goes on at its own speed until it
// is a little late, and then up to a quarter faster at the same pitch. Made piece by piece, as the game reads it.
class Retimed {
public:
    using Read = std::function<bool(std::uint32_t sector, std::uint32_t count, std::uint8_t *out)>;  // sectors of the PAL file
    Retimed(Read read, std::uint32_t pal_sectors, std::uint32_t usa_sectors);
    void sectors(std::uint32_t at, std::uint32_t count, std::uint8_t *out);

private:
    void decode_to(std::size_t sample);  // the PAL file's sound, at least to this sample
    void more();                         // the next piece of the sound made
    void encode();                       // and of the file
    bool quiet(std::size_t at);
    float likeness(std::size_t a, std::size_t b) const;

    Read read_;
    std::uint32_t pal_sectors_, usa_sectors_;
    std::vector<std::int16_t> in_[2], out_[2];  // left and right, at 48000 Hz; in_ with silence after the file's end
    std::uint32_t read_sectors_ = 0;
    int decoded_[2][2] = {}, encoded_[2][2] = {};  // the last two samples of each channel
    std::size_t at_ = 0;                           // the next sample of in_ to copy
    float loud_ = 0;                               // how loud it has been lately
    std::vector<std::uint8_t> file_;               // the file made so far, whole 2048-byte pieces
};

}  // namespace palvoice

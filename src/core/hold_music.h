#pragma once

// The sound a held call hears, made ready for the line: 8 kHz mono, an even
// loudness, no click where it starts again. Files are read by audio/music_file.

#include <cstdint>
#include <memory>
#include <vector>

namespace sosip {

constexpr std::uint32_t kHoldMusicRate = 8000;
constexpr int kHoldMusicMaxSeconds = 300; // a longer file is cut here

using HoldMusic = std::shared_ptr<const std::vector<std::int16_t>>;

// mono: samples of -1..1 at the given rate. Empty when there is nothing to
// hear (no samples, or silence).
std::vector<std::int16_t> make_hold_music(const std::vector<float> &mono, std::uint32_t rate);

} // namespace sosip

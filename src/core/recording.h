#pragma once

// Pure pieces of call recording: the file name, the WAV header and the
// stereo mixer that pairs our microphone (left) with the peer (right).
// The audio itself is tapped by sip/call_recorder.cpp.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace sosip {

// "2026-12-22_14-05-09_<number>.wav" in local time; characters Windows
// does not allow in a file name, control characters and everything outside ASCII
// become '_' (the number comes from the network), the number part is cut
// to 64 characters, and an empty one is "call".
std::string recording_file_name(long long unix_time, std::string_view number);

// Create a file for writing without ever replacing one: when path is
// taken, "name_2.wav", "name_3.wav", ... is tried, and path is set to the
// name used. Null when nothing could be created.
std::FILE *create_new_file(std::filesystem::path &path);

// The 44-byte header of a PCM 16-bit WAV file with data_bytes of samples.
std::string wav_header(std::uint32_t sample_rate, std::uint16_t channels, std::uint32_t data_bytes);

// Pairs two mono streams into interleaved stereo frames (left, right).
// Samples are paired as they arrive; when one side falls behind the other
// by more than max_lag samples (no RTP from the peer, a stalled device),
// the missing side is filled with silence so the file keeps time. A side that
// comes back after such a gap goes on at the present moment: it is not paired
// with what the other side said during the gap.
class StereoMixer {
public:
    explicit StereoMixer(std::size_t max_lag) : max_lag_(max_lag) {}

    void push_left(const std::int16_t *samples, std::size_t count);
    void push_right(const std::int16_t *samples, std::size_t count);
    // Interleaved samples ready to be written (may be empty).
    std::vector<std::int16_t> take();
    // Everything left, the shorter side padded with silence.
    std::vector<std::int16_t> flush();

private:
    std::vector<std::int16_t> pair_available(bool pad);
    void push(std::deque<std::int16_t> &side, const std::deque<std::int16_t> &other,
              const std::int16_t *samples, std::size_t count);

    std::size_t max_lag_;
    std::deque<std::int16_t> left_;
    std::deque<std::int16_t> right_;
};

} // namespace sosip

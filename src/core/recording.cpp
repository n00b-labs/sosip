#include "core/recording.h"

#include <cerrno>
#include <cstring>
#include <ctime>

namespace sosip {

std::string recording_file_name(long long unix_time, std::string_view number) {
    const std::time_t t = static_cast<std::time_t>(unix_time);
    std::tm local{};
    char stamp[32] = "0000-00-00_00-00-00";
    if (localtime_s(&local, &t) == 0)
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &local);
    std::string part;
    for (const char c : number.substr(0, 64)) {
        const unsigned char u = static_cast<unsigned char>(c);
        part += (u < 0x20 || u >= 0x7f || std::strchr("\\/:*?\"<>|", c)) ? '_' : c;
    }
    // Windows strips trailing dots and spaces from names.
    while (!part.empty() && (part.back() == '.' || part.back() == ' '))
        part.pop_back();
    if (part.empty())
        part = "call";
    return std::string(stamp) + "_" + part + ".wav";
}

std::FILE *create_new_file(std::filesystem::path &path) {
    const std::filesystem::path wanted = path;
    for (int n = 1; n <= 1000; ++n) {
        if (n > 1) {
            path = wanted.parent_path() / wanted.stem();
            path += "_" + std::to_string(n);
            path += wanted.extension();
        }
        errno = 0;
        if (std::FILE *file = _wfopen(path.c_str(), L"wbx"))
            return file;
        if (errno != EEXIST)
            break;
    }
    path = wanted;
    return nullptr;
}

std::string wav_header(std::uint32_t sample_rate, std::uint16_t channels, std::uint32_t data_bytes) {
    std::string h;
    const auto u32 = [&h](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            h += static_cast<char>((v >> (8 * i)) & 0xff);
    };
    const auto u16 = [&h](std::uint16_t v) {
        h += static_cast<char>(v & 0xff);
        h += static_cast<char>(v >> 8);
    };
    const std::uint16_t block = static_cast<std::uint16_t>(channels * 2);
    h += "RIFF";
    u32(36 + data_bytes);
    h += "WAVEfmt ";
    u32(16);
    u16(1); // PCM
    u16(channels);
    u32(sample_rate);
    u32(sample_rate * block);
    u16(block);
    u16(16);
    h += "data";
    u32(data_bytes);
    return h;
}

void StereoMixer::push(std::deque<std::int16_t> &side, const std::deque<std::int16_t> &other,
                       const std::int16_t *samples, std::size_t count) {
    // Less than this is network jitter; more is a gap (see the header).
    const std::size_t gap = max_lag_ * 3 / 5;
    if (other.size() > side.size() + count + gap)
        side.insert(side.end(), other.size() - side.size() - count, 0);
    side.insert(side.end(), samples, samples + count);
}

void StereoMixer::push_left(const std::int16_t *samples, std::size_t count) {
    push(left_, right_, samples, count);
}

void StereoMixer::push_right(const std::int16_t *samples, std::size_t count) {
    push(right_, left_, samples, count);
}

std::vector<std::int16_t> StereoMixer::pair_available(bool pad) {
    std::vector<std::int16_t> out;
    std::size_t pairs = left_.size() < right_.size() ? left_.size() : right_.size();
    const std::size_t longer = left_.size() > right_.size() ? left_.size() : right_.size();
    // One side is too far behind: the gap becomes silence on that side.
    if (pad || longer - pairs > max_lag_)
        pairs = pad ? longer : longer - max_lag_;
    out.reserve(pairs * 2);
    for (std::size_t i = 0; i < pairs; ++i) {
        std::int16_t l = 0, r = 0;
        if (!left_.empty()) {
            l = left_.front();
            left_.pop_front();
        }
        if (!right_.empty()) {
            r = right_.front();
            right_.pop_front();
        }
        out.push_back(l);
        out.push_back(r);
    }
    return out;
}

std::vector<std::int16_t> StereoMixer::take() { return pair_available(false); }

std::vector<std::int16_t> StereoMixer::flush() { return pair_available(true); }

} // namespace sosip

#include "support/text.h"

namespace sosip {
namespace {

// Length of the well-formed UTF-8 character at the start of text, 0 when
// there is none (Unicode table 3-7).
std::size_t character_length(std::string_view text) {
    const auto at = [&text](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char lead = at(0);
    if (lead < 0x80)
        return 1;
    std::size_t length = 0;
    unsigned char low = 0x80, high = 0xbf; // allowed range of the second byte
    if (lead >= 0xc2 && lead <= 0xdf) {
        length = 2;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        length = 3;
        if (lead == 0xe0)
            low = 0xa0;
        if (lead == 0xed)
            high = 0x9f;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        length = 4;
        if (lead == 0xf0)
            low = 0x90;
        if (lead == 0xf4)
            high = 0x8f;
    } else {
        return 0;
    }
    if (text.size() < length || at(1) < low || at(1) > high)
        return 0;
    for (std::size_t i = 2; i < length; ++i)
        if (at(i) < 0x80 || at(i) > 0xbf)
            return 0;
    return length;
}

constexpr std::string_view kReplacement = "\xef\xbf\xbd";

} // namespace

std::string valid_utf8(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    while (!text.empty()) {
        const std::size_t n = character_length(text);
        out += n ? text.substr(0, n) : kReplacement;
        text.remove_prefix(n ? n : 1);
    }
    return out;
}

std::string clean_line(std::string_view text, std::size_t max_bytes) {
    std::string out;
    while (!text.empty()) {
        const std::size_t n = character_length(text);
        std::string_view piece = n ? text.substr(0, n) : kReplacement;
        const auto first = static_cast<unsigned char>(piece[0]);
        const bool c1 = n == 2 && first == 0xc2 && static_cast<unsigned char>(piece[1]) < 0xa0;
        if (first < 0x20 || first == 0x7f || c1)
            piece = " ";
        if (out.size() + piece.size() > max_bytes)
            break;
        out += piece;
        text.remove_prefix(n ? n : 1);
    }
    return out;
}

std::filesystem::path path_from_utf8(std::string_view text) {
    const std::string valid = valid_utf8(text);
    return std::filesystem::path(std::u8string(valid.begin(), valid.end()));
}

std::string path_to_utf8(const std::filesystem::path &path) {
    try {
        const std::u8string u = path.u8string();
        return std::string(u.begin(), u.end());
    } catch (const std::exception &) {
        return "?"; // a name with a lone surrogate, which NTFS allows
    }
}

} // namespace sosip

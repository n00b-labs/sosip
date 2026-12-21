#include "config/base64.h"

#include <array>

namespace sosip {
namespace {
const char kAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
int value_of(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
} // namespace

std::string base64_encode(const uint8_t *data, std::size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<std::uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kAlphabet[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? kAlphabet[v & 63] : '=');
    }
    return out;
}

std::string base64_encode(const std::vector<uint8_t> &data) {
    return base64_encode(data.data(), data.size());
}

bool base64_decode(const std::string &text, std::vector<uint8_t> &out) {
    out.clear();
    if (text.size() % 4 != 0)
        return false;
    // Padding only in the final group, at most two '='.
    std::size_t pad = 0;
    if (!text.empty() && text.back() == '=') ++pad;
    if (text.size() >= 2 && text[text.size() - 2] == '=') ++pad;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '=') {
            if (i < text.size() - pad) return false;
        } else if (value_of(text[i]) < 0) {
            return false;
        }
    }
    for (std::size_t i = 0; i < text.size(); i += 4) {
        std::uint32_t v = 0;
        for (int j = 0; j < 4; ++j) {
            v <<= 6;
            if (text[i + j] != '=')
                v |= static_cast<std::uint32_t>(value_of(text[i + j]));
        }
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
        if (text[i + 2] != '=') out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
        if (text[i + 3] != '=') out.push_back(static_cast<uint8_t>(v & 0xff));
    }
    return true;
}

} // namespace sosip

#pragma once

// Text that came from outside (a SIP peer, an HTTP client, a file): made
// safe to log, store, show and turn into a path.

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace sosip {

// Longest peer name or URI kept from the network, in bytes.
constexpr std::size_t kMaxPeerText = 512;

// The text with every malformed UTF-8 byte (stray, truncated, overlong,
// surrogate, above U+10FFFF) replaced by U+FFFD; valid text is unchanged.
std::string valid_utf8(std::string_view text);

// One printable line: valid UTF-8, control characters (C0, DEL, C1)
// replaced by a space, at most max_bytes and never cut inside a character.
std::string clean_line(std::string_view text, std::size_t max_bytes);

// UTF-8 text <-> filesystem paths, whatever the system code page is. A
// narrow std::filesystem::path would go through the code page and throw
// on text it cannot represent.
std::filesystem::path path_from_utf8(std::string_view text);
std::string path_to_utf8(const std::filesystem::path &path);

} // namespace sosip

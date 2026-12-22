#include "config/contact.h"

#include "core/history.h"

#include <cctype>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <random>
#include <sstream>

#include <windows.h>

namespace sosip {
namespace {

std::string_view trim_view(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool istarts_with(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size())
        return false;
    for (std::size_t i = 0; i < prefix.size(); ++i)
        if (lower(s[i]) != lower(prefix[i]))
            return false;
    return true;
}

bool icontains(std::string_view haystack, std::string_view needle) {
    if (needle.empty())
        return true;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i)
        if (istarts_with(haystack.substr(i), needle))
            return true;
    return false;
}

int icompare(std::string_view a, std::string_view b) {
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char x = lower(a[i]);
        const char y = lower(b[i]);
        if (x != y)
            return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : (a.size() < b.size() ? -1 : 1);
}

bool has_control_or_space(std::string_view s) {
    for (unsigned char c : s)
        if (c <= 0x20 || c == 0x7f)
            return true;
    return false;
}

bool is_uri(std::string_view number) {
    return istarts_with(number, "sip:") || istarts_with(number, "sips:") ||
           number.find('@') != std::string_view::npos;
}

} // namespace

const std::vector<ContactField> &contact_fields() {
    static const std::vector<ContactField> fields = {
        {"name", "Name", &Contact::name},
        {"number", "Number", &Contact::number},
    };
    return fields;
}

bool is_valid_contact_number(std::string_view number) {
    if (number.empty() || has_control_or_space(number))
        return false;
    if (!is_uri(number)) {
        // Goes into "sip:<number>@server": nothing that ends the user part.
        for (char c : number)
            if (std::strchr("@/;:<>\"?,%\\", c))
                return false;
        return true;
    }
    for (char c : number)
        if (std::strchr("<>\"\\", c))
            return false;
    std::string_view rest = number;
    if (istarts_with(rest, "sips:"))
        rest.remove_prefix(5);
    else if (istarts_with(rest, "sip:"))
        rest.remove_prefix(4);
    const auto at = rest.find('@');
    if (at == std::string_view::npos || at == 0 || at + 1 >= rest.size())
        return false;
    // The user part must not hold URI delimiters, the host part not a second '@'.
    for (char c : rest.substr(0, at))
        if (std::strchr("/;:?,%", c))
            return false;
    const std::string_view host = rest.substr(at + 1);
    return host.find('@') == std::string_view::npos && host.front() != ':' && host.front() != ';';
}

bool validate_contact(Contact &contact, std::string &error) {
    for (const ContactField &f : contact_fields()) {
        std::string &value = contact.*(f.member);
        value = std::string(trim_view(value));
        constexpr std::size_t limit = 256;
        if (value.size() > limit) {
            error = std::string(f.label) + " is too long (at most " + std::to_string(limit) +
                    " characters)";
            return false;
        }
        for (unsigned char c : value) {
            if (c < 0x20 || c == 0x7f) {
                error = std::string(f.label) + " contains a control character";
                return false;
            }
        }
    }
    if (contact.name.empty() && contact.number.empty()) {
        error = "Give the contact a name or a number";
        return false;
    }
    if (!contact.number.empty() && !is_valid_contact_number(contact.number)) {
        error = "Number: use digits, + or a SIP user without spaces, or sip:user@host";
        return false;
    }
    if (contact.id.empty())
        contact.id = generate_contact_id();
    return true;
}

std::string generate_contact_id() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::random_device rd;
    std::ostringstream oss;
    oss << "c-" << std::hex << std::setw(16) << std::setfill('0')
        << static_cast<unsigned long long>(now) << std::setw(8) << static_cast<unsigned>(rd())
        << std::setw(8) << static_cast<unsigned>(rd());
    return oss.str();
}

namespace {

// Decode one UTF-8 code point at s[i]; advances i. Malformed bytes decode
// as U+FFFD (not a letter).
char32_t next_code_point(std::string_view s, std::size_t &i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    const int len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xe ? 3 : (c >> 3) == 0x1e ? 4 : 0;
    if (len == 0 || i + static_cast<std::size_t>(len) > s.size()) {
        ++i;
        return 0xfffd;
    }
    char32_t cp = len == 1 ? c : c & (0xff >> (len + 1));
    for (int k = 1; k < len; ++k) {
        const unsigned char cc = static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
        if ((cc & 0xc0) != 0x80) {
            ++i;
            return 0xfffd;
        }
        cp = (cp << 6) | (cc & 0x3f);
    }
    i += static_cast<std::size_t>(len);
    return cp;
}

std::string encode_utf8(char32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xc0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xe0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    }
    return out;
}

// Letters of the Basic Multilingual Plane, by Windows' own tables
// (IsCharAlphaW), uppercased with CharUpperW. Others are not letters here.
bool is_letter(char32_t cp) {
    return cp < 0x10000 && cp != 0xfffd && IsCharAlphaW(static_cast<wchar_t>(cp));
}

char32_t to_upper(char32_t cp) {
    wchar_t w[2] = {static_cast<wchar_t>(cp), 0};
    CharUpperW(w);
    return w[0];
}

bool is_space(char32_t cp) { return cp == ' ' || cp == '\t' || cp == 0xa0 || cp == '\n' || cp == '\r'; }

} // namespace

std::string avatar_letters(std::string_view name) {
    // The first letter of each word.
    std::vector<char32_t> firsts;
    bool in_word = false, have_letter = false;
    for (std::size_t i = 0; i < name.size();) {
        const char32_t cp = next_code_point(name, i);
        if (is_space(cp)) {
            in_word = false;
            continue;
        }
        if (!in_word) {
            in_word = true;
            have_letter = false;
        }
        if (!have_letter && is_letter(cp)) {
            have_letter = true;
            firsts.push_back(cp);
        }
    }
    if (firsts.empty())
        return {};
    std::string out = encode_utf8(to_upper(firsts.front()));
    if (firsts.size() > 1)
        out += encode_utf8(to_upper(firsts.back()));
    return out;
}

std::string contact_display_name(const Contact &contact) {
    return contact.name.empty() ? contact.number : contact.name;
}

bool contact_matches(const Contact &contact, std::string_view query) {
    query = trim_view(query);
    if (query.empty())
        return true;
    for (const ContactField &f : contact_fields())
        if (icontains(contact.*(f.member), query))
            return true;
    return false;
}

bool contact_less(const Contact &a, const Contact &b) {
    if (a.starred != b.starred)
        return a.starred;
    if (const int c = icompare(contact_display_name(a), contact_display_name(b)); c != 0)
        return c < 0;
    return a.number < b.number;
}

std::string contact_match_key(std::string_view number, std::string_view account_server) {
    number = trim_view(number);
    if (number.empty() || !is_uri(number))
        return std::string(number);
    return dial_string_for(number, account_server);
}

const Contact *find_contact_by_number(const std::vector<Contact> &contacts,
                                      std::string_view number, std::string_view account_server) {
    const std::string want = contact_match_key(number, account_server);
    if (want.empty())
        return nullptr;
    for (const Contact &c : contacts)
        if (!c.number.empty() && contact_match_key(c.number, account_server) == want)
            return &c;
    return nullptr;
}

} // namespace sosip

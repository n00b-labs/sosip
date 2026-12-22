#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Small strict JSON reader/writer for sosip's own files and the control
// channel: RFC 8259 grammar, UTF-8 output for \u escapes (surrogate pairs
// combined, lone surrogates rejected), bounded nesting depth. Malformed
// UTF-8 in a string becomes U+FFFD on the way in and on the way out, so a
// parsed string can always be shown, stored or turned into a path.
namespace sosip::json {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    bool integer = false;   // Number without fraction/exponent that fits in long long
    long long int_value = 0;
    double number = 0.0;
    std::string str;
    std::vector<Value> array;
    std::vector<std::pair<std::string, Value>> object; // keeps file order

    const Value *find(std::string_view key) const;
    // Typed lookups on an object: false when the key is missing or has
    // another type (or, for ints, is not an integer in [min, max]).
    bool get_string(std::string_view key, std::string &out) const;
    bool get_int(std::string_view key, int &out, long long min, long long max) const;
};

constexpr int kMaxDepth = 64;

// Parse a whole document (surrounding whitespace allowed, nothing else).
bool parse(std::string_view text, Value &out, std::string &error);

// A JSON string literal, quotes included.
std::string quote(std::string_view s);

// Compact serialization; numbers keep their integer form when integer.
std::string serialize(const Value &value);

} // namespace sosip::json

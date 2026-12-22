#include "support/json.h"

#include "support/text.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace sosip::json {
namespace {

struct Parser {
    const char *p;
    const char *end;
    std::string error;

    bool fail(const char *what) {
        if (error.empty())
            error = what;
        return false;
    }

    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            ++p;
    }

    bool literal(const char *lit) {
        const char *q = p;
        for (const char *l = lit; *l; ++l, ++q)
            if (q >= end || *q != *l)
                return false;
        p = q;
        return true;
    }

    bool hex4(unsigned &cp) {
        if (end - p < 4)
            return fail("truncated \\u escape");
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = *p++;
            cp <<= 4;
            if (c >= '0' && c <= '9')
                cp |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f')
                cp |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                cp |= static_cast<unsigned>(c - 'A' + 10);
            else
                return fail("bad \\u escape");
        }
        return true;
    }

    static void utf8(std::string &out, unsigned cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        } else {
            out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
        }
    }

    bool string(std::string &out) {
        if (p >= end || *p != '"')
            return fail("expected string");
        ++p;
        out.clear();
        while (true) {
            if (p >= end)
                return fail("unterminated string");
            const unsigned char c = static_cast<unsigned char>(*p++);
            if (c == '"') {
                out = valid_utf8(out);
                return true;
            }
            if (c < 0x20)
                return fail("control character in string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (p >= end)
                return fail("unterminated escape");
            const char e = *p++;
            switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                unsigned cp = 0;
                if (!hex4(cp))
                    return false;
                if (cp >= 0xdc00 && cp <= 0xdfff)
                    return fail("lone low surrogate");
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    unsigned low = 0;
                    if (end - p < 2 || p[0] != '\\' || p[1] != 'u')
                        return fail("lone high surrogate");
                    p += 2;
                    if (!hex4(low))
                        return false;
                    if (low < 0xdc00 || low > 0xdfff)
                        return fail("bad surrogate pair");
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                }
                utf8(out, cp);
                break;
            }
            default:
                return fail("bad escape");
            }
        }
    }

    static bool digit(char c) { return c >= '0' && c <= '9'; }

    bool number(Value &v) {
        const char *start = p;
        bool is_int = true;
        if (p < end && *p == '-')
            ++p;
        if (p >= end || !digit(*p))
            return fail("bad number");
        if (*p == '0')
            ++p;
        else
            while (p < end && digit(*p))
                ++p;
        if (p < end && *p == '.') {
            is_int = false;
            ++p;
            if (p >= end || !digit(*p))
                return fail("bad number");
            while (p < end && digit(*p))
                ++p;
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            is_int = false;
            ++p;
            if (p < end && (*p == '+' || *p == '-'))
                ++p;
            if (p >= end || !digit(*p))
                return fail("bad number");
            while (p < end && digit(*p))
                ++p;
        }
        const std::string text(start, p);
        v.type = Value::Type::Number;
        v.number = std::strtod(text.c_str(), nullptr);
        if (is_int) {
            errno = 0;
            const long long n = std::strtoll(text.c_str(), nullptr, 10);
            if (errno != ERANGE) {
                v.integer = true;
                v.int_value = n;
            }
        }
        return true;
    }

    bool value(Value &v, int depth) {
        if (depth > kMaxDepth)
            return fail("nesting too deep");
        ws();
        if (p >= end)
            return fail("unexpected end");
        const char c = *p;
        if (c == '{') {
            ++p;
            v.type = Value::Type::Object;
            ws();
            if (p < end && *p == '}') {
                ++p;
                return true;
            }
            while (true) {
                ws();
                std::string key;
                if (!string(key))
                    return false;
                ws();
                if (p >= end || *p != ':')
                    return fail("expected ':'");
                ++p;
                Value item;
                if (!value(item, depth + 1))
                    return false;
                v.object.emplace_back(std::move(key), std::move(item));
                ws();
                if (p < end && *p == ',') {
                    ++p;
                    continue;
                }
                if (p < end && *p == '}') {
                    ++p;
                    return true;
                }
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++p;
            v.type = Value::Type::Array;
            ws();
            if (p < end && *p == ']') {
                ++p;
                return true;
            }
            while (true) {
                Value item;
                if (!value(item, depth + 1))
                    return false;
                v.array.push_back(std::move(item));
                ws();
                if (p < end && *p == ',') {
                    ++p;
                    continue;
                }
                if (p < end && *p == ']') {
                    ++p;
                    return true;
                }
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            v.type = Value::Type::String;
            return string(v.str);
        }
        if (literal("true")) {
            v.type = Value::Type::Bool;
            v.boolean = true;
            return true;
        }
        if (literal("false")) {
            v.type = Value::Type::Bool;
            return true;
        }
        if (literal("null")) {
            v.type = Value::Type::Null;
            return true;
        }
        return number(v);
    }
};

void serialize_to(const Value &v, std::string &out) {
    switch (v.type) {
    case Value::Type::Null: out += "null"; break;
    case Value::Type::Bool: out += v.boolean ? "true" : "false"; break;
    case Value::Type::Number:
        if (v.integer) {
            out += std::to_string(v.int_value);
        } else {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.17g", v.number);
            out += buf;
        }
        break;
    case Value::Type::String: out += quote(v.str); break;
    case Value::Type::Array: {
        out.push_back('[');
        bool first = true;
        for (const Value &item : v.array) {
            if (!first)
                out.push_back(',');
            first = false;
            serialize_to(item, out);
        }
        out.push_back(']');
        break;
    }
    case Value::Type::Object: {
        out.push_back('{');
        bool first = true;
        for (const auto &[key, item] : v.object) {
            if (!first)
                out.push_back(',');
            first = false;
            out += quote(key);
            out.push_back(':');
            serialize_to(item, out);
        }
        out.push_back('}');
        break;
    }
    }
}

} // namespace

const Value *Value::find(std::string_view key) const {
    if (type != Type::Object)
        return nullptr;
    for (const auto &kv : object)
        if (kv.first == key)
            return &kv.second;
    return nullptr;
}

bool Value::get_string(std::string_view key, std::string &out) const {
    const Value *v = find(key);
    if (!v || v->type != Type::String)
        return false;
    out = v->str;
    return true;
}

bool Value::get_int(std::string_view key, int &out, long long min, long long max) const {
    const Value *v = find(key);
    if (!v || v->type != Type::Number || !v->integer || v->int_value < min || v->int_value > max)
        return false;
    out = static_cast<int>(v->int_value);
    return true;
}

bool parse(std::string_view text, Value &out, std::string &error) {
    Parser parser{text.data(), text.data() + text.size(), {}};
    out = Value{};
    if (!parser.value(out, 0)) {
        error = parser.error;
        return false;
    }
    parser.ws();
    if (parser.p != parser.end) {
        error = "trailing data";
        return false;
    }
    return true;
}

std::string quote(std::string_view text) {
    const std::string s = valid_utf8(text);
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

std::string serialize(const Value &value) {
    std::string out;
    serialize_to(value, out);
    return out;
}

} // namespace sosip::json

#include "config/store.h"

#include "config/dpapi.h"

#include <fstream>
#include <sstream>

#include <windows.h>

namespace sosip {
namespace {

std::filesystem::path appdata_dir() {
    char buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableA("APPDATA", buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf))
        return {};
    return std::filesystem::path(buf) / "sosip";
}

std::string json_escape(const std::string &s) {
    std::string out;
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

// Minimal JSON value parser for the fixed accounts schema.
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    bool boolean = false;
    long long number = 0;
    std::string str;
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;
    const JsonValue *find(const std::string &key) const {
        if (type != Type::Object)
            return nullptr;
        for (auto &kv : object)
            if (kv.first == key)
                return &kv.second;
        return nullptr;
    }
};

struct JsonParser {
    const char *p = nullptr;
    const char *end = nullptr;
    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            ++p;
    }
    bool consume(char c) {
        ws();
        if (p < end && *p == c) { ++p; return true; }
        return false;
    }
    bool expect_literal(const char *lit) {
        ws();
        std::size_t n = std::strlen(lit);
        if (static_cast<std::size_t>(end - p) >= n &&
            std::strncmp(p, lit, n) == 0) {
            p += n;
            return true;
        }
        return false;
    }
    bool parse_hex4(unsigned &cp) {
        if (end - p < 4) return false;
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p++;
            cp <<= 4;
            if (c >= '0' && c <= '9') cp |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') cp |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') cp |= static_cast<unsigned>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool parse_string(std::string &out) {
        if (!consume('"')) return false;
        out.clear();
        while (p < end && *p != '"') {
            char c = *p++;
            if (c == '\\') {
                if (p >= end) return false;
                char e = *p++;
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
                    if (!parse_hex4(cp)) return false;
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
                    } else {
                        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
                    }
                    break;
                }
                default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return p < end && *p++ == '"';
    }
    bool parse_number(JsonValue &v) {
        ws();
        const char *start = p;
        if (p < end && *p == '-') ++p;
        bool any = false;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' ||
                           *p == 'E' || *p == '+' || *p == '-')) {
            ++p; any = true;
        }
        if (!any) return false;
        v.type = JsonValue::Type::Number;
        v.number = std::strtoll(start, nullptr, 10);
        return true;
    }
    bool parse_value(JsonValue &v) {
        ws();
        if (p >= end) return false;
        if (*p == '{') {
            ++p; v.type = JsonValue::Type::Object;
            if (consume('}')) return true;
            while (true) {
                std::string key;
                if (!parse_string(key)) return false;
                if (!consume(':')) return false;
                JsonValue val;
                if (!parse_value(val)) return false;
                v.object.emplace_back(std::move(key), std::move(val));
                if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (*p == '[') {
            ++p; v.type = JsonValue::Type::Array;
            if (consume(']')) return true;
            while (true) {
                JsonValue val;
                if (!parse_value(val)) return false;
                v.array.push_back(std::move(val));
                if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        if (*p == '"') {
            v.type = JsonValue::Type::String;
            return parse_string(v.str);
        }
        if (expect_literal("true")) { v.type = JsonValue::Type::Bool; v.boolean = true; return true; }
        if (expect_literal("false")) { v.type = JsonValue::Type::Bool; v.boolean = false; return true; }
        if (expect_literal("null")) { v.type = JsonValue::Type::Null; return true; }
        return parse_number(v);
    }
};

std::string read_file(const std::filesystem::path &path, bool &ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { ok = false; return {}; }
    std::ostringstream ss;
    ss << in.rdbuf();
    ok = !in.bad();
    return ss.str();
}

} // namespace

std::filesystem::path default_accounts_path() {
    auto dir = appdata_dir();
    return dir.empty() ? std::filesystem::path() : dir / "accounts.json";
}

bool AccountStore::serialize(const std::vector<Account> &accounts, std::string &out,
                             std::string &error) {
    std::ostringstream ss;
    ss << "{\"version\":1,\"accounts\":[";
    bool first = true;
    for (const auto &a : accounts) {
        std::string blob;
        if (!dpapi_protect_base64(a.password, blob, error))
            return false;
        if (!first) ss << ',';
        first = false;
        ss << "{\"id\":" << json_escape(a.id)
           << ",\"display_name\":" << json_escape(a.display_name)
           << ",\"login\":" << json_escape(a.login)
           << ",\"server\":" << json_escape(a.server)
           << ",\"port\":" << a.port
           << ",\"transport\":" << json_escape(a.transport)
           << ",\"auth_user\":" << json_escape(a.effective_auth_user())
           << ",\"regint\":" << a.regint;
        // Optional device fields: omitted when empty (the default), so
        // files written before step 4 still load and round-trip alike.
        if (!a.audio_source_dev.empty())
            ss << ",\"audio_source_dev\":" << json_escape(a.audio_source_dev);
        if (!a.audio_player_dev.empty())
            ss << ",\"audio_player_dev\":" << json_escape(a.audio_player_dev);
        ss << ",\"password_dpapi\":" << json_escape(blob) << '}';
    }
    ss << "]}";
    out = ss.str();
    return true;
}

bool AccountStore::load(std::string &error) {
    accounts.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        // Missing file is an empty list, not an error.
        return true;
    }
    bool ok = false;
    std::string text = read_file(path, ok);
    if (!ok) { error = "cannot read accounts file"; return false; }
    JsonParser parser{text.data(), text.data() + text.size()};
    JsonValue root;
    if (!parser.parse_value(root)) { error = "accounts file is corrupt (invalid JSON)"; return false; }
    parser.ws();
    if (parser.p != parser.end) { error = "accounts file is corrupt (trailing data)"; return false; }
    const JsonValue *version = root.find("version");
    const JsonValue *list = root.find("accounts");
    if (!version || version->type != JsonValue::Type::Number || version->number != 1 ||
        !list || list->type != JsonValue::Type::Array) {
        error = "accounts file is corrupt (bad schema)";
        return false;
    }
    std::vector<Account> parsed;
    for (const auto &item : list->array) {
        auto get_str = [&](const char *key, std::string &out) -> bool {
            const JsonValue *v = item.find(key);
            if (!v || v->type != JsonValue::Type::String) return false;
            out = v->str; return true;
        };
        auto get_num = [&](const char *key, int &out) -> bool {
            const JsonValue *v = item.find(key);
            if (!v || v->type != JsonValue::Type::Number) return false;
            out = static_cast<int>(v->number); return true;
        };
        Account a;
        std::string blob;
        if (!get_str("id", a.id) || !get_str("login", a.login) ||
            !get_str("server", a.server) || !get_num("port", a.port) ||
            !get_str("transport", a.transport) || !get_num("regint", a.regint) ||
            !get_str("password_dpapi", blob)) {
            error = "accounts file is corrupt (bad account entry)";
            return false;
        }
        const JsonValue *display = item.find("display_name");
        if (display && display->type == JsonValue::Type::String) a.display_name = display->str;
        const JsonValue *auth = item.find("auth_user");
        if (auth && auth->type == JsonValue::Type::String) a.auth_user = auth->str;
        const JsonValue *src_dev = item.find("audio_source_dev");
        if (src_dev && src_dev->type == JsonValue::Type::String) a.audio_source_dev = src_dev->str;
        const JsonValue *play_dev = item.find("audio_player_dev");
        if (play_dev && play_dev->type == JsonValue::Type::String) a.audio_player_dev = play_dev->str;
        if (!dpapi_unprotect_base64(blob, a.password, error)) {
            error = "cannot unprotect stored password: " + error;
            return false;
        }
        std::string verr;
        if (!validate_account(a, verr)) {
            error = "accounts file contains an invalid account: " + verr;
            return false;
        }
        parsed.push_back(std::move(a));
    }
    accounts = std::move(parsed);
    return true;
}

bool AccountStore::save(std::string &error) {
    std::string text;
    if (!serialize(accounts, text, error))
        return false;
    std::error_code ec;
    auto parent = path.parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) { error = "cannot write accounts file"; return false; }
        out << text;
        out.flush();
        if (!out) { error = "cannot write accounts file"; return false; }
    }
    // std::filesystem::rename does not reliably replace an existing
    // destination on Windows, so remove the target first.
    std::error_code rec;
    std::filesystem::remove(path, rec);
    std::filesystem::rename(tmp, path, ec);
    if (ec) { error = "cannot replace accounts file"; return false; }
    return true;
}

const Account *AccountStore::find_by_id(const std::string &id) const {
    for (const auto &a : accounts)
        if (a.id == id)
            return &a;
    return nullptr;
}

bool AccountStore::add(const Account &account, std::string &error) {
    if (find_by_id(account.id)) {
        error = "an account with this id already exists";
        return false;
    }
    accounts.push_back(account);
    if (!save(error)) {
        accounts.pop_back();
        return false;
    }
    return true;
}

bool AccountStore::remove(const std::string &id, std::string &error) {
    for (auto it = accounts.begin(); it != accounts.end(); ++it) {
        if (it->id == id) {
            Account backup = *it;
            accounts.erase(it);
            if (!save(error)) {
                accounts.push_back(std::move(backup));
                return false;
            }
            return true;
        }
    }
    error = "no account with id " + id;
    return false;
}

} // namespace sosip

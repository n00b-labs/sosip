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
    return serialize(accounts, {}, out, error);
}

bool AccountStore::serialize(const std::vector<Account> &accounts,
                             const std::vector<json::Value> &preserved, std::string &out,
                             std::string &error) {
    using json::quote;
    std::ostringstream ss;
    ss << "{\"version\":1,\"accounts\":[";
    bool first = true;
    for (const auto &a : accounts) {
        std::string blob;
        if (!dpapi_protect_base64(a.password, blob, error))
            return false;
        if (!first) ss << ',';
        first = false;
        ss << "{\"id\":" << quote(a.id)
           << ",\"display_name\":" << quote(a.display_name)
           << ",\"login\":" << quote(a.login)
           << ",\"server\":" << quote(a.server)
           << ",\"port\":" << a.port
           << ",\"transport\":" << quote(a.transport)
           << ",\"auth_user\":" << quote(a.effective_auth_user())
           << ",\"regint\":" << a.regint;
        // Optional device fields: omitted when empty (the default), so
        // files written before step 4 still load and round-trip alike.
        if (!a.audio_source_dev.empty())
            ss << ",\"audio_source_dev\":" << quote(a.audio_source_dev);
        if (!a.audio_player_dev.empty())
            ss << ",\"audio_player_dev\":" << quote(a.audio_player_dev);
        ss << ",\"password_dpapi\":" << quote(blob) << '}';
    }
    // Entries this run could not read go back unchanged.
    for (const auto &raw : preserved) {
        if (!first) ss << ',';
        first = false;
        ss << json::serialize(raw);
    }
    ss << "]}";
    out = ss.str();
    return true;
}

namespace {

// One account entry; false with a reason when it cannot be used.
bool parse_account(const json::Value &item, Account &a, std::string &reason) {
    if (item.type != json::Value::Type::Object) {
        reason = "entry is not an object";
        return false;
    }
    std::string blob;
    if (!item.get_string("id", a.id) || !item.get_string("login", a.login) ||
        !item.get_string("server", a.server) || !item.get_int("port", a.port, 1, 65535) ||
        !item.get_string("transport", a.transport) ||
        !item.get_int("regint", a.regint, 0, 1000000) ||
        !item.get_string("password_dpapi", blob)) {
        reason = "missing or malformed field";
        return false;
    }
    item.get_string("display_name", a.display_name);
    item.get_string("auth_user", a.auth_user);
    item.get_string("audio_source_dev", a.audio_source_dev);
    item.get_string("audio_player_dev", a.audio_player_dev);
    std::string err;
    if (!dpapi_unprotect_base64(blob, a.password, err)) {
        reason = "cannot unprotect stored password: " + err;
        return false;
    }
    if (!validate_account(a, err)) {
        reason = "invalid account: " + err;
        return false;
    }
    return true;
}

} // namespace

bool AccountStore::load(std::string &error) {
    accounts.clear();
    warnings.clear();
    preserved.clear();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        // Missing file is an empty list, not an error.
        return true;
    }
    bool ok = false;
    std::string text = read_file(path, ok);
    if (!ok) { error = "cannot read accounts file"; return false; }
    json::Value root;
    std::string parse_error;
    if (!json::parse(text, root, parse_error)) {
        error = "accounts file is corrupt (invalid JSON: " + parse_error + ")";
        return false;
    }
    const json::Value *version = root.find("version");
    const json::Value *list = root.find("accounts");
    if (!version || version->type != json::Value::Type::Number || !version->integer ||
        version->int_value != 1 || !list || list->type != json::Value::Type::Array) {
        error = "accounts file is corrupt (bad schema)";
        return false;
    }
    for (std::size_t i = 0; i < list->array.size(); ++i) {
        const json::Value &item = list->array[i];
        Account a;
        std::string reason;
        if (parse_account(item, a, reason) && !find_by_id(a.id)) {
            accounts.push_back(std::move(a));
            continue;
        }
        if (reason.empty())
            reason = "duplicate id";
        std::string label;
        item.get_string("id", label);
        warnings.push_back("account entry " + std::to_string(i + 1) +
                           (label.empty() ? std::string() : " (" + label + ")") +
                           " skipped: " + reason);
        preserved.push_back(item);
    }
    return true;
}

bool AccountStore::save(std::string &error) {
    std::string text;
    if (!serialize(accounts, preserved, text, error))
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
    // One atomic replace: the target is never missing, and a failure
    // leaves the previous file as it was.
    if (!MoveFileExW(tmp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace accounts file (error " + std::to_string(GetLastError()) + ")";
        std::filesystem::remove(tmp, ec);
        return false;
    }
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

bool AccountStore::update(const Account &account, std::string &error) {
    for (auto &a : accounts) {
        if (a.id == account.id) {
            Account backup = a;
            a = account;
            if (!save(error)) {
                a = std::move(backup);
                return false;
            }
            return true;
        }
    }
    error = "no account with id " + account.id;
    return false;
}

bool AccountStore::remove(const std::string &id, std::string &error) {
    for (auto it = accounts.begin(); it != accounts.end(); ++it) {
        if (it->id == id) {
            const auto index = it - accounts.begin();
            Account backup = *it;
            accounts.erase(it);
            if (!save(error)) {
                accounts.insert(accounts.begin() + index, std::move(backup));
                return false;
            }
            return true;
        }
    }
    error = "no account with id " + id;
    return false;
}

} // namespace sosip

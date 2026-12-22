#pragma once

#include "config/account.h"
#include "support/json.h"

#include <filesystem>
#include <string>
#include <vector>

namespace sosip {

// %APPDATA%\sosip\accounts.json (empty string if APPDATA is unset).
std::filesystem::path default_accounts_path();

// Load/save accounts. The password is stored only as a base64 DPAPI blob
// under "password_dpapi". A missing file loads as an empty list.
//
// load() fails, leaving the file untouched, only when the file as a whole
// is unusable (unreadable, invalid JSON, wrong schema). A single bad entry
// (missing field, DPAPI failure, invalid value) is skipped with a line in
// `warnings`, and kept verbatim in `preserved`, which save() writes back:
// an entry this run cannot read is never deleted by it.
//
// save() writes a temp file and atomically replaces the target, so a
// failed or interrupted save leaves the previous file intact.
class AccountStore {
public:
    std::vector<Account> accounts;
    std::vector<std::string> warnings;     // one per skipped entry, from the last load
    std::vector<json::Value> preserved;    // skipped entries, written back as they were
    std::filesystem::path path;

    explicit AccountStore(std::filesystem::path p = {}) : path(std::move(p)) {
        if (path.empty())
            path = default_accounts_path();
    }

    bool load(std::string &error);
    bool save(std::string &error);
    const Account *find_by_id(const std::string &id) const;
    // add() and remove() save; on a failed save the list is restored.
    bool add(const Account &account, std::string &error);
    bool remove(const std::string &id, std::string &error);
    // Replaces the account with the same id, in place; saves, and restores
    // the old entry when the save fails.
    bool update(const Account &account, std::string &error);

    // Serialize to JSON, DPAPI-protecting each password. Fails (out empty)
    // if protection fails; the password itself never appears in the JSON.
    static bool serialize(const std::vector<Account> &accounts, std::string &out,
                          std::string &error);
    static bool serialize(const std::vector<Account> &accounts,
                          const std::vector<json::Value> &preserved, std::string &out,
                          std::string &error);
};

} // namespace sosip

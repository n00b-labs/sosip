#pragma once

#include "config/account.h"

#include <filesystem>
#include <string>
#include <vector>

namespace sosip {

// %APPDATA%\sosip\accounts.json (empty string if APPDATA is unset).
std::filesystem::path default_accounts_path();

// Load/save accounts. The password is stored only as a base64 DPAPI blob
// under "password_dpapi". A missing file loads as an empty list. A corrupt
// file or a DPAPI unprotect failure is an error and leaves the file
// untouched. save() writes a temp file and renames it over the target.
class AccountStore {
public:
    std::vector<Account> accounts;
    std::filesystem::path path;

    explicit AccountStore(std::filesystem::path p = {}) : path(std::move(p)) {
        if (path.empty())
            path = default_accounts_path();
    }

    bool load(std::string &error);
    bool save(std::string &error);
    const Account *find_by_id(const std::string &id) const;
    bool add(const Account &account, std::string &error);
    bool remove(const std::string &id, std::string &error);

    // Serialize to JSON, DPAPI-protecting each password. Fails (out empty)
    // if protection fails; the password itself never appears in the JSON.
    static bool serialize(const std::vector<Account> &accounts, std::string &out,
                          std::string &error);
};

} // namespace sosip

#pragma once

#include "config/contact.h"
#include "support/json.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace sosip {

// %APPDATA%\sosip\contacts.json (empty path if APPDATA is unset).
std::filesystem::path default_contacts_path();

// The address book: {"version":1,"contacts":[...]}, kept in list order
// (contact_less: starred first, then by name).
//
// Same rules as HistoryStore: load() fails only when the whole file is
// unusable, and save() then refuses to overwrite it; an unreadable or
// invalid entry (or a duplicate id) is skipped with a warning and written
// back verbatim; save() replaces the file atomically. add(), update() and
// remove() save, and restore the list when the save fails.
class ContactStore {
public:
    std::vector<Contact> contacts;      // list order
    std::vector<std::string> warnings;  // one per skipped entry, from the last load
    std::vector<json::Value> preserved; // skipped entries, written back as they were
    std::filesystem::path path;

    explicit ContactStore(std::filesystem::path p = {}) : path(std::move(p)) {
        if (path.empty())
            path = default_contacts_path();
    }

    bool load(std::string &error);
    bool save(std::string &error);
    // Validates (see validate_contact; a new id when empty), stores and
    // saves. On success `key` is the contact's key in `contacts`.
    bool add(Contact contact, std::uint64_t &key, std::string &error);
    // Replaces the contact with this key (its id is kept).
    bool update(std::uint64_t key, Contact contact, std::string &error);
    bool remove(std::uint64_t key, std::string &error);
    // Index of the contact with this key, or -1.
    int find(std::uint64_t key) const;

    static std::string serialize(const std::vector<Contact> &contacts,
                                 const std::vector<json::Value> &preserved);

private:
    void sort();

    std::uint64_t next_key_ = 1;
    bool writable_ = true; // false after a load that could not read the file
};

} // namespace sosip

#include "config/contact_store.h"

#include "config/store.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include <windows.h>

namespace sosip {
namespace {

bool read_file(const std::filesystem::path &path, std::string &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return !in.bad();
}

bool parse_contact(const json::Value &item, Contact &c, std::string &reason) {
    if (item.type != json::Value::Type::Object) {
        reason = "entry is not an object";
        return false;
    }
    if (!item.get_string("id", c.id) || c.id.empty()) {
        reason = "missing id";
        return false;
    }
    for (const ContactField &f : contact_fields()) {
        const json::Value *v = item.find(f.key);
        if (v && !item.get_string(f.key, c.*(f.member))) {
            reason = std::string("\"") + f.key + "\" is not a string";
            return false;
        }
    }
    if (const json::Value *s = item.find("starred")) {
        if (s->type != json::Value::Type::Bool) {
            reason = "\"starred\" is not true/false";
            return false;
        }
        c.starred = s->boolean;
    }
    std::string error;
    if (!validate_contact(c, error)) {
        reason = "invalid contact: " + error;
        return false;
    }
    return true;
}

} // namespace

std::filesystem::path default_contacts_path() {
    const auto accounts = default_accounts_path();
    return accounts.empty() ? std::filesystem::path() : accounts.parent_path() / "contacts.json";
}

std::string ContactStore::serialize(const std::vector<Contact> &contacts,
                                    const std::vector<json::Value> &preserved) {
    using json::quote;
    std::string out = "{\"version\":1,\"contacts\":[";
    bool first = true;
    for (const Contact &c : contacts) {
        if (!first)
            out += ',';
        first = false;
        out += "\n{\"id\":" + quote(c.id) + ",\"name\":" + quote(c.name) +
               ",\"number\":" + quote(c.number) + ",\"starred\":" + (c.starred ? "true" : "false");
        // Optional details only when set.
        for (const ContactField &f : contact_fields()) {
            if (f.member == &Contact::name || f.member == &Contact::number)
                continue;
            if (const std::string &value = c.*(f.member); !value.empty())
                out += std::string(",\"") + f.key + "\":" + quote(value);
        }
        out += '}';
    }
    for (const auto &raw : preserved) {
        if (!first)
            out += ',';
        first = false;
        out += "\n" + json::serialize(raw);
    }
    out += "\n]}\n";
    return out;
}

bool ContactStore::load(std::string &error) {
    contacts.clear();
    warnings.clear();
    preserved.clear();
    writable_ = false;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        writable_ = true; // a missing file is an empty address book
        return true;
    }
    std::string text;
    if (!read_file(path, text)) {
        error = "cannot read the contacts file";
        return false;
    }
    json::Value root;
    std::string parse_error;
    if (!json::parse(text, root, parse_error)) {
        error = "contacts file is corrupt (invalid JSON: " + parse_error + ")";
        return false;
    }
    const json::Value *version = root.find("version");
    const json::Value *list = root.find("contacts");
    if (!version || version->type != json::Value::Type::Number || !version->integer ||
        version->int_value != 1 || !list || list->type != json::Value::Type::Array) {
        error = "contacts file is corrupt (bad schema)";
        return false;
    }
    for (std::size_t i = 0; i < list->array.size(); ++i) {
        Contact c;
        std::string reason;
        const bool ok = parse_contact(list->array[i], c, reason);
        if (ok && std::none_of(contacts.begin(), contacts.end(),
                               [&c](const Contact &o) { return o.id == c.id; })) {
            c.key = next_key_++;
            contacts.push_back(std::move(c));
            continue;
        }
        warnings.push_back("contact entry " + std::to_string(i + 1) +
                           " skipped: " + (ok ? std::string("duplicate id") : reason));
        preserved.push_back(list->array[i]);
    }
    sort();
    writable_ = true;
    return true;
}

bool ContactStore::save(std::string &error) {
    if (!writable_) {
        error = "the contacts file could not be read at startup; it is not overwritten";
        return false;
    }
    const std::string text = serialize(contacts, preserved);
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty())
        std::filesystem::create_directories(parent, ec);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            error = "cannot write the contacts file";
            return false;
        }
        out << text;
        out.flush();
        if (!out) {
            error = "cannot write the contacts file";
            return false;
        }
    }
    // One atomic replace, as in AccountStore::save.
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace the contacts file (error " + std::to_string(GetLastError()) + ")";
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

bool ContactStore::add(Contact contact, std::uint64_t &key, std::string &error) {
    contact.id.clear();
    if (!validate_contact(contact, error))
        return false;
    const auto backup = contacts;
    contact.key = next_key_++;
    key = contact.key;
    contacts.push_back(std::move(contact));
    sort();
    if (!save(error)) {
        contacts = backup;
        return false;
    }
    return true;
}

bool ContactStore::update(std::uint64_t key, Contact contact, std::string &error) {
    const int index = find(key);
    if (index < 0) {
        error = "the contact no longer exists";
        return false;
    }
    contact.id = contacts[static_cast<std::size_t>(index)].id;
    contact.key = key;
    if (!validate_contact(contact, error))
        return false;
    const auto backup = contacts;
    contacts[static_cast<std::size_t>(index)] = std::move(contact);
    sort();
    if (!save(error)) {
        contacts = backup;
        return false;
    }
    return true;
}

bool ContactStore::remove(std::uint64_t key, std::string &error) {
    const int index = find(key);
    if (index < 0) {
        error = "the contact no longer exists";
        return false;
    }
    const auto backup = contacts;
    contacts.erase(contacts.begin() + index);
    if (!save(error)) {
        contacts = backup;
        return false;
    }
    return true;
}

int ContactStore::find(std::uint64_t key) const {
    for (std::size_t i = 0; i < contacts.size(); ++i)
        if (contacts[i].key == key)
            return static_cast<int>(i);
    return -1;
}

void ContactStore::sort() { std::stable_sort(contacts.begin(), contacts.end(), contact_less); }

} // namespace sosip

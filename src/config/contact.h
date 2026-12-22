#pragma once

// An address-book entry and the pure logic around it: validation, search,
// list order and matching a dialled/history number to a contact.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sosip {

struct Contact {
    std::uint64_t key = 0; // in memory only: stable row id for the UI
    std::string id;        // stored, unique ("c-...")
    std::string name;
    std::string number;    // what is dialled: a phone number/SIP user, or a sip: URI
    bool starred = false;
};

// The text fields as stored in contacts.json and used by the control
// channel (name, number), with a pointer to the member.
struct ContactField {
    const char *key;
    const char *label;
    std::string Contact::*member;
};
const std::vector<ContactField> &contact_fields();

// A dialable number: no whitespace or control characters. A plain number
// (no '@', no sip: scheme) is a SIP user part and may not contain the URI
// delimiters @ / ; : < > " ? , % \ (like an account login). A URI
// ("sip:user@host[:port][;params]" or "user@host") may not contain
// whitespace, < > " or \, and needs a non-empty user and host.
bool is_valid_contact_number(std::string_view number);

// Trims name and number, then requires a name or a number, a valid number
// when one is given, and at most 256 characters per field.
bool validate_contact(Contact &contact, std::string &error);

std::string generate_contact_id();

// Avatar letters for a name: the first letter of the first word, plus the
// first letter of the last word when there are several words; uppercase,
// UTF-8 (whole code points, any script: "Иван Петров" -> "ИП"). Only
// letters count: a word without a letter is skipped, and a name without
// any letter ("1234", "") gives "" (the UI then shows a person icon).
std::string avatar_letters(std::string_view name);

// The name to show: the name, else the number.
std::string contact_display_name(const Contact &contact);

// Case-insensitive (ASCII) substring match on name and number;
// surrounding spaces in the query are ignored, an empty query matches all.
bool contact_matches(const Contact &contact, std::string_view query);

// List order: starred first, then by display name (case-insensitive),
// then by number.
bool contact_less(const Contact &a, const Contact &b);

// Comparable form of a number for matching: trimmed; a URI (sip: or with
// '@') becomes the user part when its host is the account's server, else
// "sip:user@host[:port]" without parameters (as history numbers are made).
std::string contact_match_key(std::string_view number, std::string_view account_server);

// The first contact whose number matches (see contact_match_key), or null.
const Contact *find_contact_by_number(const std::vector<Contact> &contacts,
                                      std::string_view number, std::string_view account_server);

} // namespace sosip

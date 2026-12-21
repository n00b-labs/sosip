// Dependency-free unit tests for sosip config and error mapping.
// Run by build.ps1 via the sosip_tests target.
#include "config/account.h"
#include "core/call_state.h"
#include "config/base64.h"
#include "config/dpapi.h"
#include "config/store.h"
#include "support/errors.h"

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <iostream>
#include <string>

namespace {
int failures = 0;
int checks = 0;
void check(bool ok, const std::string &name) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << name << '\n';
    }
}
sosip::Account good_account() {
    sosip::Account a;
    a.id = "test-1";
    a.display_name = "Test User";
    a.login = "alice";
    a.server = "127.0.0.1";
    a.port = 5071;
    a.transport = "udp";
    a.password = "s3cret-test-password";
    a.regint = 3600;
    return a;
}
bool valid(sosip::Account a) {
    std::string e;
    return sosip::validate_account(a, e);
}
} // namespace

int main() {
    // --- validation ---
    check(valid(good_account()), "valid account accepted");
    { auto a = good_account(); a.auth_user = ""; std::string e; check(sosip::validate_account(a, e) && a.auth_user == "alice", "auth_user defaults to login"); }
    { auto a = good_account(); a.login = ""; check(!valid(a), "empty login rejected"); }
    { auto a = good_account(); a.login = "al ice"; check(!valid(a), "login with space rejected"); }
    { auto a = good_account(); a.login = "al@ice"; check(!valid(a), "login with @ rejected"); }
    { auto a = good_account(); a.login = "al:ice"; check(!valid(a), "login with : rejected"); }
    { auto a = good_account(); a.login = "al;ice"; check(!valid(a), "login with ; rejected"); }
    { auto a = good_account(); a.server = ""; check(!valid(a), "empty server rejected"); }
    { auto a = good_account(); a.server = "0.0.0.0"; check(!valid(a), "0.0.0.0 rejected"); }
    { auto a = good_account(); a.server = "999.1.1.1"; check(!valid(a), "IPv4 octet >255 rejected"); }
    { auto a = good_account(); a.server = "sip.example.com"; check(valid(a), "hostname accepted"); }
    { auto a = good_account(); a.server = "bad_host"; check(!valid(a), "hostname with underscore rejected"); }
    { auto a = good_account(); a.server = "bad host"; check(!valid(a), "server with space rejected"); }
    { auto a = good_account(); a.port = 0; check(!valid(a), "port 0 rejected"); }
    { auto a = good_account(); a.port = 65536; check(!valid(a), "port 65536 rejected"); }
    { auto a = good_account(); a.port = 65535; check(valid(a), "port 65535 accepted"); }
    { auto a = good_account(); a.transport = "tls"; check(!valid(a), "transport tls rejected"); }
    { auto a = good_account(); a.transport = "tcp"; check(valid(a), "transport tcp accepted"); }
    { auto a = good_account(); a.regint = 59; check(!valid(a), "regint 59 rejected"); }
    { auto a = good_account(); a.regint = 3601; check(!valid(a), "regint 3601 rejected"); }
    { auto a = good_account(); a.regint = 60; check(valid(a), "regint 60 accepted"); }
    { auto a = good_account(); a.password = ""; check(!valid(a), "empty password rejected"); }
    { auto a = good_account(); check(valid(a), "empty audio device fields accepted (default)"); }
    { auto a = good_account(); a.audio_source_dev = "({0.0.1.00000000}.{11111111-2222-3333-4444-555555555555})"; a.audio_player_dev = "({0.0.0.00000000}.{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee})"; check(valid(a), "non-empty audio device IDs accepted"); }
    { auto a = good_account(); a.audio_source_dev = "bad id"; check(!valid(a), "audio_source_dev with space rejected"); }
    { auto a = good_account(); a.audio_player_dev = "bad\tid"; check(!valid(a), "audio_player_dev with tab rejected"); }
    { auto a = good_account(); a.id = ""; check(!valid(a), "empty id rejected"); }

    // --- base64 ---
    {
        const char *plain = "hello world?";
        std::vector<uint8_t> bytes(plain, plain + std::strlen(plain));
        std::string enc = sosip::base64_encode(bytes);
        std::vector<uint8_t> dec;
        check(enc == "aGVsbG8gd29ybGQ/", "base64 encode known vector");
        check(sosip::base64_decode(enc, dec) && std::string(dec.begin(), dec.end()) == plain, "base64 round-trip");
        std::vector<uint8_t> bad;
        check(!sosip::base64_decode("!!!", bad), "base64 rejects bad characters");
        check(!sosip::base64_decode("abc", bad), "base64 rejects bad length");
    }

    // --- DPAPI ---
    {
        std::string blob, err;
        check(sosip::dpapi_protect_base64("unit-test-password", blob, err), "DPAPI protect");
        std::string back;
        check(sosip::dpapi_unprotect_base64(blob, back, err) && back == "unit-test-password", "DPAPI round-trip");
        check(blob != "unit-test-password" && blob.find("unit-test") == std::string::npos, "DPAPI blob hides plaintext");
        std::string bad;
        check(!sosip::dpapi_unprotect_base64("not-base64!!", bad, err), "DPAPI unprotect rejects bad base64");
    }

    // --- JSON store round-trip ---
    {
        auto path = std::filesystem::temp_directory_path() / "sosip_unit_accounts.json";
        std::filesystem::remove(path);
        std::filesystem::remove(std::filesystem::path(path.string() + ".tmp"));
        sosip::AccountStore store(path);
        std::string err;
        check(store.load(err) && store.accounts.empty(), "missing file loads as empty list");
        auto a = good_account();
        a.audio_source_dev = "({0.0.1.00000000}.{11111111-2222-3333-4444-555555555555})";
        a.audio_player_dev = "({0.0.0.00000000}.{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee})";
        check(store.add(a, err), "store add");
        std::string raw;
        { std::ifstream in(path, std::ios::binary);
          raw.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
        check(raw.find("s3cret-test-password") == std::string::npos, "file contains no plaintext password");
        check(raw.find("\"version\":1") != std::string::npos, "file has version 1");
        sosip::AccountStore loaded(path);
        check(loaded.load(err), "store load");
        check(loaded.accounts.size() == 1 && loaded.accounts[0].login == "alice" &&
              loaded.accounts[0].password == "s3cret-test-password" &&
              loaded.accounts[0].port == 5071, "store round-trip restores fields and password");
        check(loaded.accounts.size() == 1 &&
              loaded.accounts[0].audio_source_dev == a.audio_source_dev &&
              loaded.accounts[0].audio_player_dev == a.audio_player_dev,
              "store round-trip restores audio device fields");
        check(raw.find("\"audio_source_dev\"") != std::string::npos &&
              raw.find("\"audio_player_dev\"") != std::string::npos,
              "store serializes audio device fields");
        // An account without device fields (pre-step-4 file) still loads.
        {
            auto bare = good_account();
            bare.id = "bare-1";
            sosip::AccountStore bare_store(path);
            std::string berr;
            check(bare_store.load(berr) && bare_store.remove("test-1", berr) && bare_store.add(bare, berr), "store add bare account");
            std::string bare_raw;
            { std::ifstream in(path, std::ios::binary);
              bare_raw.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
            check(bare_raw.find("audio_source_dev") == std::string::npos &&
                  bare_raw.find("audio_player_dev") == std::string::npos,
                  "empty device fields are omitted from file");
            sosip::AccountStore bare_loaded(path);
            check(bare_loaded.load(berr) && bare_loaded.accounts.size() == 1 &&
                  bare_loaded.accounts[0].audio_source_dev.empty() &&
                  bare_loaded.accounts[0].audio_player_dev.empty(),
                  "account without device fields loads as default");
        }
        check(loaded.find_by_id("test-1") != nullptr && loaded.find_by_id("nope") == nullptr, "find_by_id");
        check(loaded.remove("test-1", err) && loaded.accounts.empty(), "store remove");
        // Corrupt file -> error, file untouched.
        { std::ofstream out(path); out << "{ not json"; }
        sosip::AccountStore corrupt(path);
        check(!corrupt.load(err), "corrupt file is an error");
        std::string raw2;
        { std::ifstream in2(path, std::ios::binary);
          raw2.assign(std::istreambuf_iterator<char>(in2), std::istreambuf_iterator<char>()); }
        check(raw2 == "{ not json", "corrupt file left untouched");
        std::filesystem::remove(path);
    }

    // --- error mapping ---
    using sosip::ErrorCode;
    auto code_of = [](const char *t) { return sosip::map_bevent_text(t).code; };
    check(code_of("401 Unauthorized") == ErrorCode::AuthFailed, "401 -> AuthFailed");
    check(code_of("407 Proxy Authentication Required") == ErrorCode::AuthFailed, "407 -> AuthFailed");
    check(code_of("403 Forbidden") == ErrorCode::AuthFailed, "403 -> AuthFailed");
    check(code_of("404 Not Found") == ErrorCode::NotFound, "404 -> NotFound");
    check(code_of("481 Temporary Unavailability") == ErrorCode::NotFound, "481 -> NotFound");
    check(code_of("480 Temporarily Unavailable") == ErrorCode::Busy, "480 -> Busy");
    check(code_of("486 Busy Here") == ErrorCode::Busy, "486 -> Busy");
    check(code_of("500 Server Internal Error") == ErrorCode::ServerError, "500 -> ServerError");
    check(code_of("503 Service Unavailable") == ErrorCode::ServerError, "503 -> ServerError");
    check(code_of("302 Moved Temporarily") == ErrorCode::ServerError, "302 -> ServerError");
    check(code_of("ETIMEDOUT") == ErrorCode::Timeout, "ETIMEDOUT -> Timeout");
    check(code_of("ECONNREFUSED") == ErrorCode::NetworkUnreachable, "ECONNREFUSED -> NetworkUnreachable");
    check(code_of("EHOSTUNREACH") == ErrorCode::NetworkUnreachable, "EHOSTUNREACH -> NetworkUnreachable");
    check(code_of("ENETUNREACH") == ErrorCode::NetworkUnreachable, "ENETUNREACH -> NetworkUnreachable");
    check(code_of("getaddrinfo failed") == ErrorCode::NetworkUnreachable, "DNS failure -> NetworkUnreachable");
    check(code_of("200 OK") == ErrorCode::Ok, "200 -> Ok");
    check(sosip::map_errno(ETIMEDOUT).code == ErrorCode::Timeout, "errno ETIMEDOUT -> Timeout");
    check(sosip::map_timeout(3000).code == ErrorCode::Timeout, "expiry -> Timeout");
    check(sosip::map_invalid_account("bad aor").code == ErrorCode::InvalidAccount, "sync error -> InvalidAccount");
    check(std::string(sosip::error_code_name(ErrorCode::AuthFailed)) == "AuthFailed", "error code name");

    // --- call state machine ---
    {
        using sosip::CallState;
        using sosip::CallStateMachine;
        CallStateMachine m;
        check(m.state() == CallState::Idle, "call state starts idle");
        check(!m.can_call(false) && m.can_call(true), "idle can call only with a number");
        check(!m.can_hangup() && !m.can_mute() && !m.can_accept() && !m.can_dtmf(),
              "idle gates all call buttons");
        m.on_outgoing("sip:bob@127.0.0.1:5061", "Bob");
        check(m.state() == CallState::OutgoingRinging && m.peer_uri() == "sip:bob@127.0.0.1:5061",
              "outgoing -> OutgoingRinging with peer");
        check(m.can_hangup() && !m.can_mute() && !m.can_accept(), "outgoing gates: hangup only");
        m.on_incoming("sip:eve@127.0.0.1:5061", "Eve");
        check(m.state() == CallState::OutgoingRinging, "second incoming ignored while busy");
        m.on_connected("sip:bob@127.0.0.1:5061", "Bob");
        check(m.state() == CallState::Connected, "established -> Connected");
        check(m.can_mute() && m.can_dtmf() && m.can_hangup() && !m.can_call(true),
              "connected gates: mute, dtmf, hangup");
        m.set_muted(true);
        check(m.muted(), "mute applies when connected");
        m.on_ending();
        check(m.state() == CallState::Ending, "ending from connected");
        m.on_closed("");
        check(m.state() == CallState::Idle && !m.muted(), "closed after ending -> idle, mute cleared");
        m.on_incoming("sip:eve@127.0.0.1:5061", "Eve");
        check(m.state() == CallState::IncomingRinging && m.can_accept() && m.can_hangup(),
              "incoming -> IncomingRinging, accept+hangup");
        m.on_closed("603 Decline");
        check(m.state() == CallState::Failed && m.error() == "603 Decline",
              "closed while ringing with text -> Failed");
        m.reset();
        check(m.state() == CallState::Idle, "reset from Failed -> Idle");
        m.on_outgoing("sip:bob@127.0.0.1:5061", "");
        m.on_failed("486 Busy Here");
        check(m.state() == CallState::Failed && m.error() == "486 Busy Here", "failed keeps error text");
        m.on_closed("");
        check(m.state() == CallState::Idle, "closed clears Failed");
    }

    if (failures) {
        std::cerr << failures << " of " << checks << " checks FAILED\n";
        return 1;
    }
    std::cout << "all " << checks << " checks passed\n";
    return 0;
}

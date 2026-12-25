// Dependency-free unit tests for sosip config and error mapping.
// Run by build.ps1 via the sosip_tests target.
#include "config/account.h"
#include "core/call_state.h"
#include "core/call_tones.h"
#include "config/base64.h"
#include "config/contact.h"
#include "config/contact_store.h"
#include "config/dpapi.h"
#include "config/history_store.h"
#include "config/settings_store.h"
#include "core/auto_answer.h"
#include "core/recording.h"
#include "mcp/protocol.h"
#include "config/store.h"
#include "core/history.h"
#include "core/hold_music.h"
#include "support/errors.h"
#include "support/json.h"
#include "support/rotating_log.h"
#include "support/text.h"
#include "ui/command_queue.h"
#include "ui/ui_ids.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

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

// A window for the MCP tests: canned replies per command, calls recorded.
struct FakeWindow : sosip::mcp::Backend {
    std::vector<std::pair<std::string, std::string>> calls; // command, args JSON
    std::map<std::string, std::pair<int, std::string>> replies;
    std::string shot_path;
    void run(const std::string &command, const sosip::json::Value &args, int &status, std::string &body) override {
        calls.emplace_back(command, sosip::json::serialize(args));
        const auto it = replies.find(command);
        status = it == replies.end() ? 200 : it->second.first;
        body = it == replies.end() ? "{\"ok\":true}" : it->second.second;
    }
    bool screenshot(const std::string &path, std::string &png, std::string &) override {
        if (path.find("throw") != std::string::npos)
            throw std::runtime_error("disk on fire");
        shot_path = path;
        png = std::string("\x89PNG\r\n\x1a\n", 8) + "pixels";
        return true;
    }
};

sosip::mcp::HttpRequest rpc(const std::string &body, std::vector<std::pair<std::string, std::string>> headers = {}) {
    sosip::mcp::HttpRequest r;
    r.method = "POST";
    r.path = "/mcp";
    r.headers = std::move(headers);
    r.headers.emplace_back("Content-Type", "application/json");
    r.headers.emplace_back("Accept", "application/json, text/event-stream");
    r.body = body;
    return r;
}

sosip::json::Value parsed(const sosip::mcp::HttpReply &reply) {
    sosip::json::Value v;
    std::string error;
    sosip::json::parse(reply.body, v, error);
    return v;
}

int main() {
    // --- validation ---
    check(valid(good_account()), "valid account accepted");
    { auto a = good_account(); a.auth_user = ""; std::string e; check(sosip::validate_account(a, e) && a.auth_user == "alice", "auth_user defaults to login"); }
    { auto a = good_account(); a.login = ""; check(!valid(a), "empty login rejected"); }
    { auto a = good_account(); a.login = "al ice"; check(!valid(a), "login with space rejected"); }
    { auto a = good_account(); a.login = "al@ice"; check(!valid(a), "login with @ rejected"); }
    { auto a = good_account(); a.login = "al:ice"; check(!valid(a), "login with : rejected"); }
    { auto a = good_account(); a.login = "al;ice"; check(!valid(a), "login with ; rejected"); }
    for (const char *bad : {"a<b", "a>b", "a\"b", "a?b", "a,b", "a%b", "a/b", "a\\b"}) {
        auto a = good_account(); a.login = bad;
        check(!valid(a), std::string("login with AOR-breaking char rejected: ") + bad);
        auto u = good_account(); u.auth_user = bad;
        check(!valid(u), std::string("auth_user with AOR-breaking char rejected: ") + bad);
    }
    { auto a = good_account(); a.login = "alice.smith-1_+"; check(valid(a), "login with . - _ + accepted"); }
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

    // --- store: atomic save, order, partial load ---
    {
        auto path = std::filesystem::temp_directory_path() / "sosip_unit_accounts2.json";
        const std::filesystem::path tmp(path.string() + ".tmp");
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove_all(tmp, ec);
        sosip::AccountStore store(path);
        std::string err;
        auto a = good_account(); a.id = "a";
        auto b = good_account(); b.id = "b";
        auto c = good_account(); c.id = "c";
        check(store.add(a, err) && store.add(b, err) && store.add(c, err), "add three accounts");
        auto read_all = [&] {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        const std::string before = read_all();
        // A directory in place of the temp file makes the write fail.
        std::filesystem::create_directory(tmp, ec);
        check(!store.remove("b", err), "remove fails when the save fails");
        check(store.accounts.size() == 3 && store.accounts[1].id == "b",
              "failed remove restores the account at its place");
        check(read_all() == before, "failed save leaves the previous file intact");
        std::filesystem::remove(tmp, ec);
        check(store.remove("b", err) && store.accounts.size() == 2, "remove after the fault");
        check(store.save(err) && store.save(err), "save replaces an existing file");

        // One unreadable entry: the rest load, the entry survives a save.
        std::string text = read_all();
        const std::string bad =
            "{\"id\":\"broken\",\"login\":\"x\",\"server\":\"h\",\"port\":5060,"
            "\"transport\":\"udp\",\"regint\":3600,\"password_dpapi\":\"bm90LWRwYXBp\"}";
        text.insert(text.rfind(']'), "," + bad);
        { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << text; }
        sosip::AccountStore partial(path);
        check(partial.load(err) && partial.accounts.size() == 2 && partial.warnings.size() == 1 &&
                  partial.warnings[0].find("broken") != std::string::npos,
              "bad entry skipped with a warning, the others load");
        check(partial.save(err) && read_all().find("\"broken\"") != std::string::npos,
              "skipped entry is written back unchanged");
        sosip::AccountStore again(path);
        check(again.load(err) && again.accounts.size() == 2 && again.preserved.size() == 1,
              "preserved entry round-trips");
        { std::ofstream out(path, std::ios::binary | std::ios::trunc);
          out << "{\"version\":1,\"accounts\":[{\"id\":\"p\",\"login\":\"x\",\"server\":\"h\","
                 "\"port\":5060.5,\"transport\":\"udp\",\"regint\":3600,\"password_dpapi\":\"\"}]}"; }
        sosip::AccountStore fractional(path);
        check(fractional.load(err) && fractional.accounts.empty() && fractional.warnings.size() == 1,
              "fractional port is a bad entry");
        std::filesystem::remove(path, ec);
    }

    // --- JSON reader ---
    {
        namespace json = sosip::json;
        json::Value v;
        std::string err;
        check(json::parse("{\"a\":\"\\ud83d\\ude00\",\"n\":-12,\"f\":1.5e3}", v, err) &&
                  v.find("a")->str == "\xf0\x9f\x98\x80" && v.find("n")->integer &&
                  v.find("n")->int_value == -12 && !v.find("f")->integer,
              "surrogate pair and numbers");
        check(!json::parse("\"\\ud83d\"", v, err), "lone high surrogate rejected");
        check(!json::parse("\"\\ude00\"", v, err), "lone low surrogate rejected");
        check(!json::parse("[1,]", v, err) && !json::parse("01", v, err) &&
                  !json::parse("1-2", v, err) && !json::parse("{} x", v, err),
              "malformed documents rejected");
        check(!json::parse(std::string(1000, '[') + std::string(1000, ']'), v, err),
              "deep nesting rejected, no stack overflow");
        check(json::parse(std::string(60, '[') + std::string(60, ']'), v, err),
              "moderate nesting accepted");
        check(json::parse("{\"k\":\"a\\n\\\"b\"}", v, err) && v.find("k")->str == "a\n\"b" &&
                  json::serialize(v) == "{\"k\":\"a\\n\\\"b\"}",
              "escapes round-trip");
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
    check(code_of("Unknown error [10061]") == ErrorCode::NetworkUnreachable &&
              sosip::map_bevent_text("Unknown error [10061]").message == "connection refused [10061]",
          "Winsock 10061 -> NetworkUnreachable, named");
    check(code_of("Unknown error [10060]") == ErrorCode::Timeout, "Winsock 10060 -> Timeout");
    check(sosip::map_errno(ETIMEDOUT).code == ErrorCode::Timeout, "errno ETIMEDOUT -> Timeout");
    check(sosip::map_timeout(3000).code == ErrorCode::Timeout, "expiry -> Timeout");
    check(sosip::map_invalid_account("bad aor").code == ErrorCode::InvalidAccount, "sync error -> InvalidAccount");
    check(std::string(sosip::error_code_name(ErrorCode::AuthFailed)) == "AuthFailed", "error code name");

    // --- call state machine ---
    {
        sosip::CallStateMachine held;
        held.set_held(true);
        const bool before = held.held() || held.can_hold();
        held.on_outgoing("sip:a@h", "");
        held.on_connected("sip:a@h", "");
        held.set_held(true);
        const bool during = held.held() && held.can_hold();
        held.on_closed("");
        held.on_outgoing("sip:b@h", "");
        check(!before && during && !held.held(), "hold: only a connected call, and never the next one");
    }
    {
        using sosip::CallState;
        using sosip::CallStateMachine;
        CallStateMachine m;
        check(m.state() == CallState::Idle, "call state starts idle");
        check(!m.can_call(false) && m.can_call(true), "idle can call only with a number");
        check(!m.can_hangup() && !m.can_mute() && !m.can_accept() && !m.can_dtmf(),
              "idle gates all call buttons");
        m.on_outgoing("sip:bob@127.0.0.1:5061", "Bob");
        check(m.state() == CallState::Connecting && m.outgoing() && m.peer_uri() == "sip:bob@127.0.0.1:5061",
              "outgoing -> Connecting with peer");
        check(m.can_hangup() && !m.can_call(true), "connecting gates: hangup only");
        m.on_ringing();
        check(m.state() == CallState::OutgoingRinging && m.outgoing(), "ringing -> OutgoingRinging");
        check(m.can_hangup() && !m.can_mute() && !m.can_accept(), "outgoing gates: hangup only");
        m.on_incoming("sip:eve@127.0.0.1:5061", "Eve");
        check(m.state() == CallState::OutgoingRinging, "second incoming ignored while busy");
        m.on_connected("sip:bob@127.0.0.1:5061", "Bob");
        check(m.state() == CallState::Connected && !m.outgoing(), "established -> Connected");
        m.on_ringing();
        check(m.state() == CallState::Connected, "late ringing is ignored");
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
        m.clear_error();
        check(m.state() == CallState::Idle && m.error().empty(), "clear_error: Failed -> Idle");
        m.on_outgoing("sip:bob@127.0.0.1:5061", "");
        m.clear_error();
        check(m.state() == CallState::Connecting, "clear_error leaves a call alone");
        m.on_failed("486 Busy Here");
        m.on_closed("");
        check(m.state() == CallState::Idle, "closed clears Failed");
        // Failed is not a dead end: the next call or an incoming call
        // starts from it (busy, decline, cancelled incoming, no account).
        m.on_outgoing("sip:bob@127.0.0.1:5061", "");
        m.on_closed("486 Busy Here");
        check(m.state() == CallState::Failed && m.can_call(true) && !m.can_call(false),
              "busy -> Failed, can call again");
        m.on_outgoing("sip:bob@127.0.0.1:5061", "");
        check(m.state() == CallState::Connecting && m.error().empty(),
              "outgoing from Failed clears the error");
        m.on_failed("no account selected");
        m.on_incoming("sip:eve@127.0.0.1:5061", "Eve");
        check(m.state() == CallState::IncomingRinging && m.can_accept(),
              "incoming from Failed rings");
        m.on_closed("Request Terminated");
        check(m.state() == CallState::Failed && m.can_call(true),
              "cancelled incoming -> Failed, can call again");
        check(!m.can_hangup() && !m.can_mute() && !m.can_accept() && !m.can_dtmf(),
              "Failed gates call buttons like Idle");
        // Ending edges.
        m.on_outgoing("sip:bob@127.0.0.1:5061", "");
        m.on_ending();
        check(m.state() == CallState::Ending && !m.can_hangup() && !m.can_call(true),
              "ending from ringing blocks hangup and call");
        m.on_closed("Rejected by user");
        check(m.state() == CallState::Idle, "closed with text after ending -> Idle");
        m.on_ending();
        check(m.state() == CallState::Idle, "ending from Idle is ignored");
        m.on_outgoing("sip:bob@127.0.0.1:5061", "");
        m.on_connected("", "");
        check(m.state() == CallState::Connected, "answered without ringing -> Connected");
    }

    // --- call sounds ---
    {
        using sosip::CallTones;
        using sosip::Tone;
        using sosip::ToneAction;
        CallTones t;
        check(t.begin(true) == ToneAction::Stop && t.ringing() == ToneAction::Ringback &&
                  t.ringing() == ToneAction::None,
              "tones: ringing starts once");
        check(t.connected() == ToneAction::Connected && t.connected() == ToneAction::None,
              "tones: one signal for answered + established");
        check(t.media() == ToneAction::None, "tones: the call's sound does not cut the signal");
        check(t.closed(true) == ToneAction::Ended, "tones: a connected call ends with its signal");
        t.begin(true);
        check(t.progress() == ToneAction::RingbackSoon && t.progress() == ToneAction::None &&
                  t.media() == ToneAction::Stop && t.progress() == ToneAction::Stop,
              "tones: the server's ringing replaces ours");
        check(t.ringing() == ToneAction::Ringback, "tones: ringing without sound after the server's stopped");
        check(t.closed(false) == ToneAction::Failed, "tones: refused");
        t.begin(true);
        t.ringing();
        check(t.closed(true) == ToneAction::Stop, "tones: our own cancel is silent");
        t.begin(false);
        check(t.ringing() == ToneAction::None && t.progress() == ToneAction::None &&
                  t.closed(false) == ToneAction::Stop,
              "tones: a missed call is silent");
        t.begin(false);
        check(t.connected() == ToneAction::Connected && t.closed(false) == ToneAction::Ended,
              "tones: an answered incoming call has both signals");
        for (const Tone tone : {Tone::Ringback, Tone::Connected, Tone::Failed, Tone::Ended}) {
            const auto s = sosip::make_tone(tone);
            const std::string name = "tone " + std::to_string(static_cast<int>(tone));
            int peak = 0, step = 0;
            for (std::size_t i = 0; i < s.size(); ++i) {
                peak = std::max(peak, std::abs(static_cast<int>(s[i])));
                if (i)
                    step = std::max(step, std::abs(s[i] - s[i - 1]));
            }
            check(s.size() > sosip::kToneTailSamples &&
                      std::all_of(s.end() - sosip::kToneTailSamples, s.end(), [](int v) { return v == 0; }),
                  name + ": ends in silence");
            check(peak > 2000 && peak < 16000, name + ": heard, not loud");
            check(!s.empty() && s.front() == 0 && step < 8000, name + ": no clicks");
        }
    }

    // --- UI element ids ---
    {
        check(ui::parse_dial_id("dial_0") == 0 && ui::parse_dial_id("dial_11") == 11,
              "dial ids parse");
        check(ui::parse_dial_id("dial_") == -1 && ui::parse_dial_id("dialx") == -1 &&
                  ui::parse_dial_id("call_btn") == -1 && ui::parse_dial_id("dial_x") == -1,
              "non-dial ids rejected");
        for (int i = 0; i < 12; ++i)
            check(ui::parse_dial_id(ui::dial_id(i)) == i, "dial id round-trip " + std::to_string(i));
        ui::Popup kind = ui::Popup::None;
        int index = -1;
        check(ui::parse_pop_id(ui::pop_id(ui::Popup::Sounds, 7), kind, index) &&
                  kind == ui::Popup::Sounds && index == 7,
              "popup id round-trip");
        check(!ui::parse_pop_id("pop_4_1", kind, index) && !ui::parse_pop_id("pop_x_1", kind, index) &&
                  !ui::parse_pop_id("pop_1", kind, index) && !ui::parse_pop_id("acct_btn", kind, index),
              "bad popup ids rejected");
    }

    // --- history: names, durations, dial strings, search ---
    {
        using sosip::CallKind;
        using sosip::CallResult;
        for (CallKind k : {CallKind::Incoming, CallKind::Outgoing, CallKind::Missed}) {
            CallKind back = CallKind::Outgoing;
            check(sosip::parse_call_kind(sosip::call_kind_name(k), back) && back == k,
                  std::string("call kind round-trip ") + sosip::call_kind_name(k));
        }
        for (CallResult r : {CallResult::Answered, CallResult::Missed, CallResult::Rejected,
                             CallResult::Cancelled, CallResult::Failed}) {
            CallResult back = CallResult::Answered;
            check(sosip::parse_call_result(sosip::call_result_name(r), back) && back == r,
                  std::string("call result round-trip ") + sosip::call_result_name(r));
        }
        CallKind kind;
        CallResult result;
        check(!sosip::parse_call_kind("IN", kind) && !sosip::parse_call_result("ok", result),
              "unknown kind/result rejected");
        check(sosip::format_duration(0) == "0:00" && sosip::format_duration(7) == "0:07" &&
                  sosip::format_duration(754) == "12:34" && sosip::format_duration(3723) == "1:02:03" &&
                  sosip::format_duration(-5) == "0:00",
              "format_duration");

        check(sosip::dial_string_for("sip:bob@sip.example.com", "sip.example.com") == "bob",
              "dial string: account server -> user part");
        check(sosip::dial_string_for("sip:bob@SIP.example.com:5060;transport=tcp", "sip.example.com") == "bob",
              "dial string: host case-insensitive, port and params ignored");
        check(sosip::dial_string_for("sip:nobody@127.0.0.1:5999", "sip.example.com") ==
                  "sip:nobody@127.0.0.1:5999",
              "dial string: other host keeps the full URI");
        check(sosip::dial_string_for("\"Bob\" <sip:bob@10.0.0.1:5070;transport=udp>", "x") ==
                  "sip:bob@10.0.0.1:5070",
              "dial string: name-addr, params dropped");
        check(sosip::dial_string_for("", "x").empty(), "dial string: empty URI");

        sosip::HistoryEntry e;
        e.name = "Alice Smith";
        e.number = "5551234";
        e.uri = "sip:5551234@sip.example.com";
        check(sosip::history_matches(e, "") && sosip::history_matches(e, "  "), "search: empty matches");
        check(sosip::history_matches(e, "alice") && sosip::history_matches(e, " SMITH "),
              "search: name, case and spaces");
        check(sosip::history_matches(e, "5512") && sosip::history_matches(e, "example.com"),
              "search: number and uri");
        check(!sosip::history_matches(e, "bob") && !sosip::history_matches(e, "5550"),
              "search: no match");
    }

    // --- history: entries from call events ---
    {
        using sosip::CallKind;
        using sosip::CallResult;
        sosip::CallRecorder r;
        check(!r.closed(false, "", 10) && !r.failed("x", 10), "recorder: no call, no entry");

        r.begin(false, "5551234", "sip:5551234@h", "", 100);
        r.begin(true, "other", "sip:other@h", "", 101);
        r.connected("sip:5551234@h", "Alice", 105);
        auto a = r.closed(true, "", 170);
        check(a && a->kind == CallKind::Outgoing && a->result == CallResult::Answered &&
                  a->number == "5551234" && a->name == "Alice" && a->time == 100 &&
                  a->duration == 65 && a->error.empty() && !r.active(),
              "recorder: outgoing answered, second begin ignored");

        r.begin(false, "5551234", "sip:5551234@h", "", 200);
        auto c = r.closed(true, "", 203);
        check(c && c->result == CallResult::Cancelled && c->duration == 0,
              "recorder: outgoing hung up here before answer -> cancelled");

        r.begin(false, "5551234", "sip:5551234@h", "", 300);
        auto b = r.closed(false, "Busy: 486 Busy Here", 302);
        check(b && b->result == CallResult::Failed && b->error == "Busy: 486 Busy Here" &&
                  b->kind == CallKind::Outgoing,
              "recorder: outgoing refused by the peer -> failed with reason");

        r.begin(false, "sip:nobody@127.0.0.1:5999", "sip:nobody@127.0.0.1:5999", "", 400);
        auto f = r.failed("NetworkUnreachable: no route", 400);
        check(f && f->result == CallResult::Failed && f->number == "sip:nobody@127.0.0.1:5999",
              "recorder: CallFailed -> failed");

        r.begin(true, "bob", "sip:bob@h", "Bob", 500);
        auto m = r.closed(false, "", 510);
        check(m && m->kind == CallKind::Missed && m->result == CallResult::Missed && m->name == "Bob",
              "recorder: incoming cancelled by the caller -> missed");

        r.begin(true, "bob", "sip:bob@h", "Bob", 600);
        auto rej = r.closed(true, "", 603);
        check(rej && rej->kind == CallKind::Incoming && rej->result == CallResult::Rejected,
              "recorder: incoming rejected here -> rejected, not missed");

        r.begin(true, "bob", "sip:bob@h", "Bob", 700);
        r.connected("", "", 702);
        auto in = r.closed(false, "", 742);
        check(in && in->kind == CallKind::Incoming && in->result == CallResult::Answered &&
                  in->duration == 40,
              "recorder: incoming answered, ended by the peer");

        r.begin(false, "x", "sip:x@h", "", 800);
        r.connected("", "", 801);
        auto lost = r.failed("engine stopped", 811);
        check(lost && lost->result == CallResult::Answered && lost->duration == 10,
              "recorder: failure after connect keeps answered + duration");
    }

    // --- history: the call's recording ---
    {
        sosip::CallRecorder rec;
        rec.recorded("nobody.wav"); // no call: ignored
        rec.begin(false, "100", "sip:100@h", "", 1000);
        rec.connected("sip:100@h", "", 1005);
        rec.recorded("recordings\\a.wav");
        const auto first = rec.closed(true, "", 1010);
        rec.begin(false, "101", "sip:101@h", "", 2000);
        const auto second = rec.closed(true, "", 2001);
        check(first && first->recording == "recordings\\a.wav" && second && second->recording.empty(),
              "history: a recording belongs to its call only");

        const auto path = std::filesystem::temp_directory_path() / "sosip_unit_history_rec.json";
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::string err;
        sosip::HistoryStore store(path);
        const bool added = store.load(err) && store.add(*second, err) && store.add(*first, err);
        sosip::HistoryStore loaded(path);
        check(added && loaded.load(err) && loaded.entries.size() == 2 &&
                  loaded.entries[0].recording == first->recording && loaded.entries[1].recording.empty(),
              "history: the recording is stored with the call");
        check(loaded.drop_recording(loaded.entries[0].key, err) && store.load(err) && store.entries.size() == 2 &&
                  store.entries[0].recording.empty() && !loaded.drop_recording(999, err),
              "history: a deleted recording is forgotten, the call stays");
        std::filesystem::remove(path, ec);
    }

    // --- history store: round-trip, cap, atomic save, bad entries ---
    {
        using sosip::CallKind;
        using sosip::CallResult;
        const auto path = std::filesystem::temp_directory_path() / "sosip_unit_history.json";
        const std::filesystem::path tmp(path.string() + ".tmp");
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(tmp, ec);
        auto read_all = [&] {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        auto make = [](int i) {
            sosip::HistoryEntry e;
            e.kind = i % 3 == 0 ? CallKind::Missed : (i % 3 == 1 ? CallKind::Incoming : CallKind::Outgoing);
            e.result = i % 3 == 0 ? CallResult::Missed : CallResult::Answered;
            e.number = "555" + std::to_string(i);
            e.name = i % 2 ? "Name \"" + std::to_string(i) + "\"\\u" : "";
            e.uri = "sip:555" + std::to_string(i) + "@h";
            e.time = 1700000000LL + i;
            e.duration = i;
            return e;
        };
        std::string err;
        {
            sosip::HistoryStore store(path);
            check(store.load(err) && store.entries.empty(), "history: missing file loads empty");
            for (int i = 1; i <= 3; ++i)
                check(store.add(make(i), err), "history: add " + std::to_string(i));
            check(store.entries.size() == 3 && store.entries[0].number == "5553",
                  "history: newest first");
            check(store.entries[0].key != 0 && store.entries[0].key != store.entries[1].key,
                  "history: distinct keys");
        }
        {
            sosip::HistoryStore loaded(path);
            check(loaded.load(err) && loaded.entries.size() == 3 && loaded.warnings.empty(),
                  "history: reload");
            bool same = loaded.entries.size() == 3;
            for (int i = 0; same && i < 3; ++i) {
                const auto want = make(3 - i);
                const auto &got = loaded.entries[static_cast<std::size_t>(i)];
                same = got.kind == want.kind && got.result == want.result && got.number == want.number &&
                       got.name == want.name && got.uri == want.uri && got.time == want.time &&
                       got.duration == want.duration;
            }
            check(same, "history: round-trip keeps every field (quotes, backslashes)");
            check(read_all().find("\"direction\":\"missed\"") != std::string::npos,
                  "history: direction stored as in/out/missed");

            // Failed save: a directory in place of the temp file.
            const std::string before = read_all();
            std::filesystem::create_directory(tmp, ec);
            check(!loaded.add(make(9), err) && loaded.entries.size() == 4,
                  "history: add reports a failed save, keeps the entry in memory");
            check(read_all() == before, "history: failed save leaves the previous file intact");
            const auto key = loaded.entries[1].key;
            check(!loaded.remove(key, err) && loaded.entries.size() == 4 && loaded.entries[1].key == key,
                  "history: failed remove restores the entry at its place");
            check(!loaded.clear(err) && loaded.entries.size() == 4, "history: failed clear restores");
            std::filesystem::remove(tmp, ec);
            check(loaded.remove(key, err) && loaded.entries.size() == 3 && loaded.find(key) < 0,
                  "history: remove after the fault");
            check(!loaded.remove(key, err), "history: remove of an unknown key fails");
        }
        {
            // One unreadable entry among good ones: kept and written back.
            std::string text = read_all();
            const std::string bad = "{\"direction\":\"sideways\",\"number\":\"1\",\"time\":1,"
                                    "\"duration\":0,\"result\":\"answered\",\"extra\":[1,2]}";
            text.insert(text.find('[') + 1, bad + ",");
            { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << text; }
            sosip::HistoryStore store(path);
            check(store.load(err) && store.entries.size() == 3 && store.warnings.size() == 1 &&
                      store.preserved.size() == 1,
                  "history: bad entry skipped, the rest loads");
            check(store.add(make(10), err), "history: add next to a bad entry");
            const std::string after = read_all();
            check(after.find("\"sideways\"") != std::string::npos && after.find("\"extra\":[1,2]") != std::string::npos,
                  "history: bad entry written back verbatim");
            sosip::HistoryStore again(path);
            check(again.load(err) && again.entries.size() == 4 && again.preserved.size() == 1,
                  "history: reload after keeping a bad entry");
            check(again.clear(err) && again.entries.empty() && again.preserved.empty(),
                  "history: clear removes everything");
            sosip::HistoryStore cleared(path);
            check(cleared.load(err) && cleared.entries.empty() && cleared.preserved.empty(),
                  "history: cleared file reloads empty");
        }
        {
            // Cap: the oldest entries go first.
            sosip::HistoryStore store(path);
            check(store.load(err), "history: load before cap");
            bool ok = true;
            const int n = static_cast<int>(sosip::HistoryStore::kMaxEntries) + 5;
            for (int i = 1; i <= n; ++i)
                ok = store.add(make(i), err) && ok;
            check(ok && store.entries.size() == sosip::HistoryStore::kMaxEntries,
                  "history: capped at kMaxEntries");
            check(store.entries.front().number == "555" + std::to_string(n) &&
                      store.entries.back().number == "5556",
                  "history: cap drops the oldest");
            sosip::HistoryStore loaded(path);
            check(loaded.load(err) && loaded.entries.size() == sosip::HistoryStore::kMaxEntries,
                  "history: capped file reloads");
        }
        {
            // A corrupt file is not overwritten.
            { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "{ not json"; }
            sosip::HistoryStore store(path);
            check(!store.load(err), "history: corrupt file is an error");
            check(!store.add(make(1), err) && store.entries.size() == 1,
                  "history: corrupt file refuses saves, keeps the call in memory");
            check(read_all() == "{ not json", "history: corrupt file left untouched");
            { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "{\"version\":2,\"calls\":[]}"; }
            check(!store.load(err), "history: unknown version is an error");
        }
        std::filesystem::remove(path, ec);
    }

    // --- contacts: validation, search, order, number matching ---
    {
        using sosip::Contact;
        auto valid_contact = [](Contact c) {
            std::string e;
            return sosip::validate_contact(c, e);
        };
        for (const char *good : {"5551234", "+4915112345678", "*21#", "alice.smith-1_+",
                                 "sip:bob@127.0.0.1:5999", "sips:bob@example.com;transport=tls",
                                 "bob@example.com", "SIP:Bob@Example.com"})
            check(sosip::is_valid_contact_number(good), std::string("number accepted: ") + good);
        for (const char *bad : {"", "555 1234", "555\t1", "a;b", "a/b", "a:b", "a<b", "a\"b", "a?b",
                                "a,b", "a%b", "a\\b", "sip:", "sip:@host", "sip:bob@", "@host",
                                "sip:bob@host@evil", "sip:<bob@host>", "sip:bo;b@host", "sip:bob@ host"})
            check(!sosip::is_valid_contact_number(bad), std::string("number rejected: ") + bad);

        Contact c;
        c.name = "  Alice  ";
        c.number = " 5551234 ";
        std::string err;
        check(sosip::validate_contact(c, err) && c.name == "Alice" && c.number == "5551234" &&
                  c.id.rfind("c-", 0) == 0,
              "validate trims and assigns an id");
        Contact only_name; only_name.name = "Bob";
        Contact only_number; only_number.number = "100";
        check(valid_contact(only_name) && valid_contact(only_number), "name or number is enough");
        check(!valid_contact(Contact{}), "neither name nor number rejected");
        Contact bad_num; bad_num.name = "X"; bad_num.number = "1 2";
        check(!valid_contact(bad_num), "bad number rejected");
        Contact long_name; long_name.name = std::string(257, 'a');
        check(!valid_contact(long_name), "overlong field rejected");
        Contact ctrl; ctrl.name = std::string("a\x01");
        check(!valid_contact(ctrl), "control character rejected");

        Contact d;
        d.name = "Alice Smith"; d.number = "sip:Alice@Example.org";
        check(sosip::contact_matches(d, "") && sosip::contact_matches(d, " smith ") &&
                  sosip::contact_matches(d, "ALICE@example") && !sosip::contact_matches(d, "vienna"),
              "contact search on name and number, case-insensitive");
        check(sosip::contact_display_name(d) == "Alice Smith" && sosip::contact_display_name(only_number) == "100",
              "display name falls back to the number");

        Contact s1; s1.name = "zed"; s1.starred = true;
        Contact s2; s2.name = "Bob";
        Contact s3; s3.name = "alice";
        check(sosip::contact_less(s1, s2) && sosip::contact_less(s3, s2) && !sosip::contact_less(s2, s3),
              "order: starred first, then name ignoring case");

        const std::string server = "sip.example.com";
        check(sosip::contact_match_key(" 5551234 ", server) == "5551234", "match key trims plain numbers");
        check(sosip::contact_match_key("sip:5551234@SIP.example.com;transport=tcp", server) == "5551234",
              "match key: account-server URI -> user part");
        check(sosip::contact_match_key("sip:nobody@127.0.0.1:5999", server) == "sip:nobody@127.0.0.1:5999",
              "match key: other host keeps the URI");
        std::vector<Contact> book(2);
        book[0].name = "Plain"; book[0].number = "5551234";
        book[1].name = "Loop"; book[1].number = "sip:nobody@127.0.0.1:5999";
        const Contact *m1 = sosip::find_contact_by_number(book, "sip:5551234@sip.example.com", server);
        const Contact *m2 = sosip::find_contact_by_number(book, "sip:nobody@127.0.0.1:5999;transport=tcp", server);
        const Contact *m3 = sosip::find_contact_by_number(book, "555123", server);
        const Contact *m4 = sosip::find_contact_by_number(book, "sip:5551234@other.example.com", server);
        check(m1 && m1->name == "Plain", "history URI on the account server matches a plain number");
        check(m2 && m2->name == "Loop", "URI matches a URI contact, parameters ignored");
        check(!m3 && !m4 && !sosip::find_contact_by_number(book, "", server),
              "no match for a prefix, another host or an empty number");
    }

    // --- avatar letters ---
    {
        using sosip::avatar_letters;
        check(avatar_letters("alice") == "A" && avatar_letters("Alice Smith") == "AS" &&
                  avatar_letters("ann marie lee") == "AL",
              "avatar: first letter, first + last word, uppercase");
        check(avatar_letters("Иван Петров") == "ИП" && avatar_letters("иван") == "И" &&
                  avatar_letters("élodie durand") == "ÉD",
              "avatar: UTF-8 letters, uppercased");
        check(avatar_letters("1234").empty() && avatar_letters("").empty() && avatar_letters("  ").empty() &&
                  avatar_letters("+1 555").empty(),
              "avatar: no letter, no letters");
        check(avatar_letters("Bob 2") == "B" && avatar_letters("(Mom)") == "M" && avatar_letters("1st Floor") == "SF",
              "avatar: words without a letter are skipped; the first letter of a word counts");
        check(avatar_letters(std::string("\xff\xfe abc")) == "A", "avatar: malformed UTF-8 is not a letter");
    }

    // --- contact store: round-trip, order, atomic save, bad entries ---
    {
        using sosip::Contact;
        const auto path = std::filesystem::temp_directory_path() / "sosip_unit_contacts.json";
        const std::filesystem::path tmp(path.string() + ".tmp");
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(tmp, ec);
        auto read_all = [&] {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        std::string err;
        std::uint64_t k_bob = 0, k_amy = 0, k_star = 0;
        {
            sosip::ContactStore store(path);
            check(store.load(err) && store.contacts.empty(), "contacts: missing file loads empty");
            Contact bob; bob.name = "Bob \"B\" \\"; bob.number = "200";
            Contact amy; amy.name = "amy"; amy.number = "sip:amy@127.0.0.1:5999";
            Contact star; star.name = "Zoe"; star.number = "300"; star.starred = true;
            check(store.add(bob, k_bob, err) && store.add(amy, k_amy, err) && store.add(star, k_star, err),
                  "contacts: add three");
            check(store.contacts.size() == 3 && store.contacts[0].name == "Zoe" &&
                      store.contacts[1].name == "amy" && store.contacts[2].number == "200",
                  "contacts: kept in list order");
            Contact bad; bad.name = "x"; bad.number = "1 2";
            std::uint64_t k = 0;
            check(!store.add(bad, k, err) && store.contacts.size() == 3, "contacts: invalid add refused");
            const std::string raw = read_all();
            check(raw.find("\"starred\":true") != std::string::npos && raw.find("\"number\":\"200\"") != std::string::npos,
                  "contacts: starred and number written");
        }
        {
            sosip::ContactStore loaded(path);
            check(loaded.load(err) && loaded.contacts.size() == 3 && loaded.warnings.empty(),
                  "contacts: reload");
            const int i = loaded.find(1); // keys restart per load: first loaded entry has key 1
            check(i == 0 && loaded.contacts[0].name == "Zoe" && loaded.contacts[0].starred,
                  "contacts: starred survives the round-trip");
            const Contact &b = loaded.contacts[2];
            check(b.name == "Bob \"B\" \\" && b.number == "200" && b.id.rfind("c-", 0) == 0,
                  "contacts: fields and id survive the round-trip");

            // Update keeps the id and re-sorts.
            Contact edit = b;
            const std::string id = b.id;
            const std::uint64_t key = b.key;
            edit.name = "Aaron"; edit.number = "201";
            check(loaded.update(key, edit, err) && loaded.contacts[1].name == "Aaron" &&
                      loaded.contacts[1].id == id && loaded.contacts[1].number == "201",
                  "contacts: update keeps the id and re-sorts");
            Contact empty;
            check(!loaded.update(key, empty, err) && loaded.contacts[1].name == "Aaron",
                  "contacts: invalid update refused");

            // Failed save: a directory in place of the temp file.
            const std::string before = read_all();
            std::filesystem::create_directory(tmp, ec);
            Contact extra; extra.name = "Extra";
            std::uint64_t k = 0;
            check(!loaded.add(extra, k, err) && loaded.contacts.size() == 3, "contacts: failed add restores");
            check(!loaded.remove(key, err) && loaded.find(key) >= 0, "contacts: failed remove restores");
            edit.name = "Changed";
            check(!loaded.update(key, edit, err) && loaded.contacts[1].name == "Aaron",
                  "contacts: failed update restores");
            check(read_all() == before, "contacts: failed save leaves the previous file intact");
            std::filesystem::remove(tmp, ec);
            check(loaded.remove(key, err) && loaded.contacts.size() == 2 && loaded.find(key) < 0,
                  "contacts: remove");
        }
        {
            // Bad entries (invalid number, duplicate id) are skipped and kept.
            std::string text = read_all();
            text.insert(text.find('[') + 1, "{\"id\":\"c-old\",\"name\":\"Old\",\"number\":\"7\",\"city\":\"Graz\"},");
            const std::string bad = "{\"id\":\"c-bad\",\"name\":\"Bad\",\"number\":\"1 2\",\"x\":[1]},"
                                    "{\"id\":\"c-bad\",\"name\":\"Dup\",\"number\":\"9\"},"
                                    "{\"id\":\"c-bad\",\"name\":\"Dup2\",\"number\":\"8\"},";
            text.insert(text.find('[') + 1, bad);
            { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << text; }
            sosip::ContactStore store(path);
            check(store.load(err) && store.contacts.size() == 4 && store.warnings.size() == 2 &&
                      store.preserved.size() == 2,
                  "contacts: invalid entry and duplicate id skipped, unknown keys ignored, the rest loads");
            Contact n; n.name = "New";
            std::uint64_t k = 0;
            check(store.add(n, k, err), "contacts: add next to bad entries");
            const std::string after = read_all();
            check(after.find("\"1 2\"") != std::string::npos && after.find("\"Dup2\"") != std::string::npos,
                  "contacts: bad entries written back");
        }
        {
            { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "[1,2"; }
            sosip::ContactStore store(path);
            check(!store.load(err), "contacts: corrupt file is an error");
            Contact n; n.name = "N";
            std::uint64_t k = 0;
            check(!store.add(n, k, err) && read_all() == "[1,2", "contacts: corrupt file never overwritten");
        }
        std::filesystem::remove(path, ec);
    }

    // --- auto answer ---
    {
        sosip::AutoAnswer aa;
        check(!aa.fire(5000), "auto answer: not armed, never fires");
        aa.arm(1000);
        check(aa.armed() && !aa.fire(1999), "auto answer: waits a second");
        check(aa.fire(2000) && !aa.armed() && !aa.fire(3000), "auto answer: fires once");
        aa.arm(1000);
        aa.cancel();
        check(!aa.fire(5000), "auto answer: cancelled when the call ends first");
    }

    // --- hold music: resampled to the line, loudness ---
    {
        // How strong hz is in the sound, 1 = all of it.
        const auto part = [](const std::vector<std::int16_t> &s, double hz) {
            double c = 0, q = 0, all = 0;
            for (std::size_t i = 0; i < s.size(); ++i) {
                const double a = 2 * 3.14159265358979 * hz * static_cast<double>(i) / 8000;
                c += s[i] * std::cos(a);
                q += s[i] * std::sin(a);
                all += static_cast<double>(s[i]) * s[i];
            }
            return all > 0 ? 2 * (c * c + q * q) / (all * static_cast<double>(s.size())) : 0.0;
        };
        const auto tone = [](double hz, int rate, float level) {
            std::vector<float> s(static_cast<std::size_t>(rate));
            for (std::size_t i = 0; i < s.size(); ++i)
                s[i] = level * static_cast<float>(std::sin(2 * 3.14159265358979 * hz * static_cast<double>(i) / rate));
            return s;
        };
        const auto loud = sosip::make_hold_music(tone(1000, 44100, 1.0f), 44100);
        const auto quiet = sosip::make_hold_music(tone(1000, 48000, 0.01f), 48000);
        const auto line = sosip::make_hold_music(tone(1000, 8000, 0.5f), 8000);
        const auto peak = [](const std::vector<std::int16_t> &s) { return s.empty() ? 0 : *std::max_element(s.begin(), s.end()); };
        check(loud.size() == 8000 && quiet.size() == 8000 && line.size() == 8000 && part(loud, 1000) > 0.98 &&
                  part(quiet, 1000) > 0.98 && part(line, 1000) > 0.98,
              "hold music: 44.1, 48 and 8 kHz keep the pitch");
        check(std::abs(peak(loud) - peak(quiet)) < 200 && peak(loud) > 3000 && peak(loud) < 6000,
              "hold music: loud and quiet files sound alike");
        auto mixed = tone(1000, 44100, 0.5f);
        const auto high = tone(6000, 44100, 0.5f); // would fold back to 2000 Hz
        for (std::size_t i = 0; i < mixed.size(); ++i)
            mixed[i] += high[i];
        const auto clean = sosip::make_hold_music(mixed, 44100);
        check(part(clean, 1000) > 0.98 && part(clean, 2000) < 0.001, "hold music: what the line cannot carry is cut");
        check(sosip::make_hold_music({}, 8000).empty() && sosip::make_hold_music(std::vector<float>(100), 8000).empty() &&
                  sosip::make_hold_music(tone(1000, 8000, 1.0f), 0).empty(),
              "hold music: nothing to hear is nothing");
    }

    // --- recording: file name, WAV header, stereo mixer ---
    {
        const std::string name = sosip::recording_file_name(1797909749, "sip:bob@127.0.0.1:5061");
        check(name.size() > 24 && name.substr(name.size() - 4) == ".wav" &&
                  name.find("sip_bob@127.0.0.1_5061") != std::string::npos &&
                  name.find(':') == std::string::npos && name[4] == '-' && name[10] == '_',
              "recording name: date, then the number with ':' replaced: " + name);
        check(sosip::recording_file_name(0, "").find("_call.wav") != std::string::npos &&
                  sosip::recording_file_name(0, "a/b\\c*?\"<>|. ").find("_a_b_c______.wav") != std::string::npos,
              "recording name: empty and unsafe numbers");
        const std::string h = sosip::wav_header(8000, 2, 400);
        auto u32 = [&h](std::size_t at) {
            return static_cast<std::uint32_t>(static_cast<unsigned char>(h[at])) |
                   static_cast<std::uint32_t>(static_cast<unsigned char>(h[at + 1])) << 8 |
                   static_cast<std::uint32_t>(static_cast<unsigned char>(h[at + 2])) << 16 |
                   static_cast<std::uint32_t>(static_cast<unsigned char>(h[at + 3])) << 24;
        };
        check(h.size() == 44 && h.substr(0, 4) == "RIFF" && h.substr(8, 8) == "WAVEfmt " &&
                  h.substr(36, 4) == "data" && u32(4) == 436 && u32(24) == 8000 && u32(28) == 32000 &&
                  u32(40) == 400 && h[22] == 2 && h[32] == 4 && h[34] == 16,
              "WAV header: PCM 16-bit stereo, sizes");

        sosip::StereoMixer mix(4);
        const std::int16_t left[] = {1, 2, 3};
        const std::int16_t right[] = {-1, -2};
        mix.push_left(left, 3);
        check(mix.take().empty(), "mixer: waits for the other side");
        mix.push_right(right, 2);
        const auto pairs = mix.take();
        check(pairs == std::vector<std::int16_t>({1, -1, 2, -2}), "mixer: interleaves left/right");
        const std::int16_t burst[] = {9, 9, 9, 9, 9, 9, 9};
        mix.push_left(burst, 7); // left now 8 ahead, lag limit 4
        const auto padded = mix.take();
        check(padded.size() == 8 && padded[0] == 3 && padded[1] == 0 && padded[2] == 9 && padded[3] == 0,
              "mixer: a lagging side is filled with silence");
        const auto rest = mix.flush();
        check(rest.size() == 8 && rest[1] == 0 && rest[7] == 0, "mixer: flush pads the rest");
        check(mix.flush().empty(), "mixer: empty after flush");

        // The right side is silent for longer than the lag allows, then speaks:
        // its first sample stands beside the left one of the same moment.
        sosip::StereoMixer gap(10);
        for (std::int16_t i = 1; i <= 40; ++i)
            gap.push_left(&i, 1);
        auto all = gap.take();
        const std::int16_t now_left = 41, now_right = -41;
        gap.push_left(&now_left, 1);
        gap.push_right(&now_right, 1);
        const auto tail = gap.flush();
        all.insert(all.end(), tail.begin(), tail.end());
        bool silent = true;
        for (std::size_t i = 0; i < 40; ++i)
            silent = silent && all[i * 2] == static_cast<std::int16_t>(i + 1) && all[i * 2 + 1] == 0;
        check(all.size() == 82 && silent && all[80] == 41 && all[81] == -41,
              "mixer: a side that comes back is not moved into the past");
    }

    // --- settings store ---
    {
        const auto path = std::filesystem::temp_directory_path() / "sosip_unit_settings.json";
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::string err;
        sosip::SettingsStore store(path);
        check(store.load(err) && !store.settings.dnd && !store.settings.auto_answer &&
                  store.settings.active_account.empty(),
              "settings: missing file gives the defaults");
        check(!store.settings.mcp_enabled && !store.settings.mcp_require_token && store.settings.mcp_port == 8765 &&
                  store.settings.mcp_token.empty(),
              "settings: the MCP server and its token are off by default, port 8765");
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out << "{\"version\":1,\"dnd\":false,\"auto_answer\":false,\"active_account\":\"acc-1\"}";
        }
        sosip::SettingsStore older(path);
        check(older.load(err) && !older.settings.mcp_enabled && !older.settings.mcp_require_token &&
                  older.settings.mcp_port == 8765,
              "settings: a file without the MCP keys gives server off, token off, port 8765");
        std::filesystem::remove(path, ec);
        store.settings.dnd = true;
        store.settings.call_sounds = false;
        store.settings.sounds_device = "{0.0.0.00000000}.{headset}";
        store.settings.active_account = "acc-1";
        store.settings.auto_record = true;
        store.settings.hold_music = false;
        store.settings.hold_music_file = "music\\a.mp3";
        store.settings.recordings_dir = "\\\\server\\\xd0\x97\xd0\xb2\xd0\xbe\xd0\xbd\xd0\xba\xd0\xb8";
        check(store.save(err), "settings: save");
        sosip::SettingsStore loaded(path);
        check(loaded.load(err) && loaded.settings.dnd && !loaded.settings.auto_answer && !loaded.settings.call_sounds &&
                  loaded.settings.sounds_device == "{0.0.0.00000000}.{headset}" &&
                  loaded.settings.active_account == "acc-1" && loaded.settings.auto_record &&
                  loaded.settings.recordings_dir == store.settings.recordings_dir &&
                  !loaded.settings.hold_music && loaded.settings.hold_music_file == "music\\a.mp3",
              "settings: round-trip");
        { std::ofstream out(path, std::ios::binary | std::ios::trunc);
          out << "{\"version\":1,\"dnd\":\"yes\",\"auto_answer\":true,\"always_on_top\":true,\"future\":{\"x\":[1]}}"; }
        sosip::SettingsStore odd(path);
        check(odd.load(err) && !odd.settings.dnd && odd.settings.auto_answer &&
                  odd.settings.always_on_top && odd.settings.call_sounds && odd.warnings.size() == 1,
              "settings: a wrong type keeps its default, with a warning");
        check(odd.save(err), "settings: save next to an unknown key");
        std::ifstream in(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        check(text.find("\"future\":{\"x\":[1]}") != std::string::npos, "settings: unknown keys kept");
        check(text.find("\"always_on_top\":true") != std::string::npos &&
                  text.find("always_on_top") == text.rfind("always_on_top"),
              "settings: always_on_top written once");
        { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "{oops"; }
        sosip::SettingsStore bad(path);
        check(!bad.load(err) && !bad.save(err), "settings: a corrupt file is not overwritten");
        std::filesystem::remove(path, ec);
    }

    // --- account store update ---
    {
        const auto path = std::filesystem::temp_directory_path() / "sosip_unit_accounts3.json";
        std::error_code ec;
        std::filesystem::remove(path, ec);
        sosip::AccountStore store(path);
        std::string err;
        auto a = good_account(); a.id = "a";
        auto b = good_account(); b.id = "b";
        check(store.add(a, err) && store.add(b, err), "update: two accounts");
        auto edited = a;
        edited.display_name = "Changed";
        edited.port = 5080;
        check(store.update(edited, err) && store.accounts[0].display_name == "Changed" &&
                  store.accounts[0].port == 5080 && store.accounts[1].id == "b",
              "update replaces in place");
        sosip::AccountStore loaded(path);
        check(loaded.load(err) && loaded.accounts[0].port == 5080 &&
                  loaded.accounts[0].password == a.password,
              "update survives a reload, password kept");
        auto ghost = a; ghost.id = "nope";
        check(!store.update(ghost, err), "update of an unknown id fails");
        std::filesystem::remove(path, ec);
        check(ui::parse_account_row_id(ui::account_row_id(0)) == 0 &&
                  ui::parse_account_row_id(ui::account_row_id(41)) == 41 &&
                  ui::parse_account_row_id("arow_0") == -1 && ui::parse_account_row_id("crow_1") == -1,
              "account row ids");
    }

    // --- in-app MCP server: JSON-RPC over Streamable HTTP ---
    {
        namespace mcp = sosip::mcp;
        using sosip::json::Value;
        FakeWindow window;
        mcp::ServerConfig open;
        open.version = "sosip test";
        auto result_of = [](const Value &v) { return v.find("result"); };
        auto error_code = [](const Value &v) {
            const Value *e = v.find("error");
            return e && e->find("code") ? e->find("code")->int_value : 0LL;
        };

        auto init = mcp::handle(rpc(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"t","version":"1"}}})"), open, window);
        const Value iv = parsed(init);
        std::string pv, name;
        check(init.status == 200 && init.content_type == "application/json" && result_of(iv) &&
                  result_of(iv)->get_string("protocolVersion", pv) && pv == "2025-06-18" &&
                  result_of(iv)->find("serverInfo")->get_string("name", name) && name == "sosip" &&
                  result_of(iv)->find("capabilities")->find("tools"),
              "mcp: initialize echoes a supported version");
        auto init2 = mcp::handle(rpc(R"({"jsonrpc":"2.0","id":"a","method":"initialize","params":{"protocolVersion":"1999-01-01"}})"), open, window);
        check(result_of(parsed(init2)) && result_of(parsed(init2))->get_string("protocolVersion", pv) && pv == "2025-11-25",
              "mcp: initialize offers the newest supported version otherwise");
        auto note = mcp::handle(rpc(R"({"jsonrpc":"2.0","method":"notifications/initialized"})"), open, window);
        check(note.status == 202 && note.body.empty(), "mcp: notification -> 202, no body");
        check(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":2,"method":"ping"})"), open, window).status == 200, "mcp: ping");

        const Value list = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})"), open, window));
        const Value *tools = result_of(list) ? result_of(list)->find("tools") : nullptr;
        bool shape = tools && tools->type == Value::Type::Array && tools->array.size() == 16;
        bool has_status = false, has_headless = false;
        for (const Value &t : tools ? tools->array : std::vector<Value>{}) {
            std::string n, d, type;
            const Value *schema = t.find("inputSchema");
            shape = shape && t.get_string("name", n) && t.get_string("description", d) && !d.empty() &&
                    schema && schema->get_string("type", type) && type == "object";
            has_status = has_status || n == "app_status";
            has_headless = has_headless || n == "headless_call";
        }
        check(shape && has_status && !has_headless, "mcp: tools/list has the 16 window tools, each with a schema");

        auto unknown = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"explode","arguments":{}}})"), open, window));
        check(error_code(unknown) == -32602, "mcp: unknown tool -> -32602");
        check(error_code(parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":5,"method":"resources/list"})"), open, window))) == -32601,
              "mcp: unknown method -> -32601");

        window.replies["status"] = {200, R"({"ok":true,"tab":"phone","call_state":"Idle"})"};
        const Value st = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"app_status","arguments":{}}})"), open, window));
        std::string text;
        const Value *content = result_of(st) ? result_of(st)->find("content") : nullptr;
        const bool text_ok = content && content->array.size() == 1 && content->array[0].get_string("text", text);
        check(text_ok && text.find("\"call_state\":\"Idle\"") != std::string::npos &&
                  text.find("\"next\":") != std::string::npos && text.find("\"ok\"") == std::string::npos &&
                  !result_of(st)->find("isError")->boolean,
              "mcp: app_status returns the window's status plus next");

        window.replies["press"] = {400, R"({"ok":false,"error":"call is not available: type a number first","fix":"set_number"})"};
        const Value refused = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"app_control","arguments":{"action":"press","changes":{"press":"call"}}}})"), open, window));
        const Value *rc = result_of(refused);
        std::string rtext;
        check(rc && rc->find("isError")->boolean && rc->find("content")->array[0].get_string("text", rtext) &&
                  rtext.find("the window refused press: call is not available") == 0 &&
                  rtext.find("\nFix: set_number") != std::string::npos &&
                  window.calls.back().second == R"({"action":"call"})",
              "mcp: a refusal is a tool error with the fix; press maps to {action}");
        window.replies.erase("press");

        mcp::handle(rpc(R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"app_control","arguments":{"action":"account_card","changes":{"login":"t","password":"pw-secret"}}}})"), open, window);
        check(window.calls.back().first == "account_card" &&
                  window.calls.back().second.find("pw-secret") != std::string::npos,
              "mcp: account_card passes the password to the window");
        const Value masked = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":"app_control","arguments":{"action":"account_card","changes":{"password":"pw-secret"}}}})"), open, window));
        std::string mtext;
        result_of(masked)->find("content")->array[0].get_string("text", mtext);
        check(mtext.find("pw-secret") == std::string::npos && mtext.find("***") != std::string::npos,
              "mcp: the answer never repeats a password");

        const Value shot = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"app_screenshot","arguments":{}}})"), open, window));
        const Value *sc = result_of(shot) ? result_of(shot)->find("content") : nullptr;
        std::string type, mime, data;
        check(sc && sc->array.size() == 2 && sc->array[1].get_string("type", type) && type == "image" &&
                  sc->array[1].get_string("mimeType", mime) && mime == "image/png" &&
                  sc->array[1].get_string("data", data) && data.rfind("iVBORw0KGg", 0) == 0,
              "mcp: app_screenshot returns the PNG as base64 image content");

        auto bad = mcp::handle(rpc("{nope"), open, window);
        check(bad.status == 400 && error_code(parsed(bad)) == -32700, "mcp: bad JSON -> 400, -32700");
        auto batch = mcp::handle(rpc("[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}]"), open, window);
        check(batch.status == 400 && error_code(parsed(batch)) == -32600, "mcp: batches refused");

        auto get = rpc("");
        get.method = "GET";
        auto got = mcp::handle(get, open, window);
        check(got.status == 405 && !got.headers.empty() && got.headers[0].second == "POST", "mcp: GET -> 405, Allow: POST");
        auto other = rpc("{}");
        other.path = "/other";
        check(mcp::handle(other, open, window).status == 404, "mcp: other paths -> 404");

        const std::string ping = R"({"jsonrpc":"2.0","id":11,"method":"ping"})";
        check(mcp::handle(rpc(ping, {{"Origin", "http://evil.example"}}), open, window).status == 403 &&
                  mcp::handle(rpc(ping, {{"Origin", "null"}}), open, window).status == 403 &&
                  mcp::handle(rpc(ping, {{"Origin", "http://127.0.0.1.evil.example"}}), open, window).status == 403 &&
                  mcp::handle(rpc(ping, {{"Origin", "http://localhost.evil.example:80"}}), open, window).status == 403,
              "mcp: foreign origins -> 403");
        check(mcp::handle(rpc(ping, {{"Origin", "http://localhost:3000"}}), open, window).status == 200 &&
                  mcp::handle(rpc(ping, {{"Origin", "http://127.0.0.1"}}), open, window).status == 200 &&
                  mcp::handle(rpc(ping, {{"Origin", "https://[::1]:8765"}}), open, window).status == 200 &&
                  mcp::handle(rpc(ping), open, window).status == 200,
              "mcp: loopback origins and no origin are allowed");

        mcp::ServerConfig locked = open;
        locked.require_token = true;
        locked.token = "t0ken-for-tests";
        check(mcp::handle(rpc(ping), locked, window).status == 401 &&
                  mcp::handle(rpc(ping, {{"Authorization", "Bearer wrong"}}), locked, window).status == 401 &&
                  mcp::handle(rpc(ping, {{"Authorization", "t0ken-for-tests"}}), locked, window).status == 401,
              "mcp: token required -> 401 without it or with a wrong one");
        check(mcp::handle(rpc(ping, {{"Authorization", "Bearer t0ken-for-tests"}}), locked, window).status == 200,
              "mcp: token required -> 200 with it");
        check(mcp::handle(rpc(ping), open, window).status == 200, "mcp: token not required -> no header needed");

        auto newer = mcp::handle(rpc(ping, {{"MCP-Protocol-Version", "2099-01-01"}}), open, window);
        check(newer.status == 400 && error_code(parsed(newer)) == -32022, "mcp: unsupported version header -> 400, -32022");
        auto meta = mcp::handle(rpc(R"({"jsonrpc":"2.0","id":12,"method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28"}}})"), open, window);
        const Value mv = parsed(meta);
        check(meta.status == 400 && error_code(mv) == -32022 &&
                  mv.find("error")->find("data")->find("supported")->array.size() == 3,
              "mcp: a 2026-07-28 request is told the supported versions");
        const Value disc = parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":13,"method":"server/discover","params":{}})"), open, window));
        check(result_of(disc) && result_of(disc)->find("supportedVersions")->array.size() == 3,
              "mcp: server/discover lists the supported versions");

        check(mcp::client_config_line(8765, false, "x") ==
                  "claude mcp add --transport http sosip-app http://127.0.0.1:8765/mcp" &&
                  mcp::client_config_line(9000, true, "abc") ==
                      "claude mcp add --transport http sosip-app http://127.0.0.1:9000/mcp --header \"Authorization: Bearer abc\"",
              "mcp: client config line with and without the token");
    }

    // --- MCP: what a local web page or a broken client can send ---
    {
        namespace mcp = sosip::mcp;
        FakeWindow window;
        const mcp::ServerConfig open;
        const std::string ping = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";
        auto typed = [&](const char *type) {
            auto r = rpc(ping);
            r.headers = {{"Origin", "http://localhost:3000"}};
            if (*type)
                r.headers.emplace_back("content-type", type);
            return mcp::handle(r, open, window).status;
        };
        check(typed("text/plain") == 415 && typed("application/x-www-form-urlencoded") == 415 && typed("") == 415 &&
                  typed("text/plain; application/json") == 415,
              "mcp: only application/json is accepted (no request without a CORS preflight)");
        check(typed("application/json") == 200 && typed("Application/JSON; charset=utf-8") == 200,
              "mcp: application/json with parameters is accepted");
        check(mcp::handle(rpc(ping, {{"Host", "evil.example:8765"}}), open, window).status == 403 &&
                  mcp::handle(rpc(ping, {{"Host", "127.0.0.1.evil.example"}}), open, window).status == 403 &&
                  mcp::handle(rpc(ping, {{"Host", "127.0.0.1:8765"}}), open, window).status == 200 &&
                  mcp::handle(rpc(ping, {{"Host", "localhost:8765"}}), open, window).status == 200,
              "mcp: the Host must be loopback");

        auto shoot = [&](const std::string &path) {
            return parsed(mcp::handle(rpc(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"app_screenshot","arguments":{"path":")" +
                                          path + R"("}}})"), open, window));
        };
        const std::string folder = sosip::path_to_utf8(std::filesystem::temp_directory_path().root_path().generic_string());
        const auto thrown = shoot(folder + "throw.png");
        std::string text;
        check(thrown.find("result") && thrown.find("result")->find("isError")->boolean &&
                  thrown.find("result")->find("content")->array[0].get_string("text", text) &&
                  text.find("disk on fire") != std::string::npos,
              "mcp: an exception in a tool is an error answer, not the end of the program");
        shoot(folder + "\xff.png");
        check(window.shot_path == folder + "\xef\xbf\xbd.png", "mcp: malformed UTF-8 never reaches a path");
    }

    // --- text from outside ---
    {
        using sosip::clean_line;
        using sosip::valid_utf8;
        const std::string bad = "\xef\xbf\xbd";
        check(valid_utf8("plain \xd0\xb8 \xe2\x82\xac \xf0\x9f\x93\x9e") == "plain \xd0\xb8 \xe2\x82\xac \xf0\x9f\x93\x9e",
              "utf-8: valid text is unchanged");
        check(valid_utf8("a\xff" "b") == "a" + bad + "b" && valid_utf8("\xd0") == bad &&
                  valid_utf8("\xc0\xaf") == bad + bad && valid_utf8("\xed\xa0\x80") == bad + bad + bad &&
                  valid_utf8("\xf4\x90\x80\x80") == bad + bad + bad + bad,
              "utf-8: stray, truncated, overlong, surrogate and too large are replaced");
        check(clean_line("Bob\r\n 2026-01-01 forged\x1b[2J\x7f\xc2\x9b!", 100) == "Bob   2026-01-01 forged [2J  !",
              "clean line: no control characters, so no forged log lines");
        check(clean_line("abcdef", 3) == "abc" && clean_line("a\xd1\x8f\xd1\x8f", 4) == "a\xd1\x8f" &&
                  clean_line("\xff", 2).empty(),
              "clean line: cut to the limit, never inside a character");
        check(sosip::path_to_utf8(sosip::path_from_utf8("dir/\xd0\xb8.png")) == "dir/\xd0\xb8.png" &&
                  sosip::path_to_utf8(sosip::path_from_utf8("\xff")) == bad,
              "paths: UTF-8 round-trip, malformed bytes do not throw");

        sosip::json::Value v;
        std::string error;
        check(sosip::json::parse("\"\xff\"", v, error) && v.str == bad && sosip::json::quote("\xff") == "\"" + bad + "\"",
              "json: malformed UTF-8 is replaced on the way in and out");
    }
    {
        const auto dir = std::filesystem::temp_directory_path() / "sosip_text_tests";
        std::filesystem::create_directories(dir);
        const auto file = dir / "history.json";
        std::filesystem::remove(file);
        std::string error;
        sosip::HistoryStore store(file);
        store.load(error);
        sosip::HistoryEntry e;
        e.number = "1002";
        e.uri = "sip:1002@example.com";
        e.name = "B\xff" "b";
        const bool added = store.add(e, error);
        sosip::HistoryStore again(file);
        check(added && again.load(error) && again.entries.size() == 1 && again.entries[0].name == "B\xef\xbf\xbd" "b",
              "history: a name with malformed UTF-8 is stored and read back");
        std::filesystem::remove(file);

        const auto log = dir / "t.log";
        const auto old = dir / "t.log.1";
        std::filesystem::remove(log);
        std::filesystem::remove(old);
        {
            sosip::RotatingLog rotating;
            check(rotating.open(log, 1000), "log: opens");
            for (int i = 0; i < 500; ++i)
                rotating.write("0123456789012345678901234567890123456789");
        }
        check(std::filesystem::file_size(log) <= 1100 && std::filesystem::file_size(old) <= 1100,
              "log: stays bounded while the program runs");
        std::filesystem::remove(log);
        std::filesystem::remove(old);

        const auto wav = dir / "call.wav";
        for (const char *n : {"call.wav", "call_2.wav", "call_3.wav"})
            std::filesystem::remove(dir / n);
        std::filesystem::path first = wav, second = wav, third = wav;
        std::FILE *a = sosip::create_new_file(first);
        if (a) {
            std::fputs("first", a);
            std::fclose(a);
        }
        std::FILE *b = sosip::create_new_file(second);
        if (b)
            std::fclose(b);
        std::FILE *c = sosip::create_new_file(third);
        if (c)
            std::fclose(c);
        check(a && b && c && first == wav && second == dir / "call_2.wav" && third == dir / "call_3.wav" &&
                  std::filesystem::file_size(wav) == 5,
              "recording: a second file of the same second does not overwrite the first");
        std::filesystem::path nowhere = dir / "missing" / "x.wav";
        check(!sosip::create_new_file(nowhere) && nowhere == dir / "missing" / "x.wav",
              "recording: no file in a missing folder");
        for (const auto &p : {first, second, third})
            std::filesystem::remove(p);
        std::filesystem::remove(dir);

        std::string name = sosip::recording_file_name(1797909749, "sip:\xd1\x8f\xff" "bob@h");
        check(name.ends_with("_sip____bob@h.wav") &&
                  std::all_of(name.begin(), name.end(), [](char ch) { return ch > 0x1f && ch < 0x7f; }),
              "recording: the file name is plain ASCII whatever the peer sent");
    }

    // --- who gets the account's password ---
    {
        using sosip::may_use_credentials;
        using sosip::password_needed_again;
        const sosip::Account stored = good_account();
        auto edited = stored;
        edited.display_name = "New name";
        edited.login = "bob";
        edited.transport = "tcp";
        check(!password_needed_again(stored, edited), "account edit: name, login, transport keep the password");
        edited = stored;
        edited.server = "attacker.example";
        auto port = stored;
        port.port = 5099;
        check(password_needed_again(stored, edited) && password_needed_again(stored, port),
              "account edit: another server or port needs the password again");
        auto account = stored;
        account.server = "sip.example.com";
        auto upper = account;
        upper.server = "SIP.Example.com";
        check(!password_needed_again(account, upper), "account edit: the case of the server does not matter");
        check(may_use_credentials("sip.example.com", "", account) &&
                  may_use_credentials("SIP.EXAMPLE.COM", ";transport=tcp", account),
              "credentials: the account's own server");
        check(!may_use_credentials("evil.example", "", account) &&
                  !may_use_credentials("sip.example.com.evil.example", "", account) &&
                  !may_use_credentials("", "", account) &&
                  !may_use_credentials("sip.example.com", ";MAddr=evil.example", account),
              "credentials: never for another host");
    }

    // --- control requests between threads ---
    {
        using namespace std::chrono_literals;
        using Outcome = CommandQueue::Outcome;
        auto request = [](const char *command) {
            auto r = std::make_shared<ControlRequest>();
            r->command = command;
            return r;
        };
        CommandQueue queue;
        auto late = request("press"), live = request("status");
        queue.push(late);
        const auto timed = queue.wait(late, 10ms);
        queue.push(live);
        check(timed == Outcome::TimedOut && queue.take() == live && !queue.take(),
              "control queue: a request reported as timed out is never carried out");

        queue.push(live);
        std::thread ui([&] {
            while (auto r = queue.take())
                queue.reply(r, 200, "ok");
        });
        const auto done = queue.wait(live, 5s);
        ui.join();
        check(done == Outcome::Done && live->body == "ok", "control queue: a reply reaches the waiting thread");

        std::atomic<bool> cancel{false};
        auto waiting = request("log");
        queue.push(waiting);
        const auto begin = std::chrono::steady_clock::now();
        std::thread canceller([&] { cancel = true; });
        const auto cancelled = queue.wait(waiting, 30s, &cancel);
        canceller.join();
        check(cancelled == Outcome::Stopped && std::chrono::steady_clock::now() - begin < 5s && !queue.take(),
              "control queue: stopping a server frees its waiting request at once");
        auto closing = request("log");
        queue.stop();
        queue.push(closing);
        check(queue.wait(closing, 30s) == Outcome::Stopped, "control queue: nothing waits once it is stopped");
    }

    // --- history row ids ---
    {
        check(ui::parse_history_row_id(ui::history_row_id(42)) == 42 &&
                  ui::parse_history_row_id(ui::history_row_id(18446744073709551615ULL)) ==
                      18446744073709551615ULL,
              "history row id round-trip");
        check(ui::parse_history_row_id("hrow_") == 0 && ui::parse_history_row_id("hrow_x") == 0 &&
                  ui::parse_history_row_id("hrow_1a") == 0 && ui::parse_history_row_id("history_menu") == 0 &&
                  ui::parse_history_row_id("hrow_18446744073709551616") == 0,
              "bad history row ids rejected");
    }

    if (failures) {
        std::cerr << failures << " of " << checks << " checks FAILED\n";
        return 1;
    }
    std::cout << "all " << checks << " checks passed\n";
    return 0;
}

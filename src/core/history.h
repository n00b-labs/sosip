#pragma once

// Call history: one entry per finished call, and the pure logic that
// turns the engine's call events into entries. No SIP, no files, no
// clock: the caller passes the time (Unix seconds) to every step.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sosip {

enum class CallKind { Incoming, Outgoing, Missed };

// How the call ended. Stored as the lower-case name (history.json).
enum class CallResult {
    Answered,  // connected, then ended by either side
    Missed,    // incoming, the caller gave up before it was answered
    Rejected,  // incoming, refused here
    Cancelled, // outgoing, hung up here before the peer answered
    Failed,    // outgoing, refused by the peer or the network
};

struct HistoryEntry {
    std::uint64_t key = 0;     // in memory only: stable row id for the UI
    CallKind kind = CallKind::Outgoing;
    std::string number;        // what the dialer needs to call back
    std::string name;          // peer display name; may be empty
    std::string uri;           // full peer URI, as the engine reported it
    long long time = 0;        // start, Unix seconds (UTC)
    int duration = 0;          // seconds connected; 0 when never connected
    CallResult result = CallResult::Answered;
    std::string error;         // "Busy: 486 Busy Here" for a failed call, else empty
    std::string recording;     // full path of the call's WAV file; empty = not recorded
};

const char *call_kind_name(CallKind kind);       // "in", "out", "missed"
bool parse_call_kind(std::string_view text, CallKind &kind);
const char *call_result_name(CallResult result); // "answered", "missed", ...
bool parse_call_result(std::string_view text, CallResult &result);
// "Answered", "Missed", ... for the UI.
const char *call_result_label(CallResult result);

// "0:07", "12:34", "1:02:03".
std::string format_duration(int seconds);

// The string to put in the dialer to call a peer URI back. When the URI's
// host is the account's server, the user part alone (the dialer adds the
// server); otherwise the URI without parameters ("sip:bob@10.0.0.1:5070"),
// so a call back reaches the same host. Empty URI -> empty.
std::string dial_string_for(std::string_view uri, std::string_view account_server);

// Case-insensitive (ASCII) substring match on name, number and URI;
// surrounding spaces in the query are ignored, an empty query matches all.
bool history_matches(const HistoryEntry &entry, std::string_view query);

// Follows the one visible call (see CallStateMachine) and produces its
// history entry when it ends. Events for no call, or a second begin while
// a call is tracked, are ignored.
class CallRecorder {
public:
    bool active() const { return active_; }

    // number: the dial string (see dial_string_for) for a call back.
    void begin(bool incoming, const std::string &number, const std::string &uri,
               const std::string &name, long long now);
    void connected(const std::string &uri, const std::string &name, long long now);
    // The call's recording is finished: it goes into the entry.
    void recorded(const std::string &file);
    // CallClosed. local: hung up or rejected here. error: the mapped
    // reason when the peer or network ended it, else empty.
    std::optional<HistoryEntry> closed(bool local, const std::string &error, long long now);
    // CallFailed, or the engine stopped during the call.
    std::optional<HistoryEntry> failed(const std::string &error, long long now);

private:
    std::optional<HistoryEntry> finish(CallResult result, const std::string &error, long long now);

    bool active_ = false;
    bool incoming_ = false;
    bool connected_ = false;
    long long connected_at_ = 0;
    HistoryEntry entry_;
};

} // namespace sosip

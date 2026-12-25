#include "core/history.h"

#include <cctype>

namespace sosip {

const char *call_kind_name(CallKind kind) {
    switch (kind) {
    case CallKind::Incoming: return "in";
    case CallKind::Outgoing: return "out";
    case CallKind::Missed: return "missed";
    }
    return "out";
}

bool parse_call_kind(std::string_view text, CallKind &kind) {
    for (CallKind k : {CallKind::Incoming, CallKind::Outgoing, CallKind::Missed}) {
        if (text == call_kind_name(k)) {
            kind = k;
            return true;
        }
    }
    return false;
}

const char *call_result_name(CallResult result) {
    switch (result) {
    case CallResult::Answered: return "answered";
    case CallResult::Missed: return "missed";
    case CallResult::Rejected: return "rejected";
    case CallResult::Cancelled: return "cancelled";
    case CallResult::Failed: return "failed";
    }
    return "failed";
}

bool parse_call_result(std::string_view text, CallResult &result) {
    for (CallResult r : {CallResult::Answered, CallResult::Missed, CallResult::Rejected,
                         CallResult::Cancelled, CallResult::Failed}) {
        if (text == call_result_name(r)) {
            result = r;
            return true;
        }
    }
    return false;
}

const char *call_result_label(CallResult result) {
    switch (result) {
    case CallResult::Answered: return "Answered";
    case CallResult::Missed: return "Missed";
    case CallResult::Rejected: return "Rejected";
    case CallResult::Cancelled: return "Cancelled";
    case CallResult::Failed: return "Failed";
    }
    return "Failed";
}

std::string format_duration(int seconds) {
    if (seconds < 0)
        seconds = 0;
    const int h = seconds / 3600;
    const int m = seconds / 60 % 60;
    const int s = seconds % 60;
    const auto two = [](int v) { return (v < 10 ? "0" : "") + std::to_string(v); };
    if (h > 0)
        return std::to_string(h) + ":" + two(m) + ":" + two(s);
    return std::to_string(m) + ":" + two(s);
}

namespace {

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

bool icontains(std::string_view haystack, std::string_view needle) {
    if (needle.empty())
        return true;
    if (needle.size() > haystack.size())
        return false;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i)
        if (iequals(haystack.substr(i, needle.size()), needle))
            return true;
    return false;
}

} // namespace

std::string dial_string_for(std::string_view uri, std::string_view account_server) {
    std::string_view rest = uri;
    // "Name" <sip:...>: keep what is inside the brackets.
    if (const auto lt = rest.find('<'); lt != std::string_view::npos) {
        const auto gt = rest.find('>', lt);
        rest = rest.substr(lt + 1, gt == std::string_view::npos ? std::string_view::npos : gt - lt - 1);
    }
    if (rest.empty())
        return {};
    std::string_view scheme = "sip:";
    if (rest.size() >= 5 && iequals(rest.substr(0, 5), "sips:"))
        scheme = "sips:";
    if (iequals(rest.substr(0, scheme.size()), scheme))
        rest.remove_prefix(scheme.size());
    if (const auto cut = rest.find_first_of(";?>"); cut != std::string_view::npos)
        rest = rest.substr(0, cut);
    const auto at = rest.rfind('@');
    if (at == std::string_view::npos)
        return std::string(scheme) + std::string(rest);
    const std::string_view user = rest.substr(0, at);
    std::string_view hostport = rest.substr(at + 1);
    std::string_view host = hostport;
    if (const auto colon = host.find(':'); colon != std::string_view::npos)
        host = host.substr(0, colon);
    if (!user.empty() && !account_server.empty() && iequals(host, account_server))
        return std::string(user);
    return std::string(scheme) + std::string(rest);
}

bool history_matches(const HistoryEntry &entry, std::string_view query) {
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.front())))
        query.remove_prefix(1);
    while (!query.empty() && std::isspace(static_cast<unsigned char>(query.back())))
        query.remove_suffix(1);
    return query.empty() || icontains(entry.name, query) || icontains(entry.number, query) ||
           icontains(entry.uri, query);
}

void CallRecorder::begin(bool incoming, const std::string &number, const std::string &uri,
                         const std::string &name, long long now) {
    if (active_)
        return;
    active_ = true;
    incoming_ = incoming;
    connected_ = false;
    connected_at_ = 0;
    entry_ = HistoryEntry{};
    entry_.kind = incoming ? CallKind::Incoming : CallKind::Outgoing;
    entry_.number = number;
    entry_.uri = uri;
    entry_.name = name;
    entry_.time = now;
}

void CallRecorder::connected(const std::string &uri, const std::string &name, long long now) {
    if (!active_ || connected_)
        return;
    connected_ = true;
    connected_at_ = now;
    if (entry_.uri.empty())
        entry_.uri = uri;
    if (entry_.name.empty())
        entry_.name = name;
}

void CallRecorder::recorded(const std::string &file) {
    if (active_)
        entry_.recording = file;
}

std::optional<HistoryEntry> CallRecorder::closed(bool local, const std::string &error, long long now) {
    if (!active_)
        return std::nullopt;
    if (connected_)
        return finish(CallResult::Answered, {}, now);
    if (incoming_)
        return finish(local ? CallResult::Rejected : CallResult::Missed, local ? std::string() : error,
                      now);
    if (local)
        return finish(CallResult::Cancelled, {}, now);
    return finish(CallResult::Failed, error, now);
}

std::optional<HistoryEntry> CallRecorder::failed(const std::string &error, long long now) {
    if (!active_)
        return std::nullopt;
    if (connected_)
        return finish(CallResult::Answered, error, now);
    return finish(incoming_ ? CallResult::Missed : CallResult::Failed, error, now);
}

std::optional<HistoryEntry> CallRecorder::finish(CallResult result, const std::string &error,
                                                 long long now) {
    HistoryEntry entry = std::move(entry_);
    entry.result = result;
    entry.error = error;
    if (result == CallResult::Missed)
        entry.kind = CallKind::Missed;
    entry.duration = connected_ && now > connected_at_ ? static_cast<int>(now - connected_at_) : 0;
    active_ = false;
    connected_ = false;
    entry_ = HistoryEntry{};
    return entry;
}

} // namespace sosip

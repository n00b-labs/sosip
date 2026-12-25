#include "mcp/protocol.h"

#include "config/base64.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>

namespace sosip::mcp {
namespace {

using json::Value;

// ---- JSON building ----------------------------------------------------------

Value object() {
    Value v;
    v.type = Value::Type::Object;
    return v;
}

Value array() {
    Value v;
    v.type = Value::Type::Array;
    return v;
}

Value string(std::string s) {
    Value v;
    v.type = Value::Type::String;
    v.str = std::move(s);
    return v;
}

Value integer(long long n) {
    Value v;
    v.type = Value::Type::Number;
    v.integer = true;
    v.int_value = n;
    v.number = static_cast<double>(n);
    return v;
}

Value boolean(bool b) {
    Value v;
    v.type = Value::Type::Bool;
    v.boolean = b;
    return v;
}

Value null_value() { return Value{}; }

// Set key on an object, replacing an existing value.
void put(Value &o, const std::string &key, Value v) {
    for (auto &[k, existing] : o.object) {
        if (k == key) {
            existing = std::move(v);
            return;
        }
    }
    o.object.emplace_back(key, std::move(v));
}

void erase(Value &o, const std::string &key) {
    o.object.erase(std::remove_if(o.object.begin(), o.object.end(),
                                  [&key](const auto &kv) { return kv.first == key; }),
                   o.object.end());
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// ---- Tool results ----------------------------------------------------------

struct ToolError {
    std::string text;
};

Value text_content(const std::string &text) {
    Value c = object();
    put(c, "type", string("text"));
    put(c, "text", string(text));
    return c;
}

Value tool_result(Value content, bool is_error) {
    Value r = object();
    put(r, "content", std::move(content));
    put(r, "isError", boolean(is_error));
    return r;
}

Value json_result(const Value &payload) {
    Value content = array();
    content.array.push_back(text_content(json::serialize(payload)));
    return tool_result(std::move(content), false);
}

// One window command; the window's reply without "ok", or a ToolError with
// its error and fix, worded as the Python server words it.
Value ask(Backend &backend, const std::string &command, const Value &args) {
    int status = 0;
    std::string body;
    backend.run(command, args, status, body);
    Value reply;
    std::string parse_error;
    if (!json::parse(body, reply, parse_error) || reply.type != Value::Type::Object)
        throw ToolError{"the window gave no readable answer to " + command + " (HTTP " +
                        std::to_string(status) + ")"};
    const Value *ok = reply.find("ok");
    if (status != 200 || !ok || ok->type != Value::Type::Bool || !ok->boolean) {
        std::string error, fix;
        reply.get_string("error", error);
        reply.get_string("fix", fix);
        if (error.empty())
            error = "HTTP " + std::to_string(status);
        throw ToolError{"the window refused " + command + ": " + error + "." +
                        (fix.empty() ? std::string() : "\nFix: " + fix)};
    }
    erase(reply, "ok");
    return reply;
}

Value ask(Backend &backend, const std::string &command) { return ask(backend, command, object()); }

Value with_next(Value v, const std::string &next) {
    put(v, "next", string(next));
    return v;
}

std::string get_string(const Value &args, const char *key, const std::string &fallback = {}) {
    std::string out;
    return args.get_string(key, out) ? out : fallback;
}

std::string call_state(Backend &backend) {
    std::string state;
    ask(backend, "status").get_string("call_state", state);
    return state;
}

Value done(Value detail, const std::string &next) {
    Value d = object();
    put(d, "detail", std::move(detail));
    put(d, "next", string(next));
    return d;
}

// ---- Tools -------------------------------------------------------------------

using Tool = std::function<Value(Backend &, const Value &, const ServerConfig &)>;

Value tool_get_status(Backend &backend, const Value &, const ServerConfig &config) {
    Value out = object();
    put(out, "version", string(config.version));
    Value problems = array();
    Value window = null_value();
    try {
        window = ask(backend, "status");
    } catch (const ToolError &e) {
        problems.array.push_back(string("window runs but status failed: " + e.text));
    }
    const bool running = window.type == Value::Type::Object;
    put(out, "window_running", boolean(running));
    put(out, "window", std::move(window));
    put(out, "problems", std::move(problems));
    put(out, "next", string(running ? "app_status, then app_control to switch tabs or press keys"
                                    : "app_status again in a moment; app_log says what the window is doing"));
    return json_result(out);
}

Value tool_app_status(Backend &backend, const Value &, const ServerConfig &) {
    Value s = ask(backend, "status");
    static const std::map<std::string, std::string> next = {
        {"Idle", "app_control set_tab to phone, then set_number and press call"},
        {"IncomingRinging", "press accept or reject"},
        {"Connecting", "wait; app_status again"},
        {"OutgoingRinging", "wait; app_status again"},
        {"Connected", "press mute, hold, rec or hangup; dial keys send DTMF"},
        {"Ending", "app_status again until Idle"},
        {"Failed", "read status_text and app_log"},
    };
    std::string state;
    s.get_string("call_state", state);
    const auto it = next.find(state);
    return json_result(with_next(std::move(s), it == next.end() ? "app_status again" : it->second));
}

// app_control: the window validates; this only names the command. press
// takes {"press": ...} here and {"action": ...} in the window.
Value tool_app_control(Backend &backend, const Value &args, const ServerConfig &) {
    const std::string action = get_string(args, "action");
    static const char *const kDirect[] = {
        "set_tab", "set_number", "dial", "select_account", "clear_logs", "history_search",
        "history_action", "contacts_search", "contacts_action", "contact_card", "level",
        "set_device", "recording_settings", "hold_music", "account_action", "account_card", "mcp_settings", "mcp_restart"};
    const Value *changes_in = args.find("changes");
    Value changes = changes_in && changes_in->type == Value::Type::Object ? *changes_in : object();
    if (changes_in && changes_in->type != Value::Type::Object && changes_in->type != Value::Type::Null)
        throw ToolError{"changes must be an object\nFix: pass changes={...} as the description shows"};
    Value reply;
    if (action == "press") {
        Value window_args = object();
        const Value *press = changes.find("press");
        if (!press || press->type != Value::Type::String)
            throw ToolError{"press needs changes={\"press\": \"call\"|\"hangup\"|...}\nFix: name the button"};
        put(window_args, "action", *press);
        reply = ask(backend, "press", window_args);
    } else if (std::any_of(std::begin(kDirect), std::end(kDirect),
                           [&action](const char *a) { return action == a; })) {
        reply = ask(backend, action, changes);
    } else {
        throw ToolError{"unknown action: " + action +
                        "\nFix: use set_tab, set_number, dial, press, select_account, clear_logs, "
                        "history_search, history_action, contacts_search, contacts_action, contact_card, "
                        "level, set_device, recording_settings, hold_music, account_action, account_card, mcp_settings or mcp_restart"};
    }
    // The detail echoes the change, never a password; mcp_settings shows the
    // window's answer (the new settings, without the token).
    Value detail = action == "mcp_settings" ? std::move(reply) : changes;
    for (auto &[key, value] : detail.object)
        if (key == "password")
            value = string("***");
    Value out = object();
    put(out, "action", string(action));
    put(out, "detail", std::move(detail));
    put(out, "next", string(action == "press" || action == "set_number" ? "app_status to see the call state"
                            : action == "mcp_restart" ? "the HTTP MCP server restarts after this answer"
                                                      : "app_status or app_screenshot to see the result"));
    return json_result(out);
}

Value simple(Backend &backend, const char *command, const std::string &next) {
    return json_result(with_next(ask(backend, command), next));
}

Value tool_app_log(Backend &backend, const Value &args, const ServerConfig &) {
    int lines = 50;
    if (args.find("lines") && !args.get_int("lines", lines, 1, 200))
        throw ToolError{"lines out of range\nFix: use 1-200"};
    Value a = object();
    put(a, "lines", integer(lines));
    return json_result(with_next(ask(backend, "log", a), "app_status for the state now"));
}

Value tool_make_call(Backend &backend, const Value &args, const ServerConfig &) {
    std::string number = get_string(args, "number");
    number.erase(0, number.find_first_not_of(" \t"));
    number.erase(number.find_last_not_of(" \t") + 1);
    if (number.empty())
        throw ToolError{"call needs a number\nFix: a phone number, a SIP user, or sip:user@host"};
    Value tab = object();
    put(tab, "tab", string("phone"));
    ask(backend, "set_tab", tab);
    Value n = object();
    put(n, "number", string(number));
    ask(backend, "set_number", n);
    Value press = object();
    put(press, "action", string("call"));
    ask(backend, "press", press);
    Value detail = object();
    put(detail, "number", string(number));
    put(detail, "call_state", string(call_state(backend)));
    return json_result(done(std::move(detail), "app_status until Connected (or Failed, a few seconds later Idle: status_text and app_log "
                                               "say why); hangup ends it"));
}

Value press_and_state(Backend &backend, const char *what) {
    Value press = object();
    put(press, "action", string(what));
    ask(backend, "press", press);
    Value detail = object();
    put(detail, "call_state", string(call_state(backend)));
    return json_result(done(std::move(detail), "app_status for the call state"));
}

Value tool_add_account(Backend &backend, const Value &args, const ServerConfig &) {
    const std::string login = get_string(args, "login");
    const std::string server = get_string(args, "server");
    if (login.empty() || server.empty() || !args.find("password"))
        throw ToolError{"add_account needs login, server and password\nFix: pass them"};
    bool make_active = true;
    if (const Value *m = args.find("make_active"); m && m->type == Value::Type::Bool)
        make_active = m->boolean;
    const Value before = ask(backend, "accounts");
    long long previous_active = -1;
    if (const Value *a = before.find("active_index"); a && a->integer)
        previous_active = a->int_value;
    Value action = object();
    put(action, "action", string("new"));
    ask(backend, "account_action", action);
    Value fields = object();
    put(fields, "login", string(login));
    put(fields, "server", string(server));
    put(fields, "password", string(get_string(args, "password")));
    put(fields, "transport", string(get_string(args, "transport", "udp")));
    put(fields, "display_name", string(get_string(args, "display_name")));
    put(fields, "auth_user", string(get_string(args, "auth_user")));
    for (const char *key : {"port", "regint"}) {
        const Value *v = args.find(key);
        if (v && v->type == Value::Type::Number && v->integer)
            put(fields, key, integer(v->int_value));
        else if (!v)
            put(fields, key, integer(std::string(key) == "port" ? 5060 : 3600));
        else
            throw ToolError{std::string(key) + " must be a whole number\nFix: pass an integer"};
    }
    put(fields, "submit", boolean(true));
    ask(backend, "account_card", fields);
    Value after = ask(backend, "accounts");
    if (const Value *open = after.find("card_open"); open && open->boolean) {
        std::string error;
        after.get_string("card_error", error);
        Value cancel = object();
        put(cancel, "cancel", boolean(true));
        ask(backend, "account_card", cancel);
        throw ToolError{"account not added: " + (error.empty() ? "the card did not accept the fields" : error) +
                        "\nFix: fix that field and call add_account again"};
    }
    long long index = -1;
    std::string label;
    if (const Value *entries = after.find("entries"); entries && entries->type == Value::Type::Array) {
        for (auto it = entries->array.rbegin(); it != entries->array.rend(); ++it) {
            if (get_string(*it, "login") == login && get_string(*it, "server") == server) {
                if (const Value *i = it->find("index"))
                    index = i->int_value;
                it->get_string("label", label);
                break;
            }
        }
    }
    if (!make_active && previous_active >= 0) {
        Value use = object();
        put(use, "action", string("use"));
        put(use, "index", integer(previous_active));
        if (const Value *a = after.find("active_index"); a && a->int_value != previous_active)
            ask(backend, "account_action", use);
    }
    long long active = -1;
    if (const Value *a = ask(backend, "accounts").find("active_index"))
        active = a->int_value;
    Value detail = object();
    put(detail, "index", integer(index));
    put(detail, "label", string(label));
    put(detail, "active", boolean(active == index));
    return json_result(done(std::move(detail), "app_accounts for its registration status"));
}

Value tool_add_contact(Backend &backend, const Value &args, const ServerConfig &) {
    const std::string name = get_string(args, "name");
    const std::string number = get_string(args, "number");
    bool starred = false;
    if (const Value *s = args.find("starred"); s && s->type == Value::Type::Bool)
        starred = s->boolean;
    Value action = object();
    put(action, "action", string("new"));
    ask(backend, "contacts_action", action);
    Value fields = object();
    put(fields, "name", string(name));
    put(fields, "number", string(number));
    put(fields, "starred", boolean(starred));
    put(fields, "submit", boolean(true));
    ask(backend, "contact_card", fields);
    Value after = ask(backend, "contacts");
    if (const Value *open = after.find("card_open"); open && open->boolean) {
        std::string error;
        after.get_string("card_error", error);
        Value cancel = object();
        put(cancel, "cancel", boolean(true));
        ask(backend, "contact_card", cancel);
        throw ToolError{"contact not added: " + (error.empty() ? "the card did not accept the fields" : error) +
                        "\nFix: fix that field and call add_contact again"};
    }
    long long index = -1;
    if (const Value *entries = after.find("entries"); entries && entries->type == Value::Type::Array)
        for (const Value &e : entries->array)
            if (get_string(e, "name") == name && get_string(e, "number") == number) {
                if (const Value *i = e.find("index"))
                    index = i->int_value;
                break;
            }
    Value detail = object();
    put(detail, "index", integer(index));
    put(detail, "name", string(name));
    put(detail, "number", string(number));
    return json_result(done(std::move(detail),
                            "app_contacts for the list; app_control contacts_action to call or edit it"));
}

Value tool_app_screenshot(Backend &backend, const Value &args, const ServerConfig &) {
    const std::string path = get_string(args, "path");
    if (!path.empty()) {
        const bool absolute = path.size() > 2 && path[1] == ':';
        if (!absolute || lower(path.substr(path.size() >= 4 ? path.size() - 4 : 0)) != ".png")
            throw ToolError{"path '" + path + "' is not the full path of a .png file.\nFix: give one, or leave it empty."};
    }
    std::string png, error;
    if (!backend.screenshot(path, png, error))
        throw ToolError{"the window refused screenshot: " + error};
    Value info = object();
    if (!path.empty())
        put(info, "path", string(path));
    put(info, "next", string("look at the picture; app_status has the numbers"));
    Value content = array();
    content.array.push_back(text_content(json::serialize(info)));
    Value image = object();
    put(image, "type", string("image"));
    put(image, "data", string(base64_encode(reinterpret_cast<const uint8_t *>(png.data()), png.size())));
    put(image, "mimeType", string("image/png"));
    content.array.push_back(std::move(image));
    return tool_result(std::move(content), false);
}

Value tool_list_devices(Backend &backend, const Value &, const ServerConfig &) {
    const Value d = ask(backend, "devices");
    std::string text;
    for (const char *kind : {"mic", "speaker", "sounds"}) {
        const Value *k = d.find(kind);
        if (!k)
            continue;
        text += std::string(kind == std::string("mic")       ? "Microphones"
                            : kind == std::string("speaker") ? "Speakers"
                                                             : "Call sounds") + ":\n";
        long long selected = -1;
        if (const Value *s = k->find("selected"))
            selected = s->int_value;
        if (const Value *list = k->find("devices"); list && list->type == Value::Type::Array)
            for (const Value &dev : list->array) {
                const long long i = dev.find("index") ? dev.find("index")->int_value : -1;
                text += "  " + std::to_string(i) + (i == selected ? " * " : "   ") + get_string(dev, "name") +
                        (get_string(dev, "id").empty() ? "" : "  [" + get_string(dev, "id") + "]") + "\n";
            }
    }
    Value out = object();
    put(out, "text", string(text));
    put(out, "next", string("app_control set_device with an index (* = the current choice)"));
    return json_result(out);
}

Value tool_list_accounts(Backend &backend, const Value &, const ServerConfig &) {
    const Value a = ask(backend, "accounts");
    std::string text;
    if (const Value *entries = a.find("entries"); entries && entries->type == Value::Type::Array)
        for (const Value &e : entries->array) {
            const bool active = e.find("active") && e.find("active")->boolean;
            text += std::to_string(e.find("index") ? e.find("index")->int_value : -1) + (active ? " * " : "   ") +
                    get_string(e, "id") + "  " + get_string(e, "login") + "@" + get_string(e, "server") + " (" +
                    get_string(e, "transport") + ")\n";
        }
    if (text.empty())
        text = "no accounts\n";
    Value out = object();
    put(out, "text", string(text));
    put(out, "next", string("app_control select_account or account_action use (* = active)"));
    return json_result(out);
}

const std::map<std::string, Tool> &tools() {
    static const std::map<std::string, Tool> table = {
        {"get_status", tool_get_status},
        {"app_status", tool_app_status},
        {"app_control", tool_app_control},
        {"app_log", tool_app_log},
        {"app_history", [](Backend &b, const Value &, const ServerConfig &) {
             return simple(b, "history", "app_control history_action with a row index; history_search to filter");
         }},
        {"app_contacts", [](Backend &b, const Value &, const ServerConfig &) {
             return simple(b, "contacts", "app_control contacts_action with a row index, or contact_card while a card is open");
         }},
        {"app_accounts", [](Backend &b, const Value &, const ServerConfig &) {
             return simple(b, "accounts", "app_control account_action / account_card");
         }},
        {"app_devices", [](Backend &b, const Value &, const ServerConfig &) {
             return simple(b, "devices", "app_control set_device with an index to choose one");
         }},
        {"make_call", tool_make_call},
        {"hangup", [](Backend &b, const Value &, const ServerConfig &) { return press_and_state(b, "hangup"); }},
        {"answer", [](Backend &b, const Value &, const ServerConfig &) { return press_and_state(b, "accept"); }},
        {"add_account", tool_add_account},
        {"add_contact", tool_add_contact},
        {"app_screenshot", tool_app_screenshot},
        {"list_devices", tool_list_devices},
        {"list_accounts", tool_list_accounts},
    };
    return table;
}

// ---- JSON-RPC ------------------------------------------------------------------

constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;
constexpr int kUnsupportedVersion = -32022;

constexpr const char *kInstructions =
    "sosip: a small Windows SIP softphone; this server runs inside its window. Tabs: phone (number, "
    "dialpad, call controls, levels, DND/AA/HOLD/REC), history, contacts, settings (accounts, audio devices, "
    "this server) and logs.\n"
    "Work method: get_status first, and again whenever something fails. app_status for the window; "
    "app_control switches tabs, types numbers, presses keys and call buttons, as if by hand. "
    "A call (make_call, press call, double_click) is a real call to a real peer: only when the user asked "
    "for it. app_screenshot to see a tab. Passwords are never returned by any tool.";

Value rpc_error(const Value &id, int code, const std::string &message, Value data = Value{}) {
    Value r = object();
    put(r, "jsonrpc", string("2.0"));
    put(r, "id", id);
    Value e = object();
    put(e, "code", integer(code));
    put(e, "message", string(message));
    if (data.type != Value::Type::Null)
        put(e, "data", std::move(data));
    put(r, "error", std::move(e));
    return r;
}

Value rpc_result(const Value &id, Value result) {
    Value r = object();
    put(r, "jsonrpc", string("2.0"));
    put(r, "id", id);
    put(r, "result", std::move(result));
    return r;
}

HttpReply json_reply(int status, const Value &body) {
    HttpReply r;
    r.status = status;
    r.content_type = "application/json";
    r.body = json::serialize(body);
    return r;
}

bool version_supported(const std::string &v) {
    const auto &all = supported_versions();
    return std::find(all.begin(), all.end(), v) != all.end();
}

Value supported_array() {
    Value a = array();
    for (const std::string &v : supported_versions())
        a.array.push_back(string(v));
    return a;
}

Value server_info(const ServerConfig &config) {
    Value info = object();
    put(info, "name", string("sosip"));
    put(info, "title", string("sosip softphone (in-app)"));
    put(info, "version", string(config.version));
    return info;
}

Value capabilities() {
    Value tools_cap = object();
    put(tools_cap, "listChanged", boolean(false));
    Value caps = object();
    put(caps, "tools", std::move(tools_cap));
    return caps;
}

bool tokens_equal(const std::string &a, const std::string &b) {
    // Length leaks, the content does not: compare every byte.
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

Value call_tool(const Value &params, const ServerConfig &config, Backend &backend, const Value &id,
                bool &unknown) {
    unknown = false;
    std::string name;
    params.get_string("name", name);
    const auto &table = tools();
    const auto it = table.find(name);
    if (it == table.end()) {
        unknown = true;
        return rpc_error(id, kInvalidParams, "Unknown tool: " + name);
    }
    const Value *arguments = params.find("arguments");
    const Value args = arguments && arguments->type == Value::Type::Object ? *arguments : object();
    try {
        return rpc_result(id, it->second(backend, args, config));
    } catch (const ToolError &e) {
        Value content = array();
        content.array.push_back(text_content(e.text));
        return rpc_result(id, tool_result(std::move(content), true));
    } catch (const std::exception &e) {
        // An exception must not leave the server thread: it would end the
        // program, and the call with it.
        Value content = array();
        content.array.push_back(text_content(std::string("internal error: ") + e.what()));
        return rpc_result(id, tool_result(std::move(content), true));
    }
}

// "application/json", with or without parameters.
bool is_json_type(std::string_view content_type) {
    std::string type = lower(content_type.substr(0, content_type.find(';')));
    while (!type.empty() && (type.back() == ' ' || type.back() == '\t'))
        type.pop_back();
    return type == "application/json";
}

} // namespace

std::string HttpRequest::header(std::string_view name) const {
    const std::string want = lower(name);
    for (const auto &[k, v] : headers)
        if (lower(k) == want)
            return v;
    return {};
}

const std::vector<std::string> &supported_versions() {
    static const std::vector<std::string> versions = {"2025-11-25", "2025-06-18", "2025-03-26"};
    return versions;
}

bool origin_allowed(std::string_view origin) {
    if (origin.empty())
        return true; // not a browser: command-line clients send none
    const std::string o = lower(origin);
    std::string_view rest = o;
    if (rest.starts_with("http://"))
        rest.remove_prefix(7);
    else if (rest.starts_with("https://"))
        rest.remove_prefix(8);
    else
        return false; // "null", file://, other schemes
    return loopback_host(rest);
}

bool loopback_host(std::string_view text) {
    const std::string h = lower(text);
    std::string_view host = h;
    if (host.starts_with("[::1]")) {
        host.remove_prefix(5);
    } else {
        const auto colon = host.find(':');
        const std::string_view name = host.substr(0, colon);
        if (name != "127.0.0.1" && name != "localhost")
            return false;
        host.remove_prefix(name.size());
    }
    // Nothing but an optional :port may follow.
    if (host.empty())
        return true;
    if (host.front() != ':' || host.size() == 1 || host.size() > 6)
        return false;
    return std::all_of(host.begin() + 1, host.end(), [](char c) { return c >= '0' && c <= '9'; });
}

const Value &tool_definitions() {
    static const Value defs = [] {
        static const char kJson[] =
#include "mcp/tool_defs.inc"
            ;
        Value v;
        std::string error;
        if (!json::parse(kJson, v, error))
            v = array();
        return v;
    }();
    return defs;
}

HttpReply handle(const HttpRequest &request, const ServerConfig &config, Backend &backend) {
    const std::string path = request.path.substr(0, request.path.find('?'));
    if (path != "/mcp") {
        HttpReply r;
        r.status = 404;
        return r;
    }
    // DNS rebinding: a web page may not drive the app.
    if (!origin_allowed(request.header("Origin")))
        return json_reply(403, rpc_error(Value{}, kInvalidRequest, "Forbidden: origin not allowed"));
    if (const std::string host = request.header("Host"); !host.empty() && !loopback_host(host))
        return json_reply(403, rpc_error(Value{}, kInvalidRequest, "Forbidden: host not allowed"));
    if (config.require_token &&
        (config.token.empty() || !tokens_equal(request.header("Authorization"), "Bearer " + config.token))) {
        HttpReply r = json_reply(401, rpc_error(Value{}, kInvalidRequest, "Unauthorized: a bearer token is required"));
        r.headers.emplace_back("WWW-Authenticate", "Bearer");
        return r;
    }
    if (request.method != "POST") {
        // No SSE stream and no sessions to delete.
        HttpReply r;
        r.status = 405;
        r.headers.emplace_back("Allow", "POST");
        return r;
    }
    // A page may send text/plain or a form to another origin without asking
    // first (no CORS preflight); application/json it may not.
    if (!is_json_type(request.header("Content-Type")))
        return json_reply(415, rpc_error(Value{}, kInvalidRequest, "Content-Type must be application/json"));
    Value message;
    std::string parse_error;
    if (!json::parse(request.body, message, parse_error))
        return json_reply(400, rpc_error(Value{}, kParseError, "Parse error: " + parse_error));
    if (message.type == Value::Type::Array)
        return json_reply(400, rpc_error(Value{}, kInvalidRequest, "Invalid Request: batches are not supported"));
    std::string jsonrpc;
    if (message.type != Value::Type::Object || !message.get_string("jsonrpc", jsonrpc) || jsonrpc != "2.0")
        return json_reply(400, rpc_error(Value{}, kInvalidRequest, "Invalid Request: not a JSON-RPC 2.0 message"));

    std::string method;
    const bool has_method = message.get_string("method", method);
    const Value *id_ptr = message.find("id");
    if (!has_method || !id_ptr) {
        HttpReply r; // a notification or a response: accepted, no body
        r.status = 202;
        return r;
    }
    const Value id = *id_ptr;
    if (id.type != Value::Type::String && !(id.type == Value::Type::Number && id.integer))
        return json_reply(400, rpc_error(Value{}, kInvalidRequest, "Invalid Request: id must be a string or an integer"));
    const Value *params_ptr = message.find("params");
    const Value params = params_ptr && params_ptr->type == Value::Type::Object ? *params_ptr : object();

    // A 2026-07-28 style request names its version in _meta: not served here.
    if (const Value *meta = params.find("_meta")) {
        std::string requested;
        if (meta->get_string("io.modelcontextprotocol/protocolVersion", requested) &&
            !version_supported(requested) && method != "server/discover") {
            Value data = object();
            put(data, "supported", supported_array());
            put(data, "requested", string(requested));
            return json_reply(400, rpc_error(id, kUnsupportedVersion, "Unsupported protocol version", std::move(data)));
        }
    }
    // After initialize the client names its version in a header.
    const std::string header_version = request.header("MCP-Protocol-Version");
    if (method != "initialize" && method != "server/discover" && !header_version.empty() &&
        !version_supported(header_version)) {
        Value data = object();
        put(data, "supported", supported_array());
        put(data, "requested", string(header_version));
        return json_reply(400, rpc_error(id, kUnsupportedVersion, "Unsupported protocol version", std::move(data)));
    }

    if (method == "initialize") {
        std::string requested;
        params.get_string("protocolVersion", requested);
        Value result = object();
        put(result, "protocolVersion", string(version_supported(requested) ? requested : supported_versions().front()));
        put(result, "capabilities", capabilities());
        put(result, "serverInfo", server_info(config));
        put(result, "instructions", string(kInstructions));
        return json_reply(200, rpc_result(id, std::move(result)));
    }
    if (method == "server/discover") {
        Value result = object();
        put(result, "supportedVersions", supported_array());
        put(result, "capabilities", capabilities());
        Value meta = object();
        put(meta, "io.modelcontextprotocol/serverInfo", server_info(config));
        put(result, "_meta", std::move(meta));
        return json_reply(200, rpc_result(id, std::move(result)));
    }
    if (method == "ping")
        return json_reply(200, rpc_result(id, object()));
    if (method == "tools/list") {
        Value result = object();
        put(result, "tools", tool_definitions());
        return json_reply(200, rpc_result(id, std::move(result)));
    }
    if (method == "tools/call") {
        bool unknown = false;
        return json_reply(200, call_tool(params, config, backend, id, unknown));
    }
    return json_reply(200, rpc_error(id, kMethodNotFound, "Method not found: " + method));
}

std::string client_config_line(int port, bool require_token, const std::string &token) {
    std::string line = "claude mcp add --transport http sosip-app http://127.0.0.1:" + std::to_string(port) + "/mcp";
    if (require_token)
        line += " --header \"Authorization: Bearer " + token + "\"";
    return line;
}

} // namespace sosip::mcp

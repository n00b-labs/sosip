#include "ui/bridge.h"

#include "audio/music_file.h"
#include "audio/volume.h"
#include "mcp/protocol.h"
#include "support/rotating_log.h"
#include "support/text.h"
#include "support/version.h"
#include "ui/mcp_server.h"
#include "ui/shell.h"

using namespace ui;

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <optional>
#include <utility>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/SystemInterface.h>

namespace {

constexpr const char kDialDigits[] = "123456789*0#";
constexpr std::uintmax_t kLogRotateBytes = 1024 * 1024;
constexpr std::size_t kMaxLogLine = 2048;

// ---- Log file ----------------------------------------------------------------

// %APPDATA%\sosip\sosip.log, rotated to sosip.log.1 once it passes 1 MiB.
// stderr is not seen when the window is started from Explorer.
void file_log(const std::string &line) {
    static sosip::RotatingLog log;
    static bool tried = false;
    if (!tried) {
        tried = true;
        const auto dir = sosip::default_accounts_path().parent_path();
        if (!dir.empty())
            (void)log.open(dir / "sosip.log", kLogRotateBytes);
    }
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "%04u-%02u-%02u %02u:%02u:%02u.%03u ", t.wYear, t.wMonth, t.wDay,
                  t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    log.write(stamp + line);
}

void add_log(UiState &ui, std::string line) {
    line = sosip::clean_line(line, kMaxLogLine); // one entry is one line, whoever wrote its text
    file_log(line); // adds its own date and time
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char stamp[16];
    std::snprintf(stamp, sizeof(stamp), "%02u:%02u:%02u  ", t.wHour, t.wMinute, t.wSecond);
    ui.log_lines.push_back(stamp + line);
    while (ui.log_lines.size() > 200)
        ui.log_lines.erase(ui.log_lines.begin());
    ui.logs_dirty = true;
}

// ---- Helpers -------------------------------------------------------------------

bool send(UiState &ui, sosip::EngineCommand command) {
    return ui.engine.send(std::move(command));
}

sosip::EngineCommand make_command(sosip::EngineCommandType type) {
    sosip::EngineCommand c;
    c.type = type;
    return c;
}

constexpr const char *kEngineDown = "the SIP engine is not running (see the log)";

// "Busy: 486 Busy Here" for a coded error, the plain text otherwise.
std::string error_label(sosip::ErrorCode code, const std::string &text) {
    if (code == sosip::ErrorCode::Ok || code == sosip::ErrorCode::Unknown)
        return text;
    return std::string(sosip::error_code_name(code)) + ": " + text;
}

std::string device_label(const sosip::WasapiDevice &d) {
    return d.friendly_name.empty() ? d.id : d.friendly_name;
}

const std::string kSameAsSpeaker = "Same as speaker"; // the call sounds' first choice

// Popup index of a device id: 0 = Default, i + 1 = devices[i].
int device_index(const std::vector<sosip::WasapiDevice> &devices, const std::string &id) {
    if (id.empty())
        return 0;
    for (std::size_t i = 0; i < devices.size(); ++i)
        if (devices[i].id == id)
            return static_cast<int>(i) + 1;
    return -1;
}

sosip::Account *selected_account(UiState &ui) {
    if (ui.selected_account >= 0 &&
        static_cast<std::size_t>(ui.selected_account) < ui.store.accounts.size())
        return &ui.store.accounts[static_cast<std::size_t>(ui.selected_account)];
    return nullptr;
}

bool call_active(const UiState &ui) { return !ui.call.idle(); }

long long now_seconds() { return static_cast<long long>(std::time(nullptr)); }

std::string account_server(UiState &ui) {
    const sosip::Account *account = selected_account(ui);
    return account ? account->server : std::string();
}

// Store the entry of a call that just ended.
void record_call(UiState &ui, std::optional<sosip::HistoryEntry> entry) {
    if (!entry)
        return;
    std::string error;
    if (!ui.history.add(std::move(*entry), error))
        add_log(ui, "Call history not saved: " + error);
    ui.history_dirty = true;
}

// Before a new call is recorded: a recording left over from a call whose
// end never arrived (the call state is idle again) is stored as failed.
void flush_stale_recording(UiState &ui) {
    if (ui.call.idle() && ui.recorder.active())
        record_call(ui, ui.recorder.failed("the end of the call was not reported", now_seconds()));
}

// ---- DOM helpers -----------------------------------------------------------

Rml::Element *by_id(UiState &ui, std::string_view id) {
    return ui.doc ? ui.doc->GetElementById(std::string(id)) : nullptr;
}

std::string escape_text(const std::string &text) {
    std::string out;
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default: out += c; break;
        }
    }
    return out;
}

// By count, not until GetChild(0) is null: after the last row it returns the
// element's own scrollbar. RmlUi keeps a pointer to that and would go on
// writing to freed memory, which the new rows then take.
void remove_children(Rml::Element *el) {
    while (el->GetNumChildren() > 0)
        el->RemoveChild(el->GetChild(0));
}

void set_text(UiState &ui, std::string_view id, const std::string &text) {
    const std::string key(id);
    if (ui.text_cache[key] == text)
        return;
    ui.text_cache[key] = text;
    if (auto *el = by_id(ui, id))
        el->SetInnerRML(escape_text(text));
}

void set_class(UiState &ui, std::string_view id, const char *cls, bool on) {
    const std::string key = "class:" + std::string(id) + ":" + cls;
    const std::string value = on ? "1" : "0";
    if (ui.text_cache[key] == value)
        return;
    ui.text_cache[key] = value;
    if (auto *el = by_id(ui, id))
        el->SetClass(cls, on);
}

// Exactly one class of the set on the element.
void set_one_class(UiState &ui, std::string_view id, std::initializer_list<const char *> all,
                   const char *chosen) {
    for (const char *cls : all)
        set_class(ui, id, cls, std::strcmp(cls, chosen) == 0);
}

void set_display(UiState &ui, std::string_view id, bool visible) {
    const std::string key = std::string("display:") + std::string(id);
    const std::string value = visible ? "flex" : "none";
    if (ui.text_cache[key] == value)
        return;
    ui.text_cache[key] = value;
    if (auto *el = by_id(ui, id))
        el->SetProperty("display", value);
    ui.pending_layout_dirty = 2;
}

std::string input_value(UiState &ui, std::string_view id) {
    if (auto *el = by_id(ui, id)) {
        if (auto *input = dynamic_cast<Rml::ElementFormControlInput *>(el))
            return input->GetValue();
        return el->GetAttribute<Rml::String>("value", "");
    }
    return {};
}

void set_input_value(UiState &ui, std::string_view id, const std::string &value) {
    if (auto *el = by_id(ui, id)) {
        if (auto *input = dynamic_cast<Rml::ElementFormControlInput *>(el))
            input->SetValue(value);
        else
            el->SetAttribute("value", value);
    }
}

// False when value does not fit (the buffer then holds a truncated copy).
bool copy_to_buffer(const std::string &value, char *buffer, std::size_t size) {
    std::strncpy(buffer, value.c_str(), size - 1);
    buffer[size - 1] = '\0';
    return value.size() < size;
}

// ---- Accounts and devices --------------------------------------------------------

void log_store_warnings(UiState &ui) {
    for (const std::string &w : ui.store.warnings)
        add_log(ui, "Accounts file: " + w);
}

void persist_device(UiState &ui, sosip::DeviceKind kind, const std::string &id) {
    sosip::Account *account = selected_account(ui);
    if (!account)
        return;
    if (kind == sosip::DeviceKind::Source)
        account->audio_source_dev = id;
    else
        account->audio_player_dev = id;
    std::string error;
    if (!ui.store.save(error)) {
        ui.form_error = "Failed to save the device choice: " + error;
        add_log(ui, ui.form_error);
    }
}

void refresh_devices(UiState &ui) {
    auto devices = sosip::enumerate_wasapi_devices();
    if (devices.empty())
        return; // keep the engine's list rather than show nothing
    ui.sources.clear();
    ui.players.clear();
    for (auto &d : devices)
        (d.kind == sosip::DeviceKind::Source ? ui.sources : ui.players).push_back(std::move(d));
}

// ---- Calls -------------------------------------------------------------------------

std::string start_call(UiState &ui) {
    const std::string number = ui.number;
    if (number.empty())
        return "type a number first";
    if (!ui.call.can_call(true))
        return "a call is already in progress";
    const sosip::Account *account = selected_account(ui);
    if (!account)
        return "select an account first";
    std::string uri;
    if (number.rfind("sip:", 0) == 0 || number.find('@') != std::string::npos) {
        uri = number.rfind("sip:", 0) == 0 ? number : "sip:" + number;
    } else {
        uri = "sip:" + number + "@" + account->server + ":" + std::to_string(account->port);
        if (account->transport == "tcp")
            uri += ";transport=tcp";
    }
    auto command = make_command(sosip::EngineCommandType::Call);
    command.text = uri;
    if (!send(ui, std::move(command)))
        return kEngineDown;
    flush_stale_recording(ui);
    ui.call.on_outgoing(uri, "");
    // The typed number, not the URI: a call back dials exactly the same.
    ui.recorder.begin(false, number, uri, "", now_seconds());
    ui.number[0] = '\0';
    set_input_value(ui, kIdNumberInput, "");
    return {};
}

// Every call button, pressed by hand or over the control channel.
// The state machine only moves where the engine cannot tell us (Ending
// until CallClosed, mute); the rest follows engine events.
std::string press_key(UiState &ui, const std::string &key);
std::string toggle(UiState &ui, const std::string &name);

std::string do_action(UiState &ui, const std::string &action) {
    if (action == "call")
        return start_call(ui);
    if (action == "hangup") {
        if (!ui.call.can_hangup())
            return "there is no call to hang up";
        auto command = make_command(sosip::EngineCommandType::Hangup);
        command.scode = ui.call.state() == sosip::CallState::IncomingRinging ? 603 : 0;
        if (!send(ui, std::move(command)))
            return kEngineDown;
        ui.call.on_ending();
        return {};
    }
    if (action == "mute") {
        if (!ui.call.can_mute())
            return "mute needs a connected call";
        const bool muted = !ui.call.muted();
        auto command = make_command(sosip::EngineCommandType::Mute);
        command.muted = muted;
        if (!send(ui, std::move(command)))
            return kEngineDown;
        ui.call.set_muted(muted);
        return {};
    }
    if (action == "hold") {
        if (!ui.call.can_hold())
            return "hold needs a connected call";
        auto command = make_command(sosip::EngineCommandType::Hold);
        command.flag = !ui.call.held();
        return send(ui, std::move(command)) ? std::string() : std::string(kEngineDown);
    }
    if (action == "accept") {
        if (!ui.call.can_accept())
            return "there is no incoming call to accept";
        if (!send(ui, make_command(sosip::EngineCommandType::Answer)))
            return kEngineDown;
        return {}; // Connected arrives from the engine
    }
    if (action == "reject") {
        if (!ui.call.can_accept())
            return "there is no incoming call to reject";
        auto command = make_command(sosip::EngineCommandType::Hangup);
        command.scode = 603;
        if (!send(ui, std::move(command)))
            return kEngineDown;
        ui.call.on_ending();
        return {};
    }
    if (action == "plus" || action == "backspace" || action == "clear")
        return press_key(ui, action);
    if (action == "redial")
        return "redial is gone: R deletes the last character (backspace); History calls a number back";
    if (action == "dnd" || action == "aa" || action == "rec")
        return toggle(ui, action);
    return "unknown action: " + action;
}

std::string press_dial(UiState &ui, int index) {
    if (index < 0 || index >= 12)
        return "unknown dial key";
    const char digit = kDialDigits[index];
    if (ui.call.can_dtmf()) {
        // During a call a key is a tone for the peer, not part of the number.
        auto command = make_command(sosip::EngineCommandType::Dtmf);
        command.digit = digit;
        return send(ui, std::move(command)) ? std::string() : std::string(kEngineDown);
    }
    if (!ui.call.idle())
        return "dial keys do nothing until the call is connected";
    const std::size_t len = std::strlen(ui.number);
    if (len + 1 >= sizeof(ui.number))
        return "the number is full (" + std::to_string(sizeof(ui.number) - 1) + " characters)";
    ui.number[len] = digit;
    ui.number[len + 1] = '\0';
    set_input_value(ui, kIdNumberInput, ui.number);
    return {};
}

void show_action_error(UiState &ui, const std::string &action, const std::string &error) {
    if (!error.empty())
        add_log(ui, "Cannot " + action + ": " + error);
}

// ---- Phone extras: R / + / C, DND / AA / REC, levels ---------------

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void save_settings(UiState &ui) {
    std::string error;
    if (!ui.settings.save(error))
        add_log(ui, "Settings not saved: " + error);
}

// The R / + / C row, as in MicroSIP: backspace (R) drops the last
// character, plus appends '+', clear (C) empties the number. Only between
// calls: during a call the dial keys send DTMF.
std::string press_key(UiState &ui, const std::string &key) {
    if (!ui.call.idle())
        return "the number cannot change during a call";
    if (key == "plus") {
        const std::size_t len = std::strlen(ui.number);
        if (len + 1 >= sizeof(ui.number))
            return "the number is full";
        ui.number[len] = '+';
        ui.number[len + 1] = '\0';
    } else if (key == "backspace") {
        std::size_t len = std::strlen(ui.number);
        // A whole UTF-8 character: continuation bytes go with it.
        while (len > 0 && (static_cast<unsigned char>(ui.number[len - 1]) & 0xc0) == 0x80)
            --len;
        if (len > 0)
            --len;
        ui.number[len] = '\0';
    } else if (key == "clear") {
        ui.number[0] = '\0';
    } else {
        return "unknown key: " + key;
    }
    set_input_value(ui, kIdNumberInput, ui.number);
    return {};
}

std::string default_recordings_dir() {
    const auto accounts = sosip::default_accounts_path();
    return accounts.empty() ? std::string() : sosip::path_to_utf8(accounts.parent_path() / "recordings");
}

std::string recordings_dir(const UiState &ui) {
    const std::string &chosen = ui.settings.settings.recordings_dir;
    return chosen.empty() ? default_recordings_dir() : chosen;
}

void send_recording(UiState &ui) {
    auto command = make_command(sosip::EngineCommandType::SetRecording);
    command.flag = ui.settings.settings.auto_record;
    command.text = recordings_dir(ui);
    command.fallback_dir = default_recordings_dir();
    if (!send(ui, std::move(command)))
        add_log(ui, std::string("Recording settings not applied: ") + kEngineDown);
}

void set_auto_record(UiState &ui, bool on) {
    if (ui.settings.settings.auto_record == on)
        return; // the switch was set from the settings, not by hand
    ui.settings.settings.auto_record = on;
    send_recording(ui);
    save_settings(ui);
    add_log(ui, on ? "Every call will be recorded" : "Calls are recorded only when REC is pressed");
}

// Already checked; the default folder is stored as "", so it follows APPDATA.
void set_recordings_dir(UiState &ui, const std::string &dir) {
    ui.settings.settings.recordings_dir = dir == default_recordings_dir() ? std::string() : dir;
    send_recording(ui);
    save_settings(ui);
    add_log(ui, "Folder for recordings: " + recordings_dir(ui));
}

std::string shell(UiState &ui, sosip::ShellJob job, const std::string &path, std::uint64_t key = 0) {
    if (path.empty())
        return "APPDATA is not set: no folder for recordings";
    return sosip::shell_start(job, sosip::path_from_utf8(path), key, ui.hwnd)
               ? std::string()
               : std::string("Windows gave no thread for it");
}

std::string pick_recordings_dir(UiState &ui) {
    if (ui.dialog_open)
        return "a dialog is already open";
    const std::string dir = recordings_dir(ui);
    std::error_code ec;
    std::filesystem::create_directories(sosip::path_from_utf8(dir), ec); // so the dialog can start there
    const std::string why = shell(ui, sosip::ShellJob::PickFolder, dir);
    ui.dialog_open = why.empty();
    return why;
}

// ---- Hold music -------------------------------------------------------------

std::filesystem::path built_in_music() {
    wchar_t exe[32768] = {};
    GetModuleFileNameW(nullptr, exe, 32767);
    return std::filesystem::path(exe).parent_path() / "assets" / "ui" / "hold_music.wav";
}

std::filesystem::path hold_music_path(const UiState &ui) {
    const std::string &file = ui.settings.settings.hold_music_file;
    return file.empty() ? built_in_music() : sosip::path_from_utf8(file);
}

// Where the chosen file is copied to; empty without APPDATA.
std::filesystem::path hold_music_folder() {
    const auto settings = sosip::default_settings_path();
    return settings.empty() ? settings : settings.parent_path() / "hold_music";
}

std::string listen(UiState &ui, bool on) {
    if (on && !ui.call.idle())
        return "a call is going on";
    if (on && !ui.hold_music.music)
        return "there is no music";
    auto command = make_command(sosip::EngineCommandType::Listen);
    if (on)
        command.music = ui.hold_music.music;
    return send(ui, std::move(command)) ? std::string() : std::string(kEngineDown);
}

void send_hold_music(UiState &ui) {
    auto command = make_command(sosip::EngineCommandType::SetHoldMusic);
    if (ui.settings.settings.hold_music)
        command.music = ui.hold_music.music;
    ui.hold_music.ready = command.music != nullptr;
    if (!send(ui, std::move(command)))
        add_log(ui, std::string("Hold music not applied: ") + kEngineDown);
}

void load_hold_music(UiState &ui, const std::filesystem::path &path, bool choosing, bool copy) {
    ui.hold_music.choosing = choosing;
    ui.hold_music.loading =
        sosip::music_load(path, ++ui.hold_music.request, copy ? hold_music_folder() : std::filesystem::path());
    if (!ui.hold_music.loading)
        ui.hold_music.error = "Windows gave no thread to read it";
}

// As the settings say. With the switch off too: "Listen" plays it.
void apply_hold_music(UiState &ui) {
    load_hold_music(ui, hold_music_path(ui), false, !ui.settings.settings.hold_music_file.empty());
}

void set_hold_music(UiState &ui, bool on) {
    if (ui.settings.settings.hold_music == on)
        return;
    ui.settings.settings.hold_music = on;
    save_settings(ui);
    send_hold_music(ui);
    add_log(ui, on ? "A held call hears music" : "A held call hears what the server plays, if anything");
}

void reset_hold_music(UiState &ui) {
    ui.hold_music.error.clear();
    ui.settings.settings.hold_music_file.clear();
    save_settings(ui);
    apply_hold_music(ui);
    add_log(ui, "Hold music: the built-in melody");
}

void hold_music_loaded(UiState &ui, sosip::LoadedMusic loaded) {
    if (loaded.key != ui.hold_music.request)
        return;
    ui.hold_music.loading = false;
    sosip::Settings &s = ui.settings.settings;
    if (loaded.music) {
        if (!loaded.copy_error.empty())
            add_log(ui, "Hold music is used where it lies, it could not be copied: " + loaded.copy_error);
        const std::string file = sosip::path_to_utf8(loaded.path);
        if (ui.hold_music.choosing) {
            ui.hold_music.error.clear();
            s.hold_music = true;
            s.hold_music_file = file;
            save_settings(ui);
            add_log(ui, "Hold music: " + file);
        } else if (loaded.path != loaded.source) {
            s.hold_music_file = file; // chosen before files were copied
            save_settings(ui);
        }
        if (ui.hold_music.listening)
            (void)listen(ui, false);
        ui.hold_music.music = std::move(loaded.music);
        send_hold_music(ui);
        return;
    }
    ui.hold_music.error = sosip::path_to_utf8(loaded.source.filename()) + ": " + loaded.error;
    add_log(ui, "Hold music cannot be used: " + ui.hold_music.error);
    if (ui.hold_music.choosing) {
        if (!ui.hold_music.music) // chosen before the old one was read
            apply_hold_music(ui);
        return; // the old one goes on
    }
    const auto built_in = built_in_music();
    if (loaded.source != built_in) // the choice is kept: the file may be back next time
        load_hold_music(ui, built_in, false, false);
}

std::string pick_hold_music(UiState &ui) {
    if (ui.dialog_open)
        return "a dialog is already open";
    const wchar_t *home = _wgetenv(L"USERPROFILE");
    const auto from = std::filesystem::path(home ? home : L"C:") / "Music";
    const std::string why = shell(ui, sosip::ShellJob::PickMusic, sosip::path_to_utf8(from));
    ui.dialog_open = why.empty();
    return why;
}

void send_call_sounds(UiState &ui) {
    auto command = make_command(sosip::EngineCommandType::SetCallSounds);
    command.flag = ui.settings.settings.call_sounds;
    command.device_id = ui.settings.settings.sounds_device;
    if (!send(ui, std::move(command)))
        add_log(ui, std::string("Call sounds not applied: ") + kEngineDown);
}

void set_call_sounds(UiState &ui, bool on) {
    if (ui.settings.settings.call_sounds == on)
        return; // the switch was set from the settings, not by hand
    ui.settings.settings.call_sounds = on;
    send_call_sounds(ui);
    save_settings(ui);
    add_log(ui, on ? "Call sounds on" : "Call sounds off");
}

// Popup index: 0 = the same as the speaker, i + 1 = ui.players[i].
void choose_sounds_device(UiState &ui, int index) {
    if (index < 0 || index > static_cast<int>(ui.players.size()))
        index = 0;
    ui.settings.settings.sounds_device =
        index == 0 ? std::string{} : ui.players[static_cast<std::size_t>(index - 1)].id;
    send_call_sounds(ui);
    save_settings(ui);
    add_log(ui, "Call sounds play on: " +
                    (index == 0 ? kSameAsSpeaker : device_label(ui.players[static_cast<std::size_t>(index - 1)])));
}

std::string toggle(UiState &ui, const std::string &name) {
    if (name == "dnd") {
        ui.settings.settings.dnd = !ui.settings.settings.dnd;
        auto command = make_command(sosip::EngineCommandType::SetDnd);
        command.flag = ui.settings.settings.dnd;
        if (!send(ui, std::move(command)))
            add_log(ui, std::string("Do not disturb not applied: ") + kEngineDown);
        save_settings(ui);
        add_log(ui, ui.settings.settings.dnd
                        ? "Do not disturb on: incoming calls are refused (480)"
                        : "Do not disturb off");
        return {};
    }
    if (name == "aa") {
        ui.settings.settings.auto_answer = !ui.settings.settings.auto_answer;
        if (!ui.settings.settings.auto_answer)
            ui.auto_answer.cancel();
        save_settings(ui);
        add_log(ui, ui.settings.settings.auto_answer ? "Auto answer on: incoming calls are answered after 1 s"
                                                     : "Auto answer off");
        return {};
    }
    if (name == "rec") {
        // In a call it is about this call only, else about the calls to come.
        if (ui.call.state() != sosip::CallState::Connected) {
            set_auto_record(ui, !ui.settings.settings.auto_record);
            return {};
        }
        auto command = make_command(sosip::EngineCommandType::Record);
        command.flag = !ui.recording;
        return send(ui, std::move(command)) ? std::string() : std::string(kEngineDown);
    }
    return "unknown toggle: " + name;
}

// ---- Speaker / microphone levels ---------------------------------------------

std::string level_device_id(UiState &ui, sosip::DeviceKind kind) {
    const sosip::Account *account = selected_account(ui);
    if (!account)
        return {};
    return kind == sosip::DeviceKind::Player ? account->audio_player_dev : account->audio_source_dev;
}

UiState::LevelView &level_view(UiState &ui, sosip::DeviceKind kind) {
    return kind == sosip::DeviceKind::Player ? ui.speaker_level : ui.mic_level;
}

void read_level(UiState &ui, sosip::DeviceKind kind) {
    UiState::LevelView &view = level_view(ui, kind);
    sosip::EndpointLevel level;
    std::string error;
    view.available = ui.volumes.level(kind, level_device_id(ui, kind), level, error);
    view.percent = view.available ? level.percent : 0;
    view.muted = view.available && level.muted;
    if (!view.available && view.error != error)
        add_log(ui, std::string(kind == sosip::DeviceKind::Player ? "Speaker" : "Microphone") +
                        " level unavailable: " + error);
    view.error = view.available ? std::string() : error;
}

void show_level(UiState &ui, sosip::DeviceKind kind) {
    const bool spk = kind == sosip::DeviceKind::Player;
    const UiState::LevelView &view = level_view(ui, kind);
    const char *row = spk ? kIdSpkRow : kIdMicRow;
    const char *slider = spk ? kIdSpkVolume : kIdMicVolume;
    // The microphone reads as off when Windows mutes it or this call does.
    const bool muted = (view.available && view.muted) || (!spk && ui.call.muted());
    set_class(ui, row, "muted", muted);
    set_class(ui, row, "unavailable", !view.available);
    set_text(ui, spk ? kIdSpkValue : kIdMicValue,
             muted ? std::string("mute")
                   : !view.available ? std::string("n/a") : std::to_string(view.percent) + "%");
    // Never move the slider under the mouse while it is being dragged.
    if (auto *el = by_id(ui, slider); el && !el->IsPseudoClassSet("active") &&
                                      input_value(ui, slider) != std::to_string(view.percent)) {
        ui.levels_syncing = true;
        set_input_value(ui, slider, std::to_string(view.percent));
        ui.levels_syncing = false;
    }
}

void refresh_levels(UiState &ui) {
    ui.volumes.reset(); // once a second: follow a new default device or a re-plugged one
    read_level(ui, sosip::DeviceKind::Player);
    read_level(ui, sosip::DeviceKind::Source);
    show_level(ui, sosip::DeviceKind::Player);
    show_level(ui, sosip::DeviceKind::Source);
    ui.levels_read_at = std::chrono::steady_clock::now();
}

void log_levels_notice(UiState &ui) {
    if (ui.levels_notice_logged)
        return;
    ui.levels_notice_logged = true;
    add_log(ui, "Speaker/microphone level and mute change the Windows device itself (all programs)");
}

std::string set_level(UiState &ui, sosip::DeviceKind kind, int percent, int mute) {
    const std::string id = level_device_id(ui, kind);
    std::string error;
    if (percent >= 0 && !ui.volumes.set_percent(kind, id, percent, error))
        return error;
    if (mute >= 0 && !ui.volumes.set_mute(kind, id, mute != 0, error))
        return error;
    log_levels_notice(ui);
    read_level(ui, kind);
    show_level(ui, kind);
    return {};
}

constexpr auto kLevelApplyInterval = std::chrono::milliseconds(40);

int level_slot(sosip::DeviceKind kind) { return kind == sosip::DeviceKind::Source ? 0 : 1; }

// Send a dragged slider's newest value to Windows, at most every 40 ms
// (force: now). Only the label follows each change; Windows is not read
// back during a drag.
void apply_pending_level(UiState &ui, sosip::DeviceKind kind, bool force) {
    const int slot = level_slot(kind);
    const int percent = ui.level_pending[slot];
    if (percent < 0)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && now - ui.level_applied_at[slot] < kLevelApplyInterval)
        return;
    ui.level_pending[slot] = -1;
    ui.level_applied_at[slot] = now;
    std::string error;
    if (!ui.volumes.set_percent(kind, level_device_id(ui, kind), percent, error)) {
        add_log(ui, "Cannot set the level: " + error);
        return;
    }
    log_levels_notice(ui);
    UiState::LevelView &view = level_view(ui, kind);
    view.percent = percent;
}

// The slider's change event: the label at once, Windows throttled.
void slider_changed(UiState &ui, sosip::DeviceKind kind, int percent) {
    ui.level_pending[level_slot(kind)] = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    ui.level_changed_at = std::chrono::steady_clock::now();
    const UiState::LevelView &view = level_view(ui, kind);
    if (view.available && !view.muted && !(kind == sosip::DeviceKind::Source && ui.call.muted()))
        set_text(ui, kind == sosip::DeviceKind::Player ? kIdSpkValue : kIdMicValue,
                 std::to_string(ui.level_pending[level_slot(kind)]) + "%");
    apply_pending_level(ui, kind, false);
}

// True while a slider is being dragged or was moved in the last half second:
// the 1 s refresh then leaves the sliders alone.
bool level_drag_active(UiState &ui) {
    for (const char *id : {kIdSpkVolume, kIdMicVolume})
        if (auto *el = by_id(ui, id); el && el->IsPseudoClassSet("active"))
            return true;
    return ui.level_pending[0] >= 0 || ui.level_pending[1] >= 0 ||
           std::chrono::steady_clock::now() - ui.level_changed_at < std::chrono::milliseconds(500);
}

std::string toggle_level_mute(UiState &ui, sosip::DeviceKind kind) {
    read_level(ui, kind);
    const UiState::LevelView &view = level_view(ui, kind);
    if (!view.available)
        return view.error.empty() ? "the device is not available" : view.error;
    return set_level(ui, kind, -1, view.muted ? 0 : 1);
}

// The microphone icon. In a call it silences this call only and leaves
// Windows alone; a microphone already muted in Windows is switched back on,
// so one click always gives the opposite of what the icon shows.
std::string toggle_microphone(UiState &ui) {
    if (!ui.call.can_mute())
        return toggle_level_mute(ui, sosip::DeviceKind::Source);
    read_level(ui, sosip::DeviceKind::Source);
    const UiState::LevelView &view = level_view(ui, sosip::DeviceKind::Source);
    if (view.available && view.muted) {
        if (const std::string why = set_level(ui, sosip::DeviceKind::Source, -1, 0); !why.empty())
            return why;
        return ui.call.muted() ? do_action(ui, "mute") : std::string();
    }
    return do_action(ui, "mute");
}

// ---- Popups ----------------------------------------------------------------

std::string account_label(const sosip::Account &a) {
    return a.display_name.empty() ? a.login + "@" + a.server : a.display_name;
}

std::string account_popup_label(const sosip::Account &a) {
    return a.display_name.empty()
               ? a.login + "@" + a.server
               : a.display_name + " (" + a.login + "@" + a.server + ")";
}

std::string device_name(const std::vector<sosip::WasapiDevice> &devices,
                        const std::string &id) {
    if (id.empty())
        return "Default";
    for (const auto &d : devices)
        if (d.id == id)
            return device_label(d);
    return id;
}

void close_popup(UiState &ui) {
    ui.open_popup = Popup::None;
    set_display(ui, kIdAcctPopup, false);
    set_display(ui, kIdMicPopup, false);
    set_display(ui, kIdSpeakerPopup, false);
    set_display(ui, kIdSoundsPopup, false);
}

void build_popup(UiState &ui, Popup kind, std::string_view container_id,
                 const std::vector<std::string> &labels, int selected) {
    close_popup(ui);
    auto *container = by_id(ui, container_id);
    if (!container)
        return;
    remove_children(container);
    for (std::size_t i = 0; i < labels.size(); ++i) {
        auto item = ui.doc->CreateElement("div");
        item->SetId(pop_id(kind, static_cast<int>(i)));
        item->SetClass("popup-item", true);
        item->SetClass("selected", static_cast<int>(i) == selected);
        item->SetInnerRML(escape_text(labels[i]));
        item->AddEventListener(kEventClick, ui.listener);
        container->AppendChild(std::move(item));
    }
    ui.open_popup = kind;
    set_display(ui, container_id, true);
}

void toggle_popup(UiState &ui, Popup kind) {
    if (ui.open_popup == kind) {
        close_popup(ui);
        return;
    }
    const sosip::Account *account = selected_account(ui);
    if (kind == Popup::Accounts) {
        if (call_active(ui)) {
            add_log(ui, "Cannot switch accounts during a call");
            return;
        }
        std::vector<std::string> labels;
        for (const auto &a : ui.store.accounts)
            labels.push_back(account_popup_label(a));
        if (labels.empty()) {
            add_log(ui, "No accounts yet: add one on the Settings tab");
            return;
        }
        build_popup(ui, Popup::Accounts, kIdAcctPopup, labels, ui.selected_account);
        return;
    }
    refresh_devices(ui); // the list may have changed since startup (hot-plug)
    if (kind == Popup::Sounds) {
        std::vector<std::string> labels{kSameAsSpeaker};
        for (const auto &d : ui.players)
            labels.push_back(device_label(d));
        build_popup(ui, kind, kIdSoundsPopup, labels, device_index(ui.players, ui.settings.settings.sounds_device));
        return;
    }
    const bool mic = kind == Popup::Microphone;
    const auto &devices = mic ? ui.sources : ui.players;
    std::vector<std::string> labels{"Default"};
    for (const auto &d : devices)
        labels.push_back(device_label(d));
    const std::string current =
        account ? (mic ? account->audio_source_dev : account->audio_player_dev) : std::string();
    build_popup(ui, kind, mic ? kIdMicPopup : kIdSpeakerPopup, labels,
                device_index(devices, current));
}

void choose_device(UiState &ui, sosip::DeviceKind kind, int index) {
    const auto &devices = kind == sosip::DeviceKind::Source ? ui.sources : ui.players;
    if (index < 0 || index > static_cast<int>(devices.size()))
        index = 0;
    const std::string id = index == 0 ? std::string{} : devices[static_cast<std::size_t>(index - 1)].id;
    close_popup(ui);
    if (!selected_account(ui)) {
        ui.form_error = "Select an account first: devices are stored per account.";
        return;
    }
    persist_device(ui, kind, id);
    auto command = make_command(sosip::EngineCommandType::SetDevice);
    command.kind = kind;
    command.device_id = id;
    if (!send(ui, std::move(command))) {
        add_log(ui, std::string("Device not applied: ") + kEngineDown);
        return;
    }
    if (call_active(ui))
        add_log(ui, "The new device applies from the next call");
}

// True when el is inside an element with one of the ids.
bool inside(Rml::Element *el, std::initializer_list<const char *> ids) {
    for (; el; el = el->GetParentNode())
        for (const char *id : ids)
            if (el->GetId() == id)
                return true;
    return false;
}

// ---- Rows, menus and the dialer (History and Contacts) ---------------------

// Estimated menu size in dp, used until the menu has been laid out once.
constexpr float kMenuWidthDp = 188.f;
constexpr float kMenuHeightDp = 180.f;

void close_history_menu(UiState &ui);
void close_contact_menu(UiState &ui);

void set_cached_property(UiState &ui, std::string_view id, const char *name,
                         const std::string &value) {
    const std::string key = std::string("prop:") + name + ":" + std::string(id);
    if (ui.text_cache[key] == value)
        return;
    ui.text_cache[key] = value;
    if (auto *el = by_id(ui, id))
        el->SetProperty(name, value);
}

// Move the "selected" class to another row. Classes only: rebuilding the
// rows here would break a double click.
void move_selection(UiState &ui, std::uint64_t &selected, std::uint64_t key,
                    std::string (*row_id)(std::uint64_t)) {
    if (selected == key)
        return;
    if (selected != 0)
        if (auto *el = by_id(ui, row_id(selected)))
            el->SetClass("selected", false);
    selected = key;
    if (key != 0)
        if (auto *el = by_id(ui, row_id(key)))
            el->SetClass("selected", true);
}

// Keep a menu inside the window, opening to the left of / above the
// cursor when there is no room, like a native menu. A negative position
// (opened over the control channel) anchors it to the row instead.
void place_menu(UiState &ui, const char *menu_id, const std::string &row_id, float x, float y) {
    auto *menu = by_id(ui, menu_id);
    if (!menu || !ui.context)
        return;
    const float ratio = ui.context->GetDensityIndependentPixelRatio();
    if (x < 0.f || y < 0.f) {
        auto *row = by_id(ui, row_id);
        if (!row)
            return;
        const Rml::Vector2f offset = row->GetAbsoluteOffset(Rml::BoxArea::Border);
        x = offset.x + 48.f * ratio;
        y = offset.y + row->GetOffsetHeight() * 0.5f;
    }
    float w = menu->GetOffsetWidth();
    float h = menu->GetOffsetHeight();
    if (w <= 0.f || h <= 0.f) {
        w = kMenuWidthDp * ratio;
        h = kMenuHeightDp * ratio;
    }
    const Rml::Vector2i size = ui.context->GetDimensions();
    const float max_x = static_cast<float>(size.x);
    const float max_y = static_cast<float>(size.y);
    if (x + w > max_x)
        x = x - w >= 0.f ? x - w : (std::max)(0.f, max_x - w);
    if (y + h > max_y)
        y = y - h >= 0.f ? y - h : (std::max)(0.f, max_y - h);
    set_cached_property(ui, menu_id, "left", std::to_string(static_cast<int>(x)) + "px");
    set_cached_property(ui, menu_id, "top", std::to_string(static_cast<int>(y)) + "px");
}

// Click on a row: its number goes to the dialer. Not during a call: the
// dial keys then send DTMF, and the row only gets selected.
void put_in_dialer(UiState &ui, const std::string &number) {
    if (!ui.call.idle() || number.empty())
        return;
    copy_to_buffer(number, ui.number, sizeof(ui.number));
    set_input_value(ui, kIdNumberInput, ui.number);
}

// Double click or "Call": the same path as the Call button.
std::string call_number(UiState &ui, const std::string &number) {
    if (number.empty())
        return "there is no number to call";
    if (!ui.call.idle())
        return "a call is already in progress";
    if (!copy_to_buffer(number, ui.number, sizeof(ui.number)))
        return "the number is too long for the dialer";
    if (const std::string why = start_call(ui); !why.empty())
        return why;
    ui.active_tab = Tab::Phone; // the call is shown and controlled there
    return {};
}

std::string copy_number(UiState &ui, const std::string &number) {
    if (number.empty())
        return "there is no number";
    Rml::SystemInterface *system = Rml::GetSystemInterface();
    if (!system)
        return "no clipboard";
    system->SetClipboardText(number);
    add_log(ui, "Number copied: " + number);
    return {};
}

// True when el is inside a row whose id parses with this function.
bool inside_row(Rml::Element *el, std::uint64_t (*parse)(std::string_view)) {
    for (; el; el = el->GetParentNode())
        if (parse(el->GetId()) != 0)
            return true;
    return false;
}

// ---- Contacts ----------------------------------------------------------------

constexpr const char *kCMenuDeleteLabel = "Delete";
constexpr const char *kCMenuDeleteConfirm = "Click again to delete";

const sosip::Contact *contact_at(UiState &ui, std::uint64_t key) {
    const int i = ui.contacts.find(key);
    return i < 0 ? nullptr : &ui.contacts.contacts[static_cast<std::size_t>(i)];
}

void set_contact_selected(UiState &ui, std::uint64_t key) {
    move_selection(ui, ui.contacts_selected, key, contact_row_id);
}

void close_contact_menu(UiState &ui) {
    ui.contact_menu_key = 0;
    ui.contact_menu_delete_armed = false;
    set_display(ui, kIdContactMenu, false);
}

void place_contact_menu(UiState &ui) {
    place_menu(ui, kIdContactMenu, contact_row_id(ui.contact_menu_key), ui.contact_menu_x,
               ui.contact_menu_y);
}

// x, y: the cursor in context pixels; negative = next to the row.
void open_contact_menu(UiState &ui, std::uint64_t key, float x, float y) {
    const sosip::Contact *c = contact_at(ui, key);
    if (!c)
        return;
    close_popup(ui);
    close_history_menu(ui);
    set_contact_selected(ui, key);
    ui.contact_menu_key = key;
    ui.contact_menu_delete_armed = false;
    ui.contact_menu_x = x;
    ui.contact_menu_y = y;
    set_text(ui, kIdCMenuTitle, c->number.empty() ? sosip::contact_display_name(*c) : c->number);
    set_text(ui, kIdCMenuDelete, kCMenuDeleteLabel);
    set_class(ui, kIdCMenuDelete, "armed", false);
    // A contact without a number cannot be called or copied.
    set_class(ui, kIdCMenuCall, "disabled", c->number.empty());
    set_class(ui, kIdCMenuCopy, "disabled", c->number.empty());
    place_contact_menu(ui);
    set_display(ui, kIdContactMenu, true);
}

std::string contact_select(UiState &ui, std::uint64_t key) {
    const sosip::Contact *c = contact_at(ui, key);
    if (!c)
        return "the contact no longer exists";
    set_contact_selected(ui, key);
    put_in_dialer(ui, c->number);
    return {};
}

std::string contact_call(UiState &ui, std::uint64_t key) {
    const sosip::Contact *c = contact_at(ui, key);
    if (!c)
        return "the contact no longer exists";
    set_contact_selected(ui, key);
    return call_number(ui, c->number);
}

std::string contact_copy(UiState &ui, std::uint64_t key) {
    const sosip::Contact *c = contact_at(ui, key);
    return c ? copy_number(ui, c->number) : "the contact no longer exists";
}

std::string contact_delete(UiState &ui, std::uint64_t key) {
    const sosip::Contact *c = contact_at(ui, key);
    if (!c)
        return "the contact no longer exists";
    const std::string label = sosip::contact_display_name(*c);
    std::string error;
    if (!ui.contacts.remove(key, error))
        return error;
    if (ui.contacts_selected == key)
        ui.contacts_selected = 0;
    ui.contacts_dirty = true;
    ui.history_dirty = true; // history rows may have shown this name
    add_log(ui, "Contact deleted: " + label);
    return {};
}

void set_contacts_query(UiState &ui, const std::string &query) {
    if (ui.contacts_query == query)
        return;
    ui.contacts_query = query;
    ui.contacts_dirty = true;
}

// ---- Contact card ----------------------------------------------------------

void set_card_error(UiState &ui, const std::string &error) {
    ui.card_error = error;
    set_text(ui, kIdCardError, error);
}

void close_card(UiState &ui) {
    ui.card_open = false;
    ui.card_key = 0;
    set_card_error(ui, "");
    set_display(ui, kIdContactCard, false);
}

bool card_starred(UiState &ui) {
    auto *el = by_id(ui, kIdCardStarred);
    return el && el->HasAttribute("checked");
}

void set_card_starred(UiState &ui, bool on) {
    if (auto *el = by_id(ui, kIdCardStarred)) {
        if (on)
            el->SetAttribute("checked", "");
        else
            el->RemoveAttribute("checked");
    }
}

// key 0 = a new contact; the fields start from `contact` either way.
void open_card(UiState &ui, std::uint64_t key, const sosip::Contact &contact) {
    close_popup(ui);
    close_history_menu(ui);
    close_contact_menu(ui);
    for (const sosip::ContactField &f : sosip::contact_fields())
        set_input_value(ui, card_field_id(f.key), contact.*(f.member));
    set_card_starred(ui, contact.starred);
    set_text(ui, kIdCardTitle, key == 0 ? "New contact" : "Edit contact");
    set_card_error(ui, "");
    ui.card_open = true;
    ui.card_key = key;
    set_display(ui, kIdContactCard, true);
    if (auto *el = by_id(ui, card_field_id("name")))
        el->Focus();
}

sosip::Contact card_from_dom(UiState &ui) {
    sosip::Contact c;
    for (const sosip::ContactField &f : sosip::contact_fields())
        c.*(f.member) = input_value(ui, card_field_id(f.key));
    c.starred = card_starred(ui);
    return c;
}

// OK: validate and store; the card stays open with the reason on failure.
std::string submit_card(UiState &ui) {
    if (!ui.card_open)
        return "no contact card is open";
    sosip::Contact c = card_from_dom(ui);
    std::string error;
    std::uint64_t key = ui.card_key;
    const bool ok = key == 0 ? ui.contacts.add(c, key, error) : ui.contacts.update(key, c, error);
    if (!ok) {
        set_card_error(ui, error);
        return error;
    }
    close_card(ui);
    ui.contacts_dirty = true;
    ui.history_dirty = true;
    ui.contacts_selected = key;
    if (const sosip::Contact *saved = contact_at(ui, key))
        add_log(ui, "Contact saved: " + sosip::contact_display_name(*saved));
    return {};
}

std::string contact_edit(UiState &ui, std::uint64_t key) {
    const sosip::Contact *c = contact_at(ui, key);
    if (!c)
        return "the contact no longer exists";
    set_contact_selected(ui, key);
    open_card(ui, key, *c);
    return {};
}

void contact_new(UiState &ui) { open_card(ui, 0, sosip::Contact{}); }

// A click on one of the contact menu's items; the menu knows its row.
void contact_menu_item(UiState &ui, const std::string &id) {
    const std::uint64_t key = ui.contact_menu_key;
    if (id == kIdCMenuDelete && !ui.contact_menu_delete_armed) {
        ui.contact_menu_delete_armed = true;
        set_text(ui, kIdCMenuDelete, kCMenuDeleteConfirm);
        set_class(ui, kIdCMenuDelete, "armed", true);
        return;
    }
    const sosip::Contact *c = contact_at(ui, key);
    if ((id == kIdCMenuCall || id == kIdCMenuCopy) && c && c->number.empty())
        return; // disabled for a contact without a number; the menu stays open
    close_contact_menu(ui);
    if (id == kIdCMenuCall)
        show_action_error(ui, "call", contact_call(ui, key));
    else if (id == kIdCMenuCopy)
        show_action_error(ui, "copy the number", contact_copy(ui, key));
    else if (id == kIdCMenuEdit)
        show_action_error(ui, "edit the contact", contact_edit(ui, key));
    else if (id == kIdCMenuDelete)
        show_action_error(ui, "delete the contact", contact_delete(ui, key));
}

// Rebuild the contact rows from the store and the search text.
void rebuild_contacts(UiState &ui) {
    ui.contacts_dirty = false;
    ui.contacts_visible.clear();
    for (const auto &c : ui.contacts.contacts)
        if (sosip::contact_matches(c, ui.contacts_query))
            ui.contacts_visible.push_back(c.key);
    if (ui.contacts_selected != 0 && ui.contacts.find(ui.contacts_selected) < 0)
        ui.contacts_selected = 0;
    if (ui.contact_menu_key != 0 && ui.contacts.find(ui.contact_menu_key) < 0)
        close_contact_menu(ui);

    if (auto *list = by_id(ui, kIdContactList)) {
        remove_children(list);
        for (const std::uint64_t key : ui.contacts_visible) {
            const sosip::Contact &c = *contact_at(ui, key);
            auto row = ui.doc->CreateElement("div");
            row->SetId(contact_row_id(key));
            row->SetClass("contact-row", true);
            row->SetClass("starred", c.starred);
            row->SetClass("selected", key == ui.contacts_selected);
            const std::string name = sosip::contact_display_name(c);
            // Letters of the name; a person icon when it has none (never a digit).
            const std::string letters = sosip::avatar_letters(c.name);
            row->SetInnerRML(
                std::string("<div class=\"avatar") + (letters.empty() ? " noletter" : "") + "\">" +
                escape_text(letters) +
                "</div><div class=\"hist-main\"><div class=\"hist-name\">" + escape_text(name) +
                "</div><div class=\"hist-number\">" +
                escape_text(c.number.empty() ? std::string("no number") : c.number) +
                "</div></div><div class=\"contact-star\"></div>");
            row->AddEventListener(kEventClick, ui.listener);
            row->AddEventListener(kEventDblClick, ui.listener);
            row->AddEventListener(kEventMouseDown, ui.listener);
            list->AppendChild(std::move(row));
        }
    }
    const std::size_t total = ui.contacts.contacts.size();
    const std::size_t shown = ui.contacts_visible.size();
    set_text(ui, kIdContactCount, ui.contacts_query.empty()
                                      ? std::to_string(total)
                                      : std::to_string(shown) + " of " + std::to_string(total));
    set_class(ui, kIdContactList, "hidden", shown == 0);
    set_class(ui, kIdContactEmpty, "shown", shown == 0);
    set_text(ui, kIdContactEmpty, total == 0 ? "No contacts yet: + New adds one"
                                             : "Nothing matches the search");
    set_class(ui, kIdContactSearchClear, "shown", !ui.contacts_query.empty());
    ui.pending_layout_dirty = 2;
}

// ---- Accounts ----------------------------------------------------------------

constexpr const char *kAMenuDeleteLabel = "Delete";
constexpr const char *kAMenuDeleteConfirm = "Click again to delete";

std::string upper(std::string s) {
    for (char &c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// "alice@sip.example.com:5060 · UDP"
std::string account_line(const sosip::Account &a) {
    return a.login + "@" + a.server + ":" + std::to_string(a.port) + " \xc2\xb7 " + upper(a.transport);
}

int account_index_by_id(const UiState &ui, const std::string &id) {
    if (id.empty())
        return -1;
    for (std::size_t i = 0; i < ui.store.accounts.size(); ++i)
        if (ui.store.accounts[i].id == id)
            return static_cast<int>(i);
    return -1;
}

const sosip::Account *account_at(UiState &ui, int index) {
    return index >= 0 && static_cast<std::size_t>(index) < ui.store.accounts.size()
               ? &ui.store.accounts[static_cast<std::size_t>(index)]
               : nullptr;
}

// Registration of the active account: a dot class and a short text.
std::pair<const char *, std::string> registration_state(const UiState &ui) {
    if (!ui.engine_running)
        return {"offline", "Engine stopped"};
    if (ui.registered)
        return {"online", "Registered"};
    if (ui.registering)
        return {"registering", "Registering..."};
    return {"offline", ui.status_text.empty() ? "Not registered" : "Failed: " + ui.status_text};
}

// Reload the file (another copy may have changed it) and keep the active
// account by id: indices can move.
bool reload_accounts(UiState &ui, std::string &error) {
    const sosip::Account *active = selected_account(ui);
    const std::string active_id = active ? active->id : std::string();
    if (!ui.store.load(error))
        return false;
    log_store_warnings(ui);
    ui.selected_account = account_index_by_id(ui, active_id);
    return true;
}

void close_account_menu(UiState &ui) {
    ui.account_menu_index = -1;
    ui.account_menu_delete_armed = false;
    set_display(ui, kIdAccountMenu, false);
}

void place_account_menu(UiState &ui) {
    place_menu(ui, kIdAccountMenu, account_row_id(ui.account_menu_index), ui.account_menu_x,
               ui.account_menu_y);
}

void open_account_menu(UiState &ui, int index, float x, float y) {
    const sosip::Account *a = account_at(ui, index);
    if (!a)
        return;
    close_popup(ui);
    close_history_menu(ui);
    close_contact_menu(ui);
    ui.account_menu_index = index;
    ui.account_menu_delete_armed = false;
    ui.account_menu_x = x;
    ui.account_menu_y = y;
    set_text(ui, kIdAMenuTitle, a->login + "@" + a->server);
    set_text(ui, kIdAMenuDelete, kAMenuDeleteLabel);
    set_class(ui, kIdAMenuDelete, "armed", false);
    set_class(ui, kIdAMenuUse, "disabled", index == ui.selected_account);
    place_account_menu(ui);
    set_display(ui, kIdAccountMenu, true);
}

void set_acard_error(UiState &ui, const std::string &error) {
    ui.acard_error = error;
    set_text(ui, kIdACardError, error);
}

void close_account_card(UiState &ui) {
    set_input_value(ui, kIdFormPassword, ""); // the password never stays in the DOM
    ui.acard_open = false;
    ui.acard_index = -1;
    set_acard_error(ui, "");
    set_display(ui, kIdAccountCard, false);
}

// index -1 = a new account; else the card starts from the stored one (the
// password field stays empty: empty on OK keeps the stored password).
void open_account_card(UiState &ui, int index) {
    close_popup(ui);
    close_history_menu(ui);
    close_contact_menu(ui);
    close_account_menu(ui);
    sosip::Account defaults;
    const sosip::Account &a = account_at(ui, index) ? *account_at(ui, index) : defaults;
    set_input_value(ui, kIdFormDisplayName, a.display_name);
    set_input_value(ui, kIdFormLogin, a.login);
    set_input_value(ui, kIdFormServer, a.server);
    set_input_value(ui, kIdFormPort, std::to_string(a.port));
    set_input_value(ui, kIdFormAuthUser, index >= 0 ? a.auth_user : std::string());
    set_input_value(ui, kIdFormRegint, std::to_string(a.regint));
    set_input_value(ui, kIdFormPassword, "");
    if (auto *el = by_id(ui, kIdFormPassword))
        el->SetAttribute("placeholder", index >= 0 ? "empty = keep the stored password" : "required");
    ui.form_transport = a.transport == "tcp" ? TransportKind::Tcp : TransportKind::Udp;
    set_text(ui, kIdACardTitle, index >= 0 ? "Edit account" : "New account");
    set_acard_error(ui, "");
    ui.acard_open = true;
    ui.acard_index = index;
    set_display(ui, kIdAccountCard, true);
    if (auto *el = by_id(ui, kIdFormDisplayName))
        el->Focus();
}

// A whole decimal number, else false.
bool parse_number(const std::string &text, int &out) {
    if (text.empty() || text.size() > 9)
        return false;
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9')
            return false;
        value = value * 10 + (c - '0');
    }
    out = value;
    return true;
}

std::string trimmed(const std::string &s) {
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    return s.substr(b, e - b);
}

// OK on the account card: validate, store, and (re)register when it is the
// active account or a new one. Failures stay on the card.
std::string submit_account_card(UiState &ui) {
    if (!ui.acard_open)
        return "no account card is open";
    const bool editing = ui.acard_index >= 0;
    const sosip::Account *stored = editing ? account_at(ui, ui.acard_index) : nullptr;
    if (editing && !stored) {
        set_acard_error(ui, "the account no longer exists");
        return ui.acard_error;
    }
    sosip::Account account = stored ? *stored : sosip::Account{};
    account.display_name = trimmed(input_value(ui, kIdFormDisplayName));
    account.login = trimmed(input_value(ui, kIdFormLogin));
    account.server = trimmed(input_value(ui, kIdFormServer));
    account.auth_user = trimmed(input_value(ui, kIdFormAuthUser));
    account.transport = ui.form_transport == TransportKind::Tcp ? "tcp" : "udp";
    if (!parse_number(trimmed(input_value(ui, kIdFormPort)), account.port)) {
        set_acard_error(ui, "Port must be a number (1-65535)");
        return ui.acard_error;
    }
    if (!parse_number(trimmed(input_value(ui, kIdFormRegint)), account.regint)) {
        set_acard_error(ui, "Regint must be a number of seconds (60-3600)");
        return ui.acard_error;
    }
    std::string password = input_value(ui, kIdFormPassword);
    if (password.empty() && stored && sosip::password_needed_again(*stored, account)) {
        set_acard_error(ui, "The server or port changed: enter the password again");
        return ui.acard_error;
    }
    if (!password.empty() || !editing)
        account.password = std::move(password);
    if (account.password.size() > 255) {
        set_acard_error(ui, "Password is too long (at most 255 characters)");
        return ui.acard_error;
    }
    if (!editing)
        account.id = sosip::generate_account_id(); // validate_account needs one
    const std::string id = account.id;
    std::string error;
    if (!sosip::validate_account(account, error)) {
        set_acard_error(ui, error);
        return error;
    }
    if (!reload_accounts(ui, error)) {
        set_acard_error(ui, "Failed to load accounts: " + error);
        return ui.acard_error;
    }
    const bool ok = editing ? ui.store.update(account, error) : ui.store.add(account, error);
    if (!ok) {
        set_acard_error(ui, "Failed to save accounts: " + error);
        return ui.acard_error;
    }
    close_account_card(ui);
    ui.accounts_shown.clear();
    add_log(ui, std::string(editing ? "Account saved: " : "Account added: ") + account.login + "@" +
                    account.server);
    const int index = account_index_by_id(ui, id);
    if (!editing || index == ui.selected_account) {
        // A new account becomes the active one; an edited active one registers again.
        if (const std::string why = select_account_index(ui, index); !why.empty())
            add_log(ui, "Saved, not registered now: " + why);
    }
    return {};
}

std::string use_account(UiState &ui, int index) {
    if (!account_at(ui, index))
        return "no account at index " + std::to_string(index);
    if (index == ui.selected_account && (ui.registered || ui.registering))
        return {}; // already the active one
    return select_account_index(ui, index);
}

std::string delete_account(UiState &ui, int index) {
    const sosip::Account *a = account_at(ui, index);
    if (!a)
        return "no account at index " + std::to_string(index);
    const bool was_active = index == ui.selected_account;
    if (was_active && call_active(ui))
        return "the active account cannot be deleted during a call";
    const std::string id = a->id;
    const std::string label = a->login + "@" + a->server;
    const sosip::Account *active = selected_account(ui);
    const std::string active_id = active ? active->id : std::string();
    std::string error;
    if (!reload_accounts(ui, error))
        return "failed to load accounts: " + error;
    if (!ui.store.remove(id, error)) // remove() saves
        return "failed to delete the account: " + error;
    add_log(ui, "Account deleted: " + label);
    ui.accounts_shown.clear();
    if (!was_active) {
        ui.selected_account = account_index_by_id(ui, active_id);
        return {};
    }
    ui.selected_account = -1;
    ui.registered = false;
    ui.registering = false;
    ui.status_text.clear();
    if (!ui.store.accounts.empty()) {
        // Never leave the window without an account while one exists.
        if (const std::string why = select_account_index(ui, 0); !why.empty())
            add_log(ui, "Next account not selected: " + why);
        return {};
    }
    auto command = make_command(sosip::EngineCommandType::SelectAccount); // empty id: drop the UA
    if (!send(ui, std::move(command)))
        add_log(ui, std::string("Account not deselected: ") + kEngineDown);
    ui.settings.settings.active_account.clear();
    save_settings(ui);
    return {};
}

void account_menu_item(UiState &ui, const std::string &id) {
    const int index = ui.account_menu_index;
    if (id == kIdAMenuDelete && !ui.account_menu_delete_armed) {
        ui.account_menu_delete_armed = true;
        set_text(ui, kIdAMenuDelete, kAMenuDeleteConfirm);
        set_class(ui, kIdAMenuDelete, "armed", true);
        return;
    }
    if (id == kIdAMenuUse && index == ui.selected_account)
        return; // already active: the item is disabled
    close_account_menu(ui);
    if (id == kIdAMenuUse)
        show_action_error(ui, "use the account", use_account(ui, index));
    else if (id == kIdAMenuEdit)
        open_account_card(ui, index);
    else if (id == kIdAMenuDelete)
        show_action_error(ui, "delete the account", delete_account(ui, index));
}

// Rebuild the rows when what they show changed (accounts, the active one,
// its registration).
void refresh_accounts(UiState &ui) {
    const auto [dot, status] = registration_state(ui);
    std::string shown = std::to_string(ui.selected_account) + "|" + dot + "|" + status;
    for (const auto &a : ui.store.accounts)
        shown += "|" + a.id + "," + account_label(a) + "," + account_line(a);
    if (shown == ui.accounts_shown)
        return;
    ui.accounts_shown = shown;
    if (ui.account_menu_index >= static_cast<int>(ui.store.accounts.size()))
        close_account_menu(ui);
    if (auto *list = by_id(ui, kIdAccountList)) {
        remove_children(list);
        for (std::size_t i = 0; i < ui.store.accounts.size(); ++i) {
            const sosip::Account &a = ui.store.accounts[i];
            const bool active = static_cast<int>(i) == ui.selected_account;
            auto row = ui.doc->CreateElement("div");
            row->SetId(account_row_id(static_cast<int>(i)));
            row->SetClass("acct-item", true);
            row->SetClass("active", active);
            std::string rml = std::string("<div class=\"acct-dot") + (active ? std::string(" ") + dot : "") +
                              "\"></div><div class=\"hist-main\"><div class=\"hist-name\">" +
                              escape_text(account_label(a)) + "</div><div class=\"hist-number\">" +
                              escape_text(account_line(a)) + "</div>";
            if (active)
                rml += std::string("<div class=\"acct-status ") + dot + "\">" + escape_text(status) + "</div>";
            rml += "</div>";
            if (active)
                rml += "<div class=\"acct-badge\">ACTIVE</div>";
            row->SetInnerRML(rml);
            row->AddEventListener(kEventClick, ui.listener);
            row->AddEventListener(kEventMouseDown, ui.listener);
            list->AppendChild(std::move(row));
        }
    }
    set_class(ui, kIdAccountList, "hidden", ui.store.accounts.empty());
    set_class(ui, kIdAccountEmpty, "shown", ui.store.accounts.empty());
    ui.pending_layout_dirty = 2;
}

// ---- In-app MCP server (Settings tab) -------------------------------------

std::string mcp_url(int port) { return "http://127.0.0.1:" + std::to_string(port) + "/mcp"; }

// A token exists whenever one is required (made on first use).
void ensure_mcp_token(UiState &ui) {
    auto &s = ui.settings.settings;
    if (s.mcp_require_token && s.mcp_token.empty())
        s.mcp_token = mcp_make_token();
}

// Port or on/off changed: (re)start or stop on a following frame, when no
// MCP request is being answered, so a tool that changes the server gets its
// own answer first.
void schedule_mcp_apply(UiState &ui) { ui.mcp.apply_pending = true; }

void apply_mcp_now(UiState &ui) {
    ui.mcp.apply_pending = false;
    const bool was_running = ui.mcp.running;
    mcp_server_stop();
    const auto &s = ui.settings.settings;
    if (!s.mcp_enabled) {
        if (ui.mcp.running)
            add_log(ui, "MCP server stopped");
        ui.mcp.running = false;
        ui.mcp.status = "Stopped";
        return;
    }
    ensure_mcp_token(ui);
    std::string error;
    McpListenConfig config;
    config.port = s.mcp_port;
    config.require_token = s.mcp_require_token;
    config.token = s.mcp_token;
    if (mcp_server_start(config, error)) {
        ui.mcp.running = true;
        ui.mcp.status = "Running";
        add_log(ui, (was_running ? "MCP server restarted: " : "MCP server started: ") + mcp_url(s.mcp_port));
    } else {
        ui.mcp.running = false;
        ui.mcp.status = "Error: " + error;
        add_log(ui, (was_running ? "MCP server restart failed: " : "MCP server not started: ") + error);
    }
}

// The token settings apply to the next request without a restart.
void push_mcp_auth(UiState &ui) {
    const auto &s = ui.settings.settings;
    mcp_server_set_auth(s.mcp_require_token, s.mcp_token);
}

void set_mcp_enabled(UiState &ui, bool on) {
    if (ui.settings.settings.mcp_enabled == on)
        return;
    ui.settings.settings.mcp_enabled = on;
    ensure_mcp_token(ui);
    save_settings(ui);
    schedule_mcp_apply(ui);
}

std::string set_mcp_port(UiState &ui, int port) {
    if (port < sosip::kMcpPortMin || port > sosip::kMcpPortMax)
        return "port must be " + std::to_string(sosip::kMcpPortMin) + "-" + std::to_string(sosip::kMcpPortMax);
    if (ui.settings.settings.mcp_port != port) {
        ui.settings.settings.mcp_port = port;
        save_settings(ui);
    }
    schedule_mcp_apply(ui); // Apply also restarts on the same port
    return {};
}

void set_mcp_require_token(UiState &ui, bool on) {
    if (ui.settings.settings.mcp_require_token == on)
        return;
    ui.settings.settings.mcp_require_token = on;
    ensure_mcp_token(ui);
    save_settings(ui);
    push_mcp_auth(ui);
    add_log(ui, on ? "MCP server: a bearer token is now required" : "MCP server: no token needed (127.0.0.1 only)");
}

std::string regenerate_mcp_token(UiState &ui) {
    const std::string token = mcp_make_token();
    if (token.empty())
        return "no random token (BCryptGenRandom failed)";
    ui.settings.settings.mcp_token = token;
    save_settings(ui);
    push_mcp_auth(ui);
    add_log(ui, "MCP server: new token; the old one no longer works");
    return {};
}

std::string copy_text(UiState &ui, const std::string &text) {
    Rml::SystemInterface *system = Rml::GetSystemInterface();
    if (!system)
        return "no clipboard";
    system->SetClipboardText(text);
    (void)ui;
    return {};
}

void mark_copied(UiState &ui, const char *id) {
    ui.mcp.copied_id = id;
    ui.mcp.copied_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
}

// The port field: applied on Enter and when it loses focus, if changed and
// valid; a refused value stays, red, with the reason in the row's hint.
void commit_mcp_port(UiState &ui) {
    const std::string text = trimmed(input_value(ui, kIdMcpPort));
    int port = 0;
    if (!parse_number(text, port) || port < sosip::kMcpPortMin || port > sosip::kMcpPortMax) {
        ui.mcp.port_invalid = true;
        return;
    }
    ui.mcp.port_invalid = false;
    if (port != ui.settings.settings.mcp_port || ui.mcp.status.rfind("Error", 0) == 0)
        (void)set_mcp_port(ui, port); // a busy port is tried again even when unchanged
}

// Escape in the port field: back to the port in use.
void restore_mcp_port(UiState &ui) {
    ui.mcp.port_invalid = false;
    set_input_value(ui, kIdMcpPort, std::to_string(ui.settings.settings.mcp_port));
}

void mcp_ui_event(UiState &ui, const std::string &id, const std::string &type) {
    auto &s = ui.settings.settings;
    if (type == kEventChange && id == kIdMcpEnabled) {
        if (!ui.mcp.syncing)
            set_mcp_enabled(ui, by_id(ui, kIdMcpEnabled)->HasAttribute("checked"));
        return;
    }
    if (type == kEventChange && id == kIdMcpRequireToken) {
        if (!ui.mcp.syncing)
            set_mcp_require_token(ui, by_id(ui, kIdMcpRequireToken)->HasAttribute("checked"));
        return;
    }
    if (type == kEventBlur && id == kIdMcpPort) {
        commit_mcp_port(ui);
        return;
    }
    if (type != kEventClick)
        return;
    if (id == kIdMcpRestart) {
        if (!s.mcp_enabled)
            add_log(ui, "MCP server is off: switch it on to start it");
        else
            schedule_mcp_apply(ui);
    } else if (id == kIdMcpAddressCopy) {
        if (copy_text(ui, mcp_url(s.mcp_port)).empty()) {
            mark_copied(ui, kIdMcpAddressCopy);
            add_log(ui, "MCP address copied: " + mcp_url(s.mcp_port));
        }
    } else if (id == kIdMcpTokenShow) {
        ui.mcp.token_shown = !ui.mcp.token_shown;
    } else if (id == kIdMcpTokenCopy) {
        if (copy_text(ui, s.mcp_token).empty()) {
            mark_copied(ui, kIdMcpTokenCopy);
            add_log(ui, "MCP token copied to the clipboard");
        }
    } else if (id == kIdMcpTokenNew) {
        const auto now = std::chrono::steady_clock::now();
        if (now < ui.mcp.regenerate_armed_until) {
            ui.mcp.regenerate_armed_until = {};
            show_action_error(ui, "make a new token", regenerate_mcp_token(ui));
        } else {
            ui.mcp.regenerate_armed_until = now + std::chrono::seconds(3);
            add_log(ui, "Click the regenerate icon again within 3 s: connected clients will need the new token");
        }
    } else if (id == kIdMcpCopyConfig) {
        if (!s.mcp_enabled) {
            add_log(ui, "MCP server is off: switch it on first");
            return;
        }
        ensure_mcp_token(ui);
        if (copy_text(ui, sosip::mcp::client_config_line(s.mcp_port, s.mcp_require_token, s.mcp_token)).empty())
            add_log(ui, "MCP client config copied to the clipboard (claude mcp add ...)");
    }
}

// A fixed short mask: a screenshot never shows the token unless Show is
// on, and then only its ends (Copy copies all of it).
std::string token_text(const std::string &token, bool shown) {
    if (token.empty())
        return "(none yet)";
    if (shown)
        return token.size() > 16 ? token.substr(0, 8) + "\xe2\x80\xa6" + token.substr(token.size() - 8) : token;
    std::string out;
    for (int i = 0; i < 12; ++i)
        out += "\xe2\x80\xa2"; // bullet
    return out;
}

void refresh_mcp(UiState &ui) {
    const auto &s = ui.settings.settings;
    const auto now = std::chrono::steady_clock::now();
    ui.mcp.syncing = true;
    for (const auto &[id, on] : {std::pair{kIdMcpEnabled, s.mcp_enabled}, std::pair{kIdMcpRequireToken, s.mcp_require_token}}) {
        if (auto *el = by_id(ui, id); el && el->HasAttribute("checked") != on) {
            if (on)
                el->SetAttribute("checked", "");
            else
                el->RemoveAttribute("checked");
        }
    }
    ui.mcp.syncing = false;
    const bool error = ui.mcp.status.rfind("Error", 0) == 0;
    // The port row only to fix the port: it stopped the server, the field
    // holds a refused value, or the port is not the default and may need
    // putting back.
    set_class(ui, kIdMcpPortRow, "shown",
              error || ui.mcp.port_invalid || s.mcp_port != sosip::Settings{}.mcp_port);
    if (auto *el = by_id(ui, kIdMcpPort); el && ui.doc->GetFocusLeafNode() != el && !ui.mcp.port_invalid &&
                                          input_value(ui, kIdMcpPort) != std::to_string(s.mcp_port))
        set_input_value(ui, kIdMcpPort, std::to_string(s.mcp_port));
    set_class(ui, kIdMcpPort, "invalid", ui.mcp.port_invalid);
    set_text(ui, kIdMcpPortHint, ui.mcp.port_invalid ? "Use a number 1024-65535 (Esc: undo)"
                                 : s.mcp_port != sosip::Settings{}.mcp_port ? "1024-65535 (default 8765)"
                                                                            : "1024-65535");
    set_class(ui, kIdMcpPortHint, "error", ui.mcp.port_invalid);
    std::string status = ui.mcp.status.empty() ? std::string("Stopped") : ui.mcp.status;
    if (error)
        status = status.substr(7); // "Error: port 8765 is in use ..." -> the reason itself
    set_text(ui, kIdMcpStatus, status);
    set_one_class(ui, kIdMcpDot, {"running", "stopped", "error"},
                  ui.mcp.running ? "running" : error ? "error" : "stopped");
    set_class(ui, kIdMcpStatus, "error", error);
    set_text(ui, kIdMcpAddress, mcp_url(s.mcp_port));
    set_class(ui, kIdMcpAddressBox, "muted", !s.mcp_enabled);
    for (const char *id : {kIdMcpRestart, kIdMcpCopyConfig})
        set_class(ui, id, "disabled", !s.mcp_enabled);
    set_class(ui, kIdMcpTokenRow, "shown", s.mcp_require_token);
    set_text(ui, kIdMcpToken, token_text(s.mcp_token, ui.mcp.token_shown));
    set_class(ui, kIdMcpTokenShow, "on", ui.mcp.token_shown);
    const bool copied = now < ui.mcp.copied_until;
    set_class(ui, kIdMcpAddressCopy, "done", copied && ui.mcp.copied_id == kIdMcpAddressCopy);
    set_class(ui, kIdMcpTokenCopy, "done", copied && ui.mcp.copied_id == kIdMcpTokenCopy);
    set_class(ui, kIdMcpTokenNew, "armed", now < ui.mcp.regenerate_armed_until);
}

// ---- History ---------------------------------------------------------------

constexpr const char *kMenuClearLabel = "Clear history";
constexpr const char *kMenuClearConfirm = "Click again to clear all";
constexpr const char *kMenuDeleteRecLabel = "Delete recording";
constexpr const char *kMenuDeleteRecConfirm = "Click again to delete";
constexpr const char *kCallGone = "the call is no longer in the history";

const sosip::HistoryEntry *history_entry(UiState &ui, std::uint64_t key) {
    const int i = ui.history.find(key);
    return i < 0 ? nullptr : &ui.history.entries[static_cast<std::size_t>(i)];
}

// The contact whose number matches the entry's, or null.
const sosip::Contact *entry_contact(UiState &ui, const sosip::HistoryEntry &e) {
    return sosip::find_contact_by_number(ui.contacts.contacts, e.number, account_server(ui));
}

// The contact's name when the number is in the address book, else the
// name the peer sent, else the number.
std::string entry_title(UiState &ui, const sosip::HistoryEntry &e) {
    if (const sosip::Contact *c = entry_contact(ui, e))
        return sosip::contact_display_name(*c);
    return e.name.empty() ? e.number : e.name;
}

// Second line under the title: the number when a name is shown, else what
// happened ("Outgoing", or the error of a failed call).
std::string entry_subtitle(UiState &ui, const sosip::HistoryEntry &e) {
    if (!e.name.empty() || entry_contact(ui, e))
        return e.number;
    if (!e.error.empty())
        return e.error;
    switch (e.kind) {
    case sosip::CallKind::Incoming: return "Incoming";
    case sosip::CallKind::Outgoing: return "Outgoing";
    case sosip::CallKind::Missed: return "Missed call";
    }
    return {};
}

// "14:05" today, "22 Dec 14:05" this year, else "22 Dec 2024" (local time).
std::string format_call_time(long long time) {
    const std::time_t t = static_cast<std::time_t>(time);
    const std::time_t now = std::time(nullptr);
    std::tm local{}, today{};
    if (localtime_s(&local, &t) != 0 || localtime_s(&today, &now) != 0)
        return {};
    const char *format = "%d %b %Y";
    if (local.tm_year == today.tm_year)
        format = local.tm_yday == today.tm_yday ? "%H:%M" : "%d %b %H:%M";
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), format, &local);
    return buffer;
}

// Duration of an answered call, else the result ("Missed", "Failed", ...).
std::string entry_result_text(const sosip::HistoryEntry &e) {
    if (e.result == sosip::CallResult::Answered)
        return sosip::format_duration(e.duration);
    return sosip::call_result_label(e.result);
}

void set_history_selected(UiState &ui, std::uint64_t key) {
    move_selection(ui, ui.history_selected, key, history_row_id);
}

void close_history_menu(UiState &ui) {
    ui.history_menu_key = 0;
    ui.history_menu_clear_armed = false;
    ui.history_menu_rec_armed = false;
    set_display(ui, kIdHistoryMenu, false);
}

void place_history_menu(UiState &ui) {
    place_menu(ui, kIdHistoryMenu, history_row_id(ui.history_menu_key), ui.history_menu_x,
               ui.history_menu_y);
}

// x, y: the cursor in context pixels; negative = next to the row.
void open_history_menu(UiState &ui, std::uint64_t key, float x, float y) {
    const sosip::HistoryEntry *e = history_entry(ui, key);
    if (!e)
        return;
    close_popup(ui);
    close_contact_menu(ui);
    set_history_selected(ui, key);
    ui.history_menu_key = key;
    ui.history_menu_clear_armed = false;
    ui.history_menu_x = x;
    ui.history_menu_y = y;
    set_text(ui, kIdMenuTitle, e->number.empty() ? entry_title(ui, *e) : e->number);
    set_text(ui, kIdMenuClear, kMenuClearLabel);
    set_class(ui, kIdMenuClear, "armed", false);
    // A number already in the address book opens its card for editing.
    set_text(ui, kIdMenuAddContact, entry_contact(ui, *e) ? "Edit contact" : "Add to contacts");
    ui.history_menu_rec_armed = false;
    std::error_code ec;
    const bool there = !e->recording.empty() && std::filesystem::exists(sosip::path_from_utf8(e->recording), ec);
    for (const char *id : {kIdMenuRecSep, kIdMenuPlay, kIdMenuShowRec, kIdMenuDeleteRec})
        set_class(ui, id, "hidden", e->recording.empty());
    set_text(ui, kIdMenuPlay, there ? "Play recording" : "Recording not found");
    set_class(ui, kIdMenuPlay, "disabled", !there);
    set_class(ui, kIdMenuShowRec, "disabled", !there);
    set_text(ui, kIdMenuDeleteRec, there ? kMenuDeleteRecLabel : "Forget recording");
    set_class(ui, kIdMenuDeleteRec, "armed", false);
    place_history_menu(ui);
    set_display(ui, kIdHistoryMenu, true);
}

std::string history_select(UiState &ui, std::uint64_t key) {
    const sosip::HistoryEntry *e = history_entry(ui, key);
    if (!e)
        return kCallGone;
    set_history_selected(ui, key);
    put_in_dialer(ui, e->number);
    return {};
}

std::string history_call(UiState &ui, std::uint64_t key) {
    const sosip::HistoryEntry *e = history_entry(ui, key);
    if (!e)
        return kCallGone;
    set_history_selected(ui, key);
    return call_number(ui, e->number);
}

std::string history_copy(UiState &ui, std::uint64_t key) {
    const sosip::HistoryEntry *e = history_entry(ui, key);
    return e ? copy_number(ui, e->number) : kCallGone;
}

// "Add to contacts": the card, filled from the call; the existing contact's
// card when the number is already in the address book.
std::string history_add_contact(UiState &ui, std::uint64_t key) {
    const sosip::HistoryEntry *e = history_entry(ui, key);
    if (!e)
        return kCallGone;
    if (const sosip::Contact *c = entry_contact(ui, *e)) {
        open_card(ui, c->key, *c);
        return {};
    }
    sosip::Contact prefill;
    prefill.name = e->name;
    prefill.number = e->number;
    open_card(ui, 0, prefill);
    return {};
}

// job: PlayFile, ShowFile or RecycleFile. A file that is already gone can
// still be "deleted": the call then forgets it.
std::string history_recording(UiState &ui, std::uint64_t key, sosip::ShellJob job) {
    const sosip::HistoryEntry *e = history_entry(ui, key);
    if (!e)
        return kCallGone;
    if (e->recording.empty())
        return "this call was not recorded";
    std::error_code ec;
    if (std::filesystem::exists(sosip::path_from_utf8(e->recording), ec))
        return shell(ui, job, e->recording, key);
    if (job != sosip::ShellJob::RecycleFile)
        return "the recording is no longer at " + e->recording;
    std::string error;
    if (!ui.history.drop_recording(key, error))
        return error;
    ui.history_dirty = true;
    return {};
}

std::string history_delete(UiState &ui, std::uint64_t key) {
    std::string error;
    if (!ui.history.remove(key, error))
        return error;
    if (ui.history_selected == key)
        ui.history_selected = 0;
    ui.history_dirty = true;
    return {};
}

std::string history_clear(UiState &ui) {
    std::string error;
    if (!ui.history.clear(error))
        return error;
    ui.history_selected = 0;
    ui.history_dirty = true;
    add_log(ui, "Call history cleared");
    return {};
}

void set_history_query(UiState &ui, const std::string &query) {
    if (ui.history_query == query)
        return;
    ui.history_query = query;
    ui.history_dirty = true;
}

// A click on one of the menu's items; the menu knows its row.
void history_menu_item(UiState &ui, const std::string &id) {
    const std::uint64_t key = ui.history_menu_key;
    if (id == kIdMenuClear && !ui.history_menu_clear_armed) {
        ui.history_menu_clear_armed = true;
        set_text(ui, kIdMenuClear, kMenuClearConfirm);
        set_class(ui, kIdMenuClear, "armed", true);
        return;
    }
    if (const sosip::HistoryEntry *e = history_entry(ui, key); id == kIdMenuPlay || id == kIdMenuShowRec) {
        std::error_code ec;
        if (!e || !std::filesystem::exists(sosip::path_from_utf8(e->recording), ec))
            return; // shown as disabled
    }
    if (id == kIdMenuDeleteRec && !ui.history_menu_rec_armed) {
        ui.history_menu_rec_armed = true;
        set_text(ui, kIdMenuDeleteRec, kMenuDeleteRecConfirm);
        set_class(ui, kIdMenuDeleteRec, "armed", true);
        return;
    }
    close_history_menu(ui);
    if (id == kIdMenuCall)
        show_action_error(ui, "call", history_call(ui, key));
    else if (id == kIdMenuCopy)
        show_action_error(ui, "copy the number", history_copy(ui, key));
    else if (id == kIdMenuAddContact)
        show_action_error(ui, "add the contact", history_add_contact(ui, key));
    else if (id == kIdMenuPlay)
        show_action_error(ui, "play the recording", history_recording(ui, key, sosip::ShellJob::PlayFile));
    else if (id == kIdMenuShowRec)
        show_action_error(ui, "show the recording", history_recording(ui, key, sosip::ShellJob::ShowFile));
    else if (id == kIdMenuDeleteRec)
        show_action_error(ui, "delete the recording", history_recording(ui, key, sosip::ShellJob::RecycleFile));
    else if (id == kIdMenuDelete)
        show_action_error(ui, "delete the call", history_delete(ui, key));
    else if (id == kIdMenuClear)
        show_action_error(ui, "clear the history", history_clear(ui));
}

// Rebuild the rows from the store and the search text.
void rebuild_history(UiState &ui) {
    ui.history_dirty = false;
    ui.history_visible.clear();
    for (const auto &e : ui.history.entries) {
        // The search also finds a call by the name of its contact.
        bool match = sosip::history_matches(e, ui.history_query);
        if (const sosip::Contact *c = entry_contact(ui, e); !match && c) {
            sosip::HistoryEntry by_name;
            by_name.name = sosip::contact_display_name(*c);
            match = sosip::history_matches(by_name, ui.history_query);
        }
        if (match)
            ui.history_visible.push_back(e.key);
    }
    if (ui.history_selected != 0 && ui.history.find(ui.history_selected) < 0)
        ui.history_selected = 0;
    if (ui.history_menu_key != 0 && ui.history.find(ui.history_menu_key) < 0)
        close_history_menu(ui);

    if (auto *list = by_id(ui, kIdHistoryList)) {
        remove_children(list);
        for (const std::uint64_t key : ui.history_visible) {
            const sosip::HistoryEntry &e = *history_entry(ui, key);
            auto row = ui.doc->CreateElement("div");
            row->SetId(history_row_id(key));
            row->SetClass("hist-row", true);
            row->SetClass(sosip::call_kind_name(e.kind), true);
            row->SetClass("contact", entry_contact(ui, e) != nullptr);
            row->SetClass("selected", key == ui.history_selected);
            row->SetInnerRML(
                "<div class=\"hist-icon\"></div>"
                "<div class=\"hist-main\"><div class=\"hist-name\">" + escape_text(entry_title(ui, e)) +
                "</div><div class=\"hist-number\">" + escape_text(entry_subtitle(ui, e)) +
                "</div></div>" + (e.recording.empty() ? "" : "<div class=\"hist-rec\"></div>") +
                "<div class=\"hist-meta\"><div class=\"hist-time\">" +
                escape_text(format_call_time(e.time)) + "</div><div class=\"hist-result " +
                sosip::call_result_name(e.result) + "\">" + escape_text(entry_result_text(e)) +
                "</div></div>");
            row->AddEventListener(kEventClick, ui.listener);
            row->AddEventListener(kEventDblClick, ui.listener);
            row->AddEventListener(kEventMouseDown, ui.listener);
            list->AppendChild(std::move(row));
        }
    }
    const std::size_t total = ui.history.entries.size();
    const std::size_t shown = ui.history_visible.size();
    set_text(ui, kIdHistoryCount, ui.history_query.empty()
                                      ? std::to_string(total)
                                      : std::to_string(shown) + " of " + std::to_string(total));
    // Classes, not set_display(): these are block elements, not flex boxes.
    set_class(ui, kIdHistoryList, "hidden", shown == 0);
    set_class(ui, kIdHistoryEmpty, "shown", shown == 0);
    set_text(ui, kIdHistoryEmpty, total == 0 ? "No calls yet" : "Nothing matches the search");
    set_class(ui, kIdHistorySearchClear, "shown", !ui.history_query.empty());
    ui.pending_layout_dirty = 2;
}

// ---- Event listener --------------------------------------------------------

struct UiListener : public Rml::EventListener {
    UiState *ui = nullptr;

    void ProcessEvent(Rml::Event &event) override {
        if (!ui)
            return;
        Rml::Element *current = event.GetCurrentElement();
        const std::string type = event.GetType();
        if (current == ui->doc) {
            document_event(event, type);
            return;
        }
        // The element the listener is attached to, not the innermost
        // target: a click on a child (e.g. the letters of a dial key)
        // belongs to its button.
        const std::string id = current ? current->GetId() : std::string();

        if (const std::uint64_t row = parse_history_row_id(id); row != 0) {
            history_row_event(event, type, row);
            return;
        }
        if (const std::uint64_t row = parse_contact_row_id(id); row != 0) {
            contact_row_event(event, type, row);
            return;
        }
        if (const int row = parse_account_row_id(id); row >= 0) {
            // Click: make it the active account; right button: its menu.
            if (type == kEventClick)
                show_action_error(*ui, "use the account", use_account(*ui, row));
            else if (type == kEventMouseDown &&
                     event.GetParameter<int>("button", 0) == kMouseButtonRight)
                open_account_menu(*ui, row, static_cast<float>(event.GetParameter<int>("mouse_x", 0)),
                                  static_cast<float>(event.GetParameter<int>("mouse_y", 0)));
            return;
        }
        if (id.rfind("mcp_", 0) == 0) {
            mcp_ui_event(*ui, id, type);
            return;
        }
        if (type == kEventChange && id == kIdHistorySearch) {
            set_history_query(*ui, input_value(*ui, kIdHistorySearch));
            return;
        }
        if (type == kEventChange && id == kIdContactSearch) {
            set_contacts_query(*ui, input_value(*ui, kIdContactSearch));
            return;
        }
        if (type == kEventChange && id == kIdCallSounds) {
            set_call_sounds(*ui, by_id(*ui, kIdCallSounds)->HasAttribute("checked"));
            return;
        }
        if (type == kEventChange && id == kIdHoldMusic) {
            set_hold_music(*ui, by_id(*ui, kIdHoldMusic)->HasAttribute("checked"));
            return;
        }
        if (type == kEventChange && id == kIdAutoRecord) {
            set_auto_record(*ui, by_id(*ui, kIdAutoRecord)->HasAttribute("checked"));
            return;
        }
        if (type == kEventChange && (id == kIdSpkVolume || id == kIdMicVolume)) {
            if (!ui->levels_syncing)
                slider_changed(*ui, id == kIdSpkVolume ? sosip::DeviceKind::Player : sosip::DeviceKind::Source,
                               std::atoi(input_value(*ui, id).c_str()));
            return;
        }
        if (type == kEventClick) {
            if (id == kIdTabPhone)
                ui->active_tab = Tab::Phone;
            else if (id == kIdTabHistory)
                ui->active_tab = Tab::History;
            else if (id == kIdTabContacts)
                ui->active_tab = Tab::Contacts;
            else if (id == kIdTabAccount)
                ui->active_tab = Tab::Account;
            else if (id == kIdTabLogs)
                ui->active_tab = Tab::Logs;
            else if (id == kIdAcctBtn)
                toggle_popup(*ui, Popup::Accounts);
            else if (id == kIdMicBtn)
                toggle_popup(*ui, Popup::Microphone);
            else if (id == kIdSpeakerBtn)
                toggle_popup(*ui, Popup::Speaker);
            else if (id == kIdSoundsBtn)
                toggle_popup(*ui, Popup::Sounds);
            else if (const int dial_index = parse_dial_id(id); dial_index >= 0)
                show_action_error(*ui, "dial", press_dial(*ui, dial_index));
            else if (id == kIdCallBtn)
                show_action_error(*ui, "call", do_action(*ui, "call"));
            else if (id == kIdHangupBtn)
                show_action_error(*ui, "hang up", do_action(*ui, "hangup"));
            else if (id == kIdAcceptBtn)
                show_action_error(*ui, "accept", do_action(*ui, "accept"));
            else if (id == kIdRejectBtn)
                show_action_error(*ui, "reject", do_action(*ui, "reject"));
            else if (id == kIdKeyDel)
                show_action_error(*ui, "delete", press_key(*ui, "backspace"));
            else if (id == kIdKeyPlus)
                show_action_error(*ui, "add +", press_key(*ui, "plus"));
            else if (id == kIdKeyClear)
                show_action_error(*ui, "clear", press_key(*ui, "clear"));
            else if (id == kIdTogDnd || id == kIdTogAa || id == kIdTogRec)
                show_action_error(*ui, id == kIdTogDnd ? "toggle DND" : id == kIdTogAa ? "toggle auto answer"
                                                                                       : "record",
                                  toggle(*ui, id.substr(4)));
            else if (id == kIdTogHold)
                show_action_error(*ui, "hold", do_action(*ui, "hold"));
            else if (id == kIdHoldMusicPlay)
                show_action_error(*ui, "play the melody", listen(*ui, !ui->hold_music.listening));
            else if (id == kIdHoldMusicReset)
                reset_hold_music(*ui);
            else if (id == kIdHoldMusicChange)
                show_action_error(*ui, "choose the music", pick_hold_music(*ui));
            else if (id == kIdRecFolderOpen)
                show_action_error(*ui, "open the folder",
                                  shell(*ui, sosip::ShellJob::OpenFolder, recordings_dir(*ui)));
            else if (id == kIdRecFolderChange)
                show_action_error(*ui, "choose a folder", pick_recordings_dir(*ui));
            else if (id == kIdSpkMute)
                show_action_error(*ui, "mute the speaker", toggle_level_mute(*ui, sosip::DeviceKind::Player));
            else if (id == kIdMicMute)
                show_action_error(*ui, "mute the microphone", toggle_microphone(*ui));
            else if (id == kIdTransportUdp)
                ui->form_transport = TransportKind::Udp;
            else if (id == kIdTransportTcp)
                ui->form_transport = TransportKind::Tcp;
            else if (id == kIdAccountNew)
                open_account_card(*ui, -1);
            else if (id == kIdACardOk)
                submit_account_card(*ui); // a failure stays on the card
            else if (id == kIdACardCancel)
                close_account_card(*ui);
            else if (id == kIdAMenuUse || id == kIdAMenuEdit || id == kIdAMenuDelete)
                account_menu_item(*ui, id);
            else if (id == kIdClearLogs)
                bridge_clear_logs(*ui);
            else if (id == kIdHistorySearchClear) {
                set_input_value(*ui, kIdHistorySearch, "");
                set_history_query(*ui, "");
            } else if (id == kIdMenuCall || id == kIdMenuCopy || id == kIdMenuAddContact ||
                       id == kIdMenuDelete || id == kIdMenuClear || id == kIdMenuPlay ||
                       id == kIdMenuShowRec || id == kIdMenuDeleteRec)
                history_menu_item(*ui, id);
            else if (id == kIdContactSearchClear) {
                set_input_value(*ui, kIdContactSearch, "");
                set_contacts_query(*ui, "");
            } else if (id == kIdContactNew)
                contact_new(*ui);
            else if (id == kIdCMenuCall || id == kIdCMenuCopy || id == kIdCMenuEdit ||
                     id == kIdCMenuDelete)
                contact_menu_item(*ui, id);
            else if (id == kIdCardOk)
                submit_card(*ui); // a failure stays on the card, under the fields
            else if (id == kIdCardCancel)
                close_card(*ui);
            else if (id.starts_with(kPopPrefix)) {
                Popup kind;
                int pop_index = 0;
                if (parse_pop_id(id, kind, pop_index)) {
                    if (kind == Popup::Accounts) {
                        close_popup(*ui);
                        if (const std::string why = select_account_index(*ui, pop_index); !why.empty())
                            add_log(*ui, "Cannot select the account: " + why);
                    } else if (kind == Popup::Microphone) {
                        choose_device(*ui, sosip::DeviceKind::Source, pop_index);
                    } else if (kind == Popup::Speaker) {
                        choose_device(*ui, sosip::DeviceKind::Player, pop_index);
                    } else if (kind == Popup::Sounds) {
                        close_popup(*ui);
                        choose_sounds_device(*ui, pop_index);
                    }
                }
            }
            return;
        }
        if (id != kIdNumberInput)
            return;
        if (type == kEventChange) {
            copy_to_buffer(input_value(*ui, kIdNumberInput), ui->number, sizeof(ui->number));
        } else if ((type == kEventKeyUp &&
                    event.GetParameter<int>("key_identifier", 0) == Rml::Input::KI_RETURN) ||
                   type == kEventSubmit) {
            copy_to_buffer(input_value(*ui, kIdNumberInput), ui->number, sizeof(ui->number));
            if (ui->call.can_call(std::strlen(ui->number) > 0))
                show_action_error(*ui, "call", start_call(*ui));
        }
    }

    // A history row: left click selects it and puts its number in the
    // dialer, a double click calls it, the right button opens the menu at
    // the cursor. RmlUi sends "click" for the left button only, and the
    // first click of a double click arrives before "dblclick".
    void history_row_event(Rml::Event &event, const std::string &type, std::uint64_t row) {
        if (type == kEventClick) {
            show_action_error(*ui, "select the call", history_select(*ui, row));
        } else if (type == kEventDblClick) {
            show_action_error(*ui, "call", history_call(*ui, row));
        } else if (type == kEventMouseDown &&
                   event.GetParameter<int>("button", 0) == kMouseButtonRight) {
            open_history_menu(*ui, row, static_cast<float>(event.GetParameter<int>("mouse_x", 0)),
                              static_cast<float>(event.GetParameter<int>("mouse_y", 0)));
        }
    }

    // A contact row: the same gestures as a history row.
    void contact_row_event(Rml::Event &event, const std::string &type, std::uint64_t row) {
        if (type == kEventClick) {
            show_action_error(*ui, "select the contact", contact_select(*ui, row));
        } else if (type == kEventDblClick) {
            show_action_error(*ui, "call", contact_call(*ui, row));
        } else if (type == kEventMouseDown &&
                   event.GetParameter<int>("button", 0) == kMouseButtonRight) {
            open_contact_menu(*ui, row, static_cast<float>(event.GetParameter<int>("mouse_x", 0)),
                              static_cast<float>(event.GetParameter<int>("mouse_y", 0)));
        }
    }

    // Document-level: Enter/Escape on the contact card (capture phase); close an open popup
    // or a row menu on Escape or on a click anywhere else (for a popup: but
    // the button that opened it). A right click on another row moves its
    // menu there; the row's own listener has already run when this one does.
    void document_event(Rml::Event &event, const std::string &type) {
        const int key = event.GetParameter<int>("key_identifier", 0);
        if (type == kEventKeyDown && event.GetPhase() == Rml::EventPhase::Capture) {
            // The card's keys, before the focused element sees them. Stopping
            // the event also skips the document's default action, which
            // turns Enter on a focused checkbox or button into a click.
            // The MCP port field: Enter applies, Escape restores.
            if (auto *port = by_id(*ui, kIdMcpPort); port && ui->doc->GetFocusLeafNode() == port) {
                if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER) {
                    commit_mcp_port(*ui);
                    event.StopPropagation();
                } else if (key == Rml::Input::KI_ESCAPE) {
                    restore_mcp_port(*ui);
                    port->Blur();
                    event.StopPropagation();
                }
                return;
            }
            if (!ui->card_open && !ui->acard_open)
                return;
            if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER) {
                if (ui->card_open)
                    submit_card(*ui);
                else
                    submit_account_card(*ui);
                event.StopPropagation();
            } else if (key == Rml::Input::KI_ESCAPE) {
                if (ui->card_open)
                    close_card(*ui);
                else
                    close_account_card(*ui);
                event.StopPropagation();
            }
            return;
        }
        if (type == kEventKeyDown) {
            if (key == Rml::Input::KI_ESCAPE) {
                close_popup(*ui);
                close_history_menu(*ui);
                close_contact_menu(*ui);
                close_account_menu(*ui);
            }
            return;
        }
        Rml::Element *target = event.GetTargetElement();
        if (type == kEventMouseDown) {
            const bool right = event.GetParameter<int>("button", 0) == kMouseButtonRight;
            if (ui->history_menu_key != 0 && !inside(target, {kIdHistoryMenu}) &&
                !(right && inside_row(target, parse_history_row_id)))
                close_history_menu(*ui);
            if (ui->contact_menu_key != 0 && !inside(target, {kIdContactMenu}) &&
                !(right && inside_row(target, parse_contact_row_id)))
                close_contact_menu(*ui);
            if (ui->account_menu_index >= 0 && !inside(target, {kIdAccountMenu}) &&
                !(right && inside_row(target, parse_account_row_key)))
                close_account_menu(*ui);
        }
        if (ui->open_popup == Popup::None)
            return;
        if (type == kEventClick &&
            !inside(target, {kIdAcctPopup, kIdMicPopup, kIdSpeakerPopup, kIdSoundsPopup,
                             kIdAcctBtn, kIdMicBtn, kIdSpeakerBtn, kIdSoundsBtn}))
            close_popup(*ui);
    }
};

constexpr auto kErrorShown = std::chrono::seconds(8);

void error_shown(UiState &ui) {
    ui.error_until = std::chrono::steady_clock::now() + kErrorShown;
    ui.error_number = ui.number;
}

// Length of the connected call so far, "1:05".
std::string call_time(const UiState &ui) {
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::steady_clock::now() - ui.connected_at)
                          .count();
    return std::to_string(secs / 60) + ":" + (secs % 60 < 10 ? "0" : "") + std::to_string(secs % 60);
}

const char *call_state_class(sosip::CallState state) {
    switch (state) {
    case sosip::CallState::Idle: return "idle";
    case sosip::CallState::Connecting: return "connecting";
    case sosip::CallState::IncomingRinging:
    case sosip::CallState::OutgoingRinging: return "ringing";
    case sosip::CallState::Connected: return "connected";
    case sosip::CallState::Ending: return "ending";
    case sosip::CallState::Failed: return "failed";
    }
    return "idle";
}

} // namespace

void bridge_log(UiState &ui, const std::string &line) { add_log(ui, line); }

void bridge_clear_logs(UiState &ui) {
    ui.log_lines.clear();
    ui.logs_dirty = true;
}

void bridge_report_store_load(UiState &ui, bool ok, const std::string &error) {
    if (!ok) {
        ui.status_text = "accounts not loaded: " + error;
        add_log(ui, "Accounts file: " + error);
        return;
    }
    log_store_warnings(ui);
    if (!ui.store.warnings.empty())
        ui.status_text = std::to_string(ui.store.warnings.size()) +
                         " account entries could not be read (see Logs)";
}

void bridge_report_settings_load(UiState &ui, bool ok, const std::string &error) {
    if (!ok) {
        add_log(ui, "Settings: " + error + " (changes are kept until the window closes)");
        return;
    }
    for (const std::string &w : ui.settings.warnings)
        add_log(ui, "Settings: " + w);
}

void bridge_report_contacts_load(UiState &ui, bool ok, const std::string &error) {
    if (!ok) {
        add_log(ui, "Contacts: " + error + " (changes are kept until the window closes)");
        return;
    }
    for (const std::string &w : ui.contacts.warnings)
        add_log(ui, "Contacts: " + w);
    ui.contacts_dirty = true;
    ui.history_dirty = true;
}

void bridge_report_history_load(UiState &ui, bool ok, const std::string &error) {
    if (!ok) {
        add_log(ui, "Call history: " + error + " (new calls are kept until the window closes)");
        return;
    }
    for (const std::string &w : ui.history.warnings)
        add_log(ui, "Call history: " + w);
    ui.history_dirty = true;
}

void bridge_handle_engine_event(UiState &ui, sosip::EngineEventMessage *message) {
    if (!message)
        return;
    const sosip::EngineEvent &e = message->event;
    switch (e.type) {
    case sosip::EngineEventType::EngineReady: {
        ui.engine_running = true;
        add_log(ui, "Engine ready");
        auto command = make_command(sosip::EngineCommandType::SetDnd);
        command.flag = ui.settings.settings.dnd;
        (void)send(ui, std::move(command));
        send_call_sounds(ui);
        send_recording(ui);
        apply_hold_music(ui);
        if (ui.settings.settings.dnd)
            add_log(ui, "Do not disturb is on: incoming calls are refused (480)");
        break;
    }
    case sosip::EngineEventType::EngineError: {
        const std::string label = error_label(e.code, e.text);
        add_log(ui, "Error: " + label);
        ui.status_text = label;
        if (e.fatal) {
            ui.engine_running = false;
            ui.registered = false;
            ui.registering = false;
            ui.call.reset();
            ui.recording = false;
            ui.hold_music.listening = false;
            record_call(ui, ui.recorder.failed(label, now_seconds()));
        }
        break;
    }
    case sosip::EngineEventType::Notice:
        add_log(ui, e.text);
        break;
    case sosip::EngineEventType::RegistrationChanged:
        ui.registered = e.registered;
        ui.registering = e.registering;
        if (e.registered) {
            ui.status_text.clear();
            add_log(ui, "Registered");
        } else if (e.registering) {
            add_log(ui, "Registering...");
        } else if (!e.text.empty()) {
            ui.status_text = error_label(e.code, e.text);
            add_log(ui, "Registration failed: " + ui.status_text);
        } else {
            add_log(ui, "Not registered");
        }
        break;
    case sosip::EngineEventType::IncomingCall:
        flush_stale_recording(ui);
        if (ui.call.idle())
            ui.recorder.begin(true, sosip::dial_string_for(e.peer_uri, account_server(ui)),
                              e.peer_uri, e.peer_name, now_seconds());
        ui.call.on_incoming(e.peer_uri, e.peer_name);
        add_log(ui, "Incoming call from " + (e.peer_name.empty() ? e.peer_uri : e.peer_name));
        if (ui.settings.settings.auto_answer && ui.call.state() == sosip::CallState::IncomingRinging) {
            if (e.from_server) {
                ui.auto_answer.arm(now_ms());
                add_log(ui, "Auto answer in 1 s");
            } else {
                add_log(ui, "Not answered automatically: the call did not come from the account's server");
            }
        }
        break;
    case sosip::EngineEventType::OutgoingCall:
        // Normally begun by start_call already; this covers any other start.
        flush_stale_recording(ui);
        if (ui.call.idle())
            ui.recorder.begin(false, sosip::dial_string_for(e.peer_uri, account_server(ui)),
                              e.peer_uri, e.peer_name, now_seconds());
        ui.call.on_outgoing(e.peer_uri, e.peer_name);
        add_log(ui, "Outgoing call to " + (e.peer_name.empty() ? e.peer_uri : e.peer_name));
        break;
    case sosip::EngineEventType::Ringing:
        ui.call.on_ringing();
        add_log(ui, "Ringing");
        break;
    case sosip::EngineEventType::Connected:
        if (ui.call.state() != sosip::CallState::Connected)
            ui.connected_at = std::chrono::steady_clock::now();
        ui.call.on_connected(e.peer_uri, e.peer_name);
        ui.recorder.connected(e.peer_uri, e.peer_name, now_seconds());
        add_log(ui, "Connected to " + (e.peer_name.empty() ? e.peer_uri : e.peer_name));
        break;
    case sosip::EngineEventType::CallClosed: {
        // A call we hung up or rejected is never a failure.
        const std::string label = e.local || e.text.empty() ? std::string() : error_label(e.code, e.text);
        if (ui.connected_at != std::chrono::steady_clock::time_point{}) {
            const auto now = std::chrono::steady_clock::now();
            ui.ended_text = "Call ended " + call_time(ui);
            ui.ended_until = now + std::chrono::seconds(4);
            ui.connected_at = {};
        }
        ui.call.on_closed(label);
        error_shown(ui);
        add_log(ui, label.empty() ? "Call ended" : "Call ended: " + label);
        record_call(ui, ui.recorder.closed(e.local, label, now_seconds()));
        break;
    }
    case sosip::EngineEventType::CallFailed: {
        const std::string label = error_label(e.code, e.text.empty() ? "call failed" : e.text);
        ui.call.on_failed(label);
        error_shown(ui);
        add_log(ui, "Call failed: " + label);
        record_call(ui, ui.recorder.failed(label, now_seconds()));
        break;
    }
    case sosip::EngineEventType::IncomingRefused: {
        sosip::HistoryEntry entry;
        entry.kind = sosip::CallKind::Missed;
        entry.result = sosip::CallResult::Rejected;
        entry.uri = e.peer_uri;
        entry.name = e.peer_name;
        entry.number = sosip::dial_string_for(e.peer_uri, account_server(ui));
        entry.time = now_seconds();
        entry.error = e.text;
        record_call(ui, std::move(entry));
        add_log(ui, "Incoming call from " + (e.peer_name.empty() ? e.peer_uri : e.peer_name) +
                        " refused: " + e.text);
        break;
    }
    case sosip::EngineEventType::RecordingChanged:
        ui.recording = e.recording;
        add_log(ui, e.text);
        break;
    case sosip::EngineEventType::RecordingSaved:
        ui.recording = false;
        ui.recorder.recorded(e.text);
        if (e.text.empty()) {
            add_log(ui, "Nothing was recorded: the call had no sound");
        } else {
            char seconds[32];
            std::snprintf(seconds, sizeof(seconds), "%.1f", e.seconds);
            add_log(ui, "Recording saved: " + e.text + " (" + seconds + " s)");
        }
        break;
    case sosip::EngineEventType::HoldChanged:
        ui.call.set_held(e.on_hold);
        add_log(ui, e.on_hold ? "On hold" : "The call goes on");
        break;
    case sosip::EngineEventType::ListenChanged:
        ui.hold_music.listening = e.listening;
        if (!e.text.empty())
            add_log(ui, "Cannot play the melody: " + e.text);
        break;
    case sosip::EngineEventType::DeviceList: {
        ui.sources.clear();
        ui.players.clear();
        for (const auto &d : e.devices)
            (d.kind == sosip::DeviceKind::Source ? ui.sources : ui.players).push_back(d);
        add_log(ui, "Devices loaded: " + std::to_string(ui.sources.size()) + " sources, " +
                        std::to_string(ui.players.size()) + " players");
        break;
    }
    }
    delete message;
}

namespace {

void show_switch(UiState &ui, const char *id, bool on) {
    auto *el = by_id(ui, id);
    if (!el || el->HasAttribute("checked") == on)
        return;
    if (on)
        el->SetAttribute("checked", "");
    else
        el->RemoveAttribute("checked");
}

} // namespace

void bridge_shell_tick(UiState &ui) {
    sosip::ShellResult r;
    while (sosip::shell_take(r)) {
        if (r.job == sosip::ShellJob::PickFolder || r.job == sosip::ShellJob::PickMusic) {
            ui.dialog_open = false;
            if (!r.error.empty() || r.cancelled) {
                // nothing chosen
            } else if (r.job == sosip::ShellJob::PickFolder) {
                set_recordings_dir(ui, sosip::path_to_utf8(r.path));
            } else {
                load_hold_music(ui, r.path, true, true);
            }
        }
        const std::string path = sosip::path_to_utf8(r.path);
        if (!r.error.empty()) {
            add_log(ui, "Cannot do it with " + path + ": " + r.error);
        } else if (r.job == sosip::ShellJob::RecycleFile) {
            add_log(ui, "Recording moved to the Recycle Bin: " + path);
            if (std::string error; ui.history.find(r.key) >= 0 && !ui.history.drop_recording(r.key, error))
                add_log(ui, "Call history not saved: " + error);
            ui.history_dirty = true;
        }
    }
    if (ui.hold_music.listening && !IsWindowVisible(ui.hwnd)) // gone to the tray: no Stop to press
        (void)listen(ui, false);
    sosip::LoadedMusic loaded;
    while (sosip::music_take(loaded))
        hold_music_loaded(ui, std::move(loaded));
}

// \\host\share. The control channel may not name one: the calls, or the sign-in
// of this Windows user, would go to another machine without a word. The
// dialogs in the window may.
static bool network_path(const std::filesystem::path &path) {
    const std::wstring root = std::filesystem::path(path).make_preferred().root_name().wstring();
    return root.starts_with(L"\\\\");
}

std::string bridge_listen(UiState &ui, bool on) { return listen(ui, on); }

std::string bridge_hold_music(UiState &ui, int enabled, const std::string *file) {
    if (file && !file->empty()) {
        const auto path = sosip::path_from_utf8(*file);
        std::error_code ec;
        if (network_path(path))
            return "a network path can only be chosen in the window";
        if (!path.is_absolute() || !sosip::is_music_file(path) || !std::filesystem::is_regular_file(path, ec))
            return "it must be the full path of a .mp3, .wav, .m4a, .wma, .flac or .aac file";
        if (enabled >= 0)
            set_hold_music(ui, enabled != 0);
        load_hold_music(ui, path, true, true); // switches the music on
        return {};
    }
    if (file)
        reset_hold_music(ui);
    if (enabled >= 0)
        set_hold_music(ui, enabled != 0);
    return {};
}

std::string bridge_recording_settings(UiState &ui, int enabled, const std::string *folder) {
    if (folder) {
        const auto path = sosip::path_from_utf8(*folder);
        std::error_code ec;
        if (network_path(path))
            return "a network path can only be chosen in the window";
        if (!folder->empty() && !path.is_absolute())
            return "the folder must be a full path";
        if (!folder->empty() && !std::filesystem::is_directory(path, ec))
            return "there is no such folder";
        set_recordings_dir(ui, *folder);
    }
    if (enabled >= 0)
        set_auto_record(ui, enabled != 0);
    return {};
}

void bridge_refresh(UiState &ui) {
    if (!ui.doc)
        return;
    // SetProperty() already marks the layout dirty and Context::Update()
    // applies it; Element::DirtyLayout() is protected in RmlUi 6.3.
    if (ui.pending_layout_dirty > 0)
        --ui.pending_layout_dirty;
    // Auto answer: fires once, a second after the call arrived.
    if (ui.call.state() != sosip::CallState::IncomingRinging) {
        ui.auto_answer.cancel();
    } else if (ui.auto_answer.fire(now_ms())) {
        add_log(ui, "Answering automatically");
        show_action_error(ui, "answer", do_action(ui, "accept"));
    }

    // The reason stays in the history and the log.
    if (ui.number != ui.error_number || std::chrono::steady_clock::now() >= ui.error_until)
        ui.call.clear_error();

    const auto state = ui.call.state();
    const auto *account = selected_account(ui);

    // Status line: dot class + short state + detail.
    const char *dot = "none";
    std::string dot_text = "No account";
    if (!ui.engine_running) {
        dot = "offline";
        dot_text = "Engine stopped";
    } else if (!account) {
        dot = "none";
    } else if (ui.registered) {
        dot = "online";
        dot_text = "Online";
    } else if (ui.registering) {
        dot = "registering";
        dot_text = "Registering...";
    } else {
        dot = "offline";
        dot_text = "Not registered";
    }
    set_one_class(ui, kIdStatusDot, {"none", "online", "registering", "offline"}, dot);
    set_text(ui, kIdStatusText, dot_text);
    std::string detail;
    if (account) {
        detail = account_label(*account);
        if (!ui.registered && !ui.status_text.empty())
            detail += " - " + ui.status_text;
    } else {
        detail = ui.status_text.empty() ? "Add an account on the Settings tab" : ui.status_text;
    }
    set_text(ui, kIdStatusDetail, detail);

    // Tabs and pages.
    set_display(ui, kIdPagePhone, ui.active_tab == Tab::Phone);
    set_display(ui, kIdPageHistory, ui.active_tab == Tab::History);
    set_display(ui, kIdPageContacts, ui.active_tab == Tab::Contacts);
    set_display(ui, kIdPageAccount, ui.active_tab == Tab::Account);
    set_display(ui, kIdPageLogs, ui.active_tab == Tab::Logs);
    if (ui.active_tab != Tab::History && ui.history_menu_key != 0)
        close_history_menu(ui);
    if (ui.active_tab != Tab::Contacts && ui.contact_menu_key != 0)
        close_contact_menu(ui);
    if (ui.active_tab != Tab::Account && ui.account_menu_index >= 0)
        close_account_menu(ui);
    set_class(ui, kIdTabPhone, "active", ui.active_tab == Tab::Phone);
    set_class(ui, kIdTabHistory, "active", ui.active_tab == Tab::History);
    set_class(ui, kIdTabContacts, "active", ui.active_tab == Tab::Contacts);
    set_class(ui, kIdTabAccount, "active", ui.active_tab == Tab::Account);
    set_class(ui, kIdTabLogs, "active", ui.active_tab == Tab::Logs);

    // Phone page.
    set_text(ui, kIdAcctLabel, account ? account_label(*account) : "No account");
    set_class(ui, kIdAcctBtn, "disabled", call_active(ui));
    if (auto *el = by_id(ui, kIdNumberInput)) {
        const bool focused = ui.doc->GetFocusLeafNode() == el;
        if (!focused && input_value(ui, kIdNumberInput) != ui.number)
            set_input_value(ui, kIdNumberInput, ui.number);
    }
    std::string status;
    switch (state) {
    case sosip::CallState::Idle:
        status = std::chrono::steady_clock::now() < ui.ended_until ? ui.ended_text : "Ready";
        break;
    case sosip::CallState::IncomingRinging:
        status = "Incoming call from " +
                 (ui.call.peer_name().empty() ? ui.call.peer_uri() : ui.call.peer_name());
        break;
    case sosip::CallState::Connecting:
        status = "Connecting to " + ui.call.peer_uri() + "...";
        break;
    case sosip::CallState::OutgoingRinging:
        status = "Ringing " + ui.call.peer_uri() + "...";
        break;
    case sosip::CallState::Connected:
        // The time first: a long address is cut at its end.
        status = (ui.call.held() ? "On hold " : "Connected ") + call_time(ui) + " - " + ui.call.peer_uri();
        break;
    case sosip::CallState::Ending: status = "Ending call..."; break;
    case sosip::CallState::Failed: status = "Failed: " + ui.call.error(); break;
    }
    set_text(ui, kIdCallStatus, status);
    set_one_class(ui, kIdCallDisplay, {"idle", "connecting", "ringing", "connected", "held", "ending", "failed"},
                  ui.call.held() ? "held" : call_state_class(state));

    const bool incoming = state == sosip::CallState::IncomingRinging;
    const bool active = ui.call.outgoing() || state == sosip::CallState::Connected ||
                        state == sosip::CallState::Ending;
    set_display(ui, kIdControlsIdle, !incoming && !active);
    set_display(ui, kIdControlsActive, active);
    set_display(ui, kIdControlsIncoming, incoming);
    if (ui.call_mute_shown != ui.call.muted()) {
        ui.call_mute_shown = ui.call.muted();
        show_level(ui, sosip::DeviceKind::Source);
    }

    // R / + / C, toggles, levels.
    const bool between_calls = ui.call.idle();
    set_class(ui, kIdKeyDel, "disabled", !between_calls);
    set_class(ui, kIdKeyPlus, "disabled", !between_calls);
    set_class(ui, kIdKeyClear, "disabled", !between_calls);
    set_class(ui, kIdTogDnd, "on", ui.settings.settings.dnd);
    set_class(ui, kIdTogAa, "on", ui.settings.settings.auto_answer);
    set_class(ui, kIdTogRec, "on", ui.recording);
    set_class(ui, kIdTogRec, "armed",
              ui.settings.settings.auto_record && !ui.recording && state != sosip::CallState::Connected);
    set_class(ui, kIdTogHold, "on", ui.call.held());
    set_class(ui, kIdTogHold, "disabled", !ui.call.can_hold());
    apply_pending_level(ui, sosip::DeviceKind::Player, false);
    apply_pending_level(ui, sosip::DeviceKind::Source, false);
    if (ui.active_tab == Tab::Phone && !level_drag_active(ui) &&
        std::chrono::steady_clock::now() - ui.levels_read_at >= std::chrono::seconds(1))
        refresh_levels(ui);

    // Account page.
    refresh_accounts(ui);
    if (ui.account_menu_index >= 0)
        place_account_menu(ui);
    set_text(ui, kIdDevicesLabel, account ? "Devices for " + account_label(*account) : "Audio devices");
    show_switch(ui, kIdCallSounds, ui.settings.settings.call_sounds);
    show_switch(ui, kIdAutoRecord, ui.settings.settings.auto_record);
    set_text(ui, kIdRecFolder, recordings_dir(ui));
    const std::string &music = ui.settings.settings.hold_music_file;
    show_switch(ui, kIdHoldMusic, ui.settings.settings.hold_music);
    set_text(ui, kIdHoldMusicName, ui.hold_music.loading         ? "Reading the file..."
                                   : !ui.hold_music.error.empty() ? ui.hold_music.error
                                   : music.empty() ? "Built-in"
                                                   : sosip::path_to_utf8(sosip::path_from_utf8(music).filename()));
    set_class(ui, kIdHoldMusicName, "error", !ui.hold_music.loading && !ui.hold_music.error.empty());
    set_text(ui, kIdHoldMusicPlay, ui.hold_music.listening ? "Stop" : "Listen");
    set_class(ui, kIdHoldMusicPlay, "on", ui.hold_music.listening);
    set_class(ui, kIdHoldMusicPlay, "disabled", !ui.call.idle() || !ui.hold_music.music);
    set_class(ui, kIdHoldMusicReset, "hidden", music.empty());
    refresh_mcp(ui);
    set_class(ui, kIdDevicesHint, "shown", !account);
    // The row says Microphone / Speaker: the chooser shows just the device.
    set_text(ui, kIdMicLabel, account ? device_name(ui.sources, account->audio_source_dev) : "Default");
    set_text(ui, kIdSpeakerLabel, account ? device_name(ui.players, account->audio_player_dev) : "Default");
    const std::string &sounds = ui.settings.settings.sounds_device;
    set_text(ui, kIdSoundsLabel, sounds.empty() ? kSameAsSpeaker : device_name(ui.players, sounds));
    set_text(ui, kIdFormError, ui.form_error);
    set_class(ui, kIdTransportUdp, "selected", ui.form_transport == TransportKind::Udp);
    set_class(ui, kIdTransportTcp, "selected", ui.form_transport == TransportKind::Tcp);

    // History page: rebuild the rows only when the history or the search
    // changed; the menu follows its size once it has been laid out.
    if (ui.history_dirty)
        rebuild_history(ui);
    if (ui.history_menu_key != 0)
        place_history_menu(ui);

    // Contacts page: the same.
    if (ui.contacts_dirty)
        rebuild_contacts(ui);
    if (ui.contact_menu_key != 0)
        place_contact_menu(ui);

    // Logs page: rebuild only when the log changed.
    if (ui.logs_dirty) {
        ui.logs_dirty = false;
        if (auto *container = by_id(ui, kIdLogs)) {
            remove_children(container);
            for (const auto &line : ui.log_lines) {
                auto item = ui.doc->CreateElement("div");
                item->SetClass("log-line", true);
                item->SetInnerRML(escape_text(line));
                container->AppendChild(std::move(item));
            }
        }
    }
}

namespace {

void attach_listeners(UiState &ui) {
    const char *ids[] = {kIdTabPhone, kIdTabHistory, kIdTabContacts, kIdTabAccount, kIdTabLogs, kIdAcctBtn,
                         kIdMicBtn, kIdSpeakerBtn, kIdSoundsBtn, kIdCallBtn,
                         kIdHangupBtn, kIdAcceptBtn, kIdRejectBtn, kIdTransportUdp,
                         kIdTransportTcp, kIdAccountNew, kIdACardOk, kIdACardCancel, kIdAMenuUse,
                         kIdAMenuEdit, kIdAMenuDelete, kIdClearLogs,
                         kIdHistorySearchClear, kIdMenuCall, kIdMenuCopy, kIdMenuAddContact,
                         kIdMenuDelete, kIdMenuClear, kIdMenuPlay, kIdMenuShowRec, kIdMenuDeleteRec,
                         kIdRecFolderOpen, kIdRecFolderChange, kIdHoldMusicPlay, kIdHoldMusicReset,
                         kIdHoldMusicChange, kIdContactSearchClear, kIdContactNew,
                         kIdCMenuCall, kIdCMenuCopy, kIdCMenuEdit, kIdCMenuDelete, kIdCardOk,
                         kIdCardCancel, kIdMcpRestart, kIdMcpTokenShow, kIdMcpTokenCopy,
                         kIdMcpTokenNew, kIdMcpCopyConfig, kIdMcpAddressCopy};
    for (const char *id : ids)
        if (auto *el = by_id(ui, id))
            el->AddEventListener(kEventClick, ui.listener);
    for (int i = 0; i < 12; ++i) {
        if (auto *el = by_id(ui, dial_id(i)))
            el->AddEventListener(kEventClick, ui.listener);
    }
    for (const char *id : {kIdKeyDel, kIdKeyPlus, kIdKeyClear, kIdTogDnd, kIdTogAa, kIdTogHold,
                           kIdTogRec, kIdSpkMute, kIdMicMute})
        if (auto *el = by_id(ui, id))
            el->AddEventListener(kEventClick, ui.listener);
    for (const char *id : {kIdSpkVolume, kIdMicVolume, kIdCallSounds, kIdAutoRecord, kIdHoldMusic, kIdMcpEnabled, kIdMcpRequireToken})
        if (auto *el = by_id(ui, id))
            el->AddEventListener(kEventChange, ui.listener);
    if (auto *el = by_id(ui, kIdMcpPort))
        el->AddEventListener(kEventBlur, ui.listener);
    if (auto *el = by_id(ui, kIdNumberInput)) {
        el->AddEventListener(kEventChange, ui.listener);
        el->AddEventListener(kEventKeyUp, ui.listener);
        el->AddEventListener(kEventSubmit, ui.listener);
    }
    if (auto *el = by_id(ui, kIdHistorySearch))
        el->AddEventListener(kEventChange, ui.listener);
    if (auto *el = by_id(ui, kIdContactSearch))
        el->AddEventListener(kEventChange, ui.listener);
    ui.doc->AddEventListener(kEventClick, ui.listener);
    ui.doc->AddEventListener(kEventKeyDown, ui.listener);
    ui.doc->AddEventListener(kEventKeyDown, ui.listener, true); // capture: the contact card's keys
    ui.doc->AddEventListener(kEventMouseDown, ui.listener);
}

} // namespace

std::string select_account_index(UiState &ui, int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= ui.store.accounts.size())
        return "no account at index " + std::to_string(index);
    if (call_active(ui))
        return "cannot switch accounts during a call";
    const auto &a = ui.store.accounts[static_cast<std::size_t>(index)];
    auto command = make_command(sosip::EngineCommandType::SelectAccount);
    command.text = a.id;
    if (!send(ui, std::move(command)))
        return kEngineDown;
    ui.selected_account = index;
    ui.registered = false;
    ui.registering = true;
    ui.status_text.clear();
    ui.accounts_shown.clear();
    add_log(ui, "Account selected: " + a.login + "@" + a.server);
    if (ui.settings.settings.active_account != a.id) {
        ui.settings.settings.active_account = a.id;
        save_settings(ui);
    }
    return {};
}

void bridge_select_startup_account(UiState &ui) {
    if (ui.store.accounts.empty())
        return;
    int index = account_index_by_id(ui, ui.settings.settings.active_account);
    if (index < 0)
        index = 0; // the remembered account is gone: the first one
    if (const std::string why = select_account_index(ui, index); !why.empty())
        add_log(ui, "Account not selected: " + why);
}

bool bridge_init(UiState &ui) {
    if (!ui.context)
        return false;
    // Full path, not a bare name: RmlUi resolves the <link> stylesheet
    // relative to the document's URL, and a bare "sosip.rml" joins wrong.
    ui.doc = ui.context->LoadDocument(ui.document_path);
    if (!ui.doc) {
        std::fprintf(stderr, "error: failed to load RML document %s\n", ui.document_path.c_str());
        return false;
    }
    set_text(ui, "app_version", "sosip " SOSIP_VERSION_LINE);
    set_text(ui, "status_version", "v" SOSIP_VERSION);
    ui.doc->Show();
    auto *ui_listener = new UiListener();
    ui_listener->ui = &ui;
    ui.listener = ui_listener;
    attach_listeners(ui);
    return true;
}

void bridge_cleanup(UiState &ui) {
    if (ui.doc && ui.listener) {
        ui.doc->RemoveEventListener(kEventClick, ui.listener);
        ui.doc->RemoveEventListener(kEventKeyDown, ui.listener);
        ui.doc->RemoveEventListener(kEventKeyDown, ui.listener, true);
        ui.doc->RemoveEventListener(kEventMouseDown, ui.listener);
    }
    if (ui.context && ui.doc)
        ui.context->UnloadDocument(ui.doc);
    ui.doc = nullptr;
    ui.context = nullptr; // owned by RmlUi; released by Rml::Shutdown
    delete ui.listener;
    ui.listener = nullptr;
}

namespace {

const char *tab_name(ui::Tab tab) {
    switch (tab) {
    case ui::Tab::Phone: return "phone";
    case ui::Tab::History: return "history";
    case ui::Tab::Contacts: return "contacts";
    case ui::Tab::Account: return "account";
    case ui::Tab::Logs: return "logs";
    }
    return "phone";
}

const char *call_state_name(sosip::CallState state) {
    switch (state) {
    case sosip::CallState::Idle: return "Idle";
    case sosip::CallState::IncomingRinging: return "IncomingRinging";
    case sosip::CallState::Connecting: return "Connecting";
    case sosip::CallState::OutgoingRinging: return "OutgoingRinging";
    case sosip::CallState::Connected: return "Connected";
    case sosip::CallState::Ending: return "Ending";
    case sosip::CallState::Failed: return "Failed";
    }
    return "Idle";
}

} // namespace

std::string bridge_status_json(UiState &ui) {
    using sosip::json::quote;
    const auto *account = selected_account(ui);
    std::string out = "{";
    out += "\"tab\":" + quote(tab_name(ui.active_tab)) + ",";
    out += "\"call_state\":" + quote(call_state_name(ui.call.state())) + ",";
    out += "\"call_error\":" + quote(ui.call.error()) + ",";
    out += "\"peer_uri\":" + quote(ui.call.peer_uri()) + ",";
    out += "\"muted\":" + std::string(ui.call.muted() ? "true" : "false") + ",";
    out += "\"engine_running\":" + std::string(ui.engine_running ? "true" : "false") + ",";
    out += "\"registered\":" + std::string(ui.registered ? "true" : "false") + ",";
    out += "\"registering\":" + std::string(ui.registering ? "true" : "false") + ",";
    out += "\"status_text\":" + quote(ui.status_text) + ",";
    out += "\"number\":" + quote(ui.number) + ",";
    out += "\"selected_account_index\":" + std::to_string(ui.selected_account) + ",";
    out += "\"selected_account_id\":" + quote(account ? account->id : "") + ",";
    out += "\"account_label\":" + quote(account ? account_label(*account) : "") + ",";
    out += "\"accounts\":" + std::to_string(ui.store.accounts.size()) + ",";
    out += "\"sources\":" + std::to_string(ui.sources.size()) + ",";
    out += "\"players\":" + std::to_string(ui.players.size()) + ",";
    out += "\"log_lines\":" + std::to_string(ui.log_lines.size()) + ",";
    out += "\"history_entries\":" + std::to_string(ui.history.entries.size()) + ",";
    out += "\"contacts\":" + std::to_string(ui.contacts.contacts.size()) + ",";
    out += "\"card_open\":" + std::string(ui.card_open ? "true" : "false") + ",";
    out += "\"dnd\":" + std::string(ui.settings.settings.dnd ? "true" : "false") + ",";
    out += "\"auto_answer\":" + std::string(ui.settings.settings.auto_answer ? "true" : "false") + ",";
    out += "\"on_hold\":" + std::string(ui.call.held() ? "true" : "false") + ",";
    out += "\"recording\":" + std::string(ui.recording ? "true" : "false") + ",";
    out += "\"auto_record\":" + std::string(ui.settings.settings.auto_record ? "true" : "false") + ",";
    out += "\"recordings_dir\":" + quote(recordings_dir(ui)) + ",";
    out += "\"hold_music\":{\"enabled\":" + std::string(ui.settings.settings.hold_music ? "true" : "false") +
           ",\"file\":" + quote(ui.settings.settings.hold_music_file) +
           ",\"ready\":" + (ui.hold_music.ready ? "true" : "false") +
           ",\"listening\":" + (ui.hold_music.listening ? "true" : "false") +
           ",\"loading\":" + (ui.hold_music.loading ? "true" : "false") +
           ",\"error\":" + quote(ui.hold_music.error) + "},";
    const auto level_json = [](const char *name, const UiState::LevelView &v) {
        return std::string("\"") + name + "\":{\"available\":" + (v.available ? "true" : "false") +
               ",\"percent\":" + std::to_string(v.percent) + ",\"muted\":" + (v.muted ? "true" : "false") +
               ",\"error\":" + quote(v.error) + "}";
    };
    out += level_json("speaker", ui.speaker_level) + "," + level_json("mic", ui.mic_level) + ",";
    const auto &ms = ui.settings.settings;
    out += "\"mcp\":{\"enabled\":" + std::string(ms.mcp_enabled ? "true" : "false") +
           ",\"port\":" + std::to_string(ms.mcp_port) +
           ",\"require_token\":" + (ms.mcp_require_token ? "true" : "false") +
           ",\"running\":" + (ui.mcp.running ? "true" : "false") +
           ",\"status\":" + quote(ui.mcp.status) + "}";
    out += "}";
    return out;
}

void bridge_set_tab(UiState &ui, ui::Tab tab) { ui.active_tab = tab; }

void bridge_set_number(UiState &ui, const std::string &number) {
    copy_to_buffer(number, ui.number, sizeof(ui.number));
    set_input_value(ui, kIdNumberInput, ui.number);
}

std::string bridge_press_dial(UiState &ui, int index) { return press_dial(ui, index); }

std::string bridge_press_action(UiState &ui, const std::string &action) {
    return do_action(ui, action);
}

std::vector<std::string> bridge_log_tail(UiState &ui, int count) {
    if (count <= 0 || ui.log_lines.empty())
        return {};
    const std::size_t start = ui.log_lines.size() > static_cast<std::size_t>(count)
                                  ? ui.log_lines.size() - static_cast<std::size_t>(count)
                                  : 0;
    return std::vector<std::string>(ui.log_lines.begin() + static_cast<std::ptrdiff_t>(start),
                                    ui.log_lines.end());
}

std::string bridge_history_json(UiState &ui) {
    using sosip::json::quote;
    if (ui.history_dirty)
        rebuild_history(ui); // the list as the next frame shows it
    const auto index_of = [&ui](std::uint64_t key) {
        const auto it = std::find(ui.history_visible.begin(), ui.history_visible.end(), key);
        return key == 0 || it == ui.history_visible.end()
                   ? -1
                   : static_cast<int>(it - ui.history_visible.begin());
    };
    std::string out = "{\"query\":" + quote(ui.history_query) +
                      ",\"total\":" + std::to_string(ui.history.entries.size()) +
                      ",\"shown\":" + std::to_string(ui.history_visible.size()) +
                      ",\"selected\":" + std::to_string(index_of(ui.history_selected)) +
                      ",\"menu_open\":" + (ui.history_menu_key != 0 ? "true" : "false") +
                      ",\"menu_index\":" + std::to_string(index_of(ui.history_menu_key)) +
                      ",\"entries\":[";
    for (std::size_t i = 0; i < ui.history_visible.size(); ++i) {
        const sosip::HistoryEntry *e = history_entry(ui, ui.history_visible[i]);
        if (!e)
            continue;
        if (i > 0)
            out += ",";
        out += "{\"index\":" + std::to_string(i) +
               ",\"direction\":" + quote(sosip::call_kind_name(e->kind)) +
               ",\"number\":" + quote(e->number) + ",\"name\":" + quote(e->name) +
               ",\"contact\":" + quote(entry_contact(ui, *e) ? sosip::contact_display_name(*entry_contact(ui, *e)) : "") +
               ",\"uri\":" + quote(e->uri) + ",\"time\":" + std::to_string(e->time) +
               ",\"time_text\":" + quote(format_call_time(e->time)) +
               ",\"duration\":" + std::to_string(e->duration) +
               ",\"result\":" + quote(sosip::call_result_name(e->result)) +
               ",\"error\":" + quote(e->error) + ",\"recording\":" + quote(e->recording) + "}";
    }
    out += "]}";
    return out;
}

void bridge_history_search(UiState &ui, const std::string &query) {
    set_input_value(ui, kIdHistorySearch, query);
    set_history_query(ui, query);
}

std::string bridge_history_action(UiState &ui, int index, const std::string &action) {
    if (action == "clear") {
        close_history_menu(ui);
        return history_clear(ui);
    }
    if (ui.history_dirty)
        rebuild_history(ui);
    if (index < 0 || static_cast<std::size_t>(index) >= ui.history_visible.size())
        return "no row " + std::to_string(index) + " (" + std::to_string(ui.history_visible.size()) +
               " shown)";
    const std::uint64_t key = ui.history_visible[static_cast<std::size_t>(index)];
    if (action == "click")
        return history_select(ui, key);
    if (action == "menu") {
        ui.active_tab = Tab::History;
        open_history_menu(ui, key, -1.f, -1.f);
        return {};
    }
    if (action != "double_click" && action != "call" && action != "copy" && action != "delete" &&
        action != "add_contact" && action != "play" && action != "show_recording" &&
        action != "delete_recording")
        return "unknown history action: " + action;
    close_history_menu(ui);
    if (action == "play")
        return history_recording(ui, key, sosip::ShellJob::PlayFile);
    if (action == "show_recording")
        return history_recording(ui, key, sosip::ShellJob::ShowFile);
    if (action == "delete_recording")
        return history_recording(ui, key, sosip::ShellJob::RecycleFile);
    if (action == "add_contact")
        return history_add_contact(ui, key);
    if (action == "double_click" || action == "call")
        return history_call(ui, key);
    if (action == "copy")
        return history_copy(ui, key);
    return history_delete(ui, key);
}

std::string bridge_mouse(UiState &ui, int x, int y, int button, int clicks, const std::string &phase) {
    if (!ui.context)
        return "the UI is not running";
    const Rml::Vector2i size = ui.context->GetDimensions();
    if (x < 0 || y < 0 || x >= size.x || y >= size.y)
        return "(" + std::to_string(x) + ", " + std::to_string(y) + ") is outside the " +
               std::to_string(size.x) + "x" + std::to_string(size.y) + " window";
    ui.context->ProcessMouseMove(x, y, 0);
    if (phase == "down") {
        ui.context->ProcessMouseButtonDown(button, 0);
    } else if (phase == "up") {
        ui.context->ProcessMouseButtonUp(button, 0);
    } else if (phase == "click") {
        for (int i = 0; i < clicks; ++i) {
            ui.context->ProcessMouseButtonDown(button, 0);
            ui.context->ProcessMouseButtonUp(button, 0);
        }
    } else if (phase != "move") {
        return "unknown phase: " + phase;
    }
    return {};
}

std::string bridge_contacts_json(UiState &ui) {
    using sosip::json::quote;
    if (ui.contacts_dirty)
        rebuild_contacts(ui); // the list as the next frame shows it
    const auto index_of = [&ui](std::uint64_t key) {
        const auto it = std::find(ui.contacts_visible.begin(), ui.contacts_visible.end(), key);
        return key == 0 || it == ui.contacts_visible.end()
                   ? -1
                   : static_cast<int>(it - ui.contacts_visible.begin());
    };
    const auto fields_json = [](const sosip::Contact &c) {
        std::string out;
        for (const sosip::ContactField &f : sosip::contact_fields())
            out += std::string(",\"") + f.key + "\":" + quote(c.*(f.member));
        return out + ",\"starred\":" + (c.starred ? "true" : "false");
    };
    std::string out = "{\"query\":" + quote(ui.contacts_query) +
                      ",\"total\":" + std::to_string(ui.contacts.contacts.size()) +
                      ",\"shown\":" + std::to_string(ui.contacts_visible.size()) +
                      ",\"selected\":" + std::to_string(index_of(ui.contacts_selected)) +
                      ",\"menu_open\":" + (ui.contact_menu_key != 0 ? "true" : "false") +
                      ",\"menu_index\":" + std::to_string(index_of(ui.contact_menu_key)) +
                      ",\"card_open\":" + (ui.card_open ? "true" : "false") +
                      ",\"card_mode\":" + quote(!ui.card_open ? "" : ui.card_key == 0 ? "new" : "edit") +
                      ",\"card_error\":" + quote(ui.card_error);
    if (ui.card_open)
        out += ",\"card\":{" + fields_json(card_from_dom(ui)).substr(1) + "}";
    out += ",\"entries\":[";
    for (std::size_t i = 0; i < ui.contacts_visible.size(); ++i) {
        const sosip::Contact *c = contact_at(ui, ui.contacts_visible[i]);
        if (!c)
            continue;
        if (i > 0)
            out += ",";
        out += "{\"index\":" + std::to_string(i) + ",\"id\":" + quote(c->id) + fields_json(*c) + "}";
    }
    out += "]}";
    return out;
}

void bridge_contacts_search(UiState &ui, const std::string &query) {
    set_input_value(ui, kIdContactSearch, query);
    set_contacts_query(ui, query);
}

std::string bridge_contacts_action(UiState &ui, int index, const std::string &action) {
    if (action == "new") {
        contact_new(ui);
        return {};
    }
    if (ui.contacts_dirty)
        rebuild_contacts(ui);
    if (index < 0 || static_cast<std::size_t>(index) >= ui.contacts_visible.size())
        return "no row " + std::to_string(index) + " (" + std::to_string(ui.contacts_visible.size()) +
               " shown)";
    const std::uint64_t key = ui.contacts_visible[static_cast<std::size_t>(index)];
    if (action == "click")
        return contact_select(ui, key);
    if (action == "menu") {
        ui.active_tab = Tab::Contacts;
        open_contact_menu(ui, key, -1.f, -1.f);
        return {};
    }
    if (action != "double_click" && action != "call" && action != "copy" && action != "edit" &&
        action != "delete")
        return "unknown contacts action: " + action;
    close_contact_menu(ui);
    if (action == "double_click" || action == "call")
        return contact_call(ui, key);
    if (action == "copy")
        return contact_copy(ui, key);
    if (action == "edit")
        return contact_edit(ui, key);
    return contact_delete(ui, key);
}

std::string bridge_contact_card(UiState &ui,
                                const std::vector<std::pair<std::string, std::string>> &fields,
                                int starred, const std::string &finish) {
    if (!ui.card_open)
        return "no contact card is open (contacts_action new or edit, or history add_contact)";
    for (const auto &[key, value] : fields) {
        const auto &all = sosip::contact_fields();
        if (std::none_of(all.begin(), all.end(), [&key](const sosip::ContactField &f) { return key == f.key; }))
            return "unknown contact field: " + key;
    }
    for (const auto &[key, value] : fields)
        set_input_value(ui, card_field_id(key), value);
    if (starred >= 0)
        set_card_starred(ui, starred != 0);
    if (finish == "submit")
        return submit_card(ui);
    if (finish == "cancel")
        close_card(ui);
    return {};
}

std::string bridge_devices_json(UiState &ui) {
    using sosip::json::quote;
    refresh_devices(ui);
    const sosip::Account *account = selected_account(ui);
    auto list = [&](const std::vector<sosip::WasapiDevice> &devices, const std::string &current,
                    const std::string &first = "Default") {
        std::string out = "{\"selected\":" + std::to_string(device_index(devices, current)) +
                          ",\"devices\":[{\"index\":0,\"id\":\"\",\"name\":" + quote(first) + "}";
        for (std::size_t i = 0; i < devices.size(); ++i)
            out += ",{\"index\":" + std::to_string(i + 1) + ",\"id\":" + quote(devices[i].id) +
                   ",\"name\":" + quote(device_label(devices[i])) + "}";
        return out + "]}";
    };
    return "{\"account\":" + quote(account ? account_label(*account) : "") +
           ",\"mic\":" + list(ui.sources, account ? account->audio_source_dev : "") +
           ",\"speaker\":" + list(ui.players, account ? account->audio_player_dev : "") +
           ",\"sounds\":" + list(ui.players, ui.settings.settings.sounds_device, kSameAsSpeaker) + "}";
}

std::string bridge_set_device(UiState &ui, const std::string &device, int index,
                              const std::string &id) {
    if (device != "mic" && device != "speaker" && device != "sounds")
        return "device must be mic, speaker or sounds";
    if (device != "sounds" && !selected_account(ui))
        return "select an account first: devices are stored per account";
    refresh_devices(ui);
    const auto kind = device == "mic" ? sosip::DeviceKind::Source : sosip::DeviceKind::Player;
    const auto &devices = kind == sosip::DeviceKind::Source ? ui.sources : ui.players;
    if (index < 0) {
        index = device_index(devices, id);
        if (index < 0)
            return "no " + device + " device with id " + id + " (list them with devices)";
    } else if (index > static_cast<int>(devices.size())) {
        return "no " + device + " device at index " + std::to_string(index) + " (0 = Default, 1.." +
               std::to_string(devices.size()) + ")";
    }
    if (device == "sounds") {
        choose_sounds_device(ui, index);
        return {};
    }
    choose_device(ui, kind, index);
    if (!ui.form_error.empty())
        return ui.form_error;
    return {};
}

std::string bridge_set_level(UiState &ui, const std::string &device, int percent, int mute) {
    if (device != "speaker" && device != "mic")
        return "unknown device: " + device;
    return set_level(ui, device == "speaker" ? sosip::DeviceKind::Player : sosip::DeviceKind::Source,
                     percent, mute);
}

std::string bridge_accounts_json(UiState &ui) {
    using sosip::json::quote;
    const auto [dot, status] = registration_state(ui);
    std::string out = "{\"active_index\":" + std::to_string(ui.selected_account) +
                      ",\"menu_open\":" + (ui.account_menu_index >= 0 ? "true" : "false") +
                      ",\"menu_index\":" + std::to_string(ui.account_menu_index) +
                      ",\"card_open\":" + (ui.acard_open ? "true" : "false") +
                      ",\"card_mode\":" + quote(!ui.acard_open ? "" : ui.acard_index < 0 ? "new" : "edit") +
                      ",\"card_error\":" + quote(ui.acard_error);
    if (ui.acard_open)
        out += ",\"card\":{\"display_name\":" + quote(input_value(ui, kIdFormDisplayName)) +
               ",\"login\":" + quote(input_value(ui, kIdFormLogin)) +
               ",\"server\":" + quote(input_value(ui, kIdFormServer)) +
               ",\"port\":" + quote(input_value(ui, kIdFormPort)) +
               ",\"transport\":" + quote(ui.form_transport == TransportKind::Tcp ? "tcp" : "udp") +
               ",\"auth_user\":" + quote(input_value(ui, kIdFormAuthUser)) +
               ",\"regint\":" + quote(input_value(ui, kIdFormRegint)) +
               ",\"password_set\":" + (input_value(ui, kIdFormPassword).empty() ? "false" : "true") + "}";
    out += ",\"entries\":[";
    for (std::size_t i = 0; i < ui.store.accounts.size(); ++i) {
        const sosip::Account &a = ui.store.accounts[i];
        const bool active = static_cast<int>(i) == ui.selected_account;
        if (i > 0)
            out += ",";
        out += "{\"index\":" + std::to_string(i) + ",\"id\":" + quote(a.id) +
               ",\"label\":" + quote(account_label(a)) + ",\"display_name\":" + quote(a.display_name) +
               ",\"login\":" + quote(a.login) + ",\"server\":" + quote(a.server) +
               ",\"port\":" + std::to_string(a.port) + ",\"transport\":" + quote(a.transport) +
               ",\"auth_user\":" + quote(a.effective_auth_user()) +
               ",\"regint\":" + std::to_string(a.regint) +
               ",\"active\":" + (active ? "true" : "false") +
               ",\"status\":" + quote(active ? status : "") + "}";
    }
    return out + "]}";
}

std::string bridge_account_action(UiState &ui, int index, const std::string &action) {
    if (action == "new") {
        open_account_card(ui, -1);
        return {};
    }
    if (!account_at(ui, index))
        return "no account at index " + std::to_string(index) + " (" +
               std::to_string(ui.store.accounts.size()) + " accounts)";
    close_account_menu(ui);
    if (action == "use")
        return use_account(ui, index);
    if (action == "edit") {
        open_account_card(ui, index);
        return {};
    }
    if (action == "delete")
        return delete_account(ui, index);
    if (action == "menu") {
        ui.active_tab = Tab::Account;
        open_account_menu(ui, index, -1.f, -1.f);
        return {};
    }
    return "unknown account action: " + action;
}

std::string bridge_account_card(UiState &ui,
                                const std::vector<std::pair<std::string, std::string>> &fields,
                                const std::string &finish) {
    if (!ui.acard_open)
        return "no account card is open (account_action new or edit)";
    static const std::pair<const char *, const char *> ids[] = {
        {"display_name", kIdFormDisplayName}, {"login", kIdFormLogin}, {"server", kIdFormServer},
        {"port", kIdFormPort}, {"auth_user", kIdFormAuthUser}, {"regint", kIdFormRegint},
        {"password", kIdFormPassword}};
    for (const auto &[key, value] : fields) {
        if (key == "transport") {
            if (value != "udp" && value != "tcp")
                return "transport must be udp or tcp";
            continue;
        }
        if (std::none_of(std::begin(ids), std::end(ids), [&key](const auto &p) { return key == p.first; }))
            return "unknown account field: " + key;
    }
    for (const auto &[key, value] : fields) {
        if (key == "transport") {
            ui.form_transport = value == "tcp" ? TransportKind::Tcp : TransportKind::Udp;
            continue;
        }
        for (const auto &[k, id] : ids)
            if (key == k)
                set_input_value(ui, id, value);
    }
    if (finish == "submit")
        return submit_account_card(ui);
    if (finish == "cancel")
        close_account_card(ui);
    return {};
}

void bridge_mcp_tick(UiState &ui) {
    if (ui.mcp.apply_pending && mcp_server_busy() == 0)
        apply_mcp_now(ui);
}

void bridge_mcp_start(UiState &ui) {
    ui.mcp.status = "Stopped";
    if (ui.settings.settings.mcp_enabled)
        schedule_mcp_apply(ui);
}

void bridge_mcp_shutdown(UiState &ui) {
    mcp_server_stop();
    ui.mcp.running = false;
}

std::string bridge_mcp_settings(UiState &ui, int enabled, int port, int require_token, bool regenerate,
                                std::string &reply_json) {
    using sosip::json::quote;
    if (port >= 0)
        if (const std::string why = set_mcp_port(ui, port); !why.empty())
            return why;
    if (require_token >= 0)
        set_mcp_require_token(ui, require_token != 0);
    if (regenerate)
        if (const std::string why = regenerate_mcp_token(ui); !why.empty())
            return why;
    if (enabled >= 0)
        set_mcp_enabled(ui, enabled != 0);
    const auto &s = ui.settings.settings;
    reply_json = "{\"enabled\":" + std::string(s.mcp_enabled ? "true" : "false") +
                 ",\"port\":" + std::to_string(s.mcp_port) +
                 ",\"require_token\":" + (s.mcp_require_token ? "true" : "false") +
                 ",\"token_set\":" + (s.mcp_token.empty() ? "false" : "true") +
                 ",\"apply_pending\":" + (ui.mcp.apply_pending ? "true" : "false") +
                 ",\"status\":" + quote(ui.mcp.status) + "}";
    return {};
}

void bridge_mcp_restart(UiState &ui) { schedule_mcp_apply(ui); }

std::string bridge_layout_json(UiState &ui, const std::vector<std::string> &ids) {
    using sosip::json::quote;
    std::string out = "[";
    bool first = true;
    const auto add = [&](Rml::Element *el) {
        if (!el || !el->IsVisible(true))
            return;
        const Rml::Vector2f pos = el->GetAbsoluteOffset(Rml::BoxArea::Border);
        const Rml::Vector2f size = el->GetBox().GetSize(Rml::BoxArea::Border);
        if (size.x <= 0.f || size.y <= 0.f)
            return;
        char buf[160];
        std::snprintf(buf, sizeof(buf), ",\"x\":%.2f,\"y\":%.2f,\"w\":%.2f,\"h\":%.2f}", pos.x, pos.y, size.x, size.y);
        out += (first ? "" : ",") + std::string("{\"id\":") + quote(el->GetId()) + buf;
        first = false;
    };
    if (!ids.empty()) {
        for (const std::string &id : ids)
            add(by_id(ui, id));
    } else if (ui.doc) {
        std::vector<Rml::Element *> stack{ui.doc};
        while (!stack.empty()) {
            Rml::Element *el = stack.back();
            stack.pop_back();
            if (!el->GetId().empty())
                add(el);
            for (int i = el->GetNumChildren() - 1; i >= 0; --i)
                stack.push_back(el->GetChild(i));
        }
    }
    return out + "]";
}

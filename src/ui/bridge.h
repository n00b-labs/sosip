#pragma once

// UI logic for the sosip window: state, engine-event handling, event
// listeners, popups, call/account actions and per-frame DOM refresh.
// No DX11, window creation or message loop here; see window.cpp.
//
// Visual state reaches the document only as CSS classes (see
// assets/ui/style.rcss), never as inline colours.

#include <chrono>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "ui/ui_ids.h"

#include "audio/volume.h"
#include "config/contact_store.h"
#include "config/history_store.h"
#include "config/settings_store.h"
#include "core/auto_answer.h"
#include "config/store.h"
#include "core/call_state.h"
#include "core/history.h"
#include "sip/engine.h"

namespace Rml {
class Context;
class ElementDocument;
class EventListener;
} // namespace Rml

struct UiState {
    sosip::SipEngine engine;
    sosip::CallStateMachine call;
    sosip::AccountStore store;
    // Call history (%APPDATA%\sosip\history.json) and the recorder that
    // turns the visible call's engine events into its entry.
    sosip::HistoryStore history;
    sosip::CallRecorder recorder;
    sosip::ContactStore contacts; // %APPDATA%\sosip\contacts.json
    sosip::SettingsStore settings; // %APPDATA%\sosip\settings.json: DND, AA, recording, active account
    sosip::AutoAnswer auto_answer;
    bool recording = false; // the engine is writing the call to a WAV file
    bool dialog_open = false; // for the recordings folder or the hold music
    // Hold music is read on another thread (audio/music_file.h).
    struct HoldMusicView {
        std::uint64_t request = 0; // the newest one; older results are dropped
        bool loading = false;
        bool choosing = false;     // a file just chosen: stored only when it can be played
        bool ready = false;        // the engine has it
        bool listening = false;    // it plays in the speaker
        sosip::HoldMusic music;    // read last; kept while the switch is off
        std::string error;
    };
    HoldMusicView hold_music;
    // Speaker / microphone: the Windows endpoint volume of the active
    // account's devices, read about once a second while the Phone tab shows.
    struct LevelView {
        bool available = false;
        int percent = 0;
        bool muted = false;
        std::string error;
    };
    LevelView speaker_level;
    LevelView mic_level;
    std::chrono::steady_clock::time_point levels_read_at{};
    bool levels_syncing = false;       // sliders being set from code: ignore their change
    bool levels_notice_logged = false; // "system-wide" said once
    sosip::EndpointVolumes volumes;    // cached IAudioEndpointVolume per kind (UI thread)
    // A slider being dragged: its newest value, applied to Windows at most
    // every kLevelApplyMs (index 0 = mic, 1 = speaker; -1 = nothing pending).
    int level_pending[2] = {-1, -1};
    std::chrono::steady_clock::time_point level_applied_at[2]{};
    std::chrono::steady_clock::time_point level_changed_at{};
    // The in-app MCP server (Settings tab).
    struct McpView {
        bool apply_pending = false; // (re)start or stop when no request is being answered
        bool running = false;
        std::string status;         // "Listening on ...", "Stopped", "Error: ..."
        std::string error;          // a refused port typed in the field
        bool token_shown = false;
        bool syncing = false;       // checkboxes being set from code: ignore their change
        bool port_invalid = false;  // the port field holds a refused value (red, reason in the hint)
        std::string copied_id;      // icon showing its check mark after a copy...
        std::chrono::steady_clock::time_point copied_until{}; // ...until then
        std::chrono::steady_clock::time_point regenerate_armed_until{}; // second click regenerates
    };
    McpView mcp;
    std::vector<sosip::WasapiDevice> sources;
    std::vector<sosip::WasapiDevice> players;
    int selected_account = -1;
    char number[128] = {};
    bool registered = false;
    bool call_mute_shown = false; // the call mute the microphone row shows now
    bool registering = false;
    bool engine_running = true; // false after a fatal EngineError
    // Detail of the last registration/engine problem; empty when none.
    std::string status_text;
    // Account card (new / edit). The password lives only in its DOM field,
    // which is emptied whenever the card closes.
    ui::TransportKind form_transport = ui::TransportKind::Udp;
    bool acard_open = false;
    int acard_index = -1; // -1 = a new account
    std::string acard_error;
    std::string form_error; // device choice problems, under the device choosers
    // Account list and its right-click menu (index -1 = closed).
    int account_menu_index = -1;
    float account_menu_x = 0.f;
    float account_menu_y = 0.f;
    bool account_menu_delete_armed = false;
    std::string accounts_shown; // what the list shows now; rebuilt when it changes
    std::chrono::steady_clock::time_point connected_at{};
    std::string ended_text; // "Call ended 1:23", shown for a moment after a connected call
    std::chrono::steady_clock::time_point ended_until{};
    // A failed call's error goes away after a while, or as soon as the
    // number is no longer the one that was there when the call failed.
    std::chrono::steady_clock::time_point error_until{};
    std::string error_number;
    HWND hwnd = nullptr;
    std::vector<std::string> log_lines;

    std::string document_path; // Full path to sosip.rml (set by window.cpp).
    // RmlUi runtime (UI thread only).
    Rml::Context *context = nullptr;
    Rml::ElementDocument *doc = nullptr;
    Rml::EventListener *listener = nullptr;
    ui::Tab active_tab = ui::Tab::Phone;
    ui::Popup open_popup = ui::Popup::None;
    bool logs_dirty = true;
    // History tab: search text, keys of the rows shown (top to bottom),
    // the selected row, and the right-click menu (key 0 = closed; x/y in
    // context pixels). history_dirty rebuilds the rows on the next refresh.
    std::string history_query;
    std::vector<std::uint64_t> history_visible;
    std::uint64_t history_selected = 0;
    std::uint64_t history_menu_key = 0;
    float history_menu_x = 0.f;
    float history_menu_y = 0.f;
    bool history_menu_clear_armed = false;
    bool history_menu_rec_armed = false; // "Delete recording" was clicked once
    bool history_dirty = true;
    // Contacts tab: the same as the history tab, plus the contact card (an
    // overlay; card_key 0 = a new contact).
    std::string contacts_query;
    std::vector<std::uint64_t> contacts_visible;
    std::uint64_t contacts_selected = 0;
    std::uint64_t contact_menu_key = 0;
    float contact_menu_x = 0.f;
    float contact_menu_y = 0.f;
    bool contact_menu_delete_armed = false;
    bool contacts_dirty = true;
    bool card_open = false;
    std::uint64_t card_key = 0;
    std::string card_error;
    // Frames left to force a full document re-layout after a display
    // change: RmlUi formats flex children at shrink-to-fit size during
    // hypothetical sizing and does not re-format them once the parent is
    // stretched, so a page shown for the first time keeps narrow children.
    int pending_layout_dirty = 0;
    // Last value written per element id and kind (text, class, display).
    // Rewriting unchanged text via SetInnerRML recreates the #text child
    // every frame, which clears RmlUi's hover state and swallows clicks.
    std::unordered_map<std::string, std::string> text_cache;
};

// Load assets/ui/sosip.rml via the context, show it and attach listeners.
// Returns false when the document cannot be loaded.
bool bridge_init(UiState &ui);

// Refresh dynamic texts, tabs, controls and the log list from UiState.
void bridge_refresh(UiState &ui);

// Handle one engine event posted as WM_APP_ENGINE_EVENT; takes ownership
// of the message (deletes it).
void bridge_handle_engine_event(UiState &ui, sosip::EngineEventMessage *message);

// Select the account at index in ui.store, sync device selections and ask
// the engine to load it. Returns "" on success, else why it was refused
// (no such account, a call is active, the engine is not running).
std::string select_account_index(UiState &ui, int index);

// Append a line to the window log (and to %APPDATA%\sosip\sosip.log).
void bridge_log(UiState &ui, const std::string &line);

// Report the result of the initial AccountStore::load.
void bridge_report_store_load(UiState &ui, bool ok, const std::string &error);

// Select the account chosen last (settings.json), else the first one.
void bridge_select_startup_account(UiState &ui);

// Report the result of the initial SettingsStore::load.
void bridge_report_settings_load(UiState &ui, bool ok, const std::string &error);

// Report the result of the initial ContactStore::load.
void bridge_report_contacts_load(UiState &ui, bool ok, const std::string &error);

// Report the result of the initial HistoryStore::load.
void bridge_report_history_load(UiState &ui, bool ok, const std::string &error);

// Drop listeners and RmlUi pointers; call before Rml::Shutdown.
void bridge_cleanup(UiState &ui);

// ---- Local control channel (src/ui/control.cpp), UI thread only ----

// Status as one JSON object. Never includes passwords.
std::string bridge_status_json(UiState &ui);

void bridge_set_tab(UiState &ui, ui::Tab tab);
void bridge_set_number(UiState &ui, const std::string &number);
// The next three return "" on success, else why nothing happened.
std::string bridge_press_dial(UiState &ui, int index);
// call, hangup, mute, accept, reject; the keys backspace (R), plus,
// clear (C); the toggles dnd, aa, hold (the connected call), rec (the
// connected call: pause or go on; between calls: record every call).
std::string bridge_press_action(UiState &ui, const std::string &action);
// Speaker or microphone ("speaker" / "mic"): percent 0-100 or -1 to keep,
// mute 0 / 1 or -1 to keep. The Windows endpoint itself: system-wide.
std::string bridge_set_level(UiState &ui, const std::string &device, int percent, int mute);
// Capture/playback devices as the Microphone/Speaker popups list them
// (re-enumerated first): {"account":..., "mic":{"selected":i,"devices":[...]},
// "speaker":{...}, "sounds":{...}}; index 0 is "Default", for the call sounds
// "Same as speaker".
std::string bridge_devices_json(UiState &ui);
// Choose the device for "mic" or "speaker" of the active account, or for the
// call sounds ("sounds", one choice for every account), by popup
// index (0 = Default) or, when index < 0, by device id ("" = Default). Same
// path as a click in the popup. "" on success, else why not.
std::string bridge_set_device(UiState &ui, const std::string &device, int index,
                              const std::string &id);
std::vector<std::string> bridge_log_tail(UiState &ui, int count);
void bridge_clear_logs(UiState &ui);

// The history rows as shown (search applied), as one JSON object:
// {"query":..., "total":N, "shown":M, "selected":i|-1, "menu_open":bool,
//  "menu_index":i|-1, "entries":[{"index":i, "direction":..., ...}]}.
std::string bridge_history_json(UiState &ui);
// Type a search into the history search field.
void bridge_history_search(UiState &ui, const std::string &query);
// Run what the mouse would on the shown row at index (search applied):
// "click" (number to the dialer), "double_click" (call it), "menu" (open
// the right-click menu at the row), or a menu item: "call", "copy",
// "add_contact", "play", "show_recording", "delete_recording" (to the Recycle
// Bin), "delete", "clear" (index ignored); none asks for confirmation.
// Returns "" on success, else why nothing happened.
std::string bridge_history_action(UiState &ui, int index, const std::string &action);

// The contact rows as shown (search applied), as one JSON object:
// {"query", "total", "shown", "selected", "menu_open", "menu_index",
//  "card_open", "card_mode" ("new"/"edit"/""), "card_error", "card" (the
//  card's fields while open), "entries":[{"index", "id", <fields>, "starred"}]}.
std::string bridge_contacts_json(UiState &ui);
// Type a search into the contacts search field.
void bridge_contacts_search(UiState &ui, const std::string &query);
// Run what the mouse would on the shown contact at index: "click",
// "double_click" (call), "menu", or a menu item: "call", "copy", "edit",
// "delete" (no confirmation); "new" opens an empty card (index ignored).
std::string bridge_contacts_action(UiState &ui, int index, const std::string &action);
// Type into the open contact card: fields by key (see contact_fields()),
// starred -1 = unchanged / 0 / 1; then finish "" (stay open), "submit"
// (the OK button) or "cancel". Returns "" or why it failed (a failed submit
// also shows the reason on the card).
std::string bridge_contact_card(UiState &ui,
                                const std::vector<std::pair<std::string, std::string>> &fields,
                                int starred, const std::string &finish);

// The accounts as one JSON object (never a password): {"active_index",
// "menu_open", "menu_index", "card_open", "card_mode", "card_error",
// "card" (fields while open, password only as "password_set"),
// "entries":[{"index", "id", "label", "display_name", "login", "server",
// "port", "transport", "auth_user", "regint", "active", "status"}]}.
std::string bridge_accounts_json(UiState &ui);
// "use", "edit", "delete" (no confirmation) on the account at index, or
// "new" (index ignored): the same code as the list, its menu and + New.
std::string bridge_account_action(UiState &ui, int index, const std::string &action);
// Type into the open account card: fields by key (display_name, login,
// server, port, transport, auth_user, regint, password), then finish ""
// (stay open), "submit" (OK) or "cancel".
std::string bridge_account_card(UiState &ui,
                                const std::vector<std::pair<std::string, std::string>> &fields,
                                const std::string &finish);

// The in-app MCP server. start: after the window is up (listens when it is
// enabled in settings.json); tick: every frame (applies changes once no
// request is being answered); shutdown: before control_stop.
void bridge_mcp_start(UiState &ui);
void bridge_mcp_tick(UiState &ui);
void bridge_mcp_shutdown(UiState &ui);
// Change its settings (-1 = keep): port 1024-65535, the token requirement,
// a new token; then on/off. reply_json: the settings now, never the token.
std::string bridge_mcp_settings(UiState &ui, int enabled, int port, int require_token, bool regenerate,
                                std::string &reply_json);
// Restart after the current request has been answered.
void bridge_mcp_restart(UiState &ui);

// Border boxes, in context pixels, of the shown elements that have an id
// (or of the ids listed): [{"id","x","y","w","h"}]. For layout checks.
std::string bridge_layout_json(UiState &ui, const std::vector<std::string> &ids);

// Record every call (-1 = keep, 0, 1) and the folder: null = keep, "" = the
// default one, else a full path of an existing folder. Returns "" or why not.
std::string bridge_recording_settings(UiState &ui, int enabled, const std::string *folder);
// Music for held calls on/off (-1 = keep) and its file: null = keep, "" = the
// built-in melody. The file is read afterwards: status tells how it went.
// Plays it in the speaker, as the other side hears it; false stops.
std::string bridge_listen(UiState &ui, bool on);
std::string bridge_hold_music(UiState &ui, int enabled, const std::string *file);
// Every loop: results of the jobs given to Explorer (ui/shell.h) and music that was read.
void bridge_shell_tick(UiState &ui);

// Feed a pointer gesture to the RmlUi context, as the Win32 backend does
// for real mouse input: a move to (x, y) in context pixels, then for phase
// "click" `clicks` press/release pairs of `button` (0 left, 1 right, 2
// middle); "down", "move" and "up" make a drag step by step. RmlUi then
// sends hover, mousedown, click, dblclick and drag events itself. For
// checking the UI's mouse handling when no real cursor can be used.
std::string bridge_mouse(UiState &ui, int x, int y, int button, int clicks, const std::string &phase);

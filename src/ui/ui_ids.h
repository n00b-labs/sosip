#pragma once

// Single source of truth for RmlUi element ids, event types and the
// enumerated UI state. The id strings must match assets/ui/sosip.rml;
// bridge.cpp must not contain id or event-type literals of its own.

#include <cstdint>
#include <string>
#include <string_view>

namespace ui {

// RmlUi event types.
constexpr const char *kEventClick = "click";
constexpr const char *kEventChange = "change";
constexpr const char *kEventKeyUp = "keyup";
constexpr const char *kEventSubmit = "submit";
constexpr const char *kEventKeyDown = "keydown";
constexpr const char *kEventBlur = "blur";
// Sent on the second press of a double click, after its first "click".
constexpr const char *kEventDblClick = "dblclick";
// Every mouse button; parameter "button": 0 left, 1 right, 2 middle
// (RmlUi's Win32 backend). "click" is sent for the left button only.
constexpr const char *kEventMouseDown = "mousedown";
constexpr int kMouseButtonRight = 1;

// Element ids from assets/ui/sosip.rml.
constexpr const char *kIdStatusDot = "status_dot";
constexpr const char *kIdStatusText = "status_text";
constexpr const char *kIdStatusDetail = "status_detail";
constexpr const char *kIdTabPhone = "tab_phone";
constexpr const char *kIdTabHistory = "tab_history";
constexpr const char *kIdTabContacts = "tab_contacts";
constexpr const char *kIdTabAccount = "tab_account";
constexpr const char *kIdTabLogs = "tab_logs";
constexpr const char *kIdPagePhone = "page_phone";
constexpr const char *kIdPageHistory = "page_history";
constexpr const char *kIdPageContacts = "page_contacts";
constexpr const char *kIdPageAccount = "page_account";
constexpr const char *kIdPageLogs = "page_logs";
constexpr const char *kIdAcctBtn = "acct_btn";
constexpr const char *kIdAcctLabel = "acct_label";
constexpr const char *kIdAcctPopup = "acct_popup";
constexpr const char *kIdNumberInput = "number_input";
constexpr const char *kIdCallDisplay = "call_display"; // its class is the call state
constexpr const char *kIdCallStatus = "call_status";
constexpr const char *kIdDialPrefix = "dial_";
constexpr const char *kIdControlsIdle = "controls_idle";
constexpr const char *kIdControlsActive = "controls_active";
constexpr const char *kIdControlsIncoming = "controls_incoming";
constexpr const char *kIdCallBtn = "call_btn";
constexpr const char *kIdHangupBtn = "hangup_btn";
constexpr const char *kIdAcceptBtn = "accept_btn";
constexpr const char *kIdRejectBtn = "reject_btn";
// R / + / C under the dial keys.
constexpr const char *kIdKeyDel = "key_del";
constexpr const char *kIdKeyPlus = "key_plus";
constexpr const char *kIdKeyClear = "key_clear";
// Speaker / microphone level rows (Windows endpoint volume).
constexpr const char *kIdSpkRow = "spk_row";
constexpr const char *kIdSpkMute = "spk_mute";
constexpr const char *kIdSpkVolume = "spk_volume";
constexpr const char *kIdSpkValue = "spk_value";
constexpr const char *kIdMicRow = "mic_row";
constexpr const char *kIdMicMute = "mic_mute";
constexpr const char *kIdMicVolume = "mic_volume";
constexpr const char *kIdMicValue = "mic_value";
// Toggles under the levels.
constexpr const char *kIdTogDnd = "tog_dnd";
constexpr const char *kIdTogAa = "tog_aa";
constexpr const char *kIdTogHold = "tog_hold";
constexpr const char *kIdTogRec = "tog_rec";
constexpr const char *kIdMicBtn = "mic_btn";
constexpr const char *kIdMicLabel = "mic_label";
constexpr const char *kIdMicPopup = "mic_popup";
constexpr const char *kIdSpeakerBtn = "speaker_btn";
constexpr const char *kIdSpeakerLabel = "speaker_label";
constexpr const char *kIdSpeakerPopup = "speaker_popup";
constexpr const char *kIdFormDisplayName = "form_display_name";
constexpr const char *kIdFormLogin = "form_login";
constexpr const char *kIdFormServer = "form_server";
constexpr const char *kIdFormPort = "form_port";
constexpr const char *kIdFormAuthUser = "form_auth_user";
constexpr const char *kIdFormRegint = "form_regint";
constexpr const char *kIdFormPassword = "form_password";
constexpr const char *kIdTransportUdp = "transport_udp";
constexpr const char *kIdTransportTcp = "transport_tcp";
constexpr const char *kIdFormError = "form_error";
// Account tab: the list, its menu and the account card (the card's inputs
// are the form_* ids above).
constexpr const char *kIdAccountNew = "account_new";
constexpr const char *kIdAccountList = "account_list";
constexpr const char *kIdAccountEmpty = "account_empty";
constexpr const char *kIdDevicesLabel = "devices_label";
constexpr const char *kIdDevicesHint = "devices_hint";
constexpr const char *kIdCallSounds = "call_sounds";
constexpr const char *kIdSoundsBtn = "sounds_btn";
constexpr const char *kIdSoundsLabel = "sounds_label";
constexpr const char *kIdSoundsPopup = "sounds_popup";
// Settings tab: call recording.
constexpr const char *kIdAutoRecord = "auto_record";
constexpr const char *kIdRecFolder = "rec_folder";
constexpr const char *kIdRecFolderChange = "rec_folder_change";
constexpr const char *kIdRecFolderOpen = "rec_folder_open";
// Settings tab: what a held call hears.
constexpr const char *kIdHoldMusic = "hold_music";
constexpr const char *kIdHoldMusicName = "hold_music_name";
constexpr const char *kIdHoldMusicPlay = "hold_music_play";
constexpr const char *kIdHoldMusicReset = "hold_music_reset";
constexpr const char *kIdHoldMusicChange = "hold_music_change";
constexpr const char *kIdAccountMenu = "account_menu";
constexpr const char *kIdAMenuTitle = "amenu_title";
constexpr const char *kIdAMenuUse = "amenu_use";
constexpr const char *kIdAMenuEdit = "amenu_edit";
constexpr const char *kIdAMenuDelete = "amenu_delete";
constexpr const char *kIdAccountCard = "account_card";
constexpr const char *kIdACardTitle = "acard_title";
constexpr const char *kIdACardError = "acard_error";
constexpr const char *kIdACardOk = "acard_ok";
constexpr const char *kIdACardCancel = "acard_cancel";
// Settings tab: the in-app MCP server.
constexpr const char *kIdMcpEnabled = "mcp_enabled";
constexpr const char *kIdMcpStatus = "mcp_status";
constexpr const char *kIdMcpDot = "mcp_dot";
constexpr const char *kIdMcpAddress = "mcp_address";
constexpr const char *kIdMcpAddressBox = "mcp_address_box";
constexpr const char *kIdMcpAddressCopy = "mcp_address_copy";
constexpr const char *kIdMcpPort = "mcp_port";
constexpr const char *kIdMcpPortRow = "mcp_port_row";
constexpr const char *kIdMcpPortHint = "mcp_port_hint";
constexpr const char *kIdMcpRequireToken = "mcp_require_token";
constexpr const char *kIdMcpTokenRow = "mcp_token_row";
constexpr const char *kIdMcpToken = "mcp_token";
constexpr const char *kIdMcpTokenShow = "mcp_token_show";
constexpr const char *kIdMcpTokenCopy = "mcp_token_copy";
constexpr const char *kIdMcpTokenNew = "mcp_token_new";
constexpr const char *kIdMcpError = "mcp_error";
constexpr const char *kIdMcpCopyConfig = "mcp_copy_config";
constexpr const char *kIdMcpRestart = "mcp_restart";
constexpr const char *kIdClearLogs = "clear_logs";
constexpr const char *kIdLogs = "logs";
constexpr const char *kIdHistorySearch = "history_search";
constexpr const char *kIdHistorySearchClear = "history_search_clear";
constexpr const char *kIdHistoryCount = "history_count";
constexpr const char *kIdHistoryList = "history_list";
constexpr const char *kIdHistoryEmpty = "history_empty";
// Right-click menu of a history row (a positioned RML popup).
constexpr const char *kIdHistoryMenu = "history_menu";
constexpr const char *kIdMenuTitle = "menu_title";
constexpr const char *kIdMenuCall = "menu_call";
constexpr const char *kIdMenuCopy = "menu_copy";
constexpr const char *kIdMenuAddContact = "menu_add_contact";
// Shown for a recorded call only.
constexpr const char *kIdMenuRecSep = "menu_rec_sep";
constexpr const char *kIdMenuPlay = "menu_play";
constexpr const char *kIdMenuShowRec = "menu_show_rec";
constexpr const char *kIdMenuDeleteRec = "menu_delete_rec";
constexpr const char *kIdMenuDelete = "menu_delete";
constexpr const char *kIdMenuClear = "menu_clear";
// Contacts tab.
constexpr const char *kIdContactSearch = "contact_search";
constexpr const char *kIdContactSearchClear = "contact_search_clear";
constexpr const char *kIdContactNew = "contact_new";
constexpr const char *kIdContactCount = "contact_count";
constexpr const char *kIdContactList = "contact_list";
constexpr const char *kIdContactEmpty = "contact_empty";
// Right-click menu of a contact row.
constexpr const char *kIdContactMenu = "contact_menu";
constexpr const char *kIdCMenuTitle = "cmenu_title";
constexpr const char *kIdCMenuCall = "cmenu_call";
constexpr const char *kIdCMenuCopy = "cmenu_copy";
constexpr const char *kIdCMenuEdit = "cmenu_edit";
constexpr const char *kIdCMenuDelete = "cmenu_delete";
// Contact card (an in-window overlay). Its text inputs are
// "card_<field key>", the keys of sosip::contact_fields().
constexpr const char *kIdContactCard = "contact_card";
constexpr const char *kIdCardTitle = "card_title";
constexpr const char *kIdCardStarred = "card_starred";
constexpr const char *kIdCardError = "card_error";
constexpr const char *kIdCardOk = "card_ok";
constexpr const char *kIdCardCancel = "card_cancel";
constexpr const char *kCardFieldPrefix = "card_";

// Popup item ids are generated as "pop_<kind>_<index>" by build_popup().
constexpr const char *kPopPrefix = "pop_";
// History rows are "hrow_<key>", key = HistoryEntry::key (never 0).
constexpr const char *kHistoryRowPrefix = "hrow_";
// Contact rows are "crow_<key>", key = Contact::key (never 0).
constexpr const char *kContactRowPrefix = "crow_";
// Account rows are "arow_<index + 1>" (index into AccountStore::accounts).
constexpr const char *kAccountRowPrefix = "arow_";

enum class Tab { Phone, History, Contacts, Account, Logs };

enum class Popup { None = -1, Accounts = 0, Microphone = 1, Speaker = 2, Sounds = 3 };

enum class TransportKind { Udp, Tcp };

inline std::string dial_id(int index) {
    return std::string(kIdDialPrefix) + std::to_string(index);
}

// Dial index for a dial button id, or -1 when the id is not a dial button.
inline int parse_dial_id(std::string_view id) {
    if (!id.starts_with(kIdDialPrefix) || id.size() == std::string_view(kIdDialPrefix).size())
        return -1;
    try {
        return std::stoi(std::string(id.substr(std::string_view(kIdDialPrefix).size())));
    } catch (...) {
        return -1;
    }
}

inline std::string pop_id(Popup kind, int index) {
    return std::string(kPopPrefix) + std::to_string(static_cast<int>(kind)) + "_" +
           std::to_string(index);
}

// Parse a "pop_<kind>_<index>" popup item id. Returns false when the id
// does not have that shape or the kind is out of range.
inline bool parse_pop_id(std::string_view id, Popup &kind, int &index) {
    if (!id.starts_with(kPopPrefix))
        return false;
    const std::string_view rest = id.substr(std::string_view(kPopPrefix).size());
    const std::string_view::size_type sep = rest.find('_');
    if (sep == std::string_view::npos)
        return false;
    int k = 0;
    try {
        k = std::stoi(std::string(rest.substr(0, sep)));
        index = std::stoi(std::string(rest.substr(sep + 1)));
    } catch (...) {
        return false;
    }
    if (k < static_cast<int>(Popup::Accounts) || k > static_cast<int>(Popup::Sounds))
        return false;
    kind = static_cast<Popup>(k);
    return true;
}

inline std::string history_row_id(std::uint64_t key) {
    return std::string(kHistoryRowPrefix) + std::to_string(key);
}

inline std::string contact_row_id(std::uint64_t key) {
    return std::string(kContactRowPrefix) + std::to_string(key);
}

inline std::string card_field_id(std::string_view field_key) {
    return std::string(kCardFieldPrefix) + std::string(field_key);
}

// Key of a "<prefix><key>" row id, or 0 when the id has another shape.
inline std::uint64_t parse_row_id(std::string_view prefix, std::string_view id) {
    if (!id.starts_with(prefix) || id.size() == prefix.size() || id.size() > prefix.size() + 20)
        return 0;
    std::uint64_t key = 0;
    for (const char c : id.substr(prefix.size())) {
        if (c < '0' || c > '9')
            return 0;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (key > (UINT64_MAX - digit) / 10)
            return 0;
        key = key * 10 + digit;
    }
    return key;
}

// History key of a row id, or 0 when the id is not a history row.
inline std::uint64_t parse_history_row_id(std::string_view id) {
    return parse_row_id(kHistoryRowPrefix, id);
}

// Contact key of a row id, or 0 when the id is not a contact row.
inline std::uint64_t parse_contact_row_id(std::string_view id) {
    return parse_row_id(kContactRowPrefix, id);
}

inline std::string account_row_id(int index) {
    return std::string(kAccountRowPrefix) + std::to_string(index + 1);
}

// Account index of a row id, or -1 when the id is not an account row.
inline int parse_account_row_id(std::string_view id) {
    const std::uint64_t n = parse_row_id(kAccountRowPrefix, id);
    return n == 0 || n > 1000000 ? -1 : static_cast<int>(n - 1);
}

// parse_row_id's shape for account rows (non-zero when it is one).
inline std::uint64_t parse_account_row_key(std::string_view id) {
    return parse_row_id(kAccountRowPrefix, id);
}

} // namespace ui

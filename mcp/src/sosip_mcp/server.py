"""sosip-mcp: an MCP server that lets an agent drive sosip and check its own work.

It talks to the open window over its local control channel (127.0.0.1,
port+token in %APPDATA%\\sosip\\control.json) and runs the existing CLI
modes (headless calls, --version, --list-devices). It never reimplements
the SIP engine and never clicks the mouse: tabs, dialpad and call buttons
are pressed by the window itself.
"""

from __future__ import annotations

import inspect
import json
import re
import time
from pathlib import Path
from typing import Any, Literal

import anyio
from mcp.server.fastmcp import FastMCP, Image
from mcp.server.fastmcp.exceptions import ToolError
from mcp.types import TextContent, ToolAnnotations
from pydantic import BaseModel, Field

from . import app, cli, locate

INSTRUCTIONS = """\
sosip: a small Windows SIP softphone (baresip/re, RmlUi). The window has five tabs: phone (number, dialpad,
call controls, R/+/C keys, speaker/mic levels, DND/AA/HOLD/REC toggles), history (past calls, search,
right-click menu), contacts (address book, search, contact card), account (account list with the active
one, account card, devices) and logs.

Work method: get_status first, and again whenever something fails.
1. app_status for the open window: tab, call state, registration, the number typed, the selected account.
   If no window runs, say so and ask the user to open it; never start, stop or kill it yourself.
2. app_control switches tabs, types numbers, presses dial keys and call buttons, as if by hand.
   A call (press call) is a real call to a real peer: only when the user asked for it.
3. app_screenshot to see a tab before and after a change; the window takes the picture itself.
   app_history lists the call history rows as shown (search applied); app_control history_action
   clicks, double-clicks or right-clicks a row, or runs a menu item (double_click/call is a real call).
   app_contacts lists the address book the same way; app_control contacts_action / contact_card
   drive its rows, menu and the contact card (new/edit, fields, OK/Cancel).
   app_devices lists microphones/speakers and the choice; app_control set_device picks one.
   Shortcuts: make_call(number), hangup(), answer(), add_account(...), add_contact(name, number).
   app_accounts lists the accounts (never passwords); app_control account_action / account_card use,
   edit, delete or add one (account_card takes a password: only for test accounts on 127.0.0.1).
4. list_devices and list_accounts for the CLI state; headless_call runs a CLI call without the window
   (loopback by default; a non-127.0.0.1 peer needs allow_external=true, only when the user asked;
   external peers are not reachable this way: the CLI modes bind SIP to 127.0.0.1).
5. Passwords are never returned by any tool: accounts live DPAPI-protected in %APPDATA%\\sosip\\accounts.json."""

mcp = FastMCP("sosip", instructions=INSTRUCTIONS, log_level="WARNING")


def tool(annotations: ToolAnnotations):
    def wrap(fn):
        fn.__doc__ = inspect.cleandoc(fn.__doc__ or "")
        return mcp.tool(annotations=annotations)(fn)
    return wrap


def ann(title: str, *, ro: bool = False, destructive: bool = False, idempotent: bool = False) -> ToolAnnotations:
    return ToolAnnotations(title=title, readOnlyHint=ro, destructiveHint=destructive,
                           idempotentHint=idempotent, openWorldHint=destructive)


async def call(fn, *args, **kw):
    try:
        return await anyio.to_thread.run_sync(lambda: fn(*args, **kw))
    except app.SosipError as e:
        raise ToolError(e.render()) from e
    except Exception as e:  # a bug or an unforeseen OS error: still an answer the agent can act on
        raise ToolError(app.SosipError(f"unexpected {type(e).__name__}: {e}",
                                       "get_status, then retry; report it if it repeats.").render()) from e


class Status(BaseModel):
    exe: str | None
    version: str
    window_running: bool
    window: dict | None = Field(description="app_status payload, or null when no window runs")
    problems: list[str]
    next: str


def _one_line(e: app.SosipError) -> str:
    return e.render().replace("\nFix: ", " Fix: ")


def _status() -> Status:
    problems: list[str] = []
    exe = locate.sosip_exe()
    version = ""
    if exe is None:
        problems.append(_one_line(locate.exe_missing()))
    else:
        try:
            r = cli.run(["--version"], timeout=30)
            version = "\n".join((r.stdout + r.stderr).splitlines()[:2])
            if r.rc != 0:
                problems.append(f"--version failed (exit {r.rc}): {r.tail()}")
        except app.SosipError as e:
            problems.append(_one_line(e))
    window = None
    if app.running():
        try:
            window = app.ask("status", timeout=5)
        except app.SosipError as e:
            problems.append(f"window runs but status failed: {_one_line(e)}")
    else:
        problems.append("no sosip window is running (or it takes no control commands)")
    nxt = "app_status, then app_control to switch tabs or press keys" if window else \
        "ask the user to open sosip, then get_status again"
    return Status(exe=str(exe) if exe else None, version=version,
                  window_running=window is not None, window=window, problems=problems, next=nxt)


@tool(ann("Status: exe, version, window", ro=True, idempotent=True))
async def get_status() -> Status:
    """Check the sosip build and the open window. Call it first and after any failure.
    Returns: exe, version, window_running, window (its status, or null), problems, next."""
    return await call(_status)


class AppStatus(BaseModel):
    tab: str
    call_state: str
    peer_uri: str
    muted: bool
    registered: bool
    registering: bool
    status_text: str
    number: str
    selected_account_index: int
    selected_account_id: str
    account_label: str
    accounts: int
    sources: int
    players: int
    log_lines: int
    history_entries: int = 0
    contacts: int = 0
    card_open: bool = False
    dnd: bool = False
    auto_answer: bool = False
    on_hold: bool = False
    recording: bool = False
    auto_record: bool = False
    recordings_dir: str = ""
    hold_music: dict | None = None
    speaker: dict | None = None
    mic: dict | None = None
    next: str


def _app_status() -> AppStatus:
    s = app.ask("status")
    nxt = {"Idle": "app_control set_tab to phone, then set_number and press call",
           "IncomingRinging": "press accept or reject",
           "Connecting": "wait; app_status again",
           "OutgoingRinging": "wait; app_status again",
           "Connected": "press mute, hold, rec or hangup; dial keys send DTMF",
           "Ending": "app_status again until Idle",
           "Failed": "read status_text and app_log"}.get(s["call_state"], "app_status again")
    return AppStatus(**{k: s[k] for k in AppStatus.model_fields if k in s}, next=nxt)


@tool(ann("The running window: status", ro=True, idempotent=True))
async def app_status() -> AppStatus:
    """See what the open sosip window is doing: active tab, call state, registration,
    the typed number, the selected account (id and label only, never a password).
    Errors when no window runs."""
    return await call(_app_status)


class AppAnswer(BaseModel):
    action: str
    detail: dict
    next: str


DIAL_KEYS = ("1", "2", "3", "4", "5", "6", "7", "8", "9", "*", "0", "#")
TABS = ("phone", "history", "contacts", "account", "logs")
HISTORY_ACTIONS = ("click", "double_click", "menu", "call", "copy", "add_contact", "play", "show_recording",
                   "delete_recording", "delete", "clear")
CONTACTS_ACTIONS = ("click", "double_click", "menu", "call", "copy", "edit", "delete", "new")
CONTACT_FIELDS = ("name", "number")
PRESS_ACTIONS = ("call", "hangup", "mute", "accept", "reject", "backspace", "plus", "clear",
                 "dnd", "aa", "hold", "rec")
ACCOUNT_ACTIONS = ("use", "edit", "delete", "menu", "new")
ACCOUNT_FIELDS = ("display_name", "login", "server", "port", "transport", "auth_user", "regint", "password")


def _app_control(action: str, changes: dict[str, Any] | None) -> AppAnswer:
    changes = changes or {}
    if action == "set_tab":
        tab = changes.get("tab")
        if tab not in TABS:
            raise app.SosipError(f"unknown tab: {tab!r}", "use phone, history, contacts, account or logs")
        app.ask("set_tab", tab=tab)
        r = {"tab": tab}
        nxt = "app_screenshot to see the tab, or app_status for its state"
    elif action == "set_number":
        number = changes.get("number")
        if not isinstance(number, str):
            raise app.SosipError("set_number needs changes={\"number\": \"...\"}", "pass the number as text")
        app.ask("set_number", number=number)
        r = {"number": number}
        nxt = "press call to dial, or dial a key to append a digit"
    elif action == "dial":
        key = changes.get("key")
        if not isinstance(key, str) or key not in DIAL_KEYS:
            raise app.SosipError(f"unknown dial key: {key!r}", "use one of 1-9, *, 0, #")
        app.ask("dial", key=key)
        r = {"key": key}
        nxt = "app_status to see the number; during a Connected call the key is DTMF"
    elif action == "press":
        press = changes.get("press")
        if press not in PRESS_ACTIONS:
            raise app.SosipError(f"unknown press: {press!r}", "use " + ", ".join(PRESS_ACTIONS))
        app.ask("press", action=press)
        r = {"press": press}
        nxt = "app_status to see the call state"
    elif action == "select_account":
        index = changes.get("index")
        if not isinstance(index, int):
            raise app.SosipError("select_account needs changes={\"index\": N}", "pass an integer index")
        app.ask("select_account", index=index)
        r = {"index": index}
        nxt = "app_status: registration starts for the new account"
    elif action == "clear_logs":
        app.ask("clear_logs")
        r = {}
        nxt = "app_log for the fresh log"
    elif action == "history_search":
        query = changes.get("query")
        if not isinstance(query, str):
            raise app.SosipError("history_search needs changes={\"query\": \"...\"}", "pass the search text; \"\" clears it")
        app.ask("history_search", query=query)
        r = {"query": query}
        nxt = "app_history for the rows that match"
    elif action == "history_action":
        what = changes.get("action")
        if what not in HISTORY_ACTIONS:
            raise app.SosipError(f"unknown history action: {what!r}", "use " + ", ".join(HISTORY_ACTIONS))
        args: dict[str, Any] = {"action": what}
        if what != "clear":
            index = changes.get("index")
            if isinstance(index, bool) or not isinstance(index, int) or index < 0:
                raise app.SosipError("history_action needs changes={\"action\": ..., \"index\": N}",
                                     "N is a row index from app_history")
            args["index"] = index
        app.ask("history_action", **args)
        r = args
        nxt = {"double_click": "app_status: the call starts on the phone tab",
               "call": "app_status: the call starts on the phone tab",
               "menu": "app_screenshot to see the menu at the row"}.get(what, "app_history for the rows now")
    elif action == "level":
        device = changes.get("device")
        if device not in ("speaker", "mic"):
            raise app.SosipError(f"unknown device: {device!r}", "use speaker or mic")
        args = {"device": device}
        if "percent" in changes:
            pct = changes["percent"]
            if isinstance(pct, bool) or not isinstance(pct, int) or not 0 <= pct <= 100:
                raise app.SosipError(f"percent={pct!r} is out of range", "use an integer 0-100")
            args["percent"] = pct
        if "mute" in changes:
            if not isinstance(changes["mute"], bool):
                raise app.SosipError("mute must be true or false", "pass a boolean")
            args["mute"] = changes["mute"]
        if len(args) == 1:
            raise app.SosipError("level needs percent and/or mute", "e.g. {\"device\": \"speaker\", \"percent\": 50}")
        app.ask("level", **args)
        r = args
        nxt = "app_status shows speaker/mic levels (system-wide Windows endpoint volume)"
    elif action == "set_device":
        device = changes.get("device")
        if device not in ("mic", "speaker", "sounds"):
            raise app.SosipError(f"unknown device: {device!r}", "use mic, speaker or sounds")
        args = {"device": device}
        if "index" in changes:
            index = changes["index"]
            if isinstance(index, bool) or not isinstance(index, int) or index < 0:
                raise app.SosipError(f"index={index!r} is not a device index",
                                     "use an index from app_devices (0 = Default)")
            args["index"] = index
        elif isinstance(changes.get("id"), str):
            args["id"] = changes["id"]
        else:
            raise app.SosipError("set_device needs index or id", "e.g. {\"device\": \"mic\", \"index\": 1}")
        app.ask("set_device", **args)
        r = args
        nxt = "app_devices shows the new choice; it applies from the next call"
    elif action == "recording_settings":
        args = {}
        if "enabled" in changes:
            if not isinstance(changes["enabled"], bool):
                raise app.SosipError("enabled must be true or false", "pass a boolean")
            args["enabled"] = changes["enabled"]
        if "folder" in changes:
            if not isinstance(changes["folder"], str):
                raise app.SosipError("folder must be text", "pass a full path, or \"\" for the default folder")
            args["folder"] = changes["folder"]
        if not args:
            raise app.SosipError("recording_settings needs enabled and/or folder", "e.g. {\"enabled\": true}")
        app.ask("recording_settings", **args)
        r = args
        nxt = "app_status shows auto_record and recordings_dir; they apply from the next recording"
    elif action == "hold_music":
        args = {}
        if "enabled" in changes:
            if not isinstance(changes["enabled"], bool):
                raise app.SosipError("enabled must be true or false", "pass a boolean")
            args["enabled"] = changes["enabled"]
        if "file" in changes:
            if not isinstance(changes["file"], str):
                raise app.SosipError("file must be text", "pass a full path, or \"\" for the built-in melody")
            args["file"] = changes["file"]
        if not args:
            raise app.SosipError("hold_music needs enabled and/or file", "e.g. {\"enabled\": true}")
        app.ask("hold_music", **args)
        r = args
        nxt = "app_status: hold_music.ready, or hold_music.error when the file cannot be played"
    elif action == "account_action":
        what = changes.get("action")
        if what not in ACCOUNT_ACTIONS:
            raise app.SosipError(f"unknown account action: {what!r}", "use " + ", ".join(ACCOUNT_ACTIONS))
        args = {"action": what}
        if what != "new":
            index = changes.get("index")
            if isinstance(index, bool) or not isinstance(index, int) or index < 0:
                raise app.SosipError("account_action needs changes={\"action\": ..., \"index\": N}",
                                     "N is an index from app_accounts")
            args["index"] = index
        app.ask("account_action", **args)
        r = args
        nxt = "app_accounts for the list and the card"
    elif action == "account_card":
        args = {}
        for key, value in changes.items():
            if key in ("submit", "cancel"):
                if not isinstance(value, bool):
                    raise app.SosipError(f"{key} must be true or false", "pass a boolean")
            elif key not in ACCOUNT_FIELDS:
                raise app.SosipError(f"unknown account field: {key!r}",
                                     "use " + ", ".join(ACCOUNT_FIELDS) + ", submit or cancel")
            elif key in ("port", "regint"):
                if isinstance(value, bool) or not isinstance(value, (int, str)):
                    raise app.SosipError(f"{key} must be a number", "pass an integer")
            elif not isinstance(value, str):
                raise app.SosipError(f"account field {key} must be text", "pass a string")
            args[key] = value
        if args.get("submit") and args.get("cancel"):
            raise app.SosipError("account_card takes submit or cancel, not both", "pick one")
        app.ask("account_card", **args)
        r = {k: ("***" if k == "password" else v) for k, v in args.items()}
        nxt = "app_accounts: card_open false after a submit that worked; card_error says why not"
    elif action == "mcp_settings":
        args = {}
        for key in ("enabled", "require_token", "regenerate_token"):
            if key in changes:
                if not isinstance(changes[key], bool):
                    raise app.SosipError(f"{key} must be true or false", "pass a boolean")
                args[key] = changes[key]
        if "port" in changes:
            port = changes["port"]
            if isinstance(port, bool) or not isinstance(port, int) or not 1024 <= port <= 65535:
                raise app.SosipError(f"port={port!r} is out of range", "use an integer 1024-65535")
            args["port"] = port
        unknown = set(changes) - {"enabled", "require_token", "regenerate_token", "port"}
        if unknown:
            raise app.SosipError(f"unknown mcp_settings keys: {sorted(unknown)}",
                                 "use enabled, port, require_token, regenerate_token")
        r = app.ask("mcp_settings", **args)
        r = {k: v for k, v in r.items() if k != "ok"}
        nxt = "the in-app HTTP MCP server applies this at once; app_status shows mcp"
    elif action == "mcp_restart":
        app.ask("mcp_restart")
        r = {}
        nxt = "the in-app HTTP MCP server restarts after this answer"
    elif action == "contacts_search":
        query = changes.get("query")
        if not isinstance(query, str):
            raise app.SosipError("contacts_search needs changes={\"query\": \"...\"}", "pass the search text; \"\" clears it")
        app.ask("contacts_search", query=query)
        r = {"query": query}
        nxt = "app_contacts for the rows that match"
    elif action == "contacts_action":
        what = changes.get("action")
        if what not in CONTACTS_ACTIONS:
            raise app.SosipError(f"unknown contacts action: {what!r}", "use " + ", ".join(CONTACTS_ACTIONS))
        args = {"action": what}
        if what != "new":
            index = changes.get("index")
            if isinstance(index, bool) or not isinstance(index, int) or index < 0:
                raise app.SosipError("contacts_action needs changes={\"action\": ..., \"index\": N}",
                                     "N is a row index from app_contacts")
            args["index"] = index
        app.ask("contacts_action", **args)
        r = args
        nxt = {"double_click": "app_status: the call starts on the phone tab",
               "call": "app_status: the call starts on the phone tab",
               "menu": "app_screenshot to see the menu at the row",
               "new": "contact_card to fill and submit the card",
               "edit": "contact_card to change fields and submit"}.get(what, "app_contacts for the rows now")
    elif action == "contact_card":
        args = {}
        for key, value in changes.items():
            if key in ("starred", "submit", "cancel"):
                if not isinstance(value, bool):
                    raise app.SosipError(f"{key} must be true or false", "pass a boolean")
            elif key not in CONTACT_FIELDS:
                raise app.SosipError(f"unknown contact field: {key!r}",
                                     "use " + ", ".join(CONTACT_FIELDS) + ", starred, submit or cancel")
            elif not isinstance(value, str):
                raise app.SosipError(f"contact field {key} must be text", "pass a string")
            args[key] = value
        if args.get("submit") and args.get("cancel"):
            raise app.SosipError("contact_card takes submit or cancel, not both", "pick one")
        app.ask("contact_card", **args)
        r = args
        nxt = "app_contacts: card_open false after a submit that worked; card_error says why not"
    else:
        raise app.SosipError(f"unknown action: {action!r}",
                             "use set_tab, set_number, dial, press, select_account, clear_logs, "
                             "history_search, history_action, contacts_search, contacts_action, contact_card, "
                             "level, set_device, recording_settings, hold_music, account_action, account_card, mcp_settings or "
                             "mcp_restart")
    return AppAnswer(action=action, detail=r, next=nxt)


@tool(ann("The running window: drive it", destructive=True))
async def app_control(action: Literal["set_tab", "set_number", "dial", "press", "select_account", "clear_logs",
                                     "history_search", "history_action", "contacts_search", "contacts_action",
                                     "contact_card", "level", "set_device", "recording_settings", "hold_music",
                                     "account_action", "account_card",
                                     "mcp_settings", "mcp_restart"],
                      changes: dict[str, Any] | None = None) -> AppAnswer:
    """Drive the user's open sosip window, as if its own tabs and buttons were pressed.
    set_tab: changes={"tab": "phone"|"history"|"contacts"|"account"|"logs"}.
    set_number: changes={"number": "..."} (replaces the dialed number).
    dial: changes={"key": "1".."9"|"*"|"0"|"#"} (appends; DTMF while Connected).
    press: changes={"press": ...}: call (a real call), hangup, mute, accept, reject; the keys
    backspace (R: delete the last character), plus, clear (C: empty the number); the toggles
    dnd, aa (auto answer), hold (the connected call: hold or resume), rec (in a connected call:
    start, pause or go on recording it, one file per call; otherwise: record every call on/off).
    level: changes={"device": "speaker"|"mic", "percent": 0-100, "mute": bool} — the Windows
    endpoint volume of the active account's device: system-wide.
    set_device: changes={"device": "mic"|"speaker"|"sounds", "index": N} (N from app_devices, 0 = Default)
    or {"device": ..., "id": "<device id>"} — which device the active account uses (next call);
    sounds: where ringing and the other call signals play, for every account (0 = Same as speaker).
    recording_settings: changes={"enabled": bool, "folder": "<full path>"} — record every call from its
    answer, and where the WAV files go (an existing folder; "" = the default one).
    hold_music: changes={"enabled": bool, "file": "<full path>"} — what the other side hears on hold: an
    mp3, wav, m4a, wma, flac or aac file ("" = the built-in melody); off: what the server plays.
    select_account: changes={"index": N}; clear_logs: no changes.
    history_search: changes={"query": "..."} (types into the history search; "" clears it).
    history_action: changes={"action": ..., "index": N}, N = a row index from app_history:
    click (number to the dialer), double_click (calls it — a real call), menu (opens the
    right-click menu at the row), or a menu item: call (a real call), copy, add_contact (opens the
    contact card filled from the call), play (the recording, in the user's player), show_recording
    (in its folder), delete_recording (to the Recycle Bin), delete, clear (all rows, no index); none
    asks for confirmation, and deleting a row keeps its recording.
    contacts_search: changes={"query": "..."}.
    contacts_action: changes={"action": ..., "index": N}, N from app_contacts: click, double_click
    (a real call), menu, call (a real call), copy, edit (opens the card), delete (no confirmation);
    {"action": "new"} opens an empty card.
    contact_card: types into the open card, as the OK/Cancel buttons do: changes={"name": "...",
    "number": "...", "starred": bool, "submit": true | "cancel": true}. A refused submit keeps the card open
    and the error says why (e.g. a number with spaces).
    account_action: changes={"action": "use"|"edit"|"delete"|"menu", "index": N} or {"action": "new"};
    delete has no confirmation here. account_card: changes={display_name, login, server, port,
    transport ("udp"/"tcp"), auth_user, regint, password, "submit": true | "cancel": true}; on edit an
    empty password keeps the stored one. Use only test accounts (server 127.0.0.1) unless the user asked.
    mcp_settings: changes={"enabled": bool, "port": 1024-65535, "require_token": bool,
    "regenerate_token": true} — the window's own HTTP MCP server (127.0.0.1 only); never returns the
    token. mcp_restart: no changes; the server restarts after answering.
    The window refuses an action its state does not allow (e.g. press call with no number):
    the error says why and what to do. Returns: action, detail, next."""
    return await call(_app_control, action, changes)


class HistoryRow(BaseModel):
    index: int
    direction: str
    number: str
    name: str
    uri: str
    time: int
    time_text: str
    duration: int
    result: str
    error: str
    recording: str = ""


class AppHistory(BaseModel):
    query: str
    total: int
    shown: int
    selected: int
    menu_open: bool
    menu_index: int
    entries: list[HistoryRow]
    next: str


def _app_history() -> AppHistory:
    h = app.ask("history")
    rows = [HistoryRow(**{k: e[k] for k in HistoryRow.model_fields if k in e}) for e in h.get("entries", [])]
    return AppHistory(**{k: h[k] for k in AppHistory.model_fields if k not in ("entries", "next")},
                      entries=rows,
                      next="app_control history_action with a row index; history_search to filter")


@tool(ann("The running window: call history", ro=True, idempotent=True))
async def app_history() -> AppHistory:
    """List the call history rows exactly as the History tab shows them (newest first, the
    search applied): index, direction (in/out/missed), number, name, uri, time (Unix s) and
    time_text, duration (s), result (answered/missed/rejected/cancelled/failed), error,
    recording (full path of the call's WAV file, "" when it was not recorded).
    Also the search text, totals, the selected row and the open menu's row (-1 = none)."""
    return await call(_app_history)


class AccountRow(BaseModel):
    index: int
    id: str
    label: str
    display_name: str
    login: str
    server: str
    port: int
    transport: str
    auth_user: str
    regint: int
    active: bool
    status: str


class AppAccounts(BaseModel):
    active_index: int
    menu_open: bool
    menu_index: int
    card_open: bool
    card_mode: str
    card_error: str
    card: dict | None = Field(default=None, description="the card's fields while open (password only as password_set)")
    entries: list[AccountRow]
    next: str


def _app_accounts() -> AppAccounts:
    a = app.ask("accounts")
    rows = [AccountRow(**{k: e[k] for k in AccountRow.model_fields if k in e}) for e in a.get("entries", [])]
    return AppAccounts(**{k: a[k] for k in AppAccounts.model_fields if k in a and k not in ("entries", "next")},
                       entries=rows, next="app_control account_action / account_card")


@tool(ann("The running window: accounts", ro=True, idempotent=True))
async def app_accounts() -> AppAccounts:
    """List the stored accounts as the Account tab shows them: index, id, label, login, server, port,
    transport, auth_user, regint, which one is active and its registration status. Never a password.
    Also the right-click menu and the account card (card_open, card_mode new/edit, card_error, fields)."""
    return await call(_app_accounts)


class DeviceRow(BaseModel):
    index: int
    id: str
    name: str


class DeviceChoice(BaseModel):
    selected: int = Field(description="index of the chosen device; 0 = Default, -1 = a stored id not present now")
    devices: list[DeviceRow]


class AppDevices(BaseModel):
    account: str
    mic: DeviceChoice
    speaker: DeviceChoice
    sounds: DeviceChoice | None = Field(None, description="where the call sounds play; 0 = Same as speaker")
    next: str


def _app_devices() -> AppDevices:
    d = app.ask("devices")
    return AppDevices(account=d.get("account", ""), mic=DeviceChoice(**d["mic"]),
                      speaker=DeviceChoice(**d["speaker"]),
                      sounds=DeviceChoice(**d["sounds"]) if "sounds" in d else None,
                      next="app_control set_device to choose; app_control level for the volume")


@tool(ann("The running window: audio devices", ro=True, idempotent=True))
async def app_devices() -> AppDevices:
    """The microphones and speakers the window offers for the active account (re-read from Windows),
    with the current choice: index 0 is Default. Choose one with app_control set_device."""
    return await call(_app_devices)


class ContactRow(BaseModel):
    index: int
    id: str
    name: str
    number: str
    starred: bool


class AppContacts(BaseModel):
    query: str
    total: int
    shown: int
    selected: int
    menu_open: bool
    menu_index: int
    card_open: bool
    card_mode: str
    card_error: str
    card: dict | None = Field(default=None, description="the card's fields while it is open")
    entries: list[ContactRow]
    next: str


def _app_contacts() -> AppContacts:
    c = app.ask("contacts")
    rows = [ContactRow(**{k: e[k] for k in ContactRow.model_fields if k in e}) for e in c.get("entries", [])]
    return AppContacts(**{k: c[k] for k in AppContacts.model_fields if k in c and k not in ("entries", "next")},
                       entries=rows,
                       next="app_control contacts_action with a row index, or contact_card while a card is open")


@tool(ann("The running window: contacts", ro=True, idempotent=True))
async def app_contacts() -> AppContacts:
    """List the address book exactly as the Contacts tab shows it (starred first, then by name, the
    search applied): index, id, name, number, starred. Also the search text,
    totals, the selected row, the open menu's row (-1 = none) and the contact card: card_open,
    card_mode (new/edit), card_error and its current fields."""
    return await call(_app_contacts)


# ---- One-call shortcuts: each runs the same window commands as app_control. ----

class Done(BaseModel):
    detail: dict
    next: str


def _call(number: str) -> Done:
    if not isinstance(number, str) or not number.strip():
        raise app.SosipError("call needs a number", "a phone number, a SIP user, or sip:user@host")
    _app_control("set_tab", {"tab": "phone"})
    _app_control("set_number", {"number": number.strip()})
    _app_control("press", {"press": "call"})
    s = app.ask("status")
    return Done(detail={"number": number.strip(), "call_state": s.get("call_state", "")},
                next="app_status until Connected (or Failed, a few seconds later Idle: status_text and app_log say why); hangup ends it")


@tool(ann("Call a number", destructive=True))
async def make_call(number: str) -> Done:
    """Dial number from the open window with the active account: a phone number, a SIP user,
    or sip:user@host. This is a REAL call to a real peer: only when the user asked for it.
    Returns the call state right after dialling."""
    return await call(_call, number)


def _press(what: str) -> Done:
    _app_control("press", {"press": what})
    s = app.ask("status")
    return Done(detail={"call_state": s.get("call_state", "")}, next="app_status for the call state")


@tool(ann("Hang up", destructive=True))
async def hangup() -> Done:
    """End the current call: hangs up a connected or ringing call, or rejects an incoming one.
    Refused (with the reason) when there is no call."""
    return await call(_press, "hangup")


@tool(ann("Answer the incoming call", destructive=True))
async def answer() -> Done:
    """Answer the incoming (ringing) call. Refused when no call is ringing."""
    return await call(_press, "accept")


def _add_account(login: str, server: str, password: str, port: int, transport: str,
                 display_name: str, auth_user: str, regint: int, make_active: bool) -> Done:
    before = app.ask("accounts")
    previous_active = before.get("active_index", -1)
    _app_control("account_action", {"action": "new"})
    fields = {"login": login, "server": server, "password": password, "port": port,
              "transport": transport, "display_name": display_name, "auth_user": auth_user,
              "regint": regint, "submit": True}
    _app_control("account_card", fields)
    after = app.ask("accounts")
    if after.get("card_open"):
        error = after.get("card_error") or "the card did not accept the fields"
        _app_control("account_card", {"cancel": True})
        raise app.SosipError(f"account not added: {error}", "fix that field and call add_account again")
    entries = after.get("entries", [])
    new = next((e for e in reversed(entries) if e.get("login") == login and e.get("server") == server), None)
    index = new["index"] if new else len(entries) - 1
    if not make_active and previous_active >= 0 and after.get("active_index") != previous_active:
        _app_control("account_action", {"action": "use", "index": previous_active})
    active = app.ask("accounts").get("active_index", -1) == index
    return Done(detail={"index": index, "label": (new or {}).get("label", ""), "active": active},
                next="app_accounts for its registration status")


@tool(ann("Add a SIP account", destructive=True))
async def add_account(login: str, server: str, password: str, port: int = 5060,
                      transport: Literal["udp", "tcp"] = "udp", display_name: str = "",
                      auth_user: str = "", regint: int = 3600, make_active: bool = True) -> Done:
    """Add an account in the open window, as its "+ New account" card does, and (by default) make it
    the active one, which registers it. The password goes to the window, is stored DPAPI-protected,
    and is never returned. Only with credentials the user gave for this. Errors name the bad field."""
    return await call(_add_account, login, server, password, port, transport, display_name,
                           auth_user, regint, make_active)


def _add_contact(name: str, number: str, starred: bool) -> Done:
    _app_control("contacts_action", {"action": "new"})
    _app_control("contact_card", {"name": name, "number": number, "starred": starred, "submit": True})
    after = app.ask("contacts")
    if after.get("card_open"):
        error = after.get("card_error") or "the card did not accept the fields"
        _app_control("contact_card", {"cancel": True})
        raise app.SosipError(f"contact not added: {error}", "fix that field and call add_contact again")
    row = next((e for e in after.get("entries", []) if e.get("name") == name and e.get("number") == number), None)
    return Done(detail={"index": row["index"] if row else -1, "name": name, "number": number},
                next="app_contacts for the list; app_control contacts_action to call or edit it")


@tool(ann("Add a contact", destructive=True))
async def add_contact(name: str, number: str, starred: bool = False) -> Done:
    """Add a contact in the open window (name and/or number; number is a phone number, a SIP user
    or sip:user@host). Errors name the bad field."""
    return await call(_add_contact, name, number, starred)


class AppLog(BaseModel):
    lines: list[str]
    next: str


def _app_log(lines: int) -> AppLog:
    if not 1 <= lines <= 200:
        raise app.SosipError("lines out of range", "use 1-200")
    got = app.ask("log", lines=lines)["lines"]
    return AppLog(lines=got, next="app_status for the state now")


@tool(ann("The running window: log", ro=True, idempotent=True))
async def app_log(lines: int = 50) -> AppLog:
    """Read the last lines of the window's log (engine events, registration, calls).
    Use it after app_status shows an error or something the state does not explain.
    lines: 1-200. Returns: lines (oldest first), next."""
    return await call(_app_log, lines)


def _app_screenshot(path: str) -> list:
    if path:
        to = Path(path).expanduser()
        if not to.is_absolute() or to.suffix.lower() != ".png":
            raise app.SosipError(f"path {path!r} is not the full path of a .png file.", "give one, or leave it empty.")
        if to.exists():
            raise app.SosipError(f"{to} exists already; it is not overwritten.", "give another name, or leave path empty.")
        if not to.parent.is_dir():
            raise app.SosipError(f"the folder {to.parent} does not exist.", "make it first, or leave path empty.")
    else:
        folder = locate.repo_root() / ".dev" / "screenshots"
        folder.mkdir(parents=True, exist_ok=True)
        to = folder / f"sosip-{time.strftime('%Y%m%d-%H%M%S')}-{time.time_ns() // 1_000_000 % 1000:03d}.png"
    app.ask("screenshot", path=str(to), timeout=30)
    return [TextContent(type="text", text=json.dumps(
        {"path": str(to), "next": "look at the picture; app_status has the numbers"}, ensure_ascii=False)),
        Image(path=str(to))]


@tool(ann("The running window: screenshot"))
async def app_screenshot(path: str = "") -> list:
    """Take a picture of the running window's client area (400x640, without the title bar),
    without bringing it forward. The window itself captures it after the next frame.
    path: the full path of a new .png; empty = .dev/screenshots under the repo.
    On failure the error names the capture step that failed. Returns: the file's path and the picture."""
    return await call(_app_screenshot, path)


class Devices(BaseModel):
    text: str
    next: str


def _devices() -> Devices:
    r = cli.run(["--list-devices"], timeout=60)
    if r.rc != 0:
        raise app.SosipError(f"--list-devices failed (exit {r.rc}).", r.tail())
    return Devices(text=(r.stdout + r.stderr).strip(),
                   next="use these names in the window's Microphone/Speaker popups")


@tool(ann("List audio devices", ro=True, idempotent=True))
async def list_devices() -> Devices:
    """List the capture and playback devices exactly as the app names them."""
    return await call(_devices)


class Accounts(BaseModel):
    text: str
    next: str


def _accounts() -> Accounts:
    r = cli.run(["--account", "list"], timeout=30)
    if r.rc != 0:
        raise app.SosipError(f"--account list failed (exit {r.rc}).", r.tail())
    return Accounts(text=(r.stdout + r.stderr).strip(),
                    next="select one in the window with app_control(select_account), or use its id with headless_call")


@tool(ann("List stored accounts", ro=True, idempotent=True))
async def list_accounts() -> Accounts:
    """List the stored accounts (id, login, server). Passwords are never shown."""
    return await call(_accounts)


class CallResult(BaseModel):
    rc: int
    output: str
    next: str


# sip:<user>@<host>[:<port>][;params]: exactly one '@', no password, no headers, and
# nothing that starts a second address (<>",).
_PEER = re.compile(r'''sip:(?P<user>[^@:;?\s<>",]+)@(?P<host>[^@:;?\s<>",]+)(?::(?P<port>\d{1,5}))?(?P<params>;[^@?\s<>",]*)?''')


def _check_range(name: str, value: int, low: int, high: int) -> None:
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise app.SosipError(f"{name}={value!r} is out of range.", f"use an integer {low}-{high}.")


def _headless_call(account_id: str, peer: str, listen_port: int, timeout_ms: int,
                   hold_ms: int, allow_external: bool) -> CallResult:
    peer_form = "peer like sip:bob@127.0.0.1:5061"
    if not account_id or not isinstance(peer, str):
        raise app.SosipError("headless_call needs account_id and a sip: peer", "list_accounts for ids; " + peer_form)
    m = _PEER.fullmatch(peer)
    if m is None or (m["port"] and not 1 <= int(m["port"]) <= 65535):
        raise app.SosipError(f"peer {peer!r} is not sip:<user>@<host>[:<port>][;params].", peer_form)
    if not allow_external and "maddr" in (m["params"] or "").lower():
        raise app.SosipError(f"peer {peer!r} names another host in maddr and allow_external is false.", peer_form)
    if not allow_external and m["host"] != "127.0.0.1":
        raise app.SosipError(f"peer host {m['host']} is not 127.0.0.1 and allow_external is false.",
                             "loopback only by default; set allow_external=true only when the user asked for this call")
    _check_range("listen_port", listen_port, 1, 65535)
    _check_range("timeout_ms", timeout_ms, 1000, 300000)
    _check_range("hold_ms", hold_ms, 1, 300000)
    r = cli.run(["--headless", "--call", "--account", account_id, "--peer", peer,
                 "--listen-port", str(listen_port), "--timeout-ms", str(timeout_ms),
                 "--hold-ms", str(hold_ms)], timeout=max(60, timeout_ms // 1000 + 30))
    nxt = "exit 0 means ESTABLISHED; read the output for registration and call events" if r.rc == 0 \
        else "read the output for the registration/call failure; get_status for the window state"
    return CallResult(rc=r.rc, output=(r.stdout + r.stderr).strip(), next=nxt)


@tool(ann("Headless call (no window)", destructive=True))
async def headless_call(account_id: str, peer: str, listen_port: int = 5060,
                        timeout_ms: int = 20000, hold_ms: int = 3000,
                        allow_external: bool = False) -> CallResult:
    """Register the stored account and dial peer without the window; exit 0 iff ESTABLISHED.
    peer: sip:<user>@<host>[:<port>][;params]. Loopback peers (host 127.0.0.1) only unless
    allow_external=true, which is a real call to a real peer — only when the user asked for it.
    External peers are not reachable this way: the CLI modes bind SIP to 127.0.0.1.
    listen_port: 1-65535; timeout_ms: 1000-300000; hold_ms: 1-300000. Returns: rc, output, next."""
    return await call(_headless_call, account_id, peer, listen_port, timeout_ms, hold_ms, allow_external)


def main() -> None:
    mcp.run()


if __name__ == "__main__":
    main()

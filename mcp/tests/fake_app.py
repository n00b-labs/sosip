"""A fake sosip window: the control channel protocol over a real socket."""

from __future__ import annotations

import json
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer


def start_fake_app(control_file, token="secret", status_payload=None, refuse=None):
    """refuse: {command: (error, fix)} answered with HTTP 400, as the window does
    when an action is not available in its current state."""
    state = {"tab": "phone", "call_state": "Idle", "number": "", "calls": [], "query": "",
             "history": [{"index": 0, "direction": "out", "number": "sip:nobody@127.0.0.1:5999",
                          "name": "", "uri": "sip:nobody@127.0.0.1:5999", "time": 1766400000,
                          "time_text": "12:00", "duration": 0, "result": "failed",
                          "error": "NetworkUnreachable: no route", "extra": "ignored"}]}
    payload = {"protocol": 1, "token": token, "call_state": "Idle", "peer_uri": "",
               "muted": False, "registered": False, "registering": False, "status_text": "",
               "number": "", "selected_account_index": -1, "selected_account_id": "",
               "account_label": "", "accounts": 0, "sources": 0, "players": 0, "log_lines": 0}
    payload.update(status_payload or {})

    class Handler(BaseHTTPRequestHandler):
        def do_POST(self):
            # Read the whole request first, as the window does: closing a socket with
            # unread data resets the connection on Windows, and the 401 is lost.
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.headers.get("Authorization") != f"Bearer {token}":
                self._send(401, {"ok": False, "error": "bad token"})
                return
            args = json.loads(body.get("args_json", "{}"))
            command = body.get("command")
            state["calls"].append((command, args))
            if command in (refuse or {}):
                error, fix = refuse[command]
                self._send(400, {"ok": False, "error": error, "fix": fix})
            elif command == "status":
                payload["tab"] = state["tab"]
                payload["number"] = state["number"]
                self._send(200, {"ok": True, **payload})
            elif command == "set_tab":
                state["tab"] = args["tab"]
                self._send(200, {"ok": True, "tab": state["tab"]})
            elif command == "set_number":
                state["number"] = args["number"]
                self._send(200, {"ok": True})
            elif command == "screenshot":
                with open(args["path"], "wb") as f:
                    f.write(b"PNG")
                self._send(200, {"ok": True, "path": args["path"]})
            elif command == "history":
                self._send(200, {"ok": True, "query": state["query"], "total": len(state["history"]),
                                 "shown": len(state["history"]), "selected": -1, "menu_open": False,
                                 "menu_index": -1, "entries": state["history"]})
            elif command == "contacts":
                self._send(200, {"ok": True, "query": "", "total": 1, "shown": 1, "selected": -1,
                                 "menu_open": False, "menu_index": -1, "card_open": state.get("contact_card_open", True), "card_mode": "new",
                                 "card_error": "", "card": {"name": "Loop", "number": "", "starred": False},
                                 "entries": [{"index": 0, "id": "c-1", "name": "Loop",
                                              "number": "sip:nobody@127.0.0.1:5999", "starred": True,
                                              "unknown": 1}]})
            elif command == "accounts":
                self._send(200, {"ok": True, "active_index": 0, "menu_open": False, "menu_index": -1,
                                 "card_open": False, "card_mode": "", "card_error": "",
                                 "entries": [{"index": 0, "id": "acc-1", "label": "Test", "display_name": "Test",
                                              "login": "t", "server": "127.0.0.1", "port": 5070,
                                              "transport": "udp", "auth_user": "t", "regint": 3600,
                                              "active": True, "status": "Registered"}]})
            elif command == "contact_card" and args.get("submit"):
                state["contact_card_open"] = not args.get("number", "").strip() and not args.get("name", "").strip()
                self._send(200, {"ok": True})
            elif command == "devices":
                self._send(200, {"ok": True, "account": "Test",
                                 "mic": {"selected": 0, "devices": [{"index": 0, "id": "", "name": "Default"},
                                                                    {"index": 1, "id": "{m1}", "name": "Mic 1"}]},
                                 "speaker": {"selected": 1, "devices": [{"index": 0, "id": "", "name": "Default"},
                                                                        {"index": 1, "id": "{s1}", "name": "Spk"}]},
                                 "sounds": {"selected": 0, "devices": [{"index": 0, "id": "", "name": "Same as speaker"},
                                                                       {"index": 1, "id": "{s1}", "name": "Spk"}]}})
            elif command == "history_search":
                state["query"] = args["query"]
                self._send(200, {"ok": True, "query": args["query"]})
            elif command == "log":
                self._send(200, {"ok": True, "lines": ["one", "two"][: args.get("lines", 50)]})
            else:
                self._send(200, {"ok": True})

        def _send(self, status, obj):
            data = json.dumps(obj).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *args):
            pass

    server = HTTPServer(("127.0.0.1", 0), Handler)
    control_file.write_text(json.dumps(
        {"protocol": 1, "port": server.server_address[1], "token": token}), encoding="utf-8")
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, state

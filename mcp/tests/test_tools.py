import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))

from sosip_mcp import app, locate, server  # noqa: E402
from fake_app import start_fake_app  # noqa: E402


def test_app_status_and_control(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        s = server._app_status()
        assert s.tab == "phone" and s.call_state == "Idle"
        assert server._app_control("set_tab", {"tab": "logs"}).detail == {"tab": "logs"}
        assert state["tab"] == "logs"
        server._app_control("set_number", {"number": "123"})
        assert state["number"] == "123"
        assert server._app_log(1).lines == ["one"]
    finally:
        srv.shutdown()


def test_screenshot(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    monkeypatch.setattr(server.locate, "repo_root", lambda: tmp_path)
    srv, _ = start_fake_app(tmp_path / "control.json")
    try:
        result = server._app_screenshot("")
        assert result[0].text and Path(json.loads(result[0].text)["path"]).is_file()
    finally:
        srv.shutdown()


def test_bad_token_rejected(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, _ = start_fake_app(tmp_path / "control.json", token="secret")
    # Stale control.json: the token on disk no longer matches the window's.
    (tmp_path / "control.json").write_text(
        json.dumps({"protocol": 1, "port": json.loads((tmp_path / "control.json").read_text())["port"], "token": "wrong"}),
        encoding="utf-8")
    try:
        try:
            app.ask("status")
            assert False, "expected SosipError"
        except app.SosipError as e:
            assert "refused" in e.text
    finally:
        srv.shutdown()


def test_headless_call_external_guard(monkeypatch):
    def boom(*args, **kwargs):  # cli.run must not be reached for an external peer
        raise AssertionError("cli.run called")

    monkeypatch.setattr(server.cli, "run", boom)
    try:
        server._headless_call("acc-1", "sip:+15550100123@example.com", 5060, 20000, 3000, False)
        assert False, "expected SosipError"
    except app.SosipError as e:
        assert "127.0.0.1" in e.text


def test_history_list_search_and_actions(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        assert server._app_control("set_tab", {"tab": "history"}).detail == {"tab": "history"}
        h = server._app_history()
        assert h.total == 1 and h.entries[0].number == "sip:nobody@127.0.0.1:5999"
        assert h.entries[0].result == "failed" and h.menu_index == -1
        assert server._app_control("history_search", {"query": "nobody"}).detail == {"query": "nobody"}
        assert state["query"] == "nobody"
        assert server._app_control("history_action", {"action": "menu", "index": 0}).detail == \
            {"action": "menu", "index": 0}
        assert server._app_control("history_action", {"action": "clear"}).detail == {"action": "clear"}
        assert state["calls"][-2] == ("history_action", {"action": "menu", "index": 0})
        assert state["calls"][-1] == ("history_action", {"action": "clear"})
    finally:
        srv.shutdown()


def test_recording_settings(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        server._app_control("recording_settings", {"enabled": True, "folder": ""})
        server._app_control("history_action", {"action": "play", "index": 0})
        assert state["calls"][-2:] == [("recording_settings", {"enabled": True, "folder": ""}),
                                       ("history_action", {"action": "play", "index": 0})]
        server._app_control("hold_music", {"file": ""})
        assert state["calls"][-1] == ("hold_music", {"file": ""})
        for bad in ({}, {"enabled": 1}, {"file": 3}):
            try:
                server._app_control("hold_music", bad)
                assert False, f"expected SosipError for {bad}"
            except app.SosipError:
                pass
        for bad in ({}, {"enabled": 1}, {"folder": None}):
            try:
                server._app_control("recording_settings", bad)
                assert False, f"expected SosipError for {bad}"
            except app.SosipError:
                pass
        assert server._app_history().entries[0].recording == ""
    finally:
        srv.shutdown()


def test_history_action_validation(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        bad = [("history_action", {"action": "explode", "index": 0}),
               ("history_action", {"action": "copy"}),
               ("history_action", {"action": "copy", "index": -1}),
               ("history_action", {"action": "copy", "index": True}),
               ("history_action", {"action": "copy", "index": "0"}),
               ("history_search", {"query": 5}),
               ("set_tab", {"tab": "dialer"})]
        for action, changes in bad:
            try:
                server._app_control(action, changes)
                assert False, f"expected SosipError for {action} {changes}"
            except app.SosipError:
                pass
        assert not any(c[0] in ("history_action", "history_search") for c in state["calls"])
    finally:
        srv.shutdown()


def test_contacts_list_and_card(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        assert server._app_control("set_tab", {"tab": "contacts"}).detail == {"tab": "contacts"}
        c = server._app_contacts()
        assert c.total == 1 and c.entries[0].starred and c.entries[0].name == "Loop"
        assert c.card_open and c.card_mode == "new" and c.card["name"] == "Loop"
        server._app_control("contacts_search", {"query": "loo"})
        server._app_control("contacts_action", {"action": "new"})
        server._app_control("contacts_action", {"action": "edit", "index": 0})
        server._app_control("contact_card", {"name": "Loop", "number": "sip:nobody@127.0.0.1:5999",
                                             "starred": True, "submit": True})
        assert state["calls"][-4:] == [
            ("contacts_search", {"query": "loo"}),
            ("contacts_action", {"action": "new"}),
            ("contacts_action", {"action": "edit", "index": 0}),
            ("contact_card", {"name": "Loop", "number": "sip:nobody@127.0.0.1:5999", "starred": True,
                              "submit": True})]
    finally:
        srv.shutdown()


def test_contacts_validation(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        bad = [("contacts_action", {"action": "explode", "index": 0}),
               ("contacts_action", {"action": "edit"}),
               ("contacts_action", {"action": "delete", "index": -2}),
               ("contacts_action", {"action": "call", "index": False}),
               ("contacts_search", {"query": None}),
               ("contact_card", {"nickname": "x"}),
               ("contact_card", {"name": 5}),
               ("contact_card", {"starred": "yes"}),
               ("contact_card", {"submit": True, "cancel": True})]
        for action, changes in bad:
            try:
                server._app_control(action, changes)
                assert False, f"expected SosipError for {action} {changes}"
            except app.SosipError:
                pass
        assert not any(c[0].startswith("contact") for c in state["calls"])
    finally:
        srv.shutdown()


def test_phone_keys_toggles_levels(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        for press in ("backspace", "plus", "clear", "dnd", "aa", "hold", "rec"):
            assert server._app_control("press", {"press": press}).detail == {"press": press}
        server._app_control("level", {"device": "speaker", "percent": 40})
        server._app_control("level", {"device": "mic", "mute": True})
        assert state["calls"][-2:] == [("level", {"device": "speaker", "percent": 40}),
                                       ("level", {"device": "mic", "mute": True})]
        for bad in ({"device": "headset", "percent": 1}, {"device": "mic"}, {"device": "mic", "percent": 101},
                    {"device": "mic", "percent": True}, {"device": "mic", "mute": "yes"}):
            try:
                server._app_control("level", bad)
                assert False, f"expected SosipError for {bad}"
            except app.SosipError:
                pass
        try:
            server._app_control("press", {"press": "explode"})
            assert False
        except app.SosipError:
            pass
    finally:
        srv.shutdown()


def test_accounts_list_and_card(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        a = server._app_accounts()
        assert a.active_index == 0 and a.entries[0].active and a.entries[0].status == "Registered"
        server._app_control("account_action", {"action": "new"})
        answer = server._app_control("account_card", {"login": "t", "server": "127.0.0.1", "port": 5070,
                                                      "password": "x-test", "submit": True})
        assert answer.detail["password"] == "***"
        assert state["calls"][-1] == ("account_card", {"login": "t", "server": "127.0.0.1", "port": 5070,
                                                       "password": "x-test", "submit": True})
        server._app_control("account_action", {"action": "use", "index": 0})
        for action, changes in [("account_action", {"action": "rename", "index": 0}),
                                ("account_action", {"action": "use"}),
                                ("account_card", {"nickname": "x"}),
                                ("account_card", {"port": True}),
                                ("account_card", {"login": 5}),
                                ("account_card", {"submit": True, "cancel": True})]:
            try:
                server._app_control(action, changes)
                assert False, f"expected SosipError for {action} {changes}"
            except app.SosipError:
                pass
    finally:
        srv.shutdown()


def test_devices_list_and_set(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        d = server._app_devices()
        assert d.account == "Test" and d.mic.devices[1].name == "Mic 1" and d.speaker.selected == 1
        assert d.sounds.devices[0].name == "Same as speaker"
        server._app_control("set_device", {"device": "sounds", "index": 1})
        assert state["calls"][-1] == ("set_device", {"device": "sounds", "index": 1})
        server._app_control("set_device", {"device": "mic", "index": 1})
        server._app_control("set_device", {"device": "speaker", "id": "{s1}"})
        assert state["calls"][-2:] == [("set_device", {"device": "mic", "index": 1}),
                                       ("set_device", {"device": "speaker", "id": "{s1}"})]
        for bad in ({"device": "headset", "index": 0}, {"device": "mic"}, {"device": "mic", "index": -1},
                    {"device": "mic", "index": True}, {"device": "mic", "id": 5}):
            try:
                server._app_control("set_device", bad)
                assert False, f"expected SosipError for {bad}"
            except app.SosipError:
                pass
    finally:
        srv.shutdown()


def test_shortcuts(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        r = server._call(" sip:nobody@127.0.0.1:5999 ")
        assert r.detail["number"] == "sip:nobody@127.0.0.1:5999"
        assert ("set_number", {"number": "sip:nobody@127.0.0.1:5999"}) in state["calls"]
        assert ("press", {"action": "call"}) in state["calls"]
        server._press("hangup")
        assert ("press", {"action": "hangup"}) in state["calls"]
        try:
            server._call("  ")
            assert False
        except app.SosipError:
            pass
        a = server._add_account("t", "127.0.0.1", "pw", 5070, "udp", "Test", "", 3600, True)
        assert a.detail["index"] == 0
        card = [c for c in state["calls"] if c[0] == "account_card"][-1][1]
        assert card["submit"] is True and card["password"] == "pw"
        c = server._add_contact("Loop", "sip:nobody@127.0.0.1:5999", True)
        assert c.detail["index"] == 0
    finally:
        srv.shutdown()


def test_mcp_settings_actions(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json")
    try:
        server._app_control("mcp_settings", {"enabled": True, "port": 8765, "require_token": False})
        server._app_control("mcp_settings", {"regenerate_token": True})
        server._app_control("mcp_restart", None)
        assert state["calls"][-3:] == [("mcp_settings", {"enabled": True, "port": 8765, "require_token": False}),
                                       ("mcp_settings", {"regenerate_token": True}),
                                       ("mcp_restart", {})]
        for bad in ({"port": 80}, {"port": True}, {"enabled": "yes"}, {"token": "x"}):
            try:
                server._app_control("mcp_settings", bad)
                assert False, f"expected SosipError for {bad}"
            except app.SosipError:
                pass
    finally:
        srv.shutdown()


def test_tool_defs_for_the_app_are_current(tmp_path):
    """src/mcp/tool_defs.inc must be what tools_export.py makes from these tools."""
    import subprocess
    import sys as _sys
    root = Path(__file__).resolve().parents[1]
    out = tmp_path / "tool_defs.inc"
    subprocess.run([_sys.executable, str(root / "tools_export.py"), str(out)], check=True, capture_output=True)
    assert out.read_text(encoding="utf-8") == (root.parent / "src" / "mcp" / "tool_defs.inc").read_text(encoding="utf-8"), \
        "run: uv run python tools_export.py ../src/mcp/tool_defs.inc"

"""Repository discovery, CLI errors, dial and peer validation, window refusals."""

import subprocess
import sys
from pathlib import Path

import anyio
import pytest
from mcp.server.fastmcp.exceptions import ToolError

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))

from sosip_mcp import app, cli, locate, server  # noqa: E402
from fake_app import start_fake_app  # noqa: E402


@pytest.fixture
def layout(tmp_path, monkeypatch):
    """A repo, an unrelated folder, and the package installed in a uv-cache-like folder."""
    tmp_path = tmp_path.resolve()
    repo = tmp_path / "repo"
    (repo / "src").mkdir(parents=True)
    (repo / "src" / "main.cpp").write_text("int main() {}", encoding="utf-8")
    elsewhere = tmp_path / "elsewhere"
    elsewhere.mkdir()
    cached = tmp_path / "uv" / "cache" / "archive-v0" / "x" / "Lib" / "site-packages" / "sosip_mcp" / "locate.py"
    monkeypatch.setattr(locate, "__file__", str(cached))
    monkeypatch.delenv("SOSIP_REPO", raising=False)
    monkeypatch.delenv("SOSIP_BIN_DIR", raising=False)
    return repo, elsewhere


def test_repo_found_from_cwd_when_package_is_in_uv_cache(layout, monkeypatch):
    repo, _ = layout
    monkeypatch.chdir(repo / "src")
    assert locate.find_repo() == repo
    assert locate.repo_root() == repo
    assert locate.sosip_exe() is None  # repo recognised without build/sosip.exe
    (repo / "build").mkdir()
    (repo / "build" / "sosip.exe").write_bytes(b"MZ")
    assert locate.sosip_exe() == repo / "build" / "sosip.exe"


def test_repo_from_sosip_repo_env(layout, monkeypatch):
    repo, elsewhere = layout
    monkeypatch.chdir(elsewhere)
    monkeypatch.setenv("SOSIP_REPO", str(repo))
    assert locate.find_repo() == repo


def test_no_repo_is_a_clear_error(layout, monkeypatch):
    _, elsewhere = layout
    monkeypatch.chdir(elsewhere)
    monkeypatch.setenv("SOSIP_REPO", str(elsewhere))
    assert locate.find_repo() is None
    assert locate.sosip_exe() is None
    with pytest.raises(app.SosipError) as e:
        locate.repo_root()
    assert "SOSIP_REPO" in e.value.text and "SOSIP_REPO" in e.value.fix
    # The screenshot default folder needs a repo: no guessing, no file in the uv cache.
    with pytest.raises(app.SosipError) as e:
        server._app_screenshot("")
    assert "repository not found" in e.value.text
    # cli.run explains the missing repository rather than a bare "exe not found".
    with pytest.raises(app.SosipError) as e:
        cli.run(["--version"])
    assert "repository not found" in e.value.text


def test_get_status_with_exe(layout, monkeypatch):
    repo, _ = layout
    exe = repo / "build" / "sosip.exe"
    monkeypatch.setattr(locate, "sosip_exe", lambda: exe)
    monkeypatch.setattr(cli, "run", lambda args, timeout=60: cli.Result(0, "sosip 0.1.0 (abc1234)\nbaresip 4\nmore\n"))
    monkeypatch.setattr(app, "running", lambda: False)
    s = anyio.run(server.call, server._status)
    assert s.exe == str(exe) and s.version == "sosip 0.1.0 (abc1234)\nbaresip 4"
    assert not s.window_running and any("no sosip window" in p for p in s.problems)


def test_get_status_without_repo(layout, monkeypatch):
    _, elsewhere = layout
    monkeypatch.chdir(elsewhere)
    monkeypatch.setattr(app, "running", lambda: False)
    s = server._status()
    assert s.exe is None and any("repository not found" in p and "Fix:" in p for p in s.problems)


def test_get_status_cli_failure_is_a_problem_not_a_crash(layout, monkeypatch):
    monkeypatch.setattr(locate, "sosip_exe", lambda: Path("nowhere/sosip.exe"))

    def fail(args, timeout=60):
        raise app.SosipError("sosip --version could not start", "rebuild")

    monkeypatch.setattr(cli, "run", fail)
    monkeypatch.setattr(app, "running", lambda: False)
    s = server._status()
    assert any("could not start" in p and "Fix: rebuild" in p for p in s.problems)


@pytest.mark.parametrize("fn,args", [(server._devices, ["--list-devices"]),
                                     (server._accounts, ["--account", "list"])])
def test_list_devices_and_accounts(monkeypatch, fn, args):
    seen = []
    monkeypatch.setattr(cli, "run", lambda a, timeout=60: seen.append(a) or cli.Result(0, "line one\n", "line two\n"))
    assert fn().text == "line one\nline two"
    assert seen == [args]
    monkeypatch.setattr(cli, "run", lambda a, timeout=60: cli.Result(3, "", "boom\n"))
    with pytest.raises(ToolError) as e:
        anyio.run(server.call, fn)
    assert "exit 3" in str(e.value) and "boom" in str(e.value)


def test_cli_run_decodes_utf8_in_exe_folder(tmp_path, monkeypatch):
    exe = tmp_path / "sosip.exe"
    monkeypatch.setattr(locate, "sosip_exe", lambda: exe)
    seen = {}

    def fake_run(cmd, **kw):
        seen.update(kw)
        return subprocess.CompletedProcess(cmd, 0, "ok", "")

    monkeypatch.setattr(cli.subprocess, "run", fake_run)
    assert cli.run(["--version"]).stdout == "ok"
    assert seen["encoding"] == "utf-8" and seen["errors"] == "replace"
    assert seen["cwd"] == str(tmp_path) and "text" not in seen


def test_cli_run_missing_exe_is_sosip_error(tmp_path, monkeypatch):
    # A path that does not exist: CreateProcess fails with FileNotFoundError, nothing starts.
    monkeypatch.setattr(locate, "sosip_exe", lambda: tmp_path / "gone" / "sosip.exe")
    with pytest.raises(app.SosipError) as e:
        cli.run(["--version"])
    assert "could not start" in e.value.text and e.value.fix
    with pytest.raises(ToolError) as e:
        anyio.run(server.call, server._devices)
    assert "Fix:" in str(e.value)


def test_unexpected_exception_becomes_tool_error():
    def bug():
        raise TypeError("boom")

    with pytest.raises(ToolError) as e:
        anyio.run(server.call, bug)
    assert "TypeError: boom" in str(e.value) and "Fix:" in str(e.value)


@pytest.fixture
def window(tmp_path, monkeypatch):
    monkeypatch.setattr(locate, "appdata_dir", lambda: tmp_path)
    srv, state = start_fake_app(tmp_path / "control.json",
                                refuse={"press": ("nothing to call: the number is empty", "set_number first")})
    yield state
    srv.shutdown()


@pytest.mark.parametrize("key", ["", "12", None, 1, "a", ["1"], "1 "])
def test_dial_rejects_bad_keys(window, key):
    with pytest.raises(ToolError) as e:
        anyio.run(server.call, server._app_control, "dial", {"key": key})
    assert "unknown dial key" in str(e.value)
    assert window["calls"] == []


@pytest.mark.parametrize("key", list("123456789*0#"))
def test_dial_accepts_keys(window, key):
    assert server._app_control("dial", {"key": key}).detail == {"key": key}
    assert window["calls"] == [("dial", {"key": key})]


def test_window_refusal_surfaces_as_tool_error(window):
    with pytest.raises(ToolError) as e:
        anyio.run(server.call, server._app_control, "press", {"press": "call"})
    text = str(e.value)
    assert "refused press" in text and "the number is empty" in text and "Fix: set_number first" in text


@pytest.fixture
def no_cli(monkeypatch):
    seen = []
    monkeypatch.setattr(server.cli, "run", lambda args, timeout=60: seen.append(args) or cli.Result(0, "ESTABLISHED"))
    return seen


@pytest.mark.parametrize("peer", [
    "sip:a@127.0.0.1@evil.example",
    "sip:a@127.0.0.1.evil.example",
    "sip:a@evil.example;x=@127.0.0.1",
    "sip:a@evil.example:5060",
    "sip:a:pw@127.0.0.1",
    "sip:@127.0.0.1",
    "sip:a@127.0.0.1:99999",
    "sip:a@127.0.0.1:0",
    "sip:a@127.0.0.1?X=y",
    "sips:a@127.0.0.1",
    "a@127.0.0.1",
    "sip:a@127.0.0.1 ",
    "sip:bob@127.0.0.1;<sip:198.51.100.7:5060;transport=tcp>",
    'sip:"a"@127.0.0.1',
    "sip:a,b@127.0.0.1",
    "sip:bob@127.0.0.1;maddr=198.51.100.7",
])
def test_headless_call_rejects_non_loopback_or_bad_peers(no_cli, peer):
    with pytest.raises(app.SosipError):
        server._headless_call("acc-1", peer, 5060, 20000, 3000, False)
    assert no_cli == []


@pytest.mark.parametrize("peer", ["sip:bob@127.0.0.1", "sip:bob@127.0.0.1:5061",
                                  "sip:+1555@127.0.0.1:5061;transport=udp"])
def test_headless_call_accepts_loopback(no_cli, peer):
    assert server._headless_call("acc-1", peer, 5060, 20000, 3000, False).rc == 0
    assert no_cli[0][no_cli[0].index("--peer") + 1] == peer


def test_headless_call_external_needs_allow_and_one_at(no_cli):
    assert server._headless_call("acc-1", "sip:+1555@example.com", 5060, 20000, 3000, True).rc == 0
    with pytest.raises(app.SosipError):
        server._headless_call("acc-1", "sip:a@b@example.com", 5060, 20000, 3000, True)
    assert len(no_cli) == 1


@pytest.mark.parametrize("listen_port,timeout_ms,hold_ms", [
    (0, 20000, 3000), (65536, 20000, 3000), (5060, 999, 3000), (5060, 300001, 3000),
    (5060, 20000, 0), (5060, 20000, 300001), (True, 20000, 3000),
])
def test_headless_call_ranges(no_cli, listen_port, timeout_ms, hold_ms):
    with pytest.raises(app.SosipError) as e:
        server._headless_call("acc-1", "sip:bob@127.0.0.1", listen_port, timeout_ms, hold_ms, False)
    assert "out of range" in e.value.text and e.value.fix
    assert no_cli == []


def test_headless_call_range_edges(no_cli):
    server._headless_call("acc-1", "sip:bob@127.0.0.1", 1, 1000, 1, False)
    server._headless_call("acc-1", "sip:bob@127.0.0.1", 65535, 300000, 300000, False)
    assert len(no_cli) == 2

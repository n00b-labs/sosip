# sosip-mcp

An MCP server that lets an agent drive sosip and check its own work: window status,
tabs, the dialpad and call buttons, screenshots, the log, stored accounts and devices,
and headless CLI calls. It talks to the open window over its local control channel
and runs the existing CLI modes; the SIP engine is never reimplemented here and no
mouse or screen capture is used.

Python with the official MCP SDK (FastMCP), run by [uv](https://docs.astral.sh/uv/):
no Python to install by hand.

## Install and connect

```powershell
uv tool install --editable ./mcp
```

Then any project's `.mcp.json`:

```json
{ "mcpServers": { "sosip": { "command": "sosip-mcp" } } }
```

Without installing, `uvx` builds and runs it from the folder (it rebuilds when a
source file changes):

```json
{ "mcpServers": { "sosip": { "command": "uvx", "args": ["--from", "<path to the repository>/mcp", "sosip-mcp"] } } }
```

`uvx` runs the package from the uv cache, so the repository is found by searching:
`SOSIP_REPO`, then the working directory and its parents, then the package's own
parents; a repository is a folder with `src/main.cpp`. The exe is `SOSIP_BIN_DIR\sosip.exe`
or `<repository>\build\sosip.exe`. With no repository found, `get_status` says so and the
tools that need one fail with a fix instead of guessing.

## The control channel

The window (`src/ui/control.cpp`) serves HTTP on `127.0.0.1` only, on an ephemeral
port, with a per-run token. Both are written to `%APPDATA%\sosip\control.json`
(`{"protocol": 1, "port": ..., "token": "..."}`) and removed on exit. Commands are
queued and carried out on the UI thread by the window itself, as if the matching
tab, button or dial key had been pressed. The screenshot is captured by the window
after the next frame is presented. Passwords are never returned: `app_status`
reports only the selected account's id and label.

The commands are listed in `src/ui/control.cpp`.

## Tools

| tool | for | annotations |
|---|---|---|
| `get_status` | exe, `--version`, whether the window runs and its status | read-only |
| `app_status` | tab, call state, registration, typed number, selected account | read-only |
| `app_control` | tabs, number, dial keys, call buttons, levels, devices, and the rows, menus and cards of the other tabs | destructive |
| `app_history`, `app_contacts`, `app_accounts`, `app_devices` | what those lists show now (never passwords) | read-only |
| `make_call`, `answer`, `hangup` | shortcuts for a call; `make_call` places a real one | destructive |
| `add_account`, `add_contact` | shortcuts for the cards | destructive |
| `app_log` | the window's last log lines | read-only |
| `app_screenshot` | a picture of the client area, as a file and in the answer | |
| `list_devices` | capture and playback devices as the app names them | read-only |
| `list_accounts` | stored accounts (id, login, server; never passwords) | read-only |
| `headless_call` | register and dial without the window; it binds SIP to 127.0.0.1, so only loopback peers are reachable | destructive |

## Tests

```powershell
cd mcp
uv run pytest   # every tool against tests/fake_app.py (no window, no engine)
```

The fake implements the control channel over a real socket on 127.0.0.1.

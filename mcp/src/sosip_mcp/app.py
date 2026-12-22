"""The running sosip window over its control channel (src/ui/control.cpp):
HTTP on 127.0.0.1 with the port and token of this run in control.json.
Nothing here starts, kills or clicks: the app carries the commands out
itself, as if its own buttons or tabs had been pressed."""

from __future__ import annotations

import http.client
import json
from pathlib import Path
from typing import Any

from . import locate
from .errors import SosipError

PROTOCOL = 1


def _read_control() -> dict | None:
    try:
        data = json.loads(locate.control_file().read_text(encoding="utf-8"))
        if isinstance(data.get("port"), int) and isinstance(data.get("token"), str):
            return data
    except (OSError, ValueError):
        pass
    return None


def not_reachable() -> SosipError:
    return SosipError(
        "The sosip window is not running, or this run takes no control commands "
        "(control.json missing or stale).",
        "ask the user to open sosip (build/sosip.exe), then call app_status again. "
        "Never start it yourself unless the user asked.",
    )


def _post(control: dict, command: str, args: dict, timeout: float) -> tuple[int, dict]:
    conn = http.client.HTTPConnection("127.0.0.1", control["port"], timeout=timeout)
    try:
        conn.request(
            "POST",
            "/",
            json.dumps({"command": command, "args_json": json.dumps(args)}, ensure_ascii=False).encode("utf-8"),
            {"Authorization": "Bearer " + control["token"], "Content-Type": "application/json"},
        )
        response = conn.getresponse()
        body = json.loads(response.read().decode("utf-8", errors="replace"))
        return response.status, body if isinstance(body, dict) else {}
    finally:
        conn.close()


def ask(command: str, timeout: float = 15, **args: Any) -> dict:
    for attempt in range(2):
        control = _read_control()
        if control is None:
            raise not_reachable()
        try:
            status, body = _post(control, command, args, timeout)
        except TimeoutError as e:
            raise SosipError(f"the window did not answer {command} in {timeout:.0f} s.",
                             "call app_status in a few seconds; app_log says what it is doing.") from e
        except (OSError, http.client.HTTPException, ValueError) as e:
            raise not_reachable() from e
        if status == 401 and attempt == 0:
            continue  # window restarted between the two reads: another token
        if status == 200 and body.get("ok"):
            return body
        # 400 = the window refused the action in its current state (e.g. press call with no number).
        raise SosipError(f"the window refused {command}: {body.get('error') or f'HTTP {status}'}.",
                         body.get("fix") or "app_status shows its state; app_log its log.")
    raise not_reachable()


def running() -> bool:
    try:
        ask("status", timeout=2)
        return True
    except SosipError:
        return False

"""Run sosip.exe CLI modes (headless / --version / --list-devices)."""

from __future__ import annotations

import subprocess
from dataclasses import dataclass

from . import locate
from .errors import SosipError


@dataclass
class Result:
    rc: int
    stdout: str = ""
    stderr: str = ""
    tail_lines: int = 20

    def tail(self) -> str:
        lines = (self.stderr + self.stdout).strip().splitlines()
        return "\n".join(lines[-self.tail_lines:]) if lines else "(no output)"


def run(args: list[str], timeout: int = 60) -> Result:
    exe = locate.sosip_exe()
    if exe is None:
        raise locate.exe_missing()
    command = f"sosip {' '.join(args)}"
    try:
        proc = subprocess.run([str(exe), *args], capture_output=True, encoding="utf-8", errors="replace",
                              timeout=timeout, cwd=str(exe.parent))
    except subprocess.TimeoutExpired as e:
        raise SosipError(f"{command} timed out after {timeout} s.",
                         "retry with a longer timeout, or check app_log / app_status.") from e
    except OSError as e:  # FileNotFoundError, PermissionError, a bad exe
        raise SosipError(f"{command} could not start {exe}: {e}.",
                         "get_status; rebuild with build.ps1, or set SOSIP_BIN_DIR to a folder with sosip.exe.") from e
    except (subprocess.SubprocessError, ValueError) as e:
        raise SosipError(f"{command} failed to run: {type(e).__name__}: {e}.", "get_status, then retry.") from e
    return Result(rc=proc.returncode, stdout=proc.stdout or "", stderr=proc.stderr or "")

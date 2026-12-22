"""Where sosip lives: the repository, the exe and the control file. First match wins.

The package may run from the uv cache (`uvx --from ./mcp sosip-mcp`), so the
repository is looked for in SOSIP_REPO, then the current directory and its
parents, then the package location's parents. A repository is a folder with
src/main.cpp; whether build/sosip.exe exists is sosip_exe()'s question."""

from __future__ import annotations

import os
from pathlib import Path

from .errors import SosipError


def _is_repo(folder: Path) -> bool:
    return (folder / "src" / "main.cpp").is_file()


def find_repo() -> Path | None:
    candidates: list[Path] = []
    env = os.environ.get("SOSIP_REPO")
    if env:
        candidates.append(Path(env).expanduser())
    cwd = Path.cwd().resolve()
    candidates += [cwd, *cwd.parents]
    candidates += Path(__file__).resolve().parents
    for candidate in candidates:
        if _is_repo(candidate):
            return candidate
    return None


def repo_missing() -> SosipError:
    env = os.environ.get("SOSIP_REPO")
    where = f"SOSIP_REPO={env} has no src/main.cpp; " if env else ""
    return SosipError(
        f"sosip repository not found: {where}no src/main.cpp in {Path.cwd()}, its parents "
        "or above this package.",
        "start the MCP server with the repository as its working directory, or set SOSIP_REPO "
        "(or SOSIP_BIN_DIR for the exe alone).")


def repo_root() -> Path:
    repo = find_repo()
    if repo is None:
        raise repo_missing()
    return repo


def sosip_exe() -> Path | None:
    candidates = []
    env = os.environ.get("SOSIP_BIN_DIR")
    if env:
        candidates.append(Path(env).expanduser() / "sosip.exe")
    repo = find_repo()
    if repo is not None:
        candidates.append(repo / "build" / "sosip.exe")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def exe_missing() -> SosipError:
    if find_repo() is None and not os.environ.get("SOSIP_BIN_DIR"):
        return repo_missing()
    return SosipError("sosip.exe not found.", "build the repository (build.ps1) or set SOSIP_BIN_DIR.")


def appdata_dir() -> Path:
    return Path(os.environ.get("APPDATA", str(Path.home()))) / "sosip"


def control_file() -> Path:
    return appdata_dir() / "control.json"

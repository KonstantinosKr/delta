"""Path and upload security helpers for the Delta UI server (stdlib only)."""

from __future__ import annotations

import os
import re
import tempfile
from pathlib import Path

_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")


class SecurityError(ValueError):
    """Raised when a requested path or upload escapes the workspace."""


def sanitize_name(name: str, allow_slashes: bool = False) -> str:
    """Validate a scenario/run/upload identifier; reject traversal."""
    if not isinstance(name, str) or not name:
        raise SecurityError("empty name")
    if "\x00" in name or "\\" in name:
        raise SecurityError("invalid name characters")
    if allow_slashes:
        parts = name.split("/")
        if any(p in ("", ".", "..") or not _NAME_RE.match(p) for p in parts):
            raise SecurityError("invalid path component")
        return name
    if name in (".", "..") or not _NAME_RE.match(name):
        raise SecurityError("invalid name")
    return name


def safe_join(root: Path, *parts: str) -> Path:
    """Resolve parts under root (resolving symlinks) or raise SecurityError."""
    root = Path(root).resolve()
    candidate = Path(*parts) if parts else Path()
    if candidate.is_absolute():
        resolved = candidate.resolve(strict=False)
    else:
        resolved = (root / candidate).resolve(strict=False)
    try:
        resolved.relative_to(root)
    except ValueError as exc:
        raise SecurityError("path escapes the workspace") from exc
    return resolved


def workspace_dir(workspace: Path, *parts: str) -> Path:
    """Resolve and create a directory under workspace, rejecting symlink escapes."""
    ws = Path(workspace).resolve()
    target = safe_join(ws, *parts)
    target.mkdir(parents=True, exist_ok=True)
    return target


def ensure_dir(path: Path) -> Path:
    path.mkdir(parents=True, exist_ok=True)
    return path


def atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            handle.write(text)
        os.replace(tmp, path)
    except Exception:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise

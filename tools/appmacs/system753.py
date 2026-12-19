"""Resolve a complete local System 7.5.3 build or the legacy test fixtures."""
import os
from pathlib import Path


def disk(role, legacy=None):
    override = os.environ.get("COPLAND_SYSTEM753")
    directory = Path(override or Path(__file__).resolve().parents[2] / "out/system753")
    if override or directory.is_dir():
        # Missing roles must fail instead of silently mixing installations.
        return str((directory / (role + ".dsk")).resolve())
    return legacy

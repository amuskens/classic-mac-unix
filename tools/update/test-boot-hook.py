#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check that installing update tools alone cannot activate slot boot policy."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / "rootfs/etc/init.d/S03update").read_text()
with tempfile.TemporaryDirectory() as tmp:
    d = Path(tmp)
    paths = ("/etc/copland-update/keys", "/usr/sbin/copland-update",
             "/usr/sbin/copland-slot", "/dev/nvram")
    for path in paths:
        source = source.replace(path, str(d / path[1:]))
        (d / path[1:]).parent.mkdir(parents=True, exist_ok=True)
    calls = d / "calls"
    for name in ("copland-update", "copland-slot"):
        p = d / "usr/sbin" / name
        p.write_text(f'#!/bin/sh\nprintf "%s\\n" "$*" >> "{calls}"\n')
        p.chmod(0o755)
    (d / "dev/nvram").touch()
    hook = d / "hook"
    hook.write_text(source)
    keys = d / "etc/copland-update/keys"
    for label, content in (("missing", None), ("empty", ""),
                           ("configured", "pinned-key-fixture\n")):
        if content is not None:
            keys.write_text(content)
        subprocess.run(["sh", str(hook)], check=True)
        assert calls.exists() == (label == "configured"), label
        if calls.exists():
            assert calls.read_text() == "boot\n"
        print(f"PASS: {label} repository")

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""QEMU function checks for patches 0240–0242; no real-Mac timing claims.

Build with scripts/build.sh, then run with --kernel and --initrd pointing
to that build. The guest is disposable; clock and parameter changes are
confined to it. Requires the apple-linux-build Docker image and QEMU.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/appmacs"))
from deskqemu import Desk


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--kernel", default="out/quadra-speed/vmlinux")
    ap.add_argument("--initrd", default="out/quadra-speed/initramfs.cpio.gz")
    ap.add_argument("--out", default="out/wake-kernel-test")
    ap.add_argument("--tick-ns", type=int, default=10000000,
                    help="10000000 at 100 Hz; 16666667 at 60 Hz")
    a = ap.parse_args()
    os.chdir(ROOT)
    out = Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    for name in ("pollcheck", "sleeplate"):
        subprocess.run(["docker", "run", "--rm", "-v", f"{ROOT}:/src:ro",
                        "-v", f"{out}:/out", "apple-linux-build",
                        "m68k-linux-gnu-gcc", "-m68030", "-O2", "-static",
                        "-pthread", "-Wall", "-o", f"/out/{name}",
                        f"/src/tools/speed/{name}.c"], check=True)
    disk = out / "payload.raw"
    with tarfile.open(disk, "w", format=tarfile.USTAR_FORMAT) as tar:
        for name in ("pollcheck", "sleeplate"):
            tar.add(out / name, arcname=name)
    with disk.open("ab") as f:
        f.truncate((disk.stat().st_size // 1048576 + 1) * 1048576)
    d = Desk(str(out / "guest"), [str(disk)], kernel=a.kernel,
             initrd=a.initrd, append="rootshell", ram=128,
             test_password=False, icount="shift=6")
    failures = []

    def check(name, ok):
        d.step(name, ok)
        if not ok:
            failures.append(name)

    def run(name, cmd, timeout=300):
        text = d.sh(cmd + '; echo "TEST_RC=$?"', timeout)
        (out / f"{name}.txt").write_text(text)
        ok = bool(re.search(r"^TEST_RC=0$", text, re.M))
        check(name, ok)
        return text

    try:
        d.serial()
        boot = d.wait_for(lambda: "rcS: done" in d.log_text(), 300, 1)
        check("boot", boot)
        if not boot:
            return 1
        run("prepare", "mkdir -p /tmp/probes && tar xf /dev/sda -C /tmp/probes && chmod 755 /tmp/probes/*")
        text = run("pollcheck", "/tmp/probes/pollcheck")
        check("poll/select checks completed", "pollcheck: 0 failures" in text)
        for enabled in (0, 1):
            run(f"hrtimer-{enabled}",
                f"echo {enabled} > /sys/module/kernel/parameters/hrtimer_lowres_tick_clock && "
                "cat /sys/module/kernel/parameters/hrtimer_lowres_tick_clock")
            for kind in ("abs", "ppoll", "nanosleep"):
                text = run(f"scan-{enabled}-{kind}",
                           f"/tmp/probes/sleeplate scan {kind} 16 {a.tick_ns}")
                check(f"{kind} no early expiry (switch {enabled})",
                      bool(re.search(rf"scansum {kind} n 16 early 0 ", text)))
            text = run(f"clock-set-{enabled}", "/tmp/probes/sleeplate set")
            check(f"clock changes preserve deadlines (switch {enabled})", "settest ok" in text)
        text = run("kernel-log", "dmesg")
        check("no kernel oops", not re.search(r"Oops:|BUG:|Kernel panic", text))
    finally:
        d.finish()
    print(f"{len(failures)} failures; results in {out}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())

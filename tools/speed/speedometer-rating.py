#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run full one-iteration Speedometer ratings on the 640x480 integrated desktop.

Start with a completed full warm-up and its alert showing. Reference PNGs
must be inspected first: a complete result (with the completion alert)
and the drive dialog inside the selected volume. Each run verifies all four
checkboxes, the selected disk label, completion alert, all scores and
iterations, and new CPU time in the same MacBox. It stops on any failure.
All screen captures and SSH snapshots are outside the timed wait. This
driver does not establish a native baseline or clock correctness by itself.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import time

import rfb

spec = importlib.util.spec_from_file_location("score_read", Path(__file__).with_name("score-read.py"))
score = importlib.util.module_from_spec(spec)
spec.loader.exec_module(score)


def crop(path, box):
    _, _, rows = score.load(path)
    x0, y0, x1, y1 = box
    return b"".join(row[x0 * 3:x1 * 3] for row in rows[y0:y1])


def snapshot(args, path, sync=False):
    command = ("sync; " if sync else "") + r'''
set -e
set -- $(pgrep -x macbox)
[ "$#" = 1 ] || { echo "expected one MacBox" >&2; exit 1; }
echo "MACBOX_PID $1"
cat /proc/uptime
head -1 /proc/stat
grep 'timer$' /proc/interrupts
awk '{print "UTIME", $14, "STIME", $15, "STARTTIME", $22}' /proc/$1/stat
grep '^MacBox' /proc/$1/status || :
'''
    text = subprocess.check_output(["ssh", "-S", args.control_socket,
                                    "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                                    args.host, command], text=True, timeout=45)
    path.write_text(text)
    pid = int(re.search(r"^MACBOX_PID (\d+)$", text, re.M)[1])
    fields = re.search(r"^UTIME (\d+) STIME (\d+) STARTTIME (\d+)$", text, re.M)
    return dict(pid=pid, utime=int(fields[1]), stime=int(fields[2]), starttime=int(fields[3]))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("socket")
    p.add_argument("control_socket")
    p.add_argument("output", type=Path)
    p.add_argument("tag")
    p.add_argument("--host", default="quadra")
    p.add_argument("--count", type=int, default=5)
    p.add_argument("--seconds", type=float, default=240)
    p.add_argument("--settle", type=float, default=15)
    p.add_argument("--drive-reference", type=Path, required=True)
    p.add_argument("--disk-label", default="Copland System")
    p.add_argument("--result-reference", type=Path, required=True)
    args = p.parse_args()
    if args.count < 1 or args.seconds < 60 or args.settle < 0:
        p.error("count >=1, seconds >=60, settle >=0 required")
    if not re.fullmatch(r"[A-Za-z0-9_-]+", args.tag):
        p.error("tag must contain only letters, digits, underscores and hyphens")
    os.environ.setdefault("RFB_BPP", "8")
    args.output.mkdir(parents=True, exist_ok=True)
    drive_box = (201, 155, 337, 171)
    drive_button_box = (384, 261, 458, 283)
    alert_box = (274, 118, 402, 137)
    drive_reference = crop(args.drive_reference, drive_box)
    drive_button_reference = crop(args.drive_reference, drive_button_box)
    result_reference = crop(args.result_reference, alert_box)
    for n in range(1, args.count + 1):
        prefix = args.output / f"{args.tag}-{n}"
        if any(path.name.startswith(prefix.name + ".") for path in args.output.iterdir()):
            raise RuntimeError(f"refusing to overwrite existing run artifacts: {prefix}")
        record = dict(run=n, tag=args.tag, disk=args.disk_label, status="incomplete", marks={})
        def mark(name):
            record["marks"][name] = time.time()
            prefix.with_suffix(".json").write_text(json.dumps(record, indent=2) + "\n")
        def fail(message):
            record["error"] = message
            mark("failed")
            raise RuntimeError(message)
        def snap(path, sync=False):
            try:
                return snapshot(args, path, sync=sync)
            except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
                fail(str(error))
        mark("start")
        setup = snap(prefix.with_suffix(".setup"), sync=True)
        time.sleep(args.settle)
        client = rfb.RFB(args.socket)
        try:
            client.chord("return")  # dismiss the completed previous run
            time.sleep(2)
            client.chord("cmd-r")
            time.sleep(4)
            client.pointer(0, 600, 400)
            dialog = prefix.with_suffix(".dialog.png")
            client.shot(dialog)
            if score.ticks(dialog) != ["cpu", "graphics", "disk", "math"]:
                fail("all four tests must be checked")
            client.chord("return")
            time.sleep(10)
            client.pointer(0, 600, 400)
            drive = prefix.with_suffix(".drive.png")
            client.shot(drive)
            if crop(drive, drive_box) != drive_reference:
                fail("disk label differs from inspected reference; select the volume manually")
            if crop(drive, drive_button_box) != drive_button_reference:
                fail("drive button differs from inspected OK button; a folder may be selected")
            before = snap(prefix.with_suffix(".before"))
            if (setup["pid"], setup["starttime"]) != (before["pid"], before["starttime"]):
                fail("MacBox changed during setup")
            mark("drive_ok")
            client.chord("return")
            # Nothing touches the target during this interval.
            time.sleep(args.seconds)
            mark("wait_end")
        finally:
            client.f.close()
            client.s.close()
        after = snap(prefix.with_suffix(".after"))
        client = rfb.RFB(args.socket)
        try:
            image = prefix.with_suffix(".png")
            client.pointer(0, 600, 400)
            client.shot(image)
        finally:
            client.f.close()
            client.s.close()
        result = score.full_rating(image)
        if crop(image, alert_box) != result_reference:
            fail("completion alert differs from inspected reference")
        if not result["complete_fields"] or any(v != "1" for v in result["iterations"].values()):
            fail("missing score, zero subtest, or wrong iteration count")
        if before["pid"] != after["pid"] or before["starttime"] != after["starttime"]:
            fail("MacBox changed during the run")
        user_seconds = (after["utime"] - before["utime"]) / 100
        if user_seconds < 3:
            fail("insufficient new MacBox CPU time; possible stale result")
        record.update(result=result, setup=setup, before=before, after=after, user_seconds=user_seconds, status="complete")
        mark("complete")
        print(json.dumps(record), flush=True)


if __name__ == "__main__":
    main()

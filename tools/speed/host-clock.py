#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Bracket two target uptime reads with client monotonic time over one SSH exec.

Run outside benchmark measurements, with screen transfers and other SSH
traffic stopped. The intervals include network uncertainty rather than
mistaking delayed stdout for clock drift. Output JSON only.
"""
import argparse
import json
import math
import os
import selectors
import subprocess
import sys
import time


def read_line(stream, timeout=30):
    deadline = time.monotonic() + timeout
    data = b""
    with selectors.DefaultSelector() as selector:
        selector.register(stream, selectors.EVENT_READ)
        while b"\n" not in data:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not selector.select(remaining):
                raise RuntimeError("timed out waiting for SSH uptime response")
            chunk = os.read(stream.fileno(), 4096)
            if not chunk:
                raise RuntimeError("SSH closed before an uptime response")
            data += chunk
            if len(data) > 1024:
                raise RuntimeError("unexpectedly long SSH uptime response")
    return data.decode("ascii").strip()


def stop(process):
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


def measure(ctl, host, seconds):
    process = subprocess.Popen(
        ["ssh", "-S", ctl, "-o", "BatchMode=yes", host,
         "while read line; do cat /proc/uptime || exit; done"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
    reads = []
    try:
        for n in range(2):
            if n:
                time.sleep(seconds)
            before = time.monotonic()
            process.stdin.write(b"read\n")
            process.stdin.flush()
            line = read_line(process.stdout)
            after = time.monotonic()
            try:
                fields = [float(field) for field in line.split()]
                if len(fields) != 2 or not all(math.isfinite(x) and x >= 0 for x in fields):
                    raise ValueError()
            except ValueError:
                raise RuntimeError(f"malformed SSH uptime response: {line!r}") from None
            reads.append(dict(before=before, after=after,
                              uptime=fields[0], raw=line))
    except BaseException:
        stop(process)
        raise
    finally:
        process.stdin.close()
    try:
        process.wait(timeout=30)
    except subprocess.TimeoutExpired:
        stop(process)
        raise RuntimeError("SSH did not exit after the uptime reads") from None
    except BaseException:
        stop(process)
        raise
    if process.returncode:
        raise RuntimeError(f"SSH exited with status {process.returncode}")
    a, b = reads
    guest = b["uptime"] - a["uptime"]
    low, high = b["before"] - a["after"], b["after"] - a["before"]
    return dict(readings=reads, target_elapsed=guest,
                client_elapsed_min=low, client_elapsed_max=high,
                ratio_min=guest / high, ratio_max=guest / low,
                consistent_with_wall_clock=low - .02 <= guest <= high + .02,
                uncertainty_seconds=high - low,
                ssh_returncode=process.returncode)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("control_socket")
    p.add_argument("host")
    p.add_argument("--seconds", type=float, default=120)
    args = p.parse_args()
    if args.seconds <= 0:
        p.error("--seconds must be positive")
    try:
        print(json.dumps(measure(args.control_socket, args.host, args.seconds), indent=2))
    except (RuntimeError, OSError, UnicodeError) as error:
        sys.exit(f"host-clock: {error}")

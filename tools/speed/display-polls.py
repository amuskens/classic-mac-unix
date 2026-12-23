#!/usr/bin/env python3
"""Measure display polls in a 48 MiB q800, using a disposable HDA overlay.

Pass the directory containing HD30_512.hda and its build.log, plus a
matching kernel. Works with older deskbench images for comparisons.
Timing uses a synthetic instruction rate, not a Quadra bus model.
"""
import argparse
from pathlib import Path
import re
import socket
import statistics
import subprocess
import tempfile
import time


def run(folder, kernel, rounds):
    cmdline = next(s[9:] for s in (folder / "build.log").read_text(errors="replace").splitlines()
                   if s.startswith("cmdline: "))
    image = folder / "HD30_512.hda"
    with tempfile.TemporaryDirectory() as tmp:
        path = str(Path(tmp) / "serial")
        cmd = ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", "48", "-kernel", kernel,
               "-append", cmdline, "-g", "640x480x8", "-monitor", "none", "-display", "none",
               "-nic", "user,restrict=on,model=dp83932", "-icount", "shift=8,sleep=off",
               "-drive", f"file={image},format=raw,if=none,snapshot=on,id=hd",
               "-device", "scsi-hd,drive=hd,scsi-id=3",
               "-serial", f"unix:{path},server=on,wait=on"]
        q = subprocess.Popen(cmd)
        try:
            with socket.socket(socket.AF_UNIX) as port:
                deadline = time.monotonic() + 600
                while not Path(path).exists():
                    if q.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("no serial console")
                    time.sleep(.25)
                port.connect(path)

                def until(marker):
                    data = bytearray()
                    while marker not in data:
                        port.settimeout(max(.1, deadline-time.monotonic()))
                        chunk = port.recv(8192)
                        if not chunk:
                            raise RuntimeError("console disconnected")
                        data.extend(chunk)
                    return data.decode(errors="replace").replace("\r", "")

                until(b"mac@copland:~$")
                modes = "idle rows full " * rounds
                port.sendall((f"sleep 200; for m in {modes}; do deskbench $m 12; sleep 1; done; "
                              "grep 'rows copied' /run/desk/desk.log; echo POLL-DONE\n").encode())
                return until(b"\nPOLL-DONE")
        finally:
            q.terminate()
            q.wait(timeout=20)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--kernel", type=Path, default=Path("out/vmlinux"))
    parser.add_argument("--rounds", type=int, default=5, choices=range(1,11))
    args = parser.parse_args()
    output = run(args.folder, args.kernel, args.rounds)
    print(output)
    timings = [(int(n), int(us)) for n, us in
               re.findall(r'window "Bench" closed: (\d+) polls, (\d+) us average', output)]
    if len(timings) != 3 * args.rounds:
        raise SystemExit("incomplete display measurements")
    for i, mode in enumerate(("idle", "rows", "full")):
        runs = timings[i::3]
        avg = statistics.median(us for n, us in runs)
        polls = statistics.median(n for n, us in runs)
        total = statistics.median(n * us for n, us in runs) / 1000
        label = f"{mode} medians over {args.rounds} runs" if args.rounds > 1 else mode
        print(f"{label} | {polls} polls, {avg} us per poll, {total:.1f} ms total")

#!/usr/bin/env python3 -I
"""Boot a disk in Snow (SE/30 or IIcx) headlessly through snowdrive and
capture what happens: screenshots every --every-ms of emulated time and both
SCC serial ports (Linux ttyS0 = channel A, the modem port; ttyS1 = B).

  scripts/snow/run-snow.py --disk images/se30-boot.hda --ram-mb 8 \
      --total-ms 240000 --every-ms 20000 --outdir /tmp/run1

Extra snowdrive FIFO commands can be run at given emulated times with
--at MS:COMMAND (e.g. --at '30000:click 100 200'). The disk is used as is:
make a copy first (make-boot-disk.sh does) - never boot an original.

Writes OUTDIR/shot-NNNNNN.png (name = emulated ms), OUTDIR/serial-a.log,
OUTDIR/serial-b.log, OUTDIR/ack.log, OUTDIR/snowdrive.log.
"""
import argparse
import os
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# The patched build (tools/snowdrive/build-linux.sh: NCR5380 MESSAGE OUT, so
# Linux sees SCSI disks) if there is one, else the plain cargo build.
SNOWDRIVE = next((p for p in (ROOT / "tools/snowdrive/target/linux/target/release/snowdrive",
                              ROOT / "tools/snowdrive/target/release/snowdrive") if p.exists()),
                 ROOT / "tools/snowdrive/target/release/snowdrive")
EM = Path.home() / "repo/retro-writer/emulation"


def serial_logger(port, path, stop):
    """Connect to snowdrive's TCP serial bridge and append bytes to path."""
    with open(path, "ab", buffering=0) as f:
        while not stop.is_set():
            try:
                s = socket.create_connection(("127.0.0.1", port), timeout=1)
            except OSError:
                time.sleep(0.2)
                continue
            s.settimeout(0.5)
            while not stop.is_set():
                try:
                    d = s.recv(4096)
                except socket.timeout:
                    continue
                except OSError:
                    break
                if not d:
                    break
                f.write(d)
            s.close()


class Drive:
    def __init__(self, fifo, ack):
        self.fifo, self.ack = fifo, ack
        self.n = 0

    def cmd(self, line, timeout=3600):
        before = self.ack.read_text(errors="replace").count("ok: ") if self.ack.exists() else 0
        with open(self.fifo, "w") as f:
            f.write(line + "\n")
        t0 = time.time()
        while time.time() - t0 < timeout:
            txt = self.ack.read_text(errors="replace")
            if txt.count("ok: ") + txt.count("error: ") > before:
                return
            time.sleep(0.1)
        raise TimeoutError(line)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disk", required=True)
    ap.add_argument("--model", default="se30", choices=["se30", "iicx", "iix"])
    ap.add_argument("--rom", default=str(EM / "se30rom.rom"))
    ap.add_argument("--vrom", default=None, help="video ROM (default: SE/30's own for se30)")
    ap.add_argument("--toby", action="store_true", help="use a Toby 342-0008 video card ROM for IIcx/IIx")
    ap.add_argument("--scsi", action="append", default=[],
                    help="extra SCSI disk ID:PATH (e.g. 1:rootfs.img -> /dev/sdb)")
    ap.add_argument("--ram-mb", type=int, default=8)
    ap.add_argument("--speed", default="uncapped")
    ap.add_argument("--snowdrive", default=str(SNOWDRIVE))
    ap.add_argument("--total-ms", type=int, default=180000)
    ap.add_argument("--every-ms", type=int, default=15000)
    ap.add_argument("--at", action="append", default=[], help="MS:COMMAND")
    ap.add_argument("--return-at", default="",
                    help="comma list of emulated ms at which to press Return "
                         "(answers Penguin's 24-bit-mode warning)")
    ap.add_argument("--port", type=int, default=0, help="serial TCP base port (A, B=+1)")
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--dump-at-end", action="store_true", help="snowdrive dump (regs+history) at the end")
    a = ap.parse_args()
    if a.toby and (not a.vrom or a.model == "se30"):
        ap.error("--toby needs --model iicx or iix and --vrom FILE")

    out = Path(a.outdir)
    out.mkdir(parents=True, exist_ok=True)
    fifo, ack = out / "cmd.fifo", out / "ack.log"
    for p in (fifo, ack):
        if p.exists():
            p.unlink()
    os.mkfifo(fifo)
    port = a.port or (20000 + os.getpid() % 20000)
    vrom = a.vrom or (str(EM / "se30vrom.uk6") if a.model == "se30" else None)
    argv = [a.snowdrive, "--rom", a.rom, "--model", a.model, "--ram-mb", str(a.ram_mb),
            "--scsi", f"0:{Path(a.disk).resolve()}", "--speed", a.speed,
            *[x for sc in a.scsi for x in ("--scsi", f"{sc.split(':', 1)[0]}:{Path(sc.split(':', 1)[1]).resolve()}")],
            "--serial", f"a:{port}", "--serial", f"b:{port + 1}",
            "--fifo", str(fifo), "--ack", str(ack)]
    if vrom:
        argv[1:1] = ["--vrom", vrom]
    if a.toby:
        argv.append("--toby")
    print(" ".join(argv))
    log = open(out / "snowdrive.log", "wb")
    env = dict(os.environ, RUST_LOG=os.environ.get("RUST_LOG", "warn"))
    proc = subprocess.Popen(argv, stdout=log, stderr=subprocess.STDOUT, env=env)
    stop = threading.Event()
    for ch, p in (("a", port), ("b", port + 1)):
        threading.Thread(target=serial_logger, args=(p, out / f"serial-{ch}.log", stop), daemon=True).start()
    d = Drive(fifo, ack)
    events = []
    for spec in a.at:
        ms, c = spec.split(":", 1)
        events.append((int(ms), c))
    for ms in filter(None, a.return_at.split(",")):
        events.append((int(ms), "key 36"))
    events.sort(key=lambda e: e[0])
    t = 0
    every = a.every_ms or a.total_ms
    next_shot = every
    try:
        # Snow opens the FIFO on a worker before creating the ack log on
        # its main thread. Wait for the model and ROMs to finish loading.
        started = time.monotonic()
        while not ack.exists() or "started: " not in ack.read_text(errors="replace"):
            if proc.poll() is not None or time.monotonic() - started > 60:
                raise RuntimeError(f"Snow startup failed, see {out / 'snowdrive.log'}")
            time.sleep(.1)
        while t < a.total_ms:
            next_shot = min(next_shot, a.total_ms)
            # Run every event due up to (and including) this shot, in order.
            # (Earlier version recomputed the step from t after an event that
            # fell exactly on a shot boundary, skipped that shot and silently
            # dropped every later event in the following window.)
            while events and events[0][0] <= next_shot:
                ms, c = events.pop(0)
                if ms > t:
                    d.cmd(f"wait {ms - t}")
                    t = ms
                d.cmd(c)
            if next_shot > t:
                d.cmd(f"wait {next_shot - t}")
                t = next_shot
            shot = out / f"shot-{t:07d}.png"
            next_shot += every
            d.cmd(f"shot {shot}")
            sa = (out / "serial-a.log")
            n = sa.stat().st_size if sa.exists() else 0
            print(f"t={t/1000:.0f}s shot={shot.name} serialA={n}B", flush=True)
        if a.dump_at_end:
            d.cmd(f"dump {out / 'dump.txt'}")
            # The dump is written once the CPU has stopped, after the ack.
            t0 = time.time()
            while "dumped:" not in ack.read_text(errors="replace") and time.time() - t0 < 300:
                time.sleep(0.5)
        d.cmd("quit", timeout=30)
    finally:
        stop.set()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
    for ch in "ab":
        p = out / f"serial-{ch}.log"
        if p.exists() and p.stat().st_size:
            print(f"--- serial {ch} (last 40 lines) ---")
            print("\n".join(p.read_text(errors="replace").splitlines()[-40:]))


if __name__ == "__main__":
    main()

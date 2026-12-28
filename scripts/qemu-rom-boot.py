#!/usr/bin/env python3
"""Boot a Mac disk image on QEMU q800 with the REAL Quadra ROM (no -kernel):
the ROM boots Mac OS from the SCSI disk, as on a real Quadra 610/650/800.

  scripts/qemu-rom-boot.py --hda out/HD00_512.hda --out out/rom1 --every 20 --total 900 \
      [--ram 128] [--pram out/pram.img] [--wait-for TEXT] [--at SECS:CMD] [--mon SECS:CMD]

--scsi-id selects the boot target. Repeat --blank-id ID[:MB] for disposable
blank extra hard disks (24 MB unless MB is given; sparse). Repeat
--disk ID:IMAGE for extra hard disks with prepared contents (raw images).
Relative paths (--hda, --disk, --rom, --out, --pram) are taken from the
repository root, whatever directory the script is started in.
The boot disk and every --disk image are attached through qcow2 overlays in
--out (the images are never modified; with --keep-overlay the overlays
stay as OUT/disk-overlay.qcow2 and OUT/diskID-overlay.qcow2).
Serial port A/B (whichever Linux calls ttyS0 on q800) goes to OUT/serial.log.
Screenshots every --every seconds (OUT/shot-NNNs.png) and at the end.
--wait-for: stop early (after a final screenshot plus --after seconds) once
TEXT appears on the serial console. --at SECS:CMD types CMD + Return on the
serial console SECS after TEXT was seen ("+SECS") or after start ("SECS").
--mon SECS:CMD runs a QEMU monitor command at SECS after start.
--pram FILE keeps the 256-byte PRAM in FILE (if=mtd; created zeroed).
--pram32 (with --pram): make sure FILE holds a valid PRAM with 32-bit
addressing (byte 0x8A = 0x45): a missing or uninitialised file gets the
defaults the Quadra ROM writes under QEMU, with 32-bit addressing on. With
a zeroed PRAM the ROM starts in 24-bit mode and Penguin stops on its
24-bit warning (docs/disk-boot.md).
"""
import argparse, os, socket, subprocess, sys, tempfile, time

ap = argparse.ArgumentParser()
ap.add_argument("--hda", required=True)
ap.add_argument("--scsi-id", type=int, choices=range(7), default=0)
ap.add_argument("--blank-id", action="append", default=[], metavar="ID[:MB]")
ap.add_argument("--disk", action="append", default=[], metavar="ID:IMAGE")
ap.add_argument("--rom", default="images/quadra.rom")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--out", default="out/rom-boot")
ap.add_argument("--every", type=float, default=30)
ap.add_argument("--total", type=float, default=900)
ap.add_argument("--wait-for")
ap.add_argument("--after", type=float, default=0, help="seconds to keep running after --wait-for text")
ap.add_argument("--at", action="append", default=[])
ap.add_argument("--mon", action="append", default=[])
ap.add_argument("--pram")
ap.add_argument("--pram32", action="store_true", help="--pram FILE: valid PRAM with 32-bit addressing")
ap.add_argument("--graphic", default="800x600x8")
ap.add_argument("--keep-overlay", action="store_true", help="keep OUT/disk-overlay.qcow2 (the disk after this run)")
a = ap.parse_args()
blanks, extra = [], []
try:
    for b in a.blank_id:
        i, _, mb = b.partition(":")
        blanks.append((int(i), int(mb) if mb else 24))
    for d in a.disk:
        i, _, image = d.partition(":")
        extra.append((int(i), image))
except ValueError:
    ap.error("--blank-id takes ID[:MB], --disk takes ID:IMAGE")
ids = [a.scsi_id] + [i for i, _ in blanks] + [i for i, _ in extra]
if len(set(ids)) != len(ids) or not all(0 <= i <= 6 for i in ids):
    ap.error("SCSI IDs must be distinct and 0 to 6")
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
extra = [(i, os.path.abspath(p)) for i, p in extra]     # like --hda: from the repository root
if not all(mb > 0 for _, mb in blanks) or not all(os.path.isfile(p) for _, p in extra):
    ap.error("--blank-id needs a size above 0, --disk an existing image")
os.makedirs(a.out, exist_ok=True)
mon = os.path.abspath(f"{a.out}/monitor.sock")
if os.path.exists(mon): os.unlink(mon)
ovl = os.path.abspath(f"{a.out}/disk-overlay.qcow2")
if os.path.exists(ovl): os.unlink(ovl)
# a .qcow2 --hda (e.g. a kept overlay of an earlier run) is a second boot of that disk state
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2" if a.hda.endswith(".qcow2") else "raw",
                "-b", os.path.abspath(a.hda), ovl], check=True)
args = ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-bios", a.rom,
        "-display", "none", "-serial", "stdio", "-g", a.graphic,
        "-monitor", f"unix:{mon},server,nowait",
        "-nic", "user,model=dp83932",
        "-drive", f"file={ovl},format=qcow2,if=none,id=hd0", "-device", f"scsi-hd,drive=hd0,scsi-id={a.scsi_id}"]
if blanks:
    scratch = tempfile.TemporaryDirectory(dir=a.out)
    for target, mb in blanks:
        path = os.path.join(scratch.name, f"blank{target}.raw")
        with open(path, "xb") as disk:
            disk.truncate(mb * 1024 * 1024)
        args += ["-drive", f"file={path},format=raw,if=none,id=blank{target}",
                 "-device", f"scsi-hd,drive=blank{target},scsi-id={target}"]
extra_ovl = []
for target, image in extra:
    path = os.path.abspath(f"{a.out}/disk{target}-overlay.qcow2")
    if os.path.exists(path): os.unlink(path)
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", image, path], check=True)
    extra_ovl.append(path)
    args += ["-drive", f"file={path},format=qcow2,if=none,id=extra{target}",
             "-device", f"scsi-hd,drive=extra{target},scsi-id={target}"]
# PRAM the Quadra ROM (F1ACAD13) writes under QEMU q800 on a first boot
# ("NuMc" validity bytes at 0x0C), with byte 0x8A = 0x45 (32-bit addressing)
PRAM32 = bytes.fromhex(
    "00004f4800000000138800cc4e754d63a8000101cc0acc0a0000000000026300"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "000000000000003b83cbcb080800000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000001ffffffdf00000000"
    "0000000000000000000045000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000005898000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000")
assert len(PRAM32) == 256 and PRAM32[0x8A] == 0x45 and PRAM32[12:16] == b"NuMc"
if a.pram32 and not a.pram:
    sys.exit("--pram32 needs --pram FILE")
if a.pram:
    if not os.path.exists(a.pram):
        open(a.pram, "wb").write(PRAM32 if a.pram32 else bytes(256))
    elif a.pram32:
        p = bytearray(open(a.pram, "rb").read())
        if len(p) != 256 or p[12:16] != b"NuMc":
            p = bytearray(PRAM32)
        p[0x8A] = 0x45
        open(a.pram, "wb").write(p)
    args += ["-drive", f"file={os.path.abspath(a.pram)},format=raw,if=mtd"]
print(" ".join(args))
qemu = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
os.set_blocking(qemu.stdout.fileno(), False)
log = open(f"{a.out}/serial.log", "wb")
t0 = time.time()
seen_at = None
buf = b""

def monitor(cmd):
    s = socket.socket(socket.AF_UNIX)
    try:
        s.connect(mon)
    except OSError:      # QEMU already gone (e.g. after "poweroff")
        s.close()
        return ""
    s.sendall(cmd.encode() + b"\n")
    time.sleep(0.5); s.settimeout(0.5); out = b""
    try:
        while True:
            d = s.recv(65536)
            if not d: break
            out += d
    except OSError:
        pass
    s.close()
    return out.decode(errors="replace")

def shot(name):
    p = os.path.abspath(f"{a.out}/{name}")
    monitor(f"screendump {p}.ppm")
    subprocess.run(["sips", "-s", "format", "png", f"{p}.ppm", "--out", f"{p}.png"], capture_output=True)
    try: os.unlink(f"{p}.ppm")
    except OSError: pass

events = []  # (abs-or-rel, secs, kind, arg)
for m in a.at:
    s, c = m.split(":", 1)
    events.append((s.startswith("+"), float(s.lstrip("+")), "sh", c))
for m in a.mon:
    s, c = m.split(":", 1)
    events.append((s.startswith("+"), float(s.lstrip("+")), "mon", c))
done = set()
next_shot = a.every
time.sleep(1)
while True:
    now = time.time() - t0
    try: chunk = qemu.stdout.read(4096)
    except BlockingIOError: chunk = None
    if chunk:
        log.write(chunk); log.flush(); sys.stdout.buffer.write(chunk); sys.stdout.flush()
        buf = (buf + chunk)[-65536:]
        if a.wait_for and seen_at is None and a.wait_for.encode() in buf:
            seen_at = now
            print(f"\n*** {a.wait_for!r} seen at {now:.0f}s")
            shot(f"seen-{int(now)}s")
    elif qemu.poll() is not None:
        print("\n*** qemu exited"); break
    else:
        time.sleep(0.05)
    for i, (rel, secs, kind, arg) in enumerate(events):
        if i in done: continue
        if rel and seen_at is None: continue
        if now >= (seen_at if rel else 0) + secs:
            done.add(i)
            if kind == "sh":
                qemu.stdin.write(arg.encode() + b"\n"); print(f"\n*** {now:.0f}s serial: {arg}")
            else:
                r = monitor(arg); print(f"\n*** {now:.0f}s monitor: {arg}")
                open(f"{a.out}/monitor.log", "a").write(f"[{now:.0f}s] {arg}\n{r}\n")
    if a.every and now >= next_shot:
        shot(f"shot-{int(next_shot):04d}s"); next_shot += a.every
    pending = [e for i, e in enumerate(events) if i not in done]
    if now >= a.total or (seen_at is not None and now >= seen_at + a.after and not pending):
        break
shot("final")
try: monitor("quit")
except OSError: pass
try: qemu.wait(10)
except subprocess.TimeoutExpired: qemu.kill()
if not a.keep_overlay:
    for path in [ovl] + extra_ovl:
        os.unlink(path)
print(f"\n*** {time.time() - t0:.0f}s; log {a.out}/serial.log; final screenshot {a.out}/final.png")
sys.exit(0 if (not a.wait_for or seen_at is not None) else 1)

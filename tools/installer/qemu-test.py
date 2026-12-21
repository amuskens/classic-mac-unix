#!/usr/bin/env python3
"""Run Copland Installer unattended on QEMU q800 and check what it reports.

  python3 tools/installer/qemu-test.py [--base out/copland-753.hda]
      [--rom images/quadra.rom] [--out out/installer/qemu] [--total 600]

Needs the developer's own files, which the repository does not hold: a
bootable Mac OS disk image with an Apple partition map whose first HFS
partition has a System Folder (--base; never modified, an APFS/reflink or
plain copy is edited), and the Quadra ROM (--rom). The defaults are
out/copland-753.hda and images/quadra.rom in this checkout; a git worktree
has neither, so name them there. Also hfsutils, qemu-img and
qemu-system-m68k. Build the app first (tools/installer/build.sh).

--out is emptied first. The script refuses a directory that has files in it
and was not made by an earlier run of this script.

The copy gets the app in Startup Items (every other startup item is
removed, so Linux is not booted) and the file "Copland Installer Auto" at
the top level, which makes the app run unattended: it writes "Copland
Report" and "Mac ROM" there and sends the report to the modem port.

Six more disks are attached, one case each of the eligibility rules in
docs/installer.md. Checked afterwards:

  - the verdict printed for each SCSI ID;
  - the report file in the kept overlay equals what came over the serial port;
  - "Mac ROM" in the overlay is byte for byte the --rom file;
  - none of the six extra disks was written (qemu-img compare with its base,
    and no cluster allocated in its overlay).

A second boot runs the app as a user would, with keys sent through the
QEMU monitor at fixed times (Return = the rightmost button, 3 = the third
button, Down = scroll): Welcome, Check, Mac ROM, Save ROM in a Standard
File dialog, Disks, three lines down, Save Report. It checks the two files the dialogs wrote and keeps a
screenshot of every screen in OUT/keys. Skip it with --no-keys.

Prints PASS/FAIL per check; exit status 1 on any failure.
"""
import argparse, os, re, shutil, struct, subprocess, sys, zlib

ap = argparse.ArgumentParser()
ap.add_argument("--base", help="default: out/copland-753.hda in this checkout")
ap.add_argument("--rom", help="default: images/quadra.rom in this checkout")
ap.add_argument("--out", help="default: out/installer/qemu in this checkout")
ap.add_argument("--app", help="default: out/installer/CoplandInstaller.bin in this checkout")
ap.add_argument("--total", type=float, default=600)
ap.add_argument("--ram", type=int, default=64)
ap.add_argument("--no-keys", action="store_true")
ap.add_argument("--keys-at", type=float, default=60, help="seconds after start at which the app is assumed to be up")
a = ap.parse_args()
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

def where(given, default):      # a given path: from the caller's directory; a default: from this checkout
    return os.path.abspath(given) if given else os.path.join(ROOT, default)

base, rom, app, OUT = (where(a.base, "out/copland-753.hda"), where(a.rom, "images/quadra.rom"),
                       where(a.app, "out/installer/CoplandInstaller.bin"), where(a.out, "out/installer/qemu"))
os.chdir(ROOT)
for p, option in ((base, "--base"), (rom, "--rom"), (app, "--app")):
    if not os.path.isfile(p):
        sys.exit(f"missing {p} (name one with {option})")
STAMP = os.path.join(OUT, ".copland-installer-qemu-test")
if os.path.lexists(OUT):
    if not os.path.isdir(OUT) or (os.listdir(OUT) and not os.path.isfile(STAMP)):
        sys.exit(f"{OUT} exists and was not made by this script; it will not be emptied. Name another --out.")
    shutil.rmtree(OUT)
os.makedirs(OUT)
open(STAMP, "w").write("made by tools/installer/qemu-test.py; emptied at every run\n")
env = dict(os.environ, HOME=OUT)        # hfsutils keeps its state in $HOME/.hcwd
results = []

def check(name, ok, detail=""):
    results.append(ok)
    print(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}", flush=True)

def h(*cmd, **kw):
    return subprocess.run(cmd, env=env, check=True, capture_output=True, text=True, **kw).stdout

def copy(src, dst):
    if subprocess.run(["cp", "-c", src, dst], capture_output=True).returncode != 0:
        shutil.copyfile(src, dst)

# ---- the Mac OS disk
sysdisk = f"{OUT}/sys.hda"
copy(base, sysdisk)
h("hmount", sysdisk, "1")
volume = re.search(r'Volume name is "(.*)"', h("hvol")).group(1)
items = ":System Folder:Startup Items"
for line in h("hls", "-1", items).splitlines():
    if line.strip():
        h("hdel", f"{items}:{line.strip()}")
h("hcopy", "-m", app, f"{items}:Copland Installer")
open(f"{OUT}/auto.txt", "w").write("unattended\n")
h("hcopy", "-r", f"{OUT}/auto.txt", ":Copland Installer Auto")
h("humount")

# ---- the six other disks
BIG = 600 * 1024 * 1024
LABEL = b"Copland-0e0ae47b7d082077"

def image(name, size=BIG):
    path = f"{OUT}/{name}.img"
    with open(path, "wb") as f:
        f.truncate(size)
    return path

def put(path, block, data):
    with open(path, "r+b") as f:
        f.seek(block * 512)
        f.write(data)

def pm(count, start, length, name, kind):
    return (b"PM\0\0" + struct.pack(">III", count, start, length) + name.ljust(32, b"\0") +
            kind.ljust(32, b"\0") + struct.pack(">III", 0, length, 0x37)).ljust(512, b"\0")

def copland_map(path):
    put(path, 1, pm(2, 1, 63, b"Apple", b"Apple_partition_map"))
    put(path, 2, pm(2, 2048, 480 * 2048, LABEL, b"Apple_UNIX_SVR2"))

disks = {}
disks[1] = image("blank")                       # eligible
disks[2] = image("small", 24 * 1024 * 1024)     # blank, but too small
disks[3] = image("hfs")                         # bare HFS volume, no partition map
h("hformat", "-l", "Somebody's Data", disks[3]); h("humount")
disks[4] = image("pc")                          # PC partition table
put(disks[4], 0, bytes(446) + bytes([0x80, 0, 2, 0, 0x0B, 0xFE, 0xFF, 0xFF]) +
    struct.pack("<II", 2048, 1000000) + bytes(48) + b"\x55\xAA")
disks[5] = image("copland")                     # a complete Copland disk
put(disks[5], 0, b"ER" + struct.pack(">HI", 512, BIG // 512) + bytes(10) + struct.pack(">H", 0))
copland_map(disks[5])
put(disks[5], 2048 + 2, bytes(56) + b"\x53\xEF")   # something that looks like its root
disks[6] = image("marker")                      # installation interrupted while writing the root
m = b"CoplMark" + struct.pack(">HH", 1, 1) + LABEL.ljust(32, b"\0") + bytes(range(1, 9))
put(disks[6], 0, m + struct.pack(">I", zlib.crc32(m)))
put(disks[6], 2048 + 2, bytes(56) + b"\x53\xEF")

cmd = [sys.executable, "scripts/qemu-rom-boot.py", "--hda", sysdisk, "--rom", rom, "--ram", str(a.ram),
       "--out", f"{OUT}/run", "--pram", f"{OUT}/pram.img", "--pram32", "--keep-overlay",
       "--wait-for", "COPLAND-INSTALLER-AUTO-DONE", "--after", "20", "--total", str(a.total), "--every", "30"]
for i, path in sorted(disks.items()):
    cmd += ["--disk", f"{i}:{path}"]
r = subprocess.run(cmd, capture_output=True)
open(f"{OUT}/qemu-rom-boot.log", "wb").write(r.stdout + r.stderr)
check("the app ran unattended and finished", r.returncode == 0, f"qemu-rom-boot.py exit {r.returncode}")

serial = open(f"{OUT}/run/serial.log", "rb").read().decode("mac_roman", "replace").replace("\r\n", "\n")
start = serial.find("Copland Installer ")
end = serial.find("\nCOPLAND-INSTALLER-AUTO-DONE")
report = serial[start:end] if start >= 0 and end > start else ""
print("---- report from the serial port ----")
print(report)
print("---- end of report ----", flush=True)

def has(name, text):
    check(name, text in report, text)

has("processor", "Pass - Processor: 68040.")
has("memory", f"Pass - Memory: {a.ram} MB.")
has("32-bit addressing", "Pass - 32-bit addressing: On.")
has("ROM class", "Class A: this ROM can run Mac OS under Copland.")
has("ROM saved and compared on the Mac", 'as "Mac ROM" and compared the file with the ROM: identical.')
has("ID 0: startup disk", f"in use by Mac OS (startup volume {volume})")
has("ID 1: blank", "MB\n    Eligible: blank disk.")
has("ID 2: too small", "Not eligible: too small (24 MB, 481 MB needed).")
has("ID 3: bare HFS volume", "Not eligible: contains a Macintosh volume.")
has("ID 4: PC partition table", "Not eligible: contains a PC partition table or boot sector.")
has("ID 5: Copland disk", f"Copland disk ({LABEL.decode()}). Reinstall or Remove only.")
has("ID 6: interrupted installation", f"Eligible: unfinished Copland installation ({LABEL.decode()}).")
has("every ID answered", "IDs where no device answered: none")
has("no write command", "The installer sent no write command to any of them.")
check("no ID without a clear answer, no drive without a SCSI ID",
      "no clear answer" not in report and "cannot match to a SCSI ID" not in report)
check("report-file-error=0", "COPLAND-INSTALLER-AUTO-DONE report-file-error=0" in serial)
for i in range(7):
    check(f"ID {i} is listed once", len(re.findall(rf"^ID {i}  ", report, re.M)) == 1)

# ---- what the app left on the Mac volume
after = f"{OUT}/sys-after.hda"
subprocess.run(["qemu-img", "convert", "-O", "raw", f"{OUT}/run/disk-overlay.qcow2", after], check=True)
h("hmount", after, "1")
h("hcopy", "-r", ":Mac ROM", f"{OUT}/Mac ROM")
h("hcopy", "-r", ":Copland Report", f"{OUT}/Copland Report")
listing = h("hls", "-l", ":")
h("humount")
os.unlink(after)
print(listing)
check("Mac ROM file equals the ROM", open(f"{OUT}/Mac ROM", "rb").read() == open(rom, "rb").read())
saved = open(f"{OUT}/Copland Report", "rb").read().decode("mac_roman").replace("\r", "\n")
check("report file equals the serial report", saved.strip() == report.strip() and len(report) > 500)

# ---- nothing was written to the other disks
for i, path in sorted(disks.items()):
    c = subprocess.run(["qemu-img", "compare", "-f", "raw", "-F", "qcow2", path, f"{OUT}/run/disk{i}-overlay.qcow2"],
                       capture_output=True, text=True)
    mapped = subprocess.run(["qemu-img", "map", "--output=json", f"{OUT}/run/disk{i}-overlay.qcow2"],
                            capture_output=True, text=True).stdout
    written = '"depth": 0, "present": true' in mapped
    check(f"ID {i} was not written", c.returncode == 0 and not written, c.stdout.strip())

# ---- the same app driven by keys, as a user would
if not a.no_keys:
    keydisk = f"{OUT}/sys-keys.hda"
    copy(sysdisk, keydisk)
    h("hmount", keydisk, "1")
    h("hdel", ":Copland Installer Auto")
    h("humount")
    t = a.keys_at
    steps = [(0, None, "1-welcome"), (2, "ret", "2-check"), (12, "ret", "3-rom"), (22, "3", "4-save-rom-dialog"),
             (32, "ret", "5-rom-saved"), (47, "ret", "6-disks"),
             (57, "down", None), (58, "down", None), (59, "down", None), (60, "down", "6-disks-scrolled"),
             (70, "3", "7-save-report-dialog"), (80, "ret", "8-report-saved")]
    cmd = [sys.executable, "scripts/qemu-rom-boot.py", "--hda", keydisk, "--rom", rom, "--ram", str(a.ram),
           "--out", f"{OUT}/keys", "--pram", f"{OUT}/pram.img", "--pram32", "--keep-overlay",
           "--total", str(t + 105), "--every", "0"]
    for i, path in sorted(disks.items()):       # all of them, so that the list is longer than the window
        cmd += ["--disk", f"{i}:{path}"]
    for secs, key, name in steps:
        if key:
            cmd += ["--mon", f"{t + secs}:sendkey {key}"]
        if name:
            cmd += ["--mon", f"{t + secs + 8}:screendump {OUT}/keys/{name}.ppm"]
    r = subprocess.run(cmd, capture_output=True)
    open(f"{OUT}/qemu-rom-boot-keys.log", "wb").write(r.stdout + r.stderr)
    for name in (n for _, _, n in steps if n):
        subprocess.run(["sips", "-s", "format", "png", f"{OUT}/keys/{name}.ppm", "--out", f"{OUT}/keys/{name}.png"],
                       capture_output=True)
        if os.path.exists(f"{OUT}/keys/{name}.ppm"):
            os.unlink(f"{OUT}/keys/{name}.ppm")
    subprocess.run(["qemu-img", "convert", "-O", "raw", f"{OUT}/keys/disk-overlay.qcow2", after], check=True)
    h("hmount", after, "1")
    found = {}
    for name in ("Mac ROM", "Copland Report"):
        for folder in (items, "", ":System Folder", ":Desktop Folder"):
            try:
                h("hcopy", "-r", f"{folder}:{name}", f"{OUT}/keys/{name}")
                found[name] = folder or ":"
                break
            except subprocess.CalledProcessError:
                pass
    h("humount")
    os.unlink(after)
    check("Save ROM dialog wrote a file", "Mac ROM" in found, found.get("Mac ROM", ""))
    check("that file equals the ROM", "Mac ROM" in found and
          open(f"{OUT}/keys/Mac ROM", "rb").read() == open(rom, "rb").read())
    check("Save Report dialog wrote a file", "Copland Report" in found, found.get("Copland Report", ""))
    text = open(f"{OUT}/keys/Copland Report", "rb").read().decode("mac_roman").replace("\r", "\n") \
        if "Copland Report" in found else ""
    check("that report has the checks, the ROM note and the disks",
          "Pass - Processor: 68040." in text and "compared the file with the ROM: identical." in text and
          "MB\n    Eligible: blank disk." in text and "(unattended)" not in text)
    for i in sorted(disks):
        c = subprocess.run(["qemu-img", "compare", "-f", "raw", "-F", "qcow2", disks[i],
                            f"{OUT}/keys/disk{i}-overlay.qcow2"], capture_output=True, text=True)
        check(f"keys run: ID {i} was not written", c.returncode == 0, c.stdout.strip())

print(f"\n{sum(results)} of {len(results)} checks passed; screenshots and logs in {OUT}/run")
sys.exit(0 if all(results) else 1)

#!/usr/bin/env python3
"""Run Copland Installer on Snow's SE/30 (68030, NCR 5380, 24-bit ROM) and
check what it reports. The companion of qemu-test.py for the other SCSI chip.

  python3 tools/installer/snow-test.py --base DISK.hda --out DIR
      [--snowdrive PATH] [--app out/installer/CoplandInstaller.bin] [--no-mouse]

Needs the developer's own files, which the repository does not hold: a
bootable System 7 disk image for Snow's SE/30 whose first HFS partition has
a System Folder with a Startup Items folder (--base; never modified, a copy
is edited), the SE/30 ROMs where scripts/snow/run-snow.py looks for them,
and a built snowdrive (tools/snowdrive). Also hfsutils.

--out is emptied first. The script refuses a directory that has files in it
and was not made by an earlier run of this script.

Run 1, unattended ("Copland Installer Auto" at the top level): a 600 MB
blank at ID 1, a 24 MB blank at ID 2 and a complete Copland disk at ID 5.
Checked: the verdicts, that floppy drives do not count as drives without a
SCSI ID, and that the three images are unchanged afterwards (cmp). The
report gives the time the scan took in emulated seconds.

Run 2, with the mouse: the buttons are clicked instead of typed. Check,
Mac ROM, Choose File (opens whatever Standard File selects first: the app
itself, whose data fork is empty), Disks, Scan Again stopped with
Command-period, the About box from the Apple menu, Save Report, Quit.
Checked: the saved report says the scan was stopped, no temporary file is
left, and the images are unchanged. The rest is in the screenshots in
OUT/mouse, which somebody has to look at. The scroll bar is not clicked: no
screen of this run has more text than fits.

Prints PASS/FAIL per check; exit status 1 on any failure.
"""
import argparse, filecmp, os, re, shutil, struct, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument("--base", required=True)
ap.add_argument("--out", required=True)
ap.add_argument("--app", help="default: out/installer/CoplandInstaller.bin in this checkout")
ap.add_argument("--snowdrive", help="default: the one scripts/snow/run-snow.py finds")
ap.add_argument("--ram", type=int, default=8)
ap.add_argument("--up-ms", type=int, default=60000, help="emulated ms after which the app is assumed to be up")
ap.add_argument("--no-mouse", action="store_true")
a = ap.parse_args()
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
base, OUT = os.path.abspath(a.base), os.path.abspath(a.out)
app = os.path.abspath(a.app) if a.app else os.path.join(ROOT, "out/installer/CoplandInstaller.bin")
snowdrive = ["--snowdrive", os.path.abspath(a.snowdrive)] if a.snowdrive else []
os.chdir(ROOT)
for p in (base, app):
    if not os.path.isfile(p):
        sys.exit(f"missing {p}")
STAMP = os.path.join(OUT, ".copland-installer-snow-test")
if os.path.lexists(OUT):
    if not os.path.isdir(OUT) or (os.listdir(OUT) and not os.path.isfile(STAMP)):
        sys.exit(f"{OUT} exists and was not made by this script; it will not be emptied. Name another --out.")
    shutil.rmtree(OUT)
os.makedirs(OUT)
open(STAMP, "w").write("made by tools/installer/snow-test.py; emptied at every run\n")
env = dict(os.environ, HOME=OUT)        # hfsutils keeps its state in $HOME/.hcwd
results = []

def check(name, ok, detail=""):
    results.append(ok)
    print(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}", flush=True)

def h(*cmd):
    return subprocess.run(cmd, env=env, check=True, capture_output=True, text=True).stdout

def copy(src, dst):
    if subprocess.run(["cp", "-c", src, dst], capture_output=True).returncode != 0:
        shutil.copyfile(src, dst)

# ---- the Mac OS disk: the app as the only startup item
sysdisk = f"{OUT}/sys.hda"
copy(base, sysdisk)
h("hmount", sysdisk, "1")
volume = re.search(r'Volume name is "(.*)"', h("hvol")).group(1)
folder = next(n.strip() for n in h("hls", "-1", ":").splitlines() if n.strip().startswith("System Folder"))
items = f":{folder}:Startup Items"
for line in h("hls", "-1", items).splitlines():
    if line.strip():
        h("hdel", f"{items}:{line.strip()}")
h("hcopy", "-m", app, f"{items}:Copland Installer")
open(f"{OUT}/auto.txt", "w").write("unattended\n")
h("hcopy", "-r", f"{OUT}/auto.txt", ":Copland Installer Auto")
h("humount")

# ---- the other disks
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

disks = {1: image("blank"), 2: image("small", 24 * 1024 * 1024), 5: image("copland")}
put(disks[5], 0, b"ER" + struct.pack(">HI", 512, BIG // 512) + bytes(10) + struct.pack(">H", 0))
put(disks[5], 1, pm(2, 1, 63, b"Apple", b"Apple_partition_map"))
put(disks[5], 2, pm(2, 2048, 480 * 2048, LABEL, b"Apple_UNIX_SVR2"))
put(disks[5], 2048 + 2, bytes(56) + b"\x53\xEF")
for path in disks.values():
    copy(path, path + ".orig")

def snow(disk, outdir, total, extra):
    cmd = [sys.executable, "-I", "scripts/snow/run-snow.py", *snowdrive, "--disk", disk, "--ram-mb", str(a.ram),
           "--total-ms", str(total), "--outdir", outdir]
    for i, path in sorted(disks.items()):
        cmd += ["--scsi", f"{i}:{path}"]
    r = subprocess.run(cmd + extra, capture_output=True)
    open(f"{outdir}.log", "wb").write(r.stdout + r.stderr)
    return r.returncode

def unchanged(run):
    for i, path in sorted(disks.items()):
        check(f"{run}: ID {i} was not written", filecmp.cmp(path, path + ".orig", shallow=False))

# ---- run 1: unattended
rc = snow(sysdisk, f"{OUT}/run", a.up_ms + 60000, ["--every-ms", "30000"])
serial = open(f"{OUT}/run/serial-a.log", "rb").read().decode("mac_roman", "replace").replace("\r\n", "\n")
start = serial.find("Copland Installer ")
end = serial.find("\nCOPLAND-INSTALLER-AUTO-DONE")
report = serial[start:end] if start >= 0 and end > start else ""
print("---- report from the modem port ----")
print(report)
print("---- end of report ----", flush=True)
check("the app ran unattended and finished", rc == 0 and bool(report), f"run-snow.py exit {rc}")

def has(name, text):
    check(name, text in report, text)

has("processor", "Pass - Processor: 68030.")
has("no 32-bit addressing", "Stop - 32-bit addressing: Not available.")
has("ROM class", "Class D: this ROM cannot run Mac OS under Copland.")
has("no ROM copy", "No copy is offered")
has("ID 0: startup disk", f"in use by Mac OS (startup volume {volume})")
has("ID 1: blank", "MB\n    Eligible: blank disk.")
has("ID 2: too small", "Not eligible: too small (24 MB, 481 MB needed).")
has("ID 5: Copland disk", f"Copland disk ({LABEL.decode()}). Reinstall or Remove only.")
has("the other IDs are empty", "IDs where no device answered: 3 4 6\n")
check("floppy drives are not counted as drives without a SCSI ID",
      "driver -5," in report and "cannot match to a SCSI ID" not in report)
took = re.search(r"The scan took (\d+) seconds", report)
check("the scan was timed", bool(took), f"{took.group(1)} emulated seconds" if took else "")
unchanged("unattended")

# ---- run 2: the same app with the mouse
if not a.no_mouse:
    mdisk = f"{OUT}/sys-mouse.hda"
    copy(sysdisk, mdisk)
    h("hmount", mdisk, "1")
    h("hdel", ":Copland Installer Auto")
    h("humount")
    # The window is 492 x 300 with its top left at (10, 40) on the 512 x 342
    # screen (MakeWindow in main.c); the four buttons are 113 wide, 121 apart.
    def button(i):
        return f"click {10 + 8 + i * 121 + 56} {40 + 300 - 36 + 18}"
    t = a.up_ms
    # (ms, command, name of the screenshot taken 1.5 s later)
    steps = [
        (-2000, None, "01-welcome"),
        (2000, button(3), "02-check"),
        (6000, button(3), "03-rom"),
        (10000, button(1), "04-choose-file-dialog"),
        (15000, "key 36", "05-choose-file-result"),             # Return: open what is selected
        (20000, "key 36", "06-rom-again"),                      # Return: OK
        (24000, button(3), "07-scanning"),                      # the window title names the ID being read
        (62000, None, "08-disks"),
        (66000, button(1), None),                               # Scan Again ...
    ]
    steps += [(68000 + 150 * k, "key 47 cmd", None) for k in range(60)]   # ... and Command-period, for 9 s
    steps += [
        (84000, None, "09-scan-stopped"),
        (88000, "move 25 10", None), (88300, "down", None), (89000, "move 60 30", "10-apple-menu"),
        (91500, "up", "11-about"),
        (96000, "key 36", None),
        (98000, button(2), "12-save-report-dialog"),
        (103000, "key 36", "13-report-saved"),
        (110000, button(3), "14-after-quit"),
    ]
    os.makedirs(f"{OUT}/mouse")
    extra = ["--every-ms", "0"]
    for ms, cmd, name in steps:
        if cmd:
            extra += ["--at", f"{t + ms}:{cmd}"]
        if name:
            extra += ["--at", f"{t + ms + 1500}:shot {OUT}/mouse/{name}.png"]
    rc = snow(mdisk, f"{OUT}/mouse-run", t + 120000, extra)
    check("the mouse run finished", rc == 0, f"run-snow.py exit {rc}")
    h("hmount", mdisk, "1")
    found = ""
    for where in (items, "", f":{folder}", ":Desktop Folder"):
        try:
            h("hcopy", "-r", f"{where}:Copland Report", f"{OUT}/mouse/Copland Report")
            found = where or ":"
            break
        except subprocess.CalledProcessError:
            pass
    temp = any("Copland Installer Temp" in h("hls", "-1", w or ":") for w in (items, "", f":{folder}", ":Desktop Folder"))
    h("humount")
    check("the Save Report button and dialog wrote a file", bool(found), found)
    text = open(f"{OUT}/mouse/Copland Report", "rb").read().decode("mac_roman").replace("\r", "\n") if found else ""
    check("Command-period stopped the second scan",
          "The scan was stopped with Command-period." in text and "not examined, because the scan was stopped" in text)
    check("no temporary file is left", not temp)
    unchanged("mouse")
    print(f"screenshots to look at: {OUT}/mouse")

print(f"\n{sum(results)} of {len(results)} checks passed")
sys.exit(0 if all(results) else 1)

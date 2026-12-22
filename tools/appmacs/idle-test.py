"""Measure a quiet Finder-launched, networked SimpleText Mac in QEMU.

The HFS disk needs SimpleText in the System Folder and the Linux Toolbox
startup item. Point --disk at the same local app base for both builds.
"""
import argparse
from pathlib import Path
import re
from deskqemu import Desk

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--build", type=Path, default=Path("out/quadra-speed"))
p.add_argument("--kernel", type=Path)
p.add_argument("--disk", type=Path, default=Path("out/appbase.dsk"))
p.add_argument("--out", default="out/idle")
p.add_argument("--icount", default="5")
p.add_argument("--baseline", action="store_true")
p.add_argument("--seconds", type=int, default=20)
p.add_argument("--no-tick-signal", action="store_true",
               help="start the Mac with /etc/macbox/no-tick-signal (the tick thread's 60 Hz loop)")
args = p.parse_args()
with args.disk.open("rb") as f:
    f.seek(1024)
    header = f.read(64)
assert header[:2] == b"BD"
volume = header[37:37+header[36]].decode("ascii")
assert re.fullmatch(r"[a-zA-Z0-9 ]+", volume)
target = f"{volume}:System Folder:SimpleText"
key = "0400000000000001"
instance = f"box501-{key}"
log = f"/var/log/macbox-{instance}.log"
d = Desk(args.out, [str(args.disk)] * 2, initrd=str(args.build / "initramfs.cpio.gz"),
         kernel=str(args.kernel or args.build / "vmlinux"), geometry="640x480x8", ram=48,
         append="desktop rootshell", ethernet="user,restrict=on,model=dp83932",
         icount=args.icount or None)
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1)
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: re.search(r"root@copland[-\w]*:", d.log_text()), 45, 1)
    if args.no_tick_signal:
        d.sh("touch /etc/macbox/no-tick-signal")
    d.sh("sed -i 's|^base=/var/lib/macbox/appbase.dsk|base=/dev/sdb|' /usr/sbin/macbox-local; "
         f"""su mac -c 'doas -n /usr/sbin/macbox-local {key} SimpleText app 14 0:0 "{target}" {key}' """
         ">/tmp/launch-test 2>&1 & true")
    assert d.wait_log(log, "Mac agent running", 150, 2), d.sh(f"cat /tmp/launch-test; tail -15 {log}")
    d.note(d.sh(f"""su mac -c 'MACBOX_INSTANCE={instance} mactool launch "{target}"'"""))
    assert d.wait_log(log, "sent first active window layout", 45), d.sh(f"tail -15 {log}")
    d.key("ctrl-meta_l-f", 1)
    # Sample inside the guest. Keep shell, SSH and display reads out of the wait.
    sample = ('cat /proc/uptime; head -1 /proc/stat; cat /proc/$pid/stat; '
              'for f in /proc/$pid/task/*; do cat "$f/stat"; '
              'grep "^voluntary_ctxt_switches" "$f/status"; done; '
              'grep "^MacBox" /proc/$pid/status')
    pid = int(re.search(r"client SimpleText \(pid (\d+)\)", d.desk_log()).group(1))
    cmd = f"pid={pid}; sleep 5; kill -USR2 $pid; sleep 1; {sample}; "
    cmd += f"sleep {args.seconds}; {sample}; kill -USR2 $pid; sleep 1"
    result = d.sh(cmd, 150)
    result += d.sh(f"grep -E 'sample pc|traps total|kernel personality|elapsed ticks|idle pauses|idle batches|tick signal' {log} | tail -14")
    d.note(result)
    d.screen("idle")
    stats = re.findall(r"^cpu +(.*)$", result, re.M)
    rows = re.findall(r"^\d+ \(macbox\) .*$", result, re.M)
    assert len(stats) == 2 and len(rows) >= 4 and len(rows) % 2 == 0
    total = sum(int(b) - int(a) for a,b in zip(*[x.split()[:8] for x in stats]))
    a, b = [r.split() for r in (rows[0], rows[len(rows)//2])]
    assert a[0] == b[0]
    ids = [row.split()[0] for row in rows]
    assert ids[:len(ids)//2] == ids[len(ids)//2:], "Thread list changed during sample"
    cost = sum(int(b[i]) - int(a[i]) for i in [13, 14])
    d.note(f"MacBox process {cost}/{total} guest jiffies ({100 * cost / total:.2f}%), icount={args.icount}")
    switches = list(map(int, re.findall(r"^voluntary_ctxt_switches:\s+(\d+)", result, re.M)))
    assert len(switches) == len(rows) - 2
    half = len(switches)//2
    delta = [y-x for x,y in zip(switches[:half],switches[half:])]
    d.note(f"Voluntary context switches per thread: {delta} (total {sum(delta)})")
    def diff(pattern):
        x, y = map(int, re.findall(pattern, result))
        return (y - x) & 0xffffffff
    ticks = diff(r"sample pc .* ticks (\d+)")
    periods = diff(r"heartbeat (\d+)")
    d.note(f"Ticks {ticks}/{periods}, A-line {diff(r'kernel personality .*? aline ([0-9]+)')}, "
           f"IRQ {diff(r'kernel personality .*? irq ([0-9]+)')}")
    assert periods > 0 and abs(ticks - periods) <= 16
    if not args.baseline:
        assert diff(r"idle batches (\d+)") > 0, "No timer coalescing during sample"
    d.type("Wakeup")
    d.key("meta_l-a")
    d.key("meta_l-c", 1)
    d.screen("awake")
    assert "Wakeup" in d.sh("macpaste --desk")
    d.note("PASS: typed and copied text after sustained foreground idle")
finally:
    d.finish()

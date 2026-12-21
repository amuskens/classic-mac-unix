#!/usr/bin/env python3
"""What the Finder costs an application Mac, measured in QEMU.

  python3 tools/appmacs/finderless-test.py [--runs 3] [--out out/finderless]
      [--icount SHIFT] [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]

Boots one System 7.5.3 disk (the minimal component set: the Finder and
SimpleText in the System Folder) two ways, alternating, RUNS times each:

  app     startupapp SimpleText: the boot blocks name SimpleText, so the
          Finder never starts (macbox-app, docs/app-macs.md)
  finder  no startupapp: the Finder starts and launches SimpleText from
          Startup Items, the way a Finder-launched private Mac
          (macbox-local) runs an application after its cold boot

Both run headless, as user mac, on a copy-on-write delta. The guest polls
the Mac's screen through the control FIFO and notes the guest uptime at
which SimpleText's untitled window covers the screen. Two seconds later it
takes a snapshot, which reports the non-zero RAM and freezes the disk
writes into a layer. It also records macbox's VmRSS at that point.

The times are QEMU times, not a real 68k Mac's. The screen poll costs the
Mac some cycles in both cases; its step is in the report.
"""
import argparse, os, re, shutil, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemulib import Qemu

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/finderless")
ap.add_argument("--base", default="out/system753/minimal.dsk")
ap.add_argument("--runs", type=int, default=3)
ap.add_argument("--ram", type=int, default=256)
ap.add_argument("--icount", type=int, default=None,
                help="QEMU -icount shift: guest time from instructions executed, not host time (6: about 15.6 MIPS)")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
a = ap.parse_args()
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
report = open(f"{OUT}/report.txt", "w")


def note(text):
    print(text, flush=True)
    report.write(text + "\n"); report.flush()


# The Finder disk: the same System with SimpleText also in Startup Items
startup = f"{OUT}/startup.dsk"
shutil.copyfile(a.base, startup)
os.chmod(startup, 0o644)
home = tempfile.mkdtemp()
env = dict(os.environ, HOME=home)
bin_ = f"{home}/SimpleText.bin"
subprocess.run(["hmount", startup], env=env, check=True, capture_output=True)
subprocess.run(["hcopy", "-m", ":System Folder:SimpleText", bin_], env=env, check=True)
subprocess.run(["hcopy", "-m", bin_, ":System Folder:Startup Items:SimpleText"], env=env, check=True)
note(subprocess.run(["hls", "-l", ":System Folder:Startup Items"], env=env, capture_output=True, text=True).stdout)
subprocess.run(["humount"], env=env, check=True)
shutil.rmtree(home)

console = f"{OUT}/console.dsk"
with open(console, "wb") as f:
    f.truncate(1 << 20)
ovl = []
for i, d in enumerate([console, a.base, startup]):
    o = f"{OUT}/disk{i}.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(d), o], check=True)
    ovl.append((o, "qcow2"))
q = Qemu(OUT, ovl, ram=a.ram, kernel=a.kernel, initrd=a.initrd, icount=a.icount)
note(f"icount: {a.icount}")

# Guest side: one run. $1 = name, $2 = profile. Prints result lines.
RUN = r'''
run() {
  R=/tmp/fl-$1; rm -rf $R; mkdir -p $R/snap $R/state; chown mac $R $R/snap $R/state; chmod 700 $R/snap
  cd /; ulimit -s 512
  T0=$(cut -d' ' -f1 /proc/uptime)
  /usr/bin/macbox --config $2 --user mac --nolinuxterminal true --statedir $R/state --overlay $R/d.delta \
      --headless --snapshot-dir $R/snap --snapshot-save S.msnap --snapshot-when ctl --snapshot-ctl $R/ctl > $R/log 2>&1 &
  P=$!
  i=0; seen=; polls=0
  while [ $i -lt 600 ]; do
    i=$((i+1)); [ -d /proc/$P ] || break
    [ -p $R/ctl ] || { sleep 0.2; continue; }
    rm -f $R/snap/p.ppm; timeout 2 sh -c "echo 'screenshot p.ppm' > $R/ctl" || continue
    j=0; while [ ! -s $R/snap/p.ppm ] && [ $j -lt 50 ]; do sleep 0.1; j=$((j+1)); done
    [ -s $R/snap/p.ppm ] || continue
    T=$(cut -d' ' -f1 /proc/uptime); polls=$((polls+1))
    W=$(head -c 15 $R/snap/p.ppm | tr '\n' ' ' | cut -d' ' -f2)
    n=0
    for y in 100 240 380; do
      c=$(dd if=$R/snap/p.ppm bs=1 skip=$((15 + (y*W + 20)*3)) count=1320 2>/dev/null | od -An -tu1 -v | tr -s ' ' '\n' | awk '$1 != "" && $1 < 240' | wc -l)
      n=$((n + c))
    done
    if [ $n -lt 40 ]; then seen=$T; break; fi
  done
  echo "RESULT $1 start=$T0 window=${seen:-none} polls=$polls"
  if [ -n "$seen" ]; then
    sleep 2
    for p in $(pidof macbox); do grep -qs "fl-$1" /proc/$p/cmdline && grep -E '^(VmRSS|RssAnon|RssShmem)' /proc/$p/status | tr -s ' \t' ' ' | sed "s/^/RESULT $1 pid$p /"; done
  fi
  [ -d /proc/$P ] && timeout 5 sh -c "echo 'snapshot-exit S.msnap' > $R/ctl"
  k=0; while [ -d /proc/$P ] && [ $k -lt 120 ]; do sleep 1; k=$((k+1)); done
  [ -d /proc/$P ] && kill $P
  ls -l $R/snap | grep -E 'msnap' | sed "s/^/RESULT $1 /"
  grep -E 'boot blocks|Finder idle|startup application|current application|snapshot [0-9a-f]+ written|layer:' $R/log | sed "s/^/LOG $1 /"
  [ -n "$seen" ] || tail -25 $R/log | sed "s/^/FAIL $1 /"
  cp $R/snap/p.ppm /tmp/fl-last-$1.ppm 2>/dev/null
}
'''

rows = []
try:
    assert q.pump(b"rcS: done", 600), "Linux did not boot"
    q.pump(b"# ", 30)
    time.sleep(2)
    note("== setup:\n" + (q.sh(
        "P=/etc/macbox/apps/SimpleText; "
        "sed 's#^disk .*#disk /dev/sdb#' $P > /etc/macbox/apps/FlApp; "
        "sed -e 's#^disk .*#disk /dev/sdc#' -e '/^startupapp/d' -e '/^#@nap/d' $P > /etc/macbox/apps/FlFinder; "
        "chmod 644 /etc/macbox/apps/Fl*; grep -E '^(disk|startupapp|ramsize)' /etc/macbox/apps/Fl*; "
        "uname -r; /usr/bin/macbox --version 2>&1 | head -1") or ""))
    q.sh(RUN.replace("\n", "\n"), 30)
    for r in range(a.runs):
        for kind, conf in (("app", "/etc/macbox/apps/FlApp"), ("finder", "/etc/macbox/apps/FlFinder")):
            name = f"{kind}{r + 1}"
            out = q.sh(f"run {name} {conf}", 900) or ""
            note(f"== {name}\n" + out)
            if "window=none" not in out:
                q.fetch(f"/tmp/fl-last-{name}.ppm", f"{OUT}/{name}-window.ppm")
            res = {"name": name, "kind": kind}
            m = re.search(rf"RESULT {name} start=([\d.]+) window=(\S+) polls=(\d+)", out)
            if m and m.group(2) != "none":
                res["window"] = float(m.group(2)) - float(m.group(1))
                res["polls"] = int(m.group(3))
            for key in ("VmRSS", "RssAnon", "RssShmem"):
                v = [int(x) for x in re.findall(rf"RESULT {name} pid\d+ {key}: (\d+) kB", out)]
                if v: res[key] = max(v)		# macbox itself, not macbox-init
            m = re.search(r"RAM\+ROM \d+ KB \((\d+) KB non-zero\).*front app \"([^\"]*)\"", out)
            if m: res["nonzero"], res["front"] = int(m.group(1)), m.group(2)
            m = re.search(r"layer \S+: (\d+) blocks", out)
            if m: res["layer"] = int(m.group(1)) // 2
            fronts = re.findall(r'current application "([^"]*)" at ([\d.]+) s', out)
            res["fronts"] = " > ".join(f"{n} {t}" for n, t in fronts)
            st = [float(t) for n, t in fronts if n == "SimpleText"]
            if st: res["front_st"] = st[0]
            m = re.search(r"Finder idle ([\d.]+) s", out)
            if m: res["finder_idle"] = float(m.group(1))
            m = re.search(r"startup application SimpleText idle ([\d.]+) s", out)
            if m: res["app_idle"] = float(m.group(1))
            rows.append(res)
            note("   " + repr(res))
finally:
    q.quit()


def avg(kind, key):
    v = [r[key] for r in rows if r["kind"] == kind and key in r]
    return (sum(v) / len(v), min(v), max(v), len(v)) if v else None


note("\n== summary (mean, min-max, n)")
for key, unit in (("front_st", "s, log: SimpleText first runs (CurApName)"), ("window", "s to SimpleText's window (screen poll, guest uptime)"), ("app_idle", "s, log: SimpleText idle"),
                  ("finder_idle", "s, log: Finder idle"), ("nonzero", "KB non-zero RAM in the snapshot"),
                  ("layer", "KB written to the disk before the snapshot (layer)"), ("VmRSS", "kB macbox VmRSS (the emulator process)"),
                  ("RssAnon", "kB RssAnon"), ("RssShmem", "kB RssShmem")):
    for kind in ("app", "finder"):
        s = avg(kind, key)
        if s:
            note(f"{kind:7s} {key:12s} {s[0]:10.2f}  ({s[1]:.2f}-{s[2]:.2f}, n={s[3]})  {unit}")

#!/usr/bin/env python3
"""Snow bench: Speedometer 4.02's CPU test in MacBox on an emulated 16 MB
SE/30 (68030 + 68882, 15.67 MHz), timed on the model's own clock, with a
cycle profile and exact kernel event counts. See docs/snow-bench.md.

  tools/speed/snow-bench.py all VARIANT --tree DIR [-n N] [build and run options]
  tools/speed/snow-bench.py build VARIANT --tree DIR [--volume VOL] [--docker-host USER@HOST]
  tools/speed/snow-bench.py run VARIANT [-n N] [--visible N] [--minimised N]
  tools/speed/snow-bench.py report VARIANT [OTHER]
  tools/speed/snow-bench.py reanalyse VARIANT [--run K]

build   builds the kernel and userland of the worktree DIR (scripts/build.sh
        in docker volume VOL, default apple-linux-work-bench) and makes
        out/snow-bench/VARIANT/disk.hda: the bench kernel (DIR's kernel with
        the command line built in, mac_ram=16M), DIR's initramfs with the
        Quadra ROM and "nosound true", and Speedometer 4.02 in the Mac
        volume's Startup Items.
run     boots that disk once in Snow (SE/30, 16 MB, --se30-live, --hold),
        runs the CPU test N times with the Mac window visible and N times
        minimised, and writes out/snow-bench/VARIANT/run-K/ (screens,
        profile, counts, result.json) and out/snow-bench/VARIANT/summary.json.
all     build, then run.
report  prints summary.json, or the change from VARIANT to OTHER.
reanalyse  analyses the runs' raw data again (after a change to the
        analysis; the task names come from each test's tasks.json).

Every wait and input is in emulated time (snowdrive --hold stops the model
while the bench thinks), so the host's speed and load do not change any
figure. Nothing is typed into the guest: serial input floods the SE/30's
ttyS0 and a sampler inside the guest costs about 20% of the score.
"""
import argparse
import bisect
import collections
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "tools/speed/snow-bench"
MAIN_CHECKOUT = Path(os.environ.get("COPLAND_MAIN", Path.home() / "repo/apple-linux"))
# Results outlive the worktree that made them: out/ of the main checkout
# (ignored by git) unless SNOW_BENCH_OUT says otherwise.
OUT = Path(os.environ.get("SNOW_BENCH_OUT", MAIN_CHECKOUT / "out/snow-bench"))
SNOWDRIVE = Path(os.environ.get("SNOWDRIVE", ROOT / "tools/snowdrive/target/profiler-linux/target/release/snowdrive"))
EM = Path(os.environ.get("SNOW_ROMS", Path.home() / "repo/retro-writer/emulation"))
SPEEDO_SIT = Path(os.environ.get("SPEEDOMETER_SIT", Path.home() / "Downloads/Speedo402.sit"))
CPU_HZ = 15_667_200
RAM_MB = 16
CMDLINE = ("root=/dev/sda5 rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 "
           "macbox desktop showmac rootshell mac_ram=16M")


def sh(cmd, **kw):
    print("+", cmd if isinstance(cmd, str) else " ".join(map(str, cmd)), flush=True)
    return subprocess.run(cmd, shell=isinstance(cmd, str), check=True, **kw)


# ================================================================== build

def docker_env(a):
    """Environment for scripts that call docker: with --docker-host, a
    `docker` that runs on that host (tools/speed/snow-bench/remote-docker)."""
    env = dict(os.environ)
    host = a.docker_host or os.environ.get("SNOW_BENCH_DOCKER_HOST")
    if host:
        shim = OUT / ".docker-shim"
        shim.mkdir(parents=True, exist_ok=True)
        link = shim / "docker"
        link.unlink(missing_ok=True)
        link.symlink_to(BENCH / "remote-docker")
        env["PATH"] = f"{shim}:{env['PATH']}"
        env["SNOW_BENCH_DOCKER_HOST"] = host
        if a.ssh_key:
            env["SNOW_BENCH_SSH_KEY"] = a.ssh_key
    return env


def speedometer_volume():
    """The clean System 7.5.3 console disk with Speedometer 4.02 in its
    Startup Items (cached in OUT; never in git)."""
    vol = OUT / "console-speedo.dsk"
    if vol.exists():
        return vol
    clean = Path(os.environ.get("COPLAND_SYSTEM753", MAIN_CHECKOUT / "out/system753"))
    if not (clean / "console.dsk").exists():
        sys.exit(f"no clean System 7.5.3 disks in {clean} (set COPLAND_SYSTEM753)")
    if not SPEEDO_SIT.exists():
        sys.exit(f"no Speedometer archive at {SPEEDO_SIT} (set SPEEDOMETER_SIT)")
    x = OUT / "speedo-x"
    shutil.rmtree(x, ignore_errors=True)
    x.mkdir(parents=True)
    sh(["unar", "-q", "-f", "-o", str(x), str(SPEEDO_SIT)])
    img = x / "Speedo402.img"
    with open(img, "r+b") as f:          # hfsutils wants at least 800 KB
        f.truncate(max(819200, img.stat().st_size))
    env = dict(os.environ, HOME=str(x))  # hfsutils keeps state in ~/.hcwd
    tmp = OUT / "console-speedo.tmp"
    sh(["cp", "-c", str(clean / "console.dsk"), str(tmp)])
    os.chmod(tmp, 0o644)
    hfs = lambda *c: subprocess.run(c, check=True, env=env, cwd=x, stdout=subprocess.DEVNULL)
    hfs("hmount", str(img))
    hfs("hcopy", "-m", ":Speedometer 4.02", "speedometer.bin")
    hfs("humount")
    hfs("hmount", str(tmp))
    hfs("hcopy", "-m", "speedometer.bin", ":System Folder:Startup Items:")
    hfs("humount")
    tmp.rename(vol)
    shutil.rmtree(x)
    return vol


def cmd_build(a):
    tree = Path(a.tree).resolve()
    work = OUT / a.variant
    work.mkdir(parents=True, exist_ok=True)
    env = docker_env(a)
    env["BUILD_VOLUME"] = a.volume
    rom = tree / "images/quadra.rom"
    if not rom.exists():
        src = MAIN_CHECKOUT / "images/quadra.rom"
        if not src.exists():
            sys.exit("no images/quadra.rom in the tree or the main checkout: MacBox needs a ROM")
        rom.parent.mkdir(parents=True, exist_ok=True)
        sh(["cp", "-c", str(src), str(rom)])
    log = open(work / "build.log", "w")
    run = lambda cmd, **kw: sh(cmd, stdout=log, stderr=subprocess.STDOUT, **kw)
    # 1. The bench kernel: the tree's kernel and patches with the command
    #    line built in (Penguin's copy of it is not reliable on a 24-bit
    #    SE/30 with more than 8 MB, patches/kernel/0091). KERNEL_EXTRA
    #    writes out/vmlinux-test only.
    kx = tree / "out/snow-bench-kextra"
    shutil.rmtree(kx, ignore_errors=True)
    kx.mkdir(parents=True)
    (kx / "fragment").write_text(f'CONFIG_BOOTPARAM=y\nCONFIG_BOOTPARAM_STRING="{CMDLINE}"\n')
    if not a.skip_compile:
        run(["scripts/build.sh"], cwd=tree, env=dict(env, KERNEL_EXTRA="out/snow-bench-kextra"))
        # 2. The userland (initramfs) without rebuilding the kernel.
        run(["scripts/build.sh"], cwd=tree, env=dict(env, SKIP_KERNEL="1"))
    for f in ("out/vmlinux-test", "out/initramfs.cpio.gz"):
        if not (tree / f).exists():
            sys.exit(f"{tree / f} missing: see {work / 'build.log'}")
    # 3. The bench's initramfs: the ROM, and no sound (with sound on,
    #    Snow's audio stalls Speedometer after "The tests are done!"); the
    #    stripped kernel, System.map, syscall table and userland symbols.
    stage = tree / "out/snow-bench-stage"
    shutil.rmtree(stage, ignore_errors=True)
    stage.mkdir(parents=True)
    shutil.copy(tree / "out/vmlinux-test", stage / "vmlinux")
    shutil.copy(tree / "out/initramfs.cpio.gz", stage / "initramfs.in.gz")
    shutil.copy(rom, stage / "ROM")
    shutil.copy(ROOT / "scripts/initramfs-pack.py", stage / "initramfs-pack.py")
    run(["docker", "run", "--rm", "-v", f"{stage}:/s", "-v", f"{a.volume}:/w:ro",
         "apple-linux-build", "sh", "-ec", """
cd /tmp && mkdir r && cd r && gzip -dc /s/initramfs.in.gz | cpio -idm --quiet
install -D -m 0444 /s/ROM etc/macbox/ROM
for f in etc/macbox/prefs etc/macbox/local etc/macbox/apps/* etc/macbox/instances/*; do
    [ -f "$f" ] && sed -i 's/^nosound .*/nosound true/' "$f"
done
grep -q '^nosound true' etc/macbox/prefs
# Since #72, S05machine gives a machine of 12 MB or less no console Mac,
# and the 16 MB SE/30 has 12.1 MB of MemTotal. Lower that cap to 11 MB
# in the bench's initramfs only, so that Speedometer still opens.
m=etc/init.d/S05machine
if [ -f "$m" ] && grep -q '"$mem" -le 12 ]' "$m"; then
    sed -i 's/"$mem" -le 12 ]/"$mem" -le 11 ]/' "$m"
    echo "bench: S05machine console-Mac cap lowered to 11 MB"
fi
find . | cpio -o -H newc --quiet > /tmp/initramfs.cpio
python3 /s/initramfs-pack.py /tmp/initramfs.cpio /s/initramfs.cpio.gz && rm -f /tmp/initramfs.cpio
m68k-linux-gnu-strip -o /s/vmlinux.stripped /s/vmlinux
m68k-linux-gnu-nm -n /s/vmlinux > /s/System.map
mkdir -p /s/syms
for f in /w/macbox-obj/macbox.debug /w/desk-obj/desk.debug; do
    [ -f "$f" ] && m68k-linux-gnu-nm -n -C "$f" > /s/syms/$(basename "$f" .debug).map || true
done
tbl=$(ls /w/linux-*/arch/m68k/kernel/syscalls/syscall.tbl 2>/dev/null | head -1)
[ -n "$tbl" ] && cp "$tbl" /s/syscall.tbl || true
rm -f /s/ROM /s/initramfs.in.gz /s/initramfs-pack.py
"""], env=env)
    shutil.copy(tree / "out/vmlinux-test", work / "vmlinux")
    for f in ("initramfs.cpio.gz", "vmlinux.stripped", "System.map", "syscall.tbl"):
        if (stage / f).exists():
            shutil.copy(stage / f, work / f)
    (work / "syms").mkdir(exist_ok=True)
    for f in (stage / "syms").glob("*.map"):
        shutil.copy(f, work / "syms" / f.name)
    shutil.rmtree(stage, ignore_errors=True)
    # 4. The disk: scripts/make-hda.sh of THIS checkout (the bench's
    #    layout) with the tree's kernel and userland.
    #    The Mac volume gets the tree's Mac applications (Linux Toolbox,
    #    Linux Terminal, PDF Printer), built from the tree's sources by the
    #    tree's scripts/install-mac-apps.sh. make-hda.sh would otherwise
    #    install this checkout's builds, so a variant that changes the
    #    agent would run with the bench checkout's agent.
    clean = Path(os.environ.get("COPLAND_SYSTEM753", MAIN_CHECKOUT / "out/system753"))
    macvol = work / "macvol.tmp"
    sh(["cp", "-c", str(speedometer_volume()), str(macvol)])
    os.chmod(macvol, 0o644)
    hfs_home = work / "hfs-home"
    hfs_home.mkdir(exist_ok=True)
    with open(work / "mac-apps.log", "w") as al:
        sh([str(tree / "scripts/install-mac-apps.sh"), str(macvol)], cwd=tree,
           env=dict(env, HFS_HOME=str(hfs_home)), stdout=al, stderr=subprocess.STDOUT)
    henv = dict(env, KERNEL=str(work / "vmlinux.stripped"), INITRD=str(work / "initramfs.cpio.gz"),
                MACVOL=str(macvol), BOOTVOL=str(clean / "system.dsk"), CMDLINE=CMDLINE,
                ROOTSHELL="1", MAC_APPS="0")
    e2fsck = tree / "out/e2fsck/e2fsck"
    if e2fsck.exists():
        henv["E2FSCK"] = str(e2fsck)
    (ROOT / "out").mkdir(exist_ok=True)  # make-hda.sh's scratch folder goes there
    with open(work / "make-hda.log", "w") as hl:
        sh(["scripts/make-hda.sh", str(work / "disk.hda")], cwd=ROOT, env=henv, stdout=hl,
           stderr=subprocess.STDOUT)
    macvol.unlink()
    shutil.rmtree(hfs_home, ignore_errors=True)
    git = lambda *c: subprocess.run(["git", "-C", str(tree), *c], capture_output=True, text=True).stdout.strip()
    meta = {"variant": a.variant, "tree": str(tree), "tree_head": git("rev-parse", "HEAD"),
            "tree_branch": git("rev-parse", "--abbrev-ref", "HEAD"),
            "tree_dirty": bool(git("status", "--porcelain", "-uno")),
            "volume": a.volume, "docker_host": env.get("SNOW_BENCH_DOCKER_HOST"),
            "cmdline": CMDLINE, "ram_mb": RAM_MB, "built": time.strftime("%Y-%m-%d %H:%M:%S")}
    (work / "image.json").write_text(json.dumps(meta, indent=1) + "\n")
    print(f"disk ready: {work / 'disk.hda'}")


# ================================================================== drive

class Drive:
    """A running snowdrive: FIFO commands, each acknowledged in ack.log."""

    def __init__(self, d):
        self.d = Path(d)
        self.fifo, self.ack = self.d / "cmd.fifo", self.d / "ack.log"
        self.pos = 0

    def send(self, *cmds, timeout=7200):
        """Queue CMDS and return the ack lines once the last is acknowledged."""
        cmds = [c for c in cmds if c]
        if not cmds:
            return []
        with open(self.fifo, "w") as f:
            f.write("".join(c + "\n" for c in cmds))
        t0 = time.time()
        while True:
            with open(self.ack, "rb") as f:
                f.seek(self.pos)
                chunk = f.read()
            if chunk.endswith(b"\n"):
                got = chunk.decode(errors="replace").splitlines()
                if sum(1 for l in got if l.startswith(("ok: ", "error: "))) >= len(cmds):
                    self.pos += len(chunk)
                    break
            if time.time() - t0 > timeout:
                raise TimeoutError(cmds[-1])
            time.sleep(0.02)
        errs = [l for l in got if l.startswith("error: ")]
        if errs:
            raise RuntimeError("; ".join(errs))
        return got

    def clock(self):
        for l in reversed(self.send("clock")):
            if l.startswith("clock: "):
                return int(l.split()[1])
        raise RuntimeError("no clock")


def home_and_move(x, y):
    """Pointer to the top left corner, then slowly to X,Y: steps of 2
    counts 50 ms apart move it one pixel per count (no acceleration)."""
    out = []
    for _ in range(12):
        out += ["rel -60 -60", "wait 30"]
    out.append("wait 300")
    while x or y:
        sx, sy = min(x, 2), min(y, 2)
        x, y = x - sx, y - sy
        out += [f"rel {sx} {sy}", "wait 50"]
    out.append("wait 300")
    return out


DY = 0	# --dy: a Mac in its own Space puts Speedometer's windows higher


SCORE_DY = 0	# --score-dy: the score window moves less than the dialogs


def sy(box, dy=None):
    dy = DY if dy is None else dy
    return tuple(v + dy if i % 2 else v for i, v in enumerate(box))


def click_at(x, y):
    return home_and_move(x, y + DY) + ["down", "wait 120", "up", "wait 300"]


def start_snow(d, disk):
    d.mkdir(parents=True, exist_ok=True)
    for f in ("cmd.fifo", "ack.log"):
        (d / f).unlink(missing_ok=True)
    os.mkfifo(d / "cmd.fifo")
    if not SNOWDRIVE.exists():
        sys.exit(f"no {SNOWDRIVE}: PROFILER=1 tools/snowdrive/build-linux.sh")
    argv = [str(SNOWDRIVE), "--rom", str(EM / "se30rom.rom"), "--vrom", str(EM / "se30vrom.uk6"),
            "--model", "se30", "--ram-mb", str(RAM_MB), "--scsi", f"0:{disk.resolve()}",
            "--speed", "uncapped", "--se30-live", "--hold",
            "--serial-log", f"a:{(d / 'serial-a.log').resolve()}",
            "--fifo", str(d / "cmd.fifo"), "--ack", str(d / "ack.log")]
    (d / "snowdrive.argv").write_text(" ".join(argv) + "\n")
    # --se30-live writes changed frames to stdout (for live.py): discarded
    proc = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=open(d / "snowdrive.log", "wb"),
                            start_new_session=True)
    (d / "pid").write_text(f"{proc.pid}\n")
    t0 = time.time()
    while not (d / "ack.log").exists() or "started: " not in (d / "ack.log").read_text(errors="replace"):
        if proc.poll() is not None or time.time() - t0 > 60:
            raise RuntimeError(f"snowdrive did not start, see {d / 'snowdrive.log'}")
        time.sleep(0.1)
    drv = Drive(d)
    drv.pos = (d / "ack.log").stat().st_size
    return proc, drv


# ================================================================== screen

def ocr_text(png, box=None, scale=3, psm=6):
    """tesseract on the screen, or on BOX of it (padded: tesseract misreads
    digits that touch the edge)."""
    from PIL import Image
    im = Image.open(png).convert("L")
    if box:
        im = im.crop(box)
    big = im.resize((im.width * scale, im.height * scale), Image.NEAREST)
    pad = Image.new("L", (big.width + 40, big.height + 40), 255)
    pad.paste(big, (20, 20))
    tmp = Path(str(png) + ".ocr.png")
    pad.save(tmp)
    r = subprocess.run(["tesseract", str(tmp), "-", "--psm", str(psm)], capture_output=True, text=True)
    tmp.unlink(missing_ok=True)
    return r.stdout


def gray(png):
    from PIL import Image
    return Image.open(png).convert("L")


def dark_fraction(im, box):
    x0, y0, x1, y1 = box
    px = im.load()
    n = sum(1 for x in range(x0, x1) for y in range(y0, y1) if px[x, y] < 128)
    return n / ((x1 - x0) * (y1 - y0))


def solid_fraction(im, box):
    """Share of 2x2 blocks that are all black: high in a picture (the
    Speedometer splash), zero in the desktop's dither pattern."""
    x0, y0, x1, y1 = box
    px = im.load()
    n = sum(1 for x in range(x0, x1, 2) for y in range(y0, y1, 2)
            if px[x, y] < 128 and px[x + 1, y] < 128 and px[x, y + 1] < 128 and px[x + 1, y + 1] < 128)
    return n / (((x1 - x0) // 2) * ((y1 - y0) // 2))


# Speedometer's Performance Rating dialog on the 512x342 screen (the MacBox
# window where desk puts it): the check boxes' centres.
BOXES = {"CPU": (194, 152), "Graphics": (194, 172), "Disk": (194, 193), "Math": (194, 214)}


def checked(im, name):
    x, y = BOXES[name]
    y += DY
    return dark_fraction(im, (x - 3, y - 3, x + 4, y + 4)) > 0.15


# Speedometer's "The tests are done!" alert and the CPU score in its
# window (MacBox window where desk puts it on the 512x342 screen)
DONE_BOX = (205, 120, 345, 142)
CPU_BOX = (150, 224, 200, 240)
# Each test's score field (--test). The result keeps the key "cpu" for
# whichever test ran; result.json's "test_kind" names it.
SCORE_BOXES = {"CPU": CPU_BOX, "Graphics": (150, 244, 200, 260)}
SCORE_TEST = "CPU"


def done_score(png):
    """(CPU score, the readings it came from) once "The tests are done!"
    shows, else None. The score is read at three scales; the majority wins."""
    if "tests are done" not in ocr_text(png, sy(DONE_BOX), 4, 7):
        return None
    reads = [ocr_text(png, sy(SCORE_BOXES[SCORE_TEST], SCORE_DY), sc, 7).strip() for sc in (2, 3, 5)]
    vals = [float(r.replace(",", ".")) for r in reads if re.fullmatch(r"[0-9][.,][0-9]{3}", r)]
    if not vals:
        return None, reads
    best = collections.Counter(vals).most_common(1)[0][0]
    return best, reads


# ================================================================== counts

# Kernel addresses whose arrivals snowdrive counts (`count start`): symbol
# (or re:REGEX), the key as FIELD=FORMAT pairs, and a label. FIELD: d0 d1
# a0 a1 (registers), task (the current thread), argN (Nth stack argument
# at entry). FORMAT: comm, sys (syscall number), irq, softirq, sym (kernel
# symbol), n. Symbols the kernel lacks are skipped.
WATCH = [
    ("system_call", "d0=sys,task=comm", "syscall"),          # TRAP #0
    ("__schedule", "task=comm", "__schedule"),                # every schedule() pass
    ("schedule", "task=comm", "schedule"),
    ("preempt_schedule_irq", "task=comm", "preempt_schedule_irq"),
    ("schedule_idle", "", "schedule_idle"),
    ("__cond_resched", "task=comm", "__cond_resched"),
    ("resume", "task=comm,a1=comm", "context switch"),        # m68k switch_to: prev, next
    ("try_to_wake_up", "arg1=comm,task=comm", "wakeup"),      # woken, waker
    ("do_sched_yield", "task=comm", "sched_yield"),
    ("schedule_timeout", "task=comm", "schedule_timeout"),
    ("schedule_hrtimeout_range_clock", "task=comm", "schedule_hrtimeout"),
    ("hrtimer_start_range_ns", "task=comm", "hrtimer_start"),
    ("hrtimer_wakeup", "", "hrtimer_wakeup"),
    ("hrtimer_run_queues", "", "hrtimer_run_queues"),
    ("__hrtimer_run_queues", "", "__hrtimer_run_queues"),
    ("hrtimer_interrupt", "", "hrtimer_interrupt"),
    ("__mod_timer", "task=comm", "mod_timer"),
    ("run_timer_softirq", "", "run_timer_softirq"),
    ("call_timer_fn", "arg2=sym", "timer callback"),
    ("legacy_timer_tick", "", "timer tick"),
    ("update_process_times", "task=comm", "update_process_times"),
    ("sched_tick", "task=comm", "sched_tick"),
    ("update_wall_time", "", "update_wall_time"),
    ("ktime_get", "task=comm", "ktime_get"),
    ("ktime_get_ts64", "task=comm", "ktime_get_ts64"),
    ("ktime_get_real_ts64", "task=comm", "ktime_get_real_ts64"),
    ("mac_read_clk", "", "clocksource read (VIA)"),
    ("via_timer_handler", "", "VIA timer interrupt"),
    ("do_IRQ", "arg1=irq", "autovector interrupt"),
    ("generic_handle_irq", "arg1=irq", "irq"),
    ("handle_softirqs", "", "softirq run"),
    ("raise_softirq", "arg1=softirq", "raise_softirq"),
    ("__raise_softirq_irqoff", "arg1=softirq", "raise_softirq"),
    ("send_signal_locked", "arg1=n,arg3=comm", "signal sent"),  # signal, target
    ("get_signal", "task=comm", "get_signal"),
    ("do_futex", "task=comm,arg2=n", "futex"),
    ("do_sys_poll", "task=comm", "poll"),
    ("do_select", "task=comm", "select"),
    ("do_epoll_wait", "task=comm", "epoll_wait"),
    ("do_page_fault", "task=comm", "page fault"),
    ("__seccomp_filter", "task=comm", "seccomp filter"),
    ("mactrap", "task=comm", "Mac trap (mactrap)"),
    ("mac_trap_c", "task=comm", "Mac trap (mac_trap_c)"),
    ("re:^mac_fast(\\..*)?$", "task=comm", "Mac trap fast path"),
    ("update_curr", "", "update_curr"),
    ("__update_load_avg_se", "", "__update_load_avg_se"),
    ("__update_load_avg_cfs_rq", "", "__update_load_avg_cfs_rq"),
    ("decay_load", "", "decay_load"),
    ("update_rq_clock", "", "update_rq_clock"),
    ("memcpy", "", "memcpy"),
    ("memset", "", "memset"),
    ("re:^__(u?divdi3|u?moddi3|muldi3|udivmoddi4|lshrdi3|ashldi3|ashrdi3|divsi3|udivsi3|modsi3|umodsi3|mulsi3)$", "",
     "libgcc helper"),
]
SOFTIRQS = ["HI", "TIMER", "NET_TX", "NET_RX", "BLOCK", "IRQ_POLL", "TASKLET", "SCHED", "HRTIMER", "RCU"]

# m68k Mac Linux interrupt numbers (arch/m68k/include/asm/macintosh.h,
# mac_via.h): autovectors 1-7, then the VIA and NuBus sources.
IRQ_NAMES = {1: "auto 1 (VIA1)", 2: "auto 2 (VIA2)", 3: "auto 3", 4: "auto 4 (SCC)", 5: "auto 5", 6: "auto 6",
             7: "auto 7 (NMI)", 8: "VIA1 0 (one second)", 9: "VIA1 1 (VBL)", 10: "VIA1 2 (ADB shift)",
             11: "VIA1 3 (ADB data)", 12: "VIA1 4 (ADB clock)", 13: "VIA1 5 (timer 2)",
             14: "VIA1 6 (timer 1: Linux tick)", 15: "VIA1 7", 16: "VIA2 0 (SCSI DRQ)",
             17: "VIA2 1 (NuBus)", 18: "VIA2 2", 19: "VIA2 3 (SCSI)", 20: "VIA2 4", 21: "VIA2 5",
             22: "VIA2 6", 23: "VIA2 7"}
for _i in range(56, 63):
    IRQ_NAMES[_i] = f"NuBus slot {_i - 47:X}"

VECTORS = {2: "bus error (page fault)", 3: "address error", 4: "illegal (EMUL_OP)", 5: "divide by zero",
           8: "privilege violation", 9: "trace", 10: "A-line", 11: "F-line", 13: "coprocessor protocol",
           24: "spurious interrupt", 25: "IRQ 1 (VIA1: timer, ADB)", 26: "IRQ 2 (VIA2: SCSI, slots)",
           27: "IRQ 3", 28: "IRQ 4 (SCC)", 29: "IRQ 5", 30: "IRQ 6", 31: "IRQ 7 (NMI)",
           32: "TRAP #0 (system call)", 56: "MMU configuration"}
for _v in range(33, 48):
    VECTORS.setdefault(_v, f"TRAP #{_v - 32}")

# MacBox's emulator traps (third_party/basilisk/src/include/emul_op.h):
# the ones the scored window and the ledger name. $7127 is the Microseconds()
# replacement (emul_op.cpp, M68K_EMUL_OP_MICROSECONDS), which the guest's
# _Microseconds trap reaches through MacBox's ROM patch.
EMULOP_MICROSECONDS = 0x7127
EMULOP_NAMES = {0x7100: "EXEC_RETURN", 0x7123: "ADBOP", 0x7124: "INSTIME", 0x7125: "RMVTIME",
                0x7126: "PRIMETIME", EMULOP_MICROSECONDS: "MICROSECONDS", 0x7129: "IRQ"}
# The label of the emulator-trap watch: kernel patch 0071's mactrap path
# at `andiw #$ff00,%d3`, where d3 holds the guest's $71xx opcode and d0 the
# address it was executed at.
EMULOP_LABEL = "emulator trap ($71xx)"
EMULOP_CODE = bytes.fromhex("0243ff000c437100")    # andiw #$ff00,d3; cmpiw #$7100,d3


def elf_text_find(vmlinux, pattern, lo, hi):
    """Virtual addresses in [lo, hi) of the executable sections of the ELF
    file VMLINUX (32-bit big-endian, m68k) where PATTERN starts."""
    import struct
    d = Path(vmlinux).read_bytes()
    if d[:4] != b"\x7fELF" or d[4] != 1 or d[5] != 2:
        return []
    shoff, = struct.unpack(">I", d[32:36])
    shentsize, shnum = struct.unpack(">HH", d[46:50])
    hits = []
    for i in range(shnum):
        o = shoff + i * shentsize
        _, typ, flags, addr, off, size = struct.unpack(">IIIIII", d[o:o + 24])
        if typ != 1 or not flags & 4:                # PROGBITS, executable
            continue
        a, b = max(lo, addr), min(hi, addr + size)
        j = d.find(pattern, off + a - addr, off + b - addr) if a < b else -1
        while j >= 0:
            hits.append(addr + j - off)
            j = d.find(pattern, j + 1, off + b - addr)
    return hits


def emulop_watch_addr(smap, vmlinux):
    """The address of the emulator-trap opcode test in mactrap (patch 0071),
    or None (no such kernel, or no vmlinux)."""
    lo = smap.by_name.get("mactrap")
    if lo is None or not vmlinux or not Path(vmlinux).exists():
        return None
    i = bisect.bisect_right(smap.addrs, lo)
    hi = smap.addrs[i] if i < len(smap.addrs) else lo + 0x1000
    hits = elf_text_find(vmlinux, EMULOP_CODE, lo, hi)
    return hits[0] if len(hits) == 1 else None


def snowdrive_v2(path=None):
    """Does the snowdrive binary keep first and last cycles per count key
    and take any register as a key field (patches/snow_core-pc-count.patch,
    pccount v2)? Older binaries refuse the d3 field and stop the run."""
    p = Path(path or SNOWDRIVE)
    try:
        return b"pccount v2" in p.read_bytes()
    except OSError:
        return False


def syscall_names(work):
    """m68k syscall numbers -> names (the built kernel's syscall.tbl)."""
    p = work / "syscall.tbl"
    names = {}
    if p.exists():
        for line in p.read_text().splitlines():
            f = line.split()
            if len(f) >= 3 and f[0].isdigit():
                names[int(f[0])] = f[2]
    return names


class SymMap:
    def __init__(self, path):
        self.by_name = {}
        rows = []
        for line in Path(path).read_text(errors="replace").splitlines():
            f = line.split()
            if len(f) < 3:
                continue
            try:
                addr = int(f[0], 16)
            except ValueError:
                continue
            self.by_name.setdefault(f[2], addr)
            if f[1] in "tTwW":
                rows.append((addr, f[2]))
        # Several names at one address (section markers beside a function,
        # e.g. __softirqentry_text_end at __schedule): keep the function's.
        marker = re.compile(r"^__.*_(start|end)$|_text_(start|end)$")
        best = {}
        for addr, name in rows:
            if addr not in best or (marker.search(best[addr]) and not marker.search(name)):
                best[addr] = name
        self.addrs = sorted(best)
        self.names = [best[a] for a in self.addrs]

    def lookup(self, pc):
        i = bisect.bisect_right(self.addrs, pc) - 1
        return self.names[i] if i >= 0 else "?"


def watch_file(smap, path, vmlinux=None, v2=False):
    """Write the `count start` file; return {addr: (name, label, [(field, format)])}.
    With V2 (a pccount v2 snowdrive) and the kernel's VMLINUX, also watch
    the emulator traps by opcode, for the exact scored window."""
    out, info = [], {}
    if v2:
        addr = emulop_watch_addr(smap, vmlinux)
        if addr is not None:
            spec = [("d3", "emulop"), ("d0", "hex"), ("task", "comm")]
            info[addr] = ("mactrap emulop", EMULOP_LABEL, spec)
            out.append(f"{addr:X} d3,d0,task")
    for name, fields, label in WATCH:
        if name.startswith("re:"):
            rx = re.compile(name[3:])
            hits = sorted((n, a) for n, a in smap.by_name.items() if rx.match(n))
        else:
            hits = [(name, smap.by_name[name])] if name in smap.by_name else []
        spec = [tuple(f.split("=")) for f in fields.split(",")] if fields else []
        for n, addr in hits:
            if addr in info or addr & 1:
                continue
            info[addr] = (n, label, spec)
            out.append(f"{addr:X} {','.join(f for f, _ in spec) or '-'}")
    if path:
        Path(path).write_text("\n".join(out) + "\n")
    return info


def read_counts(path):
    rows = []
    for line in Path(path).read_text().splitlines():
        f = line.split()
        if f and f[0] == "H":
            rows.append((int(f[1], 16), int(f[2]), tuple(int(x, 16) for x in f[3:6])))
    return rows


def read_count_times(path):
    """Like read_counts, with the CPU cycles of each key's first and last
    arrival (pccount v2 count files; None, None in older ones)."""
    rows = []
    for line in Path(path).read_text().splitlines():
        f = line.split()
        if f and f[0] == "H":
            first, last = (int(f[6]), int(f[7])) if len(f) >= 8 else (None, None)
            rows.append((int(f[1], 16), int(f[2]), tuple(int(x, 16) for x in f[3:6]), first, last))
    return rows


def read_stats(p):
    st = {"vectors": {}}
    for line in Path(p).read_text().splitlines():
        f = line.split()
        if f[0] == "vector":
            st["vectors"][int(f[1])] = int(f[2])
        else:
            st[f[0]] = int(f[1])
    return st


# ================================================================== run

class Bench:
    def __init__(self, a, work, d):
        self.a, self.work, self.d = a, work, d
        self.log = open(d / "run.log", "a")
        self.smap = SymMap(work / "System.map")
        self.v2 = snowdrive_v2()
        watch_file(self.smap, d / "watch.txt", work / "vmlinux", self.v2)
        if not self.v2:
            print("snow-bench: snowdrive is not pccount v2 (tools/snowdrive/build-profiler.sh): "
                  "no exact scored window, the profile's hot code stands in", flush=True)
        self.n = 0

    def say(self, msg):
        line = f"[{time.strftime('%H:%M:%S')}] {msg}"
        print(line, flush=True)
        self.log.write(line + "\n")
        self.log.flush()

    def shot(self, tag, folder=None):
        self.n += 1
        p = (folder or self.d) / f"{self.n:03d}-{tag}.png"
        self.drv.send(f"shot {p}")
        return p

    def boot(self):
        """Penguin's 24-bit warning (Return), Linux, desk, MacBox, then
        Speedometer from the Startup Items: its splash (a click), the
        shareware notice ("Not Yet") and the Hardware Information window
        (its close box)."""
        drv = self.drv
        drv.send("wait 40000", "key 36", f"wait {self.a.boot_s * 1000}")
        self.say(f"booted to {drv.clock() / CPU_HZ:.0f} s (model)")
        # Speedometer's menus show before its splash: ready only once the
        # Hardware Information window has come and gone.
        seen_info = False
        for i in range(60):
            png = self.shot("boot")
            im = gray(png)
            text = ocr_text(png)
            if DY:	# the dithered Space desktop spoils whole-screen OCR
                text += ocr_text(png, (190, 25, 470, 245))
            if re.search(r"Physical|Nominal CPU", text):
                seen_info = True
                # In a Space the window sits at the top: its close box at 201,31
                drv.send(*click_at(*((199, 72) if not DY else (201, 31 - DY))), "wait 8000")
            elif re.search(r"regist", text, re.I):
                drv.send(*click_at(311, 297), "wait 20000")
            elif solid_fraction(im, sy((140, 130, 380, 280))) > self.a.splash_solid:
                drv.send(*click_at(250, 200), "wait 20000")
            elif seen_info and re.search(r"Tests\s+Analysis", text):
                self.say(f"Speedometer ready at {drv.clock() / CPU_HZ:.0f} s (model)")
                return
            else:
                drv.send("wait 20000")
        raise RuntimeError("Speedometer did not come up")

    def stable_shot(self, tag, folder, box, tries=8):
        """A screen whose BOX no longer changes (the busy Mac draws dialogs
        slowly): shots 5 s apart until two agree."""
        prev = None
        for _ in range(tries):
            png = self.shot(tag, folder)
            crop = gray(png).crop(box).tobytes()
            if crop == prev:
                return png
            prev = crop
            self.drv.send("wait 5000")
        raise RuntimeError(f"the screen does not settle ({png})")

    def open_dialog(self, folder):
        """Performance Rating (Cmd-R) with only CPU checked. The dialog is
        found by its pixels (tesseract cannot read it on the dithered
        desktop): a mostly white box where the desktop is half black."""
        drv = self.drv
        drv.send("key 15 cmd", "wait 15000")
        box = sy((145, 120, 365, 275))
        for attempt in range(12):
            png = self.stable_shot("dialog", folder, box)
            im = gray(png)
            if dark_fraction(im, box) > 0.2:
                raise RuntimeError(f"no Performance Rating dialog ({png})")
            todo = [n for n in BOXES if n != SCORE_TEST and checked(im, n)]
            if not checked(im, SCORE_TEST):
                todo.append(SCORE_TEST)
            if not todo:
                return png
            for n in todo:
                drv.send(*click_at(*BOXES[n]))
            # park the pointer off the check boxes (it would look like a mark)
            drv.send(*home_and_move(430, 290), "wait 3000")
        raise RuntimeError(f"could not set the dialog to {SCORE_TEST} only ({png})")

    def chunked(self, folder, seconds, stop_when=None):
        """Run SECONDS of model time in steps of --chunk-ms, with counts
        and CPU counters per step (and a screen, with stop_when). Returns
        (step, stop_when's result) at the first step it holds."""
        step = self.a.chunk_ms
        for i in range(1, int(seconds * 1000 / step) + 1):
            cmds = [f"wait {step}", f"count stop {folder / f'count-{i:03d}.txt'}",
                    f"count start {self.d / 'watch.txt'}", f"stats {folder / f'stats-{i:03d}.txt'}"]
            if stop_when:
                cmds.append(f"shot {folder / f'f-{i:03d}.png'}")
            self.drv.send(*cmds)
            if stop_when:
                hit = stop_when(folder / f"f-{i:03d}.png")
                if hit:
                    return i, hit
        return None, None

    def test(self, k, minimise):
        tag = f"{'min' if minimise else 'vis'}{k}"
        folder = self.d / tag
        folder.mkdir(exist_ok=True)
        drv = self.drv
        self.open_dialog(folder)
        drv.send("wait 10000")
        prof = f"profile start {self.a.profile} 0" if self.a.profile else None
        # One batch: with --hold nothing runs in between, so the counters,
        # the profile and the key press start at the same model cycle.
        drv.send(prof, f"stats {folder / 'stats-000.txt'}", f"count start {self.d / 'watch.txt'}", "key 36")
        t0 = read_stats(folder / "stats-000.txt")["cycles"]
        self.say(f"{tag}: started at {t0 / CPU_HZ:.1f} s (model)")
        res = {"test": tag, "window": "minimised" if minimise else "visible", "start_cycles": t0}
        stop = [f"count stop {folder / 'count-tail.txt'}",
                f"profile stop {folder / 'profile.txt'}" if self.a.profile else None]
        if minimise:
            drv.send("wait 2500", "key 46 cmd")              # Cmd-M: desk minimises the Mac
            self.chunked(folder, self.a.min_wait_s)
            drv.send(*stop)
            # Restore: click the minimised Mac in the dock; if desk shows
            # its menu instead, choose "Restore".
            drv.send(*click_at(346, 318), "wait 15000")
            png = self.shot("restored", folder)
            hit = done_score(png)
            if not hit:
                drv.send(*click_at(300, 251), "wait 15000")
                png = self.shot("result", folder)
                hit = done_score(png)
            if not hit:
                raise RuntimeError(f"{tag}: no result after restoring ({png})")
            res["end_step"] = None
        else:
            i, hit = self.chunked(folder, self.a.test_limit_s, done_score)
            if not hit:
                raise RuntimeError(f"{tag}: no result within {self.a.test_limit_s} s")
            drv.send(*stop)
            png = folder / f"f-{i:03d}.png"
            res["end_step"] = i
        score, reads = hit
        shutil.copy(png, self.d / f"{tag}-result.png")
        for f in folder.glob("f-*.png"):
            if f != png:
                f.unlink()
        res["cpu"] = score
        res["cpu_ocr"] = reads
        res["test_kind"] = SCORE_TEST
        self.say(f"{tag}: {SCORE_TEST} {score}")
        drv.send("key 36", "wait 5000")                          # OK
        return res

    def run(self):
        disk = self.d / "disk.hda"
        sh(["cp", "-c", str(self.work / "disk.hda"), str(disk)])
        self.proc, self.drv = start_snow(self.d, disk)
        tests = []
        try:
            self.boot()
            for k in range(1, self.a.visible + 1):
                tests.append(self.test(k, False))
            for k in range(1, self.a.minimised + 1):
                tests.append(self.test(k, True))
            self.shot("final")
        finally:
            try:
                self.drv.send("quit", timeout=60)
            except Exception:
                pass
            try:
                self.proc.wait(timeout=30)
            except subprocess.TimeoutExpired:
                self.proc.kill()
            if not self.a.keep_disk:
                disk.unlink(missing_ok=True)
            self.log.close()
        return tests


# ================================================================== analysis

# Kernel functions by purpose, first match wins: the categories of
# out/se30cmp/REPORT.md (out/se30cmp/macbox/tools/prof.py).
KCATS = [
    ("mac trap fast path", r"^(mactrap|mac_trap_c|mac_syscall_c|mac_fast|mac_ea|mac_ea_index|mac_get_reg|mac_count|mac_check_irq|m68k_macos_.*)(\..*)?$"),
    ("exception entry/exit, signals", r"^(trap|buserr|ret_from_exception|resume_userspace|exit_work|do_signal_return|do_delayed_trace|.*signal.*|setup_frame|setup_rt_frame|do_notify_resume|restore_.*|sys_sigreturn|sys_rt_sigreturn|send_fault_sig|force_sig.*|send_sig.*|__send_signal.*|complete_signal|get_signal|dequeue_signal|recalc_sigpending.*|arch_do_signal_or_restart|sigprocmask|__set_task_blocked|copy_siginfo.*|send_signal_locked|kill_pid_info.*|group_send_sig_info|do_send_sig_info|sys_kill|kill_.*|prepare_signal|sig_.*)$"),
    ("syscall entry + seccomp", r"^(system_call|syscall|ret_from_syscall|mac_syscall|syscall_exit_work|syscall_trace_.*|__seccomp_filter|seccomp_.*|bpf_.*|___bpf_prog_run|__bpf_prog_run.*|populate_seccomp_data|do_trace_entry|do_trace_exit|badsys|__secure_computing|audit.*)$"),
    ("scheduler", r"(vruntime|load_avg|decay_load|^pick_|enqueue|dequeue|^__schedule|^schedule|^resume$|switch_|try_to_wake_up|ttwu|finish_task_switch|calc_delta_fair|set_next_|put_prev_|update_curr|update_se|update_rq_clock|reweight|place_entity|check_preempt|wakeup_preempt|^__update_idle|select_task_rq|activate_task|sched_|update_cfs|account_|cpuacct|cgroup_rstat|update_min_vruntime|avg_vruntime|entity_|__calc_delta|resched|preempt_|wake_up_q|wake_q|yield|do_sched_yield|hrtick|task_tick|tick_.*sched|cpu_util|__enqueue|__dequeue|pick_eevdf|min_vruntime)"),
    ("libgcc 64-bit helpers", r"^__(ashldi3|lshrdi3|ashrdi3|muldi3|udivdi3|divdi3|umoddi3|moddi3|udivmoddi4|mulsi3|udivsi3|divsi3|umodsi3|modsi3|clzsi2|ucmpdi2|cmpdi2)$"),
    ("timekeeping, clock, timers", r"(timekeeping|ktime_|mac_read_clk|clocksource|^hrtimer|^__hrtimer|tick_|^timer|^__timer|run_timer|^update_wall|^do_timer|^jiffies|^via_timer|^via_read|posix_|clock_|^read_persistent|^update_process_times|^calc_global_load|^get_jiffies|^nsec|^ns_to|^timespec|^__run_timers|^__mod_timer|^mod_timer|^add_timer|^del_timer|^__next_timer|^process_timeout|^schedule_hrtimeout|^schedule_timeout|^do_nanosleep|^hrtimer_nanosleep|^common_nsleep|^legacy_timer_tick)"),
    ("interrupts (VIA, ADB, SCSI, SCC), softirq", r"(irq|^via|^macii|^adb|^auto_inthandler|^user_inthandler|^do_IRQ|softirq|^note_interrupt|add_interrupt_randomness|fast_mix|^mix_pool|^handle_|^mac_.*int|^psc_|^oss_|^baboon|^NCR5380|^macscsi|^pmz_|^scsi_|^input_|^evdev|^mousedev|^kbd_|^adbhid|^add_input_randomness|^credit_entropy|^crng|^_get_random|^blake2s|^chacha)"),
    ("memory management, page faults", r"(^do_page_fault|fault|^handle_mm|pte|pmd|pgd|tlb|^flush_|^cache_|^__flush|^clear_page|^copy_page|^copy_user_page|slab|kmem|^__alloc|^alloc_|^free_|page|^folio|^lru|^vma|^find_vma|^mmap|^do_mmap|^unmap|^__do_munmap|^mprotect|^zap_|^rmap|^anon_|^vm_|^mm_|^__mm|^get_user_pages|^follow_|^__get_user_pages|^pmmu|^mmu_|^m68k_mmu|memcg|^__mod_|^mod_|^__count_|^count_vm|^__inc_|^__dec_|^inc_|^dec_|lruvec)"),
    ("memcpy/memset/copy to user", r"^(memcpy|memset|memmove|__generic_copy_.*|copy_.*user.*|_copy_.*|__copy_.*|__clear_user|clear_user|strncpy_from_user|strnlen_user|__get_user.*|__put_user.*|csum_.*)$"),
    ("poll/select/futex/pipes/sockets/fs", r"(poll|select|futex|pipe|sock|unix_|skb|tcp|udp|^vfs_|^ksys_|^do_sys|^fd|^fget|^fput|^__fget|^__fput|eventfd|epoll|^ep_|^wait_|^__wait|^prepare_to_wait|^finish_wait|^autoremove|^default_wake|^__wake_up|^wake_up|^add_wait|^remove_wait|^kernfs|^seq_|^proc_|^ext2|^generic_file|^filemap|^iov_|^copy_page_to_iter|^iter|^__fsnotify|^fsnotify|^security_|^rw_verify|^do_iter|^new_sync|^read_|^write_|^do_readv|^do_writev|^sys_read|^sys_write|^__sys_|^sys_)"),
]
KCATS = [(n, re.compile(r)) for n, r in KCATS]


def kcat(name):
    for n, r in KCATS:
        if r.search(name):
            return n
    return "other kernel"


class Tasks:
    """task_struct pointer -> comm, from a RAM dump (profile stop's .ram),
    or from the names a previous analysis saved (tasks.json)."""

    def __init__(self, ram_path, smap, saved=None):
        self.ram = Path(ram_path).read_bytes() if Path(ram_path).exists() else b""
        self.saved = {int(k, 16): v for k, v in json.loads(Path(saved).read_text()).items()} \
            if saved and Path(saved).exists() and not self.ram else {}
        self.off = None
        it = smap.by_name.get("init_task")
        if it is not None and self.ram:
            k = self.ram.find(b"swapper", it, it + 4096)     # "swapper/0"
            self.off = k - it if k >= 0 else None
        self.cache = {}

    def comm(self, t):
        if t not in self.cache and t in self.saved:
            self.cache[t] = self.saved[t]
        if t not in self.cache:
            c = f"task@{t:x}"
            if self.off is not None and 0 < t < len(self.ram) - 64:
                raw = self.ram[t + self.off:t + self.off + 16].split(b"\0")[0]
                if raw and all(32 <= x < 127 for x in raw):
                    c = raw.decode()
            if c.startswith("swapper"):
                c = "idle (swapper)"
            self.cache[t] = re.sub(r"^kworker/.*", "kworker", c)
        return self.cache[t]


def pct_table(counter, total, top=None):
    return {k: {"samples": v, "pct": round(100.0 * v / total, 2)} for k, v in counter.most_common(top)}


def read_profile(prof, t0, t1):
    out = []
    for line in open(prof):
        if not line.startswith("S "):
            continue
        f = line.split()
        cyc = int(f[1])
        if not t0 <= cyc < t1:
            continue
        L = next((x for x in f if x.startswith("L:")), None)
        if not L:
            continue
        _, rawpc, isp, crp, task = L.split(":")
        out.append((cyc, int(rawpc, 16), int(f[3], 16), int(crp, 16), int(task, 16)))
    return out


def profile_analysis(samples, smap, tasks, secs, umaps):
    """Samples by process, thread, mode, kernel category and function."""
    tot = len(samples)
    if not tot:
        return {}
    # Threads that share an address space (the CRP of their user-mode
    # samples) are one process, named after its busiest thread.
    space = collections.defaultdict(collections.Counter)
    for cyc, pc, sr, crp, t in samples:
        if not sr & 0x2000:
            space[t][crp] += 1
    task_space = {t: c.most_common(1)[0][0] for t, c in space.items()}
    members = collections.defaultdict(collections.Counter)
    for cyc, pc, sr, crp, t in samples:
        if t in task_space:
            members[task_space[t]][t] += 1
    space_name = {s: tasks.comm(c.most_common(1)[0][0]) for s, c in members.items()}

    def proc_of(t):
        return space_name[task_space[t]] if t in task_space else f"kernel thread {tasks.comm(t)}"

    by_thread, by_proc, by_mode = collections.Counter(), collections.Counter(), collections.Counter()
    kcats, kfunc, kfunc_thread, ucat, ufunc = (collections.Counter() for _ in range(5))
    for cyc, pc, sr, crp, t in samples:
        c = tasks.comm(t)
        by_thread[c] += 1
        by_proc[proc_of(t)] += 1
        if sr & 0x2000:
            s = smap.lookup(pc)
            by_mode[(c, "kernel")] += 1
            kcats[kcat(s)] += 1
            kfunc[s] += 1
            kfunc_thread[(c, s)] += 1
            continue
        by_mode[(c, "user")] += 1
        if c.startswith("macbox"):
            if pc < 0x00400000:
                g = "Mac RAM code (application, System, patches)"
            elif pc < 0x00500000:
                g = "Mac ROM code"
            elif pc < 0x00600000:
                g = "PVSR trampolines"
            elif pc >= 0x80000000:
                g = "MacBox host code (C/C++, libc)"
                if umaps.get("macbox"):
                    ufunc["macbox: " + umaps["macbox"].lookup(pc)] += 1
            else:
                g = "macbox other user"
            ucat[(c, g)] += 1
        else:
            ucat[(c, "user code")] += 1
            if c.startswith("desk") and umaps.get("desk") and pc >= 0x80000000:
                ufunc[f"{c}: " + umaps["desk"].lookup(pc)] += 1
    return {
        "samples": tot, "seconds": round(secs, 3),
        "by_process": pct_table(by_proc, tot),
        "by_thread": pct_table(by_thread, tot),
        "by_thread_and_mode": {f"{c} ({m})": v for (c, m), v in pct_table(by_mode, tot).items()},
        "kernel_categories": pct_table(kcats, tot),
        "user_regions": {f"{c}: {g}": v for (c, g), v in pct_table(ucat, tot).items()},
        "kernel_functions": pct_table(kfunc, tot, 60),
        "kernel_functions_by_thread": {f"{c}: {s}": v for (c, s), v in pct_table(kfunc_thread, tot, 60).items()},
        "user_functions": pct_table(ufunc, tot, 40),
    }


def mac_share_timeline(samples, tasks, t0, step):
    """Share of samples in Mac RAM user code per STEP cycles."""
    b = collections.defaultdict(lambda: [0, 0])
    for cyc, pc, sr, crp, t in samples:
        i = (cyc - t0) // step
        b[i][1] += 1
        if not sr & 0x2000 and pc < 0x00400000 and tasks.comm(t).startswith("macbox"):
            b[i][0] += 1
    n = max(b) + 1 if b else 0
    return [b[i][0] / b[i][1] if b[i][1] else 0.0 for i in range(n)]


def thread_share_timeline(samples, tasks, t0, step, comm="macbox"):
    """Share of samples (user and kernel) in thread COMM per STEP cycles."""
    b = collections.defaultdict(lambda: [0, 0])
    for cyc, pc, sr, crp, t in samples:
        i = (cyc - t0) // step
        b[i][1] += 1
        if tasks.comm(t) == comm:
            b[i][0] += 1
    n = max(b) + 1 if b else 0
    return [b[i][0] / b[i][1] if b[i][1] else 0.0 for i in range(n)]


def mac_ram_sample(x, tasks):
    """A profile sample (read_profile) in the guest's own RAM code: user
    mode in a macbox thread, below MacBox's ROM copy."""
    cyc, pc, sr, crp, t = x
    return not sr & 0x2000 and pc < 0x00400000 and tasks.comm(t).startswith("macbox")


def hot_code_window(samples, tasks, lo, hi, bin_cycles=CPU_HZ // 4, fine_cycles=CPU_HZ // 20,
                    merge_gap_s=0.5):
    """The scored window as the profile shows it (the proxy, when there is
    no exact window): Speedometer's CPU test runs in a few hundred bytes of
    its own code, the "hot pages" (the 1 KB page of Mac RAM code with the
    most of the Mac's samples in the step window LO..HI, then any page with
    a tenth as many inside the window that page gives). Their samples come 30-40 times denser while the test
    runs than before or after it, and at least 4 times denser in the test's
    slower stretches. The window is the stretch of 250 ms bins with at least
    15% of the plateau's density (gaps up to MERGE_GAP_S bridged) that holds
    the most hot samples. Its edges are refined to the first 50 ms bin with
    30% of the plateau's density: from that bin's first hot sample to the
    last hot sample of the last such bin. The edges are good to about 50 ms."""
    mac = [(x[0], x[1] >> 10) for x in samples if mac_ram_sample(x, tasks)]
    pages = collections.Counter(pg for c, pg in mac if lo <= c < hi)
    if sum(pages.values()) < 100:
        return None
    # First the top page alone; then the pages with a tenth of its samples
    # inside the window it gives (a long step window holds the event loop
    # too, whose pages must not count).
    w = _hot_window(mac, [pages.most_common(1)[0][0]], lo, hi, bin_cycles, fine_cycles, merge_gap_s)
    if not w:
        return None
    inner = collections.Counter(pg for c, pg in mac if w["start_cycles"] <= c <= w["end_cycles"])
    top = inner.most_common(1)[0][1]
    hot = [pg for pg, n in inner.most_common(8) if n >= 0.1 * top]
    if len(hot) > 1:
        w = _hot_window(mac, hot, lo, hi, bin_cycles, fine_cycles, merge_gap_s) or w
    return w


def _hot_window(mac, hot, lo, hi, bin_cycles, fine_cycles, merge_gap_s):
    pages = collections.Counter(pg for c, pg in mac if lo <= c < hi)
    total = sum(pages.values())
    cover = sum(pages[pg] for pg in hot)
    hs = sorted(c for c, pg in mac if pg in set(hot))
    base = hs[0]
    bins = collections.Counter((c - base) // bin_cycles for c in hs)
    inside = sorted((bins.get(i, 0) for i in range((lo - base) // bin_cycles, (hi - base) // bin_cycles + 1)),
                    reverse=True)
    # The plateau: the median of the densest 5 s of bins (a CPU test on
    # the 030 is longer than that; the step window may be far longer).
    k = min(len(inside), int(5 * CPU_HZ / bin_cycles))
    plateau = inside[k // 2] if k else 0
    if plateau < 20:
        return None
    thr = max(5, 0.15 * plateau)
    runs, cur, gap = [], None, int(merge_gap_s * CPU_HZ / bin_cycles)
    for i in sorted(k for k, v in bins.items() if v >= thr):
        if cur and i - cur[1] <= gap + 1:
            cur[1] = i
        else:
            cur = [i, i]
            runs.append(cur)
    if not runs:
        return None

    def weight(r):
        return sum(bins.get(i, 0) for i in range(r[0], r[1] + 1))
    a, b = max(runs, key=weight)
    c0 = base + a * bin_cycles
    c1 = base + (b + 1) * bin_cycles
    inw = [c for c in hs if c0 <= c < c1]
    # Edges: the first and last fine bins with 30% of the plateau's density.
    fthr = max(2, 0.3 * plateau * fine_cycles / bin_cycles)
    fine = collections.Counter((c - c0) // fine_cycles for c in inw)
    dense = sorted(i for i, v in fine.items() if v >= fthr)
    if dense:
        f0, f1 = c0 + dense[0] * fine_cycles, c0 + (dense[-1] + 1) * fine_cycles
        inw = [c for c in inw if f0 <= c < f1]
    return {"method": "hot code (profile proxy)", "start_cycles": inw[0], "end_cycles": inw[-1],
            "hot_pages": [f"${pg << 10:06X}" for pg in hot], "hot_cover": round(cover / total, 3),
            "plateau_hot_samples_per_bin": plateau, "bin_s": round(bin_cycles / CPU_HZ, 3)}


def microseconds_window(folder, watch, lo=None, hi=None):
    """The exact scored window: the first and last _Microseconds emulator
    trap ($7127) the count files of FOLDER saw (pccount v2 files with the
    emulator-trap watch), only counting files that overlap LO..HI. None
    without such a watch or without calls."""
    addrs = {a for a, (n, label, spec) in watch.items() if label == EMULOP_LABEL}
    if not addrs:
        return None
    first = last = None
    calls, by_file = 0, {}
    for p in sorted(folder.glob("count-[0-9]*.txt")):
        head = p.read_text().split("\n", 1)[0].split()
        if len(head) >= 4 and lo is not None and (int(head[3]) < lo or int(head[2]) > hi):
            continue
        n_here = 0
        for addr, n, key, f, l in read_count_times(p):
            if addr in addrs and key[0] & 0xffff == EMULOP_MICROSECONDS and f is not None:
                first = f if first is None else min(first, f)
                last = l if last is None else max(last, l)
                n_here += n
        if n_here:
            by_file[p.name] = n_here
            calls += n_here
    if first is None or last <= first:
        return None
    return {"method": "_Microseconds calls (exact)", "start_cycles": first, "end_cycles": last,
            "calls": calls, "calls_by_count_file": by_file}


def scored_window(folder, watch, samples, tasks, lo, hi, margin_s=4):
    """The scored window of one test: exact from the _Microseconds traps if
    the run counted them, else the hot-code proxy, else None. LO..HI is
    the step window; calls further than MARGIN_S from it are not the test's."""
    m = int(margin_s * CPU_HZ)
    w = microseconds_window(folder, watch, lo - m, hi + m)
    proxy = hot_code_window(samples, tasks, lo, hi) if samples else None
    if w and proxy:
        w["proxy_start_cycles"], w["proxy_end_cycles"] = proxy["start_cycles"], proxy["end_cycles"]
    w = w or proxy
    if w:
        w["seconds"] = round((w["end_cycles"] - w["start_cycles"]) / CPU_HZ, 3)
    return w


def count_analysis(folder, steps, watch, tasks, secs, sysnames, smap):
    """Sum the count files of STEPS (count-K covers step K-1 to K) into
    events by label and key."""
    tot = collections.Counter()
    for i in steps:
        p = folder / f"count-{i:03d}.txt"
        if not p.exists():
            break
        for addr, n, key in read_counts(p):
            tot[(addr, key)] += n

    def fmt(kind, v):
        if kind == "comm":
            return tasks.comm(v)
        if kind == "sys":
            return f"{v} {sysnames.get(v, '?')}"
        if kind == "irq":
            return f"{v} {IRQ_NAMES.get(v, '')}".strip()
        if kind == "softirq":
            return SOFTIRQS[v] if v < len(SOFTIRQS) else str(v)
        if kind == "sym":
            return smap.lookup(v)
        if kind == "emulop":
            return f"${v & 0xffff:04X} {EMULOP_NAMES.get(v & 0xffff, '')}".strip()
        if kind == "hex":
            return f"${v:X}"
        return str(v)

    ev = collections.defaultdict(collections.Counter)
    for (addr, key), n in tot.items():
        if addr in watch:
            name, label, spec = watch[addr]
            ev[label][(name, tuple(fmt(k, v) for (_, k), v in zip(spec, key)))] += n
    out = {}
    for label, c in sorted(ev.items()):
        total = sum(c.values())
        out[label] = {"total": total, "per_s": round(total / secs, 1)}
        if any(k[1] for k in c):
            keyed = collections.Counter()
            for (name, vals), n in c.items():
                keyed[" | ".join(vals)] += n
            out[label]["by_key"] = {k: {"count": n, "per_s": round(n / secs, 1)} for k, n in keyed.most_common(40)}
        if len({k[0] for k in c}) > 1:
            fn = collections.Counter()
            for (name, vals), n in c.items():
                fn[name] += n
            out[label]["by_function"] = dict(fn.most_common())
    return out


def derived(ev, prof, secs):
    """The figures the scheduler question needs, from counts and profile.
    EV, PROF and SECS all cover the step window."""
    g = lambda k: ev.get(k, {}).get("total", 0)
    sw, calls = g("context switch"), g("__schedule")
    d = {"__schedule_calls_per_s": round(calls / secs, 1),
         "context_switches_per_s": round(sw / secs, 1),
         "__schedule_calls_per_switch": round(calls / sw, 2) if sw else None,
         "wakeups_per_s": round(g("wakeup") / secs, 1),
         "syscalls_per_s": round(g("syscall") / secs, 1),
         "timer_ticks_per_s": round(g("timer tick") / secs, 1),
         "ktime_get_calls_per_s": round(sum(g(k) for k in ("ktime_get", "ktime_get_ts64", "ktime_get_real_ts64")) / secs, 1)}
    if prof:
        # PROF must cover the same window as EV and SECS (the step window).
        sched = prof["kernel_categories"].get("scheduler", {}).get("pct", 0)
        cycles = secs * CPU_HZ * sched / 100
        d["scheduler_pct"] = sched
        d["scheduler_cycles_per_switch"] = round(cycles / sw) if sw else None
        d["scheduler_cycles_per___schedule_call"] = round(cycles / calls) if calls else None
        mac = sum(v["pct"] for k, v in prof["user_regions"].items() if "Mac RAM code" in k)
        d["mac_ram_code_pct"] = round(mac, 2)
    return d


def stats_delta(a, b):
    sec = (b["cycles"] - a["cycles"]) / CPU_HZ
    out = {"seconds": round(sec, 3), "crp_loads_per_s": round((b["crp_loads"] - a["crp_loads"]) / sec, 1),
           "pflushes_per_s": round((b["pflushes"] - a["pflushes"]) / sec, 1), "exceptions": {}}
    for v in sorted(set(a["vectors"]) | set(b["vectors"])):
        n = b["vectors"].get(v, 0) - a["vectors"].get(v, 0)
        if n:
            out["exceptions"][VECTORS.get(v, f"vector {v}")] = {"count": n, "per_s": round(n / sec, 1)}
    return out


def cpu_step_window(tl, horizon=15):
    """The step window of a CPU test from its Mac code share per step TL:
    (first, end), the steps first..end-1; END is None if the share never
    drops for good. Steps are --chunk-ms long and step 0 starts at the key.

    REF is the busy share: the highest share in the first HORIZON steps
    (the test starts within them on every machine measured). The test
    starts in the first step at REF/2 or above; that step is part dialog
    close or (minimised test) desk's minimise animation, so the window
    starts one step later. It ends after the last pair of steps in a row
    at REF/2 or above: after it, Speedometer draws the scores and waits.
    A slow test (a busy share near 0.1, a score near 0.02) can dip below
    half for several steps in the middle (out/snow-bench/host-quiet), so
    the end is not the first drop; a single busy step in the idle tail
    does not count either. Without such a pair, the end is the first drop.

    An earlier rule took REF as the median of steps 4-14. When the test is
    busy for only 6 of them the median lands on a transition step, and
    whether step 1 (the minimise animation) cleared half of it was jitter:
    some minimised windows started at step 1 and some at step 3. It also
    never ended before step 15, which added the idle steps after the test."""
    ref = max(tl[:horizon], default=0)
    if ref < 0.02:
        return 0, None
    half = 0.5 * ref
    rise = next(i for i, v in enumerate(tl) if v >= half)
    first = min(rise + 1, len(tl) - 1)
    pairs = [j for j in range(max(first, 1), len(tl)) if tl[j] >= half and tl[j - 1] >= half]
    end = pairs[-1] + 1 if pairs else next((i for i in range(first + 1, len(tl)) if tl[i] < half), len(tl))
    return first, (end if end < len(tl) else None)


def analyse_test(work, d, res, a):
    smap = SymMap(work / "System.map")
    folder = d / res["test"]
    watch = watch_file(smap, folder / "watch.txt", work / "vmlinux", True)
    prof = folder / "profile.txt"
    tasks = Tasks(str(prof) + ".ram", smap, folder / "tasks.json")
    step = a.chunk_ms * CPU_HZ // 1000
    t0 = res["start_cycles"]
    allsamp = read_profile(prof, t0, t0 + 10 ** 13) if prof.exists() else []
    tl = mac_share_timeline(allsamp, tasks, t0, step)
    res["mac_code_share_by_step"] = [round(v, 3) for v in tl]
    screen_end = res["end_step"]
    if res.get("test_kind", "CPU") == "CPU":
        first, prof_end = cpu_step_window(tl)
    else:
        # QuickDraw tests run mostly in the ROM and in the kernel: Mac RAM
        # code is no guide. The window is the whole test after the first
        # step (the dialog closes), to the step before the result shows,
        # or (minimised) until the macbox thread stops being busy.
        tl = thread_share_timeline(allsamp, tasks, t0, step)
        res["macbox_thread_share_by_step"] = [round(v, 3) for v in tl]
        ref = statistics.median(tl[1:15]) if len(tl) > 15 else 0
        first = 1
        prof_end = next((i for i in range(15, len(tl) - 1)
                         if ref and tl[i] < 0.5 * ref and tl[i + 1] < 0.5 * ref), None)
        if screen_end:
            screen_end -= 1
    last = max(min(x for x in (prof_end, screen_end, len(tl) or None) if x), first + 1)
    how = "Mac code share (profile)" if last == prof_end else "result on screen"
    ta, tb = t0 + first * step, t0 + last * step
    # The scored window inside it: exact (the first to the last _Microseconds
    # call) or the hot-code proxy. The profile is cut to it; the counts and
    # CPU counters come in steps, so they keep the step window.
    # The hot-code proxy follows the CPU test's Mac RAM code; QuickDraw
    # tests get the exact window or the step window.
    cpu = res.get("test_kind", "CPU") == "CPU"
    sw = scored_window(folder, watch, allsamp if cpu else [], tasks, ta, tb)
    res["scored_window"] = sw
    pa, pb = (sw["start_cycles"], sw["end_cycles"]) if sw else (ta, tb)
    secs = (tb - ta) / CPU_HZ
    res["measured"] = {"seconds": round(secs, 2), "from_step": first, "to_step": last, "end": how,
                       "end_step_profile": prof_end, "end_step_screen": screen_end,
                       "key_to_end_seconds": round(last * a.chunk_ms / 1000, 1),
                       "profile_window": sw["method"] if sw else "step window",
                       "profile_seconds": round((pb - pa) / CPU_HZ, 3)}
    res["model_counters"] = stats_delta(read_stats(folder / f"stats-{first:03d}.txt"),
                                        read_stats(folder / f"stats-{last:03d}.txt"))
    umaps = {n: SymMap(work / f"syms/{n}.map") for n in ("macbox", "desk") if (work / f"syms/{n}.map").exists()}
    p = profile_analysis([x for x in allsamp if pa <= x[0] <= pb], smap, tasks, (pb - pa) / CPU_HZ, umaps)
    res["profile"] = p
    ev = count_analysis(folder, range(first + 1, last + 1), watch, tasks, secs, syscall_names(work), smap)
    res["events"] = ev
    # derived() puts counts and profile shares together, so it takes both
    # over the step window (the counts cannot be cut finer than a step).
    pstep = p if (pa, pb) == (ta, tb) else profile_analysis(
        [x for x in allsamp if ta <= x[0] < tb], smap, tasks, secs, umaps)
    res["derived"] = derived(ev, pstep, secs)
    # every task this test saw, by name, so that it can be analysed again
    # without the 16 MB RAM dump
    for x in allsamp:
        tasks.comm(x[4])
    count_analysis(folder, range(1, len(tl) + 1), watch, tasks, 1, {}, smap)
    if tasks.ram:
        (folder / "tasks.json").write_text(json.dumps({f"{k:x}": v for k, v in sorted(tasks.cache.items())}) + "\n")
    if not a.keep_ram:
        Path(str(prof) + ".ram").unlink(missing_ok=True)
    return res


def summarise(work):
    runs = sorted((p for p in work.glob("run-*/result.json")), key=lambda p: int(p.parent.name[4:]))
    tests = [t for r in runs for t in json.loads(r.read_text())["tests"]]
    summ = {"variant": work.name,
            "image": json.loads((work / "image.json").read_text()) if (work / "image.json").exists() else {},
            "runs": [r.parent.name for r in runs]}
    for window in ("visible", "minimised"):
        ts = [t for t in tests if t["window"] == window]
        if not ts:
            continue
        cpu = [t["cpu"] for t in ts if t["cpu"] is not None]
        s = {"n": len(ts), "cpu": cpu, "cpu_mean": round(statistics.mean(cpu), 4) if cpu else None,
             "cpu_stdev": round(statistics.stdev(cpu), 4) if len(cpu) > 1 else 0.0}

        def mean_of(get):
            vals = [v for v in (get(t) for t in ts) if v is not None]
            return round(statistics.mean(vals), 2) if vals else None

        def mean_table(key):
            acc = collections.defaultdict(float)
            for t in ts:
                for k, v in t.get("profile", {}).get(key, {}).items():
                    acc[k] += v["pct"]
            return {k: round(v / len(ts), 2) for k, v in sorted(acc.items(), key=lambda kv: -kv[1])}

        s["seconds_mean"] = mean_of(lambda t: t["measured"]["seconds"])
        s["key_to_end_seconds_mean"] = mean_of(lambda t: t["measured"]["key_to_end_seconds"])
        for key in ("by_process", "by_thread", "by_thread_and_mode", "kernel_categories", "user_regions"):
            s[key + "_pct"] = mean_table(key)
        s["kernel_functions_pct"] = dict(list(mean_table("kernel_functions").items())[:30])
        dkeys = sorted({k for t in ts for k in t.get("derived", {})})
        s["derived"] = {k: mean_of(lambda t, k=k: t.get("derived", {}).get(k)) for k in dkeys}
        labels = sorted({k for t in ts for k in t.get("events", {})})
        s["events_per_s"] = {k: mean_of(lambda t, k=k: t["events"].get(k, {}).get("per_s", 0)) for k in labels}
        exc = sorted({k for t in ts for k in t.get("model_counters", {}).get("exceptions", {})})
        s["exceptions_per_s"] = {k: mean_of(lambda t, k=k: t["model_counters"]["exceptions"].get(k, {}).get("per_s", 0))
                                 for k in exc}
        s["crp_loads_per_s"] = mean_of(lambda t: t["model_counters"]["crp_loads_per_s"])
        summ[window] = s
    (work / "summary.json").write_text(json.dumps(summ, indent=1) + "\n")
    print_summary(summ)
    return summ


def print_summary(s):
    print(f"{s['variant']}: tree {s.get('image', {}).get('tree_head', '?')[:10]}, {', '.join(s.get('runs', []))}")
    for w in ("visible", "minimised"):
        if w not in s:
            continue
        x = s[w]
        print(f"  {w}: CPU {x['cpu_mean']} (sd {x['cpu_stdev']}, {x['cpu']}), test {x['seconds_mean']} s")
        print("    by process: " + ", ".join(f"{k} {v}%" for k, v in list(x["by_process_pct"].items())[:6]))
        print("    by thread:  " + ", ".join(f"{k} {v}%" for k, v in list(x["by_thread_pct"].items())[:6]))
        print("    kernel:     " + ", ".join(f"{k} {v}%" for k, v in list(x["kernel_categories_pct"].items())[:6]))
        d = x["derived"]
        print(f"    __schedule {d.get('__schedule_calls_per_s')}/s, switches {d.get('context_switches_per_s')}/s "
              f"({d.get('__schedule_calls_per_switch')} calls/switch), wakeups {d.get('wakeups_per_s')}/s, "
              f"syscalls {d.get('syscalls_per_s')}/s, scheduler cycles/switch {d.get('scheduler_cycles_per_switch')}")


def cmd_run(a):
    work = OUT / a.variant
    if not (work / "disk.hda").exists():
        sys.exit(f"no {work}/disk.hda: snow-bench.py build {a.variant} --tree DIR first")
    k = a.run or 1 + max([int(p.name[4:]) for p in work.glob("run-*") if p.name[4:].isdigit()], default=0)
    d = work / f"run-{k}"
    if d.exists():
        shutil.rmtree(d)
    d.mkdir(parents=True)
    t0 = time.time()
    try:
        tests = Bench(a, work, d).run()
    except Exception as e:
        (d / "error.txt").write_text(f"{e}\n")
        raise
    (d / "tests.json").write_text(json.dumps(tests, indent=1) + "\n")
    analyse_run(a, work, d, round(time.time() - t0))


def analyse_run(a, work, d, host_s=None):
    tests = json.loads((d / "tests.json").read_text())
    res = {"variant": a.variant, "run": d.name, "host_s": host_s,
           "options": {k: v for k, v in vars(a).items()}, "tests": []}
    for t in tests:
        res["tests"].append(analyse_test(work, d, dict(t), a))
    (d / "result.json").write_text(json.dumps(res, indent=1) + "\n")
    summarise(work)


def cmd_reanalyse(a):
    """Analyse a run's raw data again (after a change to the analysis)."""
    work = OUT / a.variant
    for d in sorted(work.glob("run-*")):
        if (d / "tests.json").exists() and (a.run is None or d.name == f"run-{a.run}"):
            old = json.loads((d / "result.json").read_text()) if (d / "result.json").exists() else {}
            analyse_run(a, work, d, old.get("host_s"))


def cmd_report(a):
    w1 = OUT / a.variant
    if a.rebuild or not (w1 / "summary.json").exists():
        s1 = summarise(w1)
    else:
        s1 = json.loads((w1 / "summary.json").read_text())
        print_summary(s1)
    if not a.other:
        return
    s2 = json.loads((OUT / a.other / "summary.json").read_text())
    print(f"{a.variant} -> {a.other}")
    for w in ("visible", "minimised"):
        if w in s1 and w in s2:
            m1, m2 = s1[w]["cpu_mean"], s2[w]["cpu_mean"]
            print(f"  {w} CPU: {m1} -> {m2} ({100.0 * (m2 - m1) / m1:+.1f}%)")
            for key in ("by_process_pct", "kernel_categories_pct"):
                g1, g2 = s1[w][key], s2[w][key]
                for k in sorted(set(g1) | set(g2), key=lambda k: -max(g1.get(k, 0), g2.get(k, 0)))[:8]:
                    print(f"    {g1.get(k, 0):6.2f}% -> {g2.get(k, 0):6.2f}%  {k}")
            d1, d2 = s1[w]["derived"], s2[w]["derived"]
            for k in d1:
                print(f"    {k}: {d1[k]} -> {d2.get(k)}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    def build_opts(p):
        p.add_argument("--tree", required=True, help="worktree whose kernel and userland to build")
        p.add_argument("--volume", default="apple-linux-work-bench", help="docker build volume")
        p.add_argument("--docker-host", help="USER@HOST: run docker there (snow-bench/remote-docker)")
        p.add_argument("--ssh-key", help="ssh identity for --docker-host")
        p.add_argument("--skip-compile", action="store_true", help="reuse the tree's out/vmlinux-test and initramfs")

    def run_opts(p):
        p.add_argument("-n", type=int, default=3, help="tests per window state (default 3)")
        p.add_argument("--visible", type=int, help="visible tests (default -n)")
        p.add_argument("--minimised", type=int, help="minimised tests (default -n)")
        p.add_argument("--run", type=int, help="run folder number (default: the next)")
        p.add_argument("--profile", type=int, default=20000, help="sample every N cycles (0: off)")
        p.add_argument("--chunk-ms", type=int, default=2000, help="count, counter and screen step (model ms)")
        p.add_argument("--boot-s", type=int, default=400, help="model seconds before looking for Speedometer")
        p.add_argument("--test-limit-s", type=int, default=300)
        p.add_argument("--min-wait-s", type=int, default=100, help="model seconds a minimised test gets")
        p.add_argument("--keep-disk", action="store_true")
        p.add_argument("--keep-ram", action="store_true", help="keep the profiles' RAM dumps (16 MB each)")
        p.add_argument("--dy", type=int, default=0,
                       help="move every click and screen box by DY pixels (a Mac in its own Space: -34)")
        p.add_argument("--score-dy", type=int, default=None,
                       help="move the score fields by this instead of --dy (a Space: -13)")
        p.add_argument("--splash-solid", type=float, default=0.10,
                       help="share of solid 2x2 blocks that marks Speedometer's splash (a Mac in a Space dithers it: 0.04)")
        p.add_argument("--test", choices=sorted(SCORE_BOXES), default="CPU",
                       help="Speedometer test to run (default CPU); its score is stored as \"cpu\"")

    for name in ("build", "run", "all"):
        p = sub.add_parser(name)
        p.add_argument("variant")
        if name in ("build", "all"):
            build_opts(p)
        if name in ("run", "all"):
            run_opts(p)
    p = sub.add_parser("reanalyse")
    p.add_argument("variant")
    p.add_argument("--run", type=int, help="only run-N (default: all)")
    p.add_argument("--chunk-ms", type=int, default=2000, help="as the run used")
    p.add_argument("--keep-ram", action="store_true")
    p = sub.add_parser("report")
    p.add_argument("variant")
    p.add_argument("other", nargs="?")
    p.add_argument("--rebuild", action="store_true", help="recompute summary.json from the runs")
    a = ap.parse_args()
    if a.cmd in ("run", "all"):
        a.visible = a.n if a.visible is None else a.visible
        a.minimised = a.n if a.minimised is None else a.minimised
    global SCORE_TEST, DY, SCORE_DY
    SCORE_TEST = getattr(a, "test", "CPU")
    DY = getattr(a, "dy", 0)
    SCORE_DY = getattr(a, "score_dy", None)
    SCORE_DY = DY if SCORE_DY is None else SCORE_DY
    OUT.mkdir(parents=True, exist_ok=True)
    if a.cmd in ("build", "all"):
        cmd_build(a)
    if a.cmd in ("run", "all"):
        cmd_run(a)
    if a.cmd == "reanalyse":
        cmd_reanalyse(a)
    if a.cmd == "report":
        cmd_report(a)


if __name__ == "__main__":
    main()

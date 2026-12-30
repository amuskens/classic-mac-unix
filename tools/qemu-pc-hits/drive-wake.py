#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot a q800 under pchits and count clock reads around timed wakes.

usage: drive-wake.py OUT VMLINUX INITRD PLUGIN QEMULIB_DIR

INITRD must hold /wake-probe. Dumps (pchits format) go to OUT/pchits.dump:
idle0/idle1 bracket 20 s of idle, then each wake-probe run is bracketed by
<label>.a / <label>.b. Counts only: QEMU timings mean nothing.
"""
import os, subprocess, sys, time

out, vmlinux, initrd, plugin, qlib = sys.argv[1:6]
sys.path.insert(0, qlib)
import qemulib

SYMS = ["mac_read_clk", "via_timer_handler", "hrtimer_wakeup",
        "ktime_get_update_offsets_now", "ktime_get_ts64", "ktime_get",
        "ktime_get_real_ts64", "ktime_get_with_offset", "ktime_get_raw",
        "ktime_get_mono_fast_ns", "select_estimate_accuracy",
        "poll_select_set_timeout", "__se_sys_poll", "hrtimer_run_queues",
        "__hrtimer_run_queues.constprop.0", "update_wall_time", "__schedule",
        "try_to_wake_up", "hrtimer_start_range_ns", "via1_irq",
        "legacy_timer_tick", "mac_random_get_entropy", "sched_clock"]
nm = subprocess.run(["m68k-elf-nm", vmlinux], capture_output=True, text=True).stdout
addr = {}
for line in nm.splitlines():
    p = line.split()
    if len(p) == 3 and p[2] in SYMS and p[1] in "tTW":
        addr[p[2]] = p[0]
os.makedirs(out, exist_ok=True)
args = [f"out={out}/pchits", "io=50f00000-50f03fff"]
args += [f"pc={addr[s]}:{s}" for s in SYMS if s in addr]
FNS = ["mac_read_clk", "ktime_get_ts64", "ktime_get_update_offsets_now",
       "hrtimer_run_queues", "ktime_lowres_none_due", "__hrtimer_run_queues.constprop.0",
       "hrtimer_update_next_event", "__hrtimer_next_event_base.constprop.0",
       "select_estimate_accuracy", "poll_select_set_timeout", "set_normalized_timespec64",
       "timespec64_add_safe", "delta_to_ns_safe", "sched_clock", "sched_clock_cpu",
       "update_rq_clock", "__timekeeping_advance.constprop.0", "hrtimer_wakeup",
       "try_to_wake_up", "__schedule", "hrtimer_start_range_ns", "do_sys_poll",
       "__se_sys_poll", "schedule_hrtimeout_range_clock", "hrtimer_try_to_cancel"]
srt = subprocess.run(["m68k-elf-nm", "-n", vmlinux], capture_output=True, text=True).stdout.split("\n")
srt = [l.split() for l in srt if len(l.split()) == 3]
for i, p in enumerate(srt):
    if p[2] in FNS and p[1] in "tTW" and i + 1 < len(srt):
        args.append(f"fn={p[0]}-{srt[i + 1][0]}:{p[2]}")
args += ["caller=mac_read_clk", "caller=ktime_get_ts64", "caller=ktime_get"]
popen = subprocess.Popen


def popen_plugin(cmd, *a, **k):
    if cmd and cmd[0] == "qemu-system-m68k":
        cmd = cmd + ["-plugin", plugin + "," + ",".join(args)]
    return popen(cmd, *a, **k)


qemulib.subprocess.Popen = popen_plugin
req = f"{out}/pchits.req"


def mark(label):
    with open(req, "w") as f:
        f.write(label + "\n")
    for _ in range(50):
        if not os.path.exists(req):
            return
        time.sleep(0.1)
    raise SystemExit("plugin did not take the dump request")


q = qemulib.Qemu(out + "/run", [], ram=128, kernel=vmlinux, initrd=initrd)
try:
    assert q.pump(b"Copland OS - booted", 900)
    time.sleep(20); q.pump(None, 1)
    print(q.sh("uname -v; cat /proc/sys/kernel/timer_slack_ns 2>/dev/null; "
               "cat /sys/devices/system/clocksource/clocksource0/current_clocksource; "
               "cat /proc/cmdline", 60))
    mark("idle0"); time.sleep(20); mark("idle1")
    for t in ("20", "100"):
        lab = "t" + t
        mark(lab + ".a")
        print(q.sh(f"/wake-probe -t {t} -m thread -l reg -d 4 -r 1; echo exit=$?", 900))
        mark(lab + ".b")
    mark("idle2"); time.sleep(20); mark("idle3")
finally:
    q.quit()

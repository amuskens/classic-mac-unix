#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot a q800 with the desktop and the Bluebox under the m68kcount plugin
and take commands from a file, so a person or an agent can drive the Mac
step by step (README.md in this directory).

  drive.py OUT BUILD DISK [ICOUNT]

BUILD holds vmlinux and initramfs.cpio.gz (scripts/build.sh's
out/quadra-speed). DISK is the Bluebox's disk (never written: Desk puts a
qcow2 overlay on it). ICOUNT is QEMU's -icount argument (default
shift=6,sleep=off; "none" for no -icount). Environment: PLUGIN (the built
plugin, default OUT/m68kcount.dylib), PLUGIN_ARGS (more plugin options,
e.g. adb=...,timer=...,irqpc=...), RAM (MB, default 64), APPEND (the
kernel command line, default "desktop macbox rootshell").

Commands, one per line, appended to OUT/cmd (the driver reads new lines
every half second and writes what each did to OUT/cmd.out):
  shot NAME            screenshot OUT/NAME.png
  click X Y | dclick X Y | key K | wait S
  sh CMD               root shell command on the serial console
  usr                  SIGUSR2 to macbox (its counters go to /var/log/macbox.log)
  dump LABEL           m68kcount dump labelled LABEL (OUT/m68k.dump)
  mark LABEL           usr, then dump (one window boundary)
  quit
"""
import os, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk  # noqa: E402

out, build, disk = (os.path.abspath(p) for p in sys.argv[1:4])
icount = sys.argv[4] if len(sys.argv) > 4 else "shift=6,sleep=off"
plugin = os.environ.get("PLUGIN") or os.path.join(out, "m68kcount.dylib")
os.makedirs(out, exist_ok=True)
d = Desk(out, [disk], geometry="640x480x8", ram=int(os.environ.get("RAM", "64")),
         kernel=os.path.join(build, "vmlinux"), initrd=os.path.join(build, "initramfs.cpio.gz"),
         append=os.environ.get("APPEND", "desktop macbox rootshell"),
         icount=None if icount == "none" else icount,
         qemu_args=["-plugin", f"{plugin},out={out}/m68k" + (("," + os.environ["PLUGIN_ARGS"]) if os.environ.get("PLUGIN_ARGS") else "")])
cmdf, res = os.path.join(out, "cmd"), open(os.path.join(out, "cmd.out"), "a")
open(cmdf, "a").close()
done = 0


def log(s):
    res.write(f"{time.strftime('%H:%M:%S')} {s}\n")
    res.flush()


def plugin_dump(label):
    req = os.path.join(out, "m68k.req")
    with open(req, "w") as f:
        f.write(label + "\n")
    for _ in range(100):
        if not os.path.exists(req):
            return True
        time.sleep(0.05)
    return False


def usr():
    return d.sh("kill -USR2 $(pidof macbox | cut -d' ' -f1); sleep 1; "
                "grep -E 'sample pc|traps total|kernel personality|host clocks|virq|tick' /var/log/macbox.log | tail -9", 60)


log(f"booting: build {build} disk {disk} icount {icount}")
try:
    while d.qemu.poll() is None:
        lines = open(cmdf).read().splitlines()
        if len(lines) <= done:
            time.sleep(0.5)
            continue
        for line in lines[done:]:
            done += 1
            w = line.split(None, 1)
            if not w:
                continue
            c, arg = w[0], (w[1] if len(w) > 1 else "")
            try:
                if c == "shot":
                    d.screen(arg or "shot")
                    log(f"shot {arg}")
                elif c in ("click", "dclick"):
                    x, y = (int(v) for v in arg.split())
                    if d.ptr == [0, 0]:
                        d.ptr_home()
                    d.click(x, y, double=(c == "dclick"))
                    log(f"{c} {x} {y}")
                elif c == "home":
                    d.ptr_home()
                    log("home")
                elif c == "key":
                    d.key(arg)
                    log(f"key {arg}")
                elif c == "wait":
                    time.sleep(float(arg))
                    log(f"wait {arg}")
                elif c == "sh":
                    log(f"sh {arg}\n" + d.sh(arg, 300))
                elif c == "usr":
                    log("usr\n" + usr())
                elif c == "dump":
                    log(f"dump {arg} {plugin_dump(arg)}")
                elif c == "mark":
                    ok = plugin_dump(arg)
                    log(f"mark {arg} dump {ok}\n" + usr())
                elif c == "quit":
                    raise SystemExit
                else:
                    log(f"unknown: {line}")
            except SystemExit:
                raise
            except Exception as e:
                log(f"error in {line!r}: {e!r}")
except SystemExit:
    pass
finally:
    log("quitting")
    d.finish()

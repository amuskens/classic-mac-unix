"""MacBox on a host without an FPU (docs/duo-230.md "FPU"), in QEMU q800.

    python3 tools/appmacs/no-fpu-test.py IMAGE.hda WORD [OUT]

IMAGE.hda is built by make-hda.sh with ROOTSHELL=1, an APPBASE with
SimpleText and CMDLINE='console=ttyS0 logo.nologo vt.global_cursor_default=0
root=/dev/sda5 ro init=/init desktop macbox rootshell WORD', where WORD is
MACBOX_FPU=off (the Mac is told there is no FPU) or MACBOX_GESTALT_LOG=1
(the baseline: the Mac keeps QEMU's 68040 FPU and logs its Gestalt too).

QEMU's q800 has an FPU, so the override stands in for a Duo 230's missing
one. Checks: a SimpleText Mac (desk-app) cold boots with the expected
startup line and Gestalt answer in its log and reaches "SimpleText
running"; screenshots and the logs go to OUT. QEMU
timings are not real-Mac measurements.
"""
import os, re, sys, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from deskqemu import Desk

image, word = sys.argv[1], sys.argv[2]
out = sys.argv[3] if len(sys.argv) > 3 else f"out/no-fpu-host/{word.split('=')[0].lower()}"
off = word == "MACBOX_FPU=off"
want_fpu = "0" if off else "3"
want_line = "FPU no (MACBOX_FPU)" if off else "FPU yes"

d = Desk(out, [image], ram=128, initrd=None, geometry="640x480x8",
         append=f"root=/dev/sda5 ro init=/init desktop macbox rootshell {word}")
ok = True
try:
    d.step("rcS done", d.wait_for(lambda: "rcS: done" in d.log_text(), 300, 2))
    d.serial().sendall(b"\n")
    time.sleep(2)
    d.step("command line trusted", "trusted" in d.sh("test ! -e /run/cmdline-untrusted && echo trusted"))
    d.note("cpuinfo: " + d.sh("grep -E '^(CPU|FPU):' /proc/cpuinfo").replace("\n", " | "))
    d.note("macbox environment word: " + d.sh("tr '\\0' '\\n' < /proc/1/environ | grep ^MACBOX_"))
    gestalt = re.compile(r"Mac Gestalt: proc (-?\d+), fpu (-?\d+), mmu (-?\d+)")
    log = "/var/log/macbox-app-mac-SimpleText-1.log"

    # A SimpleText Mac: cold boot, snapshot, then a restore
    d.sh("su mac -c 'desk-app SimpleText' >/tmp/launch 2>&1 & true")
    cold = d.wait_log(log, "Mac Gestalt", 900, 10)
    d.wait_log(log, "startup application SimpleText running", 300, 10)
    st = d.sh(f"grep -h -E 'macbox: RAM|Mac Gestalt|snapshot|restore|SimpleText running' {log} | head -20")
    d.note("SimpleText log (cold):\n" + st)
    m = gestalt.search(st)
    d.step("startup line says " + want_line, want_line in st)
    d.step(f"SimpleText Mac Gestalt fpu {want_fpu}", bool(cold) and m and m.group(2) == want_fpu)
    time.sleep(30)
    d.screen("simpletext-cold")
    d.note("launch output: " + d.sh("cat /tmp/launch"))
    d.note("prepare state: " + d.sh("cat /run/macbox/prepare-501 2>/dev/null; ls -la /var/lib/macbox/apps/mac/snap/ 2>/dev/null"))
    d.note("dmesg fpu: " + d.sh("dmesg | grep -i 'fpu' | tail -5"))
    d.note("processes: " + d.sh("ps | grep -c '[m]acbox '"))
    ok = all(r for _, r in d.results)
    d.sh("cp /var/log/macbox*.log /tmp/ 2>/dev/null; ls /var/log")
    for f in d.sh("ls /var/log/macbox*.log").split():
        with open(os.path.join(d.out, os.path.basename(f)), "w") as fh:
            fh.write(d.sh(f"cat {f}", 60))
    d.serial().sendall(b"poweroff\n")
    try:
        d.qemu.wait(timeout=90)
    except Exception:
        pass
finally:
    d.finish()
print("PASS" if ok else "FAIL", d.results)
sys.exit(0 if ok else 1)

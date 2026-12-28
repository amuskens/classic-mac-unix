#!/usr/bin/env python3
"""Test the PCI passthrough driver and QEMU device in QEMU's Power Mac.

usage: test-pci-pt.py VMLINUX [BZIMAGE QEMU-PPC]

VMLINUX is a PowerPC kernel with platform/powerpc/pci-pt/kernel.patch,
CONFIG_PCI_PASSTHROUGH_NOIOMMU and CONFIG_PROC_PAGE_MONITOR. Needs
powerpc-linux-gnu-gcc and qemu-system-ppc. The four boots run together.

With BZIMAGE and QEMU-PPC it goes on to the QEMU device, copland-pci-pt.
An x86 Linux with the same driver stands in for the G4 host. It runs
QEMU-PPC, whose Power Mac guest tests the cards again. BZIMAGE is that x86
kernel. QEMU-PPC is a static x86 qemu-system-ppc 7.2 with the device. If
VMLINUX has the e1000 and 8139too drivers, they are tried on the cards too.
Needs qemu-system-x86_64 and a static busybox.
"""
import concurrent.futures
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent.parent
ONE = ["-device", "e1000,addr=0x10,mac=52:54:00:12:34:57", "-device", "rtl8139,addr=0x12,mac=52:54:00:12:34:56"]
# Slot 0x11 would share the USB controller's line. Lines repeat every four slots on mac99.
TWO = ["-device", "e1000,addr=0x10", "-device", "e1000,addr=0x14"]
CASES = [
    ("masked at the card", ONE, "line=0"),
    ("masked at the line", ONE, "line=1 pci_pt.exclusive=1"),
    ("two cards on one line", TWO, "twins=1 line=0"),
    ("two cards, line masking", TWO, "twins=1 line=1 pci_pt.exclusive=1"),
]


def cpio(name, data, mode, rdev=(0, 0)):
    head = [0, mode, 0, 0, 1, 0, len(data), 0, 0, *rdev, len(name) + 1, 0]
    out = b"070701" + b"".join(b"%08x" % n for n in head) + name.encode() + b"\0"
    out += b"\0" * (-len(out) % 4) + data
    return out + b"\0" * (-len(out) % 4)


OUTER_INIT = """#!/bin/busybox sh
/bin/busybox --install -s /bin
export PATH=/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
dmesg | grep pci-pt
/bin/qemu-ppc -L /fw -M mac99,via=pmu -cpu G4 -m 128 -kernel /vmlinux -initrd /inner \\
    -nic none -display none -serial stdio -monitor none -no-reboot \\
    -device copland-pci-pt,host=0000:00:10.0,addr=0x10,log=/tmp/e1000 \\
    -device copland-pci-pt,host=0000:00:12.0,addr=0x12,log=/tmp/rtl8139 \\
    -append "console=ttyS0,38400 guest=1 line=0 $inner" </dev/null 2>&1
echo "qemu exit $?"
for card in e1000 rtl8139; do echo "LOG $card $(wc -l </tmp/$card)"; head -40 /tmp/$card; done
grep -h -m1 'bus mastering on' /tmp/e1000
for d in 10 12; do echo "HOST $d $(od -An -tx1 -j4 -N1 /sys/bus/pci/devices/0000:00:$d.0/config)"; done
poweroff -f
"""


def run(cmd, limit):
    try:
        r = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=limit)
        return r.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired as e:
        return (e.stdout or b"").decode(errors="replace") + "\nTIMEOUT\n"


def nested(tmp, vmlinux, initrd, bzimage, qemu):
    """The guest's test, and Linux's own drivers in the guest, side by side."""
    # Linux does not start on mac99 without a video card, so pack its ROM too.
    share = [pathlib.Path("/usr/share") / d for d in ("qemu", "seabios", "openbios")]
    firmware = {f"fw/{n}": next(p / n for p in share if (p / n).exists()).read_bytes()
                for n in ("openbios-ppc", "vgabios-stdvga.bin")}
    files = {"init": OUTER_INIT.encode(), "bin/busybox": pathlib.Path(shutil.which("busybox")).read_bytes(),
             "bin/qemu-ppc": pathlib.Path(qemu).read_bytes(), "vmlinux": pathlib.Path(vmlinux).read_bytes(),
             "inner": pathlib.Path(initrd).read_bytes(),
             **firmware}
    data = b"".join(cpio(d, b"", 0o40755) for d in ("bin", "dev", "proc", "sys", "tmp", "fw"))
    data += cpio("dev/console", b"", 0o20600, (5, 1))
    data += b"".join(cpio(n, d, 0o100755) for n, d in files.items()) + cpio("TRAILER!!!", b"", 0)
    outer = f"{tmp}/outer"
    pathlib.Path(outer).write_bytes(data)

    def go(inner):
        return run(["qemu-system-x86_64", "-M", "pc", "-cpu", "max", "-m", "1024", "-smp", "2",
                    "-kernel", bzimage, "-initrd", outer, "-nic", "none", "-display", "none",
                    "-serial", "stdio", "-monitor", "none", "-no-reboot", *ONE, "-append",
                    f"console=ttyS0 quiet loglevel=4 pci_pt=8086:100e,10ec:8139 \"inner={inner}\""], 60)

    with concurrent.futures.ThreadPoolExecutor() as pool:
        own, linux = pool.map(go, ["pci_pt=8086:100e,10ec:8139", ""])
    # The card's own command register: memory and I/O on, bus master off.
    # That only counts if the guest tried.
    off = "guest turned bus mastering on" in own and all(f"HOST {d}  {v}" in own for d, v in (("10", "03"), ("12", "03")))
    results = [("guest test", "PCI-PT PASS" in own, own),
               ("host's bus master bit stayed off", off, own)]
    if "e1000: Intel" in linux:
        mac = "52:54:00:12:34:5"
        results.append(("guest's own e1000 and 8139too drivers find the cards",
                        linux.lower().count(mac) >= 2, linux))
    return results


def boot(vmlinux, initrd, devices, args):
    cmd = ["qemu-system-ppc", "-M", "mac99,via=pmu", "-cpu", "G4", "-m", "128",
           "-kernel", vmlinux, "-initrd", initrd, "-nic", "none", "-display", "none",
           "-serial", "stdio", "-monitor", "none", "-no-reboot", *devices,
           "-append", f"console=ttyS0,38400 pci_pt=8086:100e,10ec:8139 {args}"]
    return run(cmd, 120)


def main():
    if len(sys.argv) not in (2, 4):
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory() as tmp:
        init, initrd = f"{tmp}/init", f"{tmp}/initrd"
        subprocess.run(["powerpc-linux-gnu-gcc", "-Wall", "-Wextra", "-O2", "-static",
                        "-D_FILE_OFFSET_BITS=64", "-D_GNU_SOURCE", "-o", init,
                        HERE / "platform/powerpc/pci-pt/test.c"], check=True)
        pathlib.Path(initrd).write_bytes(
            cpio("dev", b"", 0o40755) + cpio("proc", b"", 0o40755) + cpio("sys", b"", 0o40755)
            + cpio("dev/console", b"", 0o20600, (5, 1))
            + cpio("init", pathlib.Path(init).read_bytes(), 0o100755) + cpio("TRAILER!!!", b"", 0))
        with concurrent.futures.ThreadPoolExecutor() as pool:
            logs = list(pool.map(lambda c: boot(sys.argv[1], initrd, *c[1:]), CASES))
        deeper = nested(tmp, sys.argv[1], initrd, *sys.argv[2:]) if len(sys.argv) == 4 else []
    bad = 0
    for (name, *_), log in zip(CASES, logs):
        passed = "PCI-PT PASS" in log and "BUG:" not in log and "WARNING:" not in log
        bad += not passed
        print(f"== {name}: {'pass' if passed else 'FAIL'}")
        lines = log.splitlines()
        shown = [l for l in lines if l.startswith(("ok ", "FAIL", "    ")) or "pci-pt" in l]
        print("\n".join(shown if passed else lines[-60:]))
    for i, (name, passed, log) in enumerate(deeper):
        bad += not passed
        print(f"== passed through: {name}: {'pass' if passed else 'FAIL'}")
        if not passed or i == 0:
            print("\n".join(log.splitlines()[-170:]))
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())

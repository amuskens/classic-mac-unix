#!/usr/bin/env python3
"""Test the PCI passthrough driver in QEMU's Power Mac.

usage: test-pci-pt.py VMLINUX

VMLINUX is a PowerPC kernel with platform/powerpc/pci-pt.patch,
CONFIG_PCI_PASSTHROUGH_NOIOMMU and CONFIG_PROC_PAGE_MONITOR. Needs
powerpc-linux-gnu-gcc and qemu-system-ppc. The four boots run together.
"""
import concurrent.futures
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent.parent
ONE = ["-device", "e1000,addr=0x10", "-device", "rtl8139,addr=0x12,mac=52:54:00:12:34:56"]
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


def boot(vmlinux, initrd, devices, args):
    cmd = ["qemu-system-ppc", "-M", "mac99,via=pmu", "-cpu", "G4", "-m", "128",
           "-kernel", vmlinux, "-initrd", initrd, "-nic", "none", "-display", "none",
           "-serial", "stdio", "-monitor", "none", "-no-reboot", *devices,
           "-append", f"console=ttyS0,38400 pci_pt=8086:100e,10ec:8139 {args}"]
    try:
        r = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=120)
        return r.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired as e:
        return (e.stdout or b"").decode(errors="replace") + "\nTIMEOUT\n"


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory() as tmp:
        init, initrd = f"{tmp}/init", f"{tmp}/initrd"
        subprocess.run(["powerpc-linux-gnu-gcc", "-Wall", "-Wextra", "-O2", "-static",
                        "-D_FILE_OFFSET_BITS=64", "-D_GNU_SOURCE", "-o", init,
                        HERE / "platform/powerpc/pci-pt-test.c"], check=True)
        pathlib.Path(initrd).write_bytes(
            cpio("dev", b"", 0o40755) + cpio("proc", b"", 0o40755) + cpio("sys", b"", 0o40755)
            + cpio("dev/console", b"", 0o20600, (5, 1))
            + cpio("init", pathlib.Path(init).read_bytes(), 0o100755) + cpio("TRAILER!!!", b"", 0))
        with concurrent.futures.ThreadPoolExecutor() as pool:
            logs = list(pool.map(lambda c: boot(sys.argv[1], initrd, *c[1:]), CASES))
    bad = 0
    for (name, *_), log in zip(CASES, logs):
        passed = "PCI-PT PASS" in log and "BUG:" not in log and "WARNING:" not in log
        bad += not passed
        print(f"== {name}: {'pass' if passed else 'FAIL'}")
        lines = log.splitlines()
        shown = [l for l in lines if l.startswith(("ok ", "FAIL", "    ")) or "pci-pt" in l]
        print("\n".join(shown if passed else lines[-60:]))
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Test platform/powerpc/pci-report against made-up PCI devices.

The IDs and values are invented. They do not describe any real card.
"""
import os
import pathlib
import struct
import subprocess
import sys
import tempfile

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "platform/powerpc/pci-report"
SHELL = os.environ.get("TEST_SHELL", "sh").split()


def config(vendor, device, command=0, status=0, header=0, pin=0, cap=0, length=256):
    data = bytearray(256)
    struct.pack_into("<HHHH", data, 0, vendor, device, command, status)
    data[8:12] = bytes([2, 0, 0x80, 4])
    data[14] = header
    struct.pack_into("<HH", data, 44, 0x1234, 0x5678)
    data[52] = cap
    data[61] = pin
    data[0x40:0x42] = bytes([1, 0x50])
    data[0x50:0x52] = bytes([5, 0])
    return bytes(data[:length])


def add(root, slot, data, irq=0, resources=(), driver=None):
    d = root / "sys/bus/pci/devices" / slot
    d.mkdir(parents=True)
    (d / "config").write_bytes(data)
    (d / "irq").write_text(f"{irq}\n")
    rows = list(resources) + [(0, 0, 0)] * (7 - len(resources))
    (d / "resource").write_text("".join("0x%016x 0x%016x 0x%016x\n" % r for r in rows))
    if driver:
        target = root / "sys/bus/pci/drivers" / driver
        target.mkdir(parents=True, exist_ok=True)
        (d / "driver").symlink_to(target)


def run(root, *args):
    env = dict(os.environ, PCI_REPORT_ROOT=str(root))
    return subprocess.run([*SHELL, str(SCRIPT), *args], env=env, text=True, capture_output=True)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp)
        (root / "proc").mkdir()
        (root / "proc/interrupts").write_text("52: 7 usb\n")
        mem = (0x80000000, 0x8000FFFF, 0x200)
        port = (0x1000, 0x10FF, 0x101)
        rom = (0x80100000, 0x8010FFFF, 0x7200)
        add(root, "0001:10:12.0", config(0xAAAA, 0x0001, 6, 0, pin=1), 52, [mem])
        add(root, "0001:10:13.0", config(0xAAAA, 0x0002, 2, 0x10, pin=1, cap=0x40), 53,
            [mem, port] + [(0, 0, 0)] * 4 + [rom])
        add(root, "0001:10:14.0", config(0xAAAA, 0x0003, 2, 0x10, pin=1, cap=0x40, length=64), 54, [mem])
        add(root, "0001:10:18.0", config(0x106B, 0x0019, 6, pin=1), 52, [mem], "ohci-pci")
        add(root, "0001:10:0d.0", config(0xBBBB, 0x0004, header=1))

        def one(slot):
            r = run(root, slot)
            assert r.returncode == 0 and not r.stderr, r.stderr
            return r.stdout

        checks = [
            ("0001:10:12.0", ["aaaa:0001 class 048000 revision 02", "subsystem: 1234:5678",
                              "command 0006: memory bus-master", "BAR0: memory at 0x80000000, 65536 bytes",
                              "SHARED with 0001:10:18.0", "legacy interrupt only", "candidate"], ["I/O"]),
            ("0001:10:13.0", ["BAR1: I/O at 0x1000, 256 bytes", "ROM: expansion ROM at 0x80100000, 65536 bytes",
                              "power@40 MSI@50 (MSI: yes)", "    f0: 00"], ["SHARED", "bus-master"]),
            ("0001:10:14.0", ["run this as root"], ["MSI: yes", "    40:"]),
            ("0001:10:18.0", ["driver: ohci-pci"], ["candidate"]),
            ("0001:10:0d.0", ["bridge (header type 1)"], ["candidate", "BAR"]),
        ]
        for slot, present, absent in checks:
            text = one(slot)
            for s in present:
                assert s in text, f"{slot}: missing {s!r}\n{text}"
            for s in absent:
                assert s not in text, f"{slot}: unexpected {s!r}\n{text}"
        everything = run(root)
        assert everything.returncode == 0 and not everything.stderr, everything.stderr
        assert everything.stdout.count(" class ") == 5 and "52: 7 usb" in everything.stdout
        assert run(root, "0009:00:00.0").returncode == 1
    print("pci-report: ok")


if __name__ == "__main__":
    sys.exit(main())

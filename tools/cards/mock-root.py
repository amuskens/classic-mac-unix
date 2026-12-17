#!/usr/bin/env python3
"""Build a fake /proc, /sys and dmesg for testing rootfs/usr/bin/nubus-report
without a Mac: an IIcx with an Apple 8*24 (main screen, slot 9), an unknown
24-bit card (slot A, stands in for the user's "TrueColor 24") and an Apple
Ethernet NB Twisted-Pair (slot B, no Linux driver); or (--q610) a Quadra 610
whose main screen is a "Generic NuBus" card in slot E at 8 bpp. --pt binds
the slot B card to a passthrough driver ("nubus-pt").

  tools/cards/mock-root.py DIR [--q610] [--pt]
  NUBUS_REPORT_ROOT=DIR NUBUS_REPORT_DMESG=DIR/dmesg sh rootfs/usr/bin/nubus-report --full
  (any BusyBox sh works, e.g. docker run --rm -v $PWD:/src -v DIR:DIR busybox:musl sh ...)
All names, vendors and part numbers here are invented test data."""
import os, struct, sys

root = sys.argv[1]
q610 = "--q610" in sys.argv

def w(path, data, mode="w"):
    p = os.path.join(root, path.lstrip("/"))
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb" if isinstance(data, bytes) else "w") as f:
        f.write(data)

def ids(cat, typ, sw, hw):
    return struct.pack(">4H", cat, typ, sw, hw)

if q610:
    cards = [("e", "Test Generic 8-bit Card", [(0x80, ids(3, 1, 1, 0x13B), "Display_Video_Test")], None, None)]
    model, fb, bpp, fbaddr = "Apple Macintosh Centris 610", "Generic NuBus", 8, "fe000000"
    dm = ["macfb: framebuffer at 0xfe000000, mapped to 0x1234, size 300k",
          "macfb: frame buffer is on the card in slot E (Test Generic 8-bit Card)",
          "macfb: no palette (CLUT) driver for Generic NuBus video: at 8 bpp the colours ...",
          "fb0: Generic NuBus frame buffer device"]
else:
    cards = [
        ("9", "Macintosh Display Card 8*24", [(0x80, ids(3, 1, 1, 0x19), "Display_Video_Apple_MDC")], None, None),
        ("a", "TrueColor 24 (mock)", [(0x80, ids(3, 1, 0x1A5, 0x7777), "Display_Video_Mock_TC24")],
         {1: "Mock Vendor Inc.", 2: "SN0001", 3: "1.2", 4: "TC24-NB", 5: "1990"}, None),
        ("b", "Apple Ethernet NB Twisted-Pair", [(0x80, ids(4, 1, 0, 0x118), "Network_Ethernet_Apple_SONIC_NB")], None, None),
    ]
    model, fb, bpp, fbaddr = "Apple Macintosh IIcx", "Mac Disp. Card", 8, "f9000a00"
    dm = ["NuBus: Scanning NuBus slots.", "macfb: framebuffer at 0xf9000a00, mapped to 0x1234, size 300k",
          "fb0: Mac Disp. Card frame buffer device"]

w("/proc/hardware", f"CPU:\t\t68030\nMMU:\t\t68030\nFPU:\t\t68882\nModel:\t\t{model}\nSystem Memory:\t20480K\n")
w("/proc/cmdline", "console=ttyS0 nubus.populate_procfs=1\n")
w("/proc/cpuinfo", "CPU:\t\t68030\n")
w("/proc/fb", f"0 {fb}\n")
w("/sys/class/graphics/fb0/bits_per_pixel", f"{bpp}\n")
w("/sys/class/graphics/fb0/virtual_size", "640,480\n")
w("/proc/nubus", "".join(f"Slot {s.upper()}: {n}\n" for s, n, *_ in cards))
dev = ""
for s, name, funcs, vend, drv in cards:
    w(f"/proc/bus/nubus/{s}/1/1", ids(1, 0, 0, 0))
    w(f"/proc/bus/nubus/{s}/1/2", name.encode() + b"\0")
    w(f"/proc/bus/nubus/{s}/1/20", b"\x00\x12\x34")
    if vend:
        for k, v in vend.items():
            w(f"/proc/bus/nubus/{s}/1/24/{k}", v.encode() + b"\0")
    for rid, t, fname in funcs:
        w(f"/proc/bus/nubus/{s}/{rid:x}/1", t)
        w(f"/proc/bus/nubus/{s}/{rid:x}/2", fname.encode() + b"\0")
        c, ty, sw, hw = struct.unpack(">4H", t)
        dev += f"{s}\t{c:04x} {ty:04x} {sw:04x} {hw:04x}\tf{s}000000\n"
    os.makedirs(os.path.join(root, f"sys/bus/nubus/devices/slot.{s.upper()}"), exist_ok=True)
w("/proc/bus/nubus/devices", dev)
if "--pt" in sys.argv and not q610:
    os.makedirs(os.path.join(root, "sys/bus/nubus/drivers/nubus-pt"), exist_ok=True)
    os.symlink("../../drivers/nubus-pt", os.path.join(root, "sys/bus/nubus/devices/slot.B/driver"))
w("/dmesg", "\n".join("[    1.000000] " + l for l in dm) + "\n")

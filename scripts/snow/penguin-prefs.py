#!/usr/bin/env python3 -I
"""Show or edit a saved "Penguin Prefs" file (MacBinary).

  penguin-prefs.py IN.macbin                              print the settings
  penguin-prefs.py IN.macbin OUT.macbin [--cmdline 'console=ttyS0 ...'] [--no-ramdisk]

Penguin 19 keeps its settings as tagged records in the data fork (prefs.c:
'jim\\xa6' magic, format version, then records of 4-byte length + 4-byte tag
+ body). read_prefs() reads these after the old 'jim\\xa6' 128 resource, so
they win. Records used here:
  Cmdl  the kernel command line, a fixed 256-byte C string
  Rb01  ramdisk bits; bit 31 = "Ram Disk" checkbox (the alias to the file
        itself is resource 'alis' 129 and stays)
Record sizes never change, so the MacBinary header (and its CRC) stays valid.
"""
import argparse
import struct
import sys

ap = argparse.ArgumentParser()
ap.add_argument("src")
ap.add_argument("dst", nargs="?")
ap.add_argument("--cmdline")
ap.add_argument("--no-ramdisk", action="store_true")
a = ap.parse_args()

buf = bytearray(open(a.src, "rb").read())
dlen = struct.unpack(">I", buf[83:87])[0]
if buf[128:132] != b"jim\xa6":
    sys.exit("not a Penguin prefs file")
recs = {}
pos = 8
while pos + 8 <= dlen:
    ln = struct.unpack(">I", buf[128 + pos:132 + pos])[0]
    tag = bytes(buf[132 + pos:136 + pos]).decode("mac_roman")
    recs[tag] = (128 + pos + 8, ln)
    pos += 8 + ln

off, ln = recs["Cmdl"]
cur = bytes(buf[off:off + ln]).split(b"\0")[0].decode("mac_roman")
roff, _ = recs["Rb01"]
ramdisk = bool(buf[roff] & 0x80)
if not a.dst:
    print(f"cmdline: {cur}\nramdisk: {'on' if ramdisk else 'off'}")
    sys.exit(0)
if a.cmdline is not None:
    new = a.cmdline.encode("mac_roman")
    if len(new) >= ln:
        sys.exit(f"command line too long ({len(new)} >= {ln})")
    buf[off:off + ln] = new + b"\0" * (ln - len(new))
if a.no_ramdisk:
    buf[roff] &= 0x7F
open(a.dst, "wb").write(buf)

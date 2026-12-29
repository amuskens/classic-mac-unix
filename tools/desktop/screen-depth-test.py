#!/usr/bin/env python3
"""Displays > Screen in QEMU q800, with a synthetic ColorBoard 264 ROM.

    python3 tools/desktop/screen-depth-test.py [--out out/screen-depth-test]
        [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]

QEMU's DAFB sits in slot 9; -global nubus-macfb.romfile gives it a made-up
declaration ROM (tools/cards/mkdeclrom.py) that says DrHW 0x13B, board ID
0x0026 and video modes 0x80-0x83 (1, 2, 4, 8 bpp) and 0x84 (32 bpp) at
800x600 (QEMU has no 1024x768). A test PRAM holds slot 9's record at 0x46 with mode 0x83 in its
first vendor byte (0x48). video=macfb:depthtest lets kernel patch 0222 change
depth although QEMU's frame buffer starts 0xe00 into the slot.

The ROM is padded to 128 KB, so that QEMU maps it from slot +0xFE0000 and
the ColorBoard's register writes (+0xFF6004, +0xFF7000) land in ROM, where
QEMU drops them, instead of a bus error. QEMU's DAFB goes on scanning 8
bits a pixel after Linux switched to 4, so the screenshots after a depth
change are scrambled on purpose. Checked are the kernel's and desk's side:

  1. macfb picks the ColorBoard 264 palette and depth code, no oops
  2. Displays lists Black & White, 4 Grays, 16 Colors, 256 Colors and
     Millions (after restart); desk.log finds the PRAM byte at 0x48
  3. choosing 16 Colors: fb0 reports 4 bpp, desk logs 8 -> 4 bpp, keeps
     running, and PRAM 0x48 holds 0x82 (Mac OS would start in 16 colours)
  4. choosing Millions (after restart): fb0 stays at 4 bpp, PRAM 0x48 holds
     0x84, the panel offers Restart
  5. back to 256 Colors: fb0 at 8 bpp, PRAM 0x48 holds 0x83 again

A QEMU run says nothing about a real ColorBoard 264 or a real 68030 Mac.
"""
import argparse
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "appmacs"))
from deskqemu import Desk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/screen-depth-test")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--keep", action="store_true", help="leave QEMU running at the end (debugging)")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
rom = os.path.abspath(os.path.join(a.out, "synthetic-264.rom"))
subprocess.run([sys.executable, os.path.join(ROOT, "tools/cards/mkdeclrom.py"), rom, "--drhw", "13b",
                "--board", "ColorBoard 264 (synthetic)", "--boardid", "26", "--pram", "0000830000",
                "--modes", "1:1024,2:1024,4:1024,8:1024,32:4096", "--size", "800x600", "--rom-size", "131072"], check=True)
pram = bytearray(256)
pram[12:16] = b"NuMc"
pram[0x78:0x7c] = b"\xff\xff\xff\xdf"
pram[0x46:0x4e] = bytes([0x00, 0x26, 0x83, 0, 0, 0, 0, 0])

# The Displays window: desk centres it, 312 wide, at y 40 (server.c)
WX, WY = (800 - 312) // 2, 40
fails = []


def step(name, ok, detail=""):
    d.step(name, ok, detail)
    if not ok:
        fails.append(name)


def pram_byte(off):
    out = d.sh(f"dd if=/dev/nvram bs=1 skip={off} count=1 2>/dev/null | od -An -tx1").strip()
    return int(out, 16) if out else -1


def fb_bpp():
    return d.sh("cat /sys/class/graphics/fb0/bits_per_pixel").strip()


def choose(item, title_dy=0):
    """Pick ITEM (0-based) from the Screen popup (its rect: 15, 28, 200, 24)"""
    x, y = WX + 15 + 60, WY + title_dy + 28 + 12
    d.ptr_to(x, y)
    d.press()
    time.sleep(0.5)
    d.screen(f"popup-{item}")
    # the menu opens below the popup, rows of 20 (desk's UI_POPUP)
    d.ptr_to(x, WY + 63 + item * 20)
    time.sleep(0.3)
    d.release()
    time.sleep(2)


d = Desk(a.out, [], geometry="800x600x8", ram=128, kernel=a.kernel, initrd=a.initrd,
         append="desktop rootshell nodhcp video=macfb:depthtest", pram=bytes(pram),
         ethernet="user,restrict=on,model=dp83932", qemu_args=["-global", f"nubus-macfb.romfile={rom}"])
try:
    step("boot", bool(d.wait_for(lambda: "rcS: done" in d.log_text(), 300, 2)))
    d.serial().sendall(b"\n")
    time.sleep(2)
    k = d.sh("dmesg | grep -iE 'macfb|oops|bug:|unable to handle'")
    d.note("dmesg:\n" + k)
    step("macfb: ColorBoard 264 palette", "ColorBoard 264 palette through the Bt473" in k)
    step("macfb: depth changes on (depthtest)", "the depth can change between 1, 2, 4 and 8 bpp" in k)
    step("no oops", not any(w in k.lower() for w in ("oops", "bug:", "unable to handle")))
    step("fb0 at 8 bpp", fb_bpp() == "8")
    step("fb0 is named ColorBoard 264", "ColorBoard 264" in d.sh("cat /sys/class/graphics/fb0/name"))
    # patch 0221: root reads the declaration ROM; it must match the file
    want = subprocess.run(["shasum", rom], capture_output=True, text=True).stdout.split()[0]
    got = d.sh("sha1sum /sys/bus/nubus/devices/slot.9/rom")
    step("slot.9/rom reads back the synthetic ROM", want in got, got.strip())
    r = d.sh("nubus-report --rom /tmp/romdump 2>&1; ls /tmp/romdump")
    d.note("nubus-report --rom:\n" + r)
    step("nubus-report --rom copies slot 9 and PRAM", "slot-9.rom" in r and "xpram.bin" in r)
    step("desk up", bool(d.wait_for(lambda: "socket" in d.sh("ls /run/desk"), 120, 2)))
    time.sleep(10)
    d.ptr_home()
    d.point_to_panel("Displays")
    time.sleep(1)
    d.release()
    time.sleep(3)
    d.screen("displays")
    log = d.desk_log()
    step("desk finds the PRAM byte", "screen: slot 9: mode 0x83 (8 bpp) in PRAM at 0x48; 5 modes in the ROM" in log,
         "\n".join(l for l in log.splitlines() if "screen:" in l))
    step("desk sees three other depths now", "screen: 8 bpp; 3 other depths now, the ROM's modes at the next start" in log)
    choose.current = 3
    choose(2)
    d.screen("after-16")
    log = d.desk_log()
    step("16 Colors: fb0 at 4 bpp", fb_bpp() == "4", fb_bpp())
    step("16 Colors: desk logged 8 -> 4 bpp", "screen: 8 -> 4 bpp" in log)
    step("16 Colors: PRAM 0x48 holds 0x82", pram_byte(0x48) == 0x82, hex(pram_byte(0x48)))
    step("desk still running", "desk" in d.sh("pidof desk && echo desk"))
    choose.current = 2
    choose(4)
    d.screen("after-millions")
    step("Millions: fb0 stays at 4 bpp", fb_bpp() == "4")
    step("Millions: PRAM 0x48 holds 0x84", pram_byte(0x48) == 0x84, hex(pram_byte(0x48)))
    choose.current = 4
    choose(3)
    d.screen("after-256")
    step("256 Colors: fb0 at 8 bpp", fb_bpp() == "8")
    step("256 Colors: PRAM 0x48 holds 0x83", pram_byte(0x48) == 0x83, hex(pram_byte(0x48)))
    d.note("desk.log screen lines:\n" + "\n".join(l for l in d.desk_log().splitlines() if "screen" in l))
finally:
    if not a.keep:
        d.finish()
print("all passed" if not fails else "FAILED: " + ", ".join(fails))
sys.exit(1 if fails else 0)

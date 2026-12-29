#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Host test of the ColorBoard 264 CLUT writer in kernel patch 0220.

    python3 tools/cards/rops264-clut-test.py [PATCH]

Takes rops264_load() and rops264_setpalette() out of the patch as they
are, compiles them on the host against a stand-in for nubus_writeb() that
records each write, and checks:

  - the address register is the byte at slot + 0xFF7000 and the data
    register the byte at slot + 0xFF7004: the first byte of each long
    word, the most significant byte lane (D31-D24) that MAME's model reads;
  - every palette load is one address write and then red, green, blue;
  - at 1, 2, 4 and 8 bpp, loading pixel value v fills its whole group of
    2^(8 - bpp) Bt473 entries, so that both readings of the low index bits
    (MAME's v << (8 - bpp), its notes' 0x3F/0x7F/0xBF/0xFF) get the colour;
  - a whole palette is 256 entries at every depth and leaves no entry
    unwritten or written twice.

A model of the Bt473 (address auto-increment after blue) replays the
writes, as MAME and the Brooktree data sheet describe the chip.
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
patch = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    ROOT, "patches/kernel/0220-fbdev-macfb-load-the-colour-table-of-the-RasterOps-ColorBoard-264.patch")

# the new side of each hunk: its context and added lines, in file order
new_side = []
for l in open(patch).read().splitlines():
    if l.startswith("@@"):
        new_side.append("")
    elif new_side and (l.startswith(" ") or (l.startswith("+") and not l.startswith("+++"))):
        new_side.append(l[1:])
text = "\n".join(new_side)
regs = re.search(r"struct rops264_cmap_regs \{.*?\n\};", text, re.S)
funcs = re.search(r"static void rops264_load\(.*?\nstatic int rops264_setpalette\(.*?\n\}\n", text + "\n", re.S)
if not regs or not funcs:
    sys.exit(f"{patch}: rops264_cmap_regs, rops264_load or rops264_setpalette not found")

shim = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned char slot[0x1000000];
static void *slot_addr = slot;
static long writes[4096][2];
static int nwrites;
static void nubus_writeb(unsigned v, volatile void *p)
{
	writes[nwrites][0] = (unsigned char *)p - slot;
	writes[nwrites][1] = v & 0xff;
	nwrites++;
}
#define nop() do { } while (0)
#define local_irq_save(f) ((void)(f = 0))
#define local_irq_restore(f) ((void)(f))
struct fb_var_screeninfo { unsigned bits_per_pixel; };
struct fb_info { struct fb_var_screeninfo var; };
"""
main = r"""
int main(int argc, char **argv)
{
	struct fb_info info;
	info.var.bits_per_pixel = atoi(argv[1]);
	/* one line per loaded pixel value: "v r g b" */
	unsigned v, r, g, b;
	while (scanf("%u %u %u %u", &v, &r, &g, &b) == 4) {
		nwrites = 0;
		rops264_setpalette(v, r, g, b, &info);
		printf("load %u", v);
		for (int i = 0; i < nwrites; i++)
			printf(" %lx:%lx", writes[i][0], writes[i][1]);
		printf("\n");
	}
	return 0;
}
"""
fails = 0
def check(name, ok, detail=""):
    global fails
    fails += not ok
    print(f"{'PASS' if ok else 'FAIL'}: {name}{' - ' + detail if detail and not ok else ''}")

with tempfile.TemporaryDirectory() as d:
    src, exe = os.path.join(d, "t.c"), os.path.join(d, "t")
    open(src, "w").write(shim + regs.group(0) + "\n" + funcs.group(0) + main)
    subprocess.run(["cc", "-std=gnu99", "-Wall", "-Werror", "-Wno-unused-function", "-o", exe, src], check=True)

    ADDR, DATA = 0xFF7000, 0xFF7004
    check("address register is the first byte of the long word at +0xFF7000", ADDR % 4 == 0)
    for bpp in (1, 2, 4, 8):
        n = 1 << bpp
        colours = [((v * 37) & 255, (v * 91 + 7) & 255, (255 - v * 13) & 255) for v in range(n)]
        inp = "".join(f"{v} {r} {g} {b}\n" for v, (r, g, b) in enumerate(colours))
        out = subprocess.run([exe, str(bpp)], input=inp, capture_output=True, text=True, check=True).stdout
        dac = [None] * 256
        count = [0] * 256
        lanes_ok = order_ok = True
        group = 1 << (8 - bpp)
        for line in out.splitlines():
            f = line.split()
            v = int(f[1])
            w = [tuple(int(x, 16) for x in t.split(":")) for t in f[2:]]
            if not w or w[0][0] != ADDR or any(a != DATA for a, _ in w[1:]):
                lanes_ok = False
                continue
            if len(w) != 1 + 3 * group or w[0][1] != v << (8 - bpp):
                order_ok = False
            # Bt473: address, then red, green, blue; the address counts on after blue
            ptr, k = w[0][1], 0
            for _, val in w[1:]:
                if k == 0:
                    rgb = [val]
                else:
                    rgb.append(val)
                k += 1
                if k == 3:
                    dac[ptr & 255] = tuple(rgb)
                    count[ptr & 255] += 1
                    ptr += 1
                    k = 0
        check(f"{bpp} bpp: only +0xFF7000 (address) and +0xFF7004 (data) written", lanes_ok)
        check(f"{bpp} bpp: one address write, then {group} red/green/blue entries per value", order_ok)
        check(f"{bpp} bpp: every one of the 256 entries written exactly once", count == [1] * 256,
              f"counts {sorted(set(count))}")
        mame = all(dac[v << (8 - bpp)] == colours[v] for v in range(n))
        notes = all(dac[(v << (8 - bpp)) | (0xFF >> bpp)] == colours[v] for v in range(n))
        check(f"{bpp} bpp: MAME's index (v << {8 - bpp}) shows the colour", mame)
        check(f"{bpp} bpp: the low-bits-set index (v << {8 - bpp} | 0x{0xFF >> bpp:02X}) shows it too", notes)
    for bpp in (1, 2, 4):
        out = subprocess.run([exe, str(bpp)], input=f"{1 << bpp} 1 2 3\n255 1 2 3\n", capture_output=True,
                             text=True, check=True).stdout.split("\n")
        check(f"{bpp} bpp: an index past the depth writes nothing", out[:2] == [f"load {1 << bpp}", "load 255"], repr(out))
print("all passed" if not fails else f"{fails} failed")
sys.exit(1 if fails else 0)

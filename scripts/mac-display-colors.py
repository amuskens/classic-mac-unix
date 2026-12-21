#!/usr/bin/env python3
"""Make Mac OS 7.5 start macbox's screen in colour (256 colours) instead of
256 grays, by writing the display setting into a Mac disk image, in place.

Where the setting lives: System 7.5's Display Manager keeps one 'scrn'
resource per display configuration in System Folder:Preferences:Display
Preferences, plus 'dmpg' 0, whose second long is the ID of the 'scrn' in use.
A 'scrn' holds the device's driver hardware ID ('B2' = Basilisk's video
driver), slot, base address, depth mode, gdFlags (0x0001 = colour device) and
its global rectangle. When no 'scrn' matches the screen, the Mac comes up in
grays; that is what system753.dsk does at macbox's 800x600 (its Basilisk
entry is for 640x480). Mac OS writes Display Preferences only when it shuts
down or restarts, and macbox is usually killed instead, so a change made in
the Monitors control panel does not survive.

This script reuses the disk's existing Basilisk 'scrn' entry (no allocation
or catalog changes, the fork keeps its size): it sets the rectangle to the
screen size, depth mode 0x80 (the screen's own depth in macbox's driver,
whatever that depth is; the lower depths it also offers are 0x81 and up,
docs/desktop.md "Lower screen depths"; the disk's own entry has 0x83, so
it never matched), the colour flag and the
base address, and points 'dmpg' at it. The values are those Mac OS 7.5.3
wrote after Monitors -> Colors at 800x600x8 under macbox. The entry keeps
its resource ID: Mac OS used 11477 for 800x600, but the ID turned out not
to matter. Verified under QEMU (next boot in colour, counted with
scripts/count-colours.py) at 800x600 and 640x480, the size the Quadra ROM
picks; 512x384 (LC II with a 12" monitor) cannot be tested in QEMU q800 and
is written the same way. The size must be the one macbox gets, i.e. the
framebuffer size Linux inherits from Mac OS (or the QEMU -g size).

Works on a raw HFS volume or a disk with an Apple partition map (first
Apple_HFS partition, or --partition N).

  scripts/mac-display-colors.py DISK              # show the 'scrn' entries
  scripts/mac-display-colors.py DISK --colors [--size 640x480]   # start in 256 colours
  scripts/mac-display-colors.py DISK --grays  [--size 640x480]   # start in 256 grays
"""
import argparse, struct, sys

ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
ap.add_argument("disk")
ap.add_argument("--colors", action="store_true", help="make the macbox screen start in colour")
ap.add_argument("--grays", action="store_true", help="make it start in grays (undoes --colors)")
ap.add_argument("--size", default="800x600", help="screen size WxH macbox will have (default 800x600, qemu-test.py's -g size)")
ap.add_argument("--partition", type=int, help="partition map entry number (1-based) of the HFS volume")
a = ap.parse_args()

MODE_8BIT = 0x80            # macbox's driver: the screen's own depth
FLAG_COLOR = 0x0001         # gdDevType

write = a.colors or a.grays
if a.colors and a.grays: sys.exit("mac-display-colors: --colors or --grays, not both")
f = open(a.disk, "r+b" if write else "rb")

def rd(off, n):
    f.seek(off); b = f.read(n)
    if len(b) != n: sys.exit(f"short read at {off:#x}")
    return b

def die(msg): sys.exit(f"mac-display-colors: {msg}")

# --- locate the HFS volume ---------------------------------------------------
base = 0
if rd(0, 2) == b"ER":
    blk = struct.unpack(">H", rd(2, 2))[0] or 512
    n = struct.unpack(">I", rd(blk + 4, 4))[0]
    found = None
    for i in range(1, n + 1):
        e = rd(i * blk, blk)
        if e[:2] != b"PM": break
        start = struct.unpack(">I", e[8:12])[0]
        ptype = e[48:80].split(b"\0")[0].decode("latin-1")
        if (a.partition == i) or (a.partition is None and ptype == "Apple_HFS" and found is None):
            found = (i, start, ptype)
    if not found: die("no Apple_HFS partition found")
    base = found[1] * blk
mdb = rd(base + 1024, 162)
if mdb[:2] != b"BD": die("not an HFS volume (no BD signature)")
alblksiz = struct.unpack(">I", mdb[0x14:0x18])[0]
alblst = struct.unpack(">H", mdb[0x1C:0x1E])[0]
blessed = struct.unpack(">I", mdb[0x5C:0x60])[0]
ct_ext = [struct.unpack(">HH", mdb[0x96 + 4 * i:0x9A + 4 * i]) for i in range(3)]

def ext_offset(exts, pos):
    for start, count in exts:
        span = count * alblksiz
        if pos < span:
            return base + alblst * 512 + start * alblksiz + pos
        pos -= span
    die("fork continues in the extents overflow file (not supported)")

def fork_read(exts, pos, n):
    out = b""
    while n:
        o = ext_offset(exts, pos)
        chunk = min(n, alblksiz - (pos % alblksiz))
        out += rd(o, chunk); pos += chunk; n -= chunk
    return out

def fork_write(exts, pos, data):
    while data:
        o = ext_offset(exts, pos)
        chunk = min(len(data), alblksiz - (pos % alblksiz))
        f.seek(o); f.write(data[:chunk]); pos += chunk; data = data[chunk:]

hdr = fork_read(ct_ext, 0, 512)
first_leaf = struct.unpack(">I", hdr[14 + 10:14 + 14])[0]
nodesize = struct.unpack(">H", hdr[14 + 18:14 + 20])[0]

def leaves():
    node = first_leaf
    while node:
        nd = fork_read(ct_ext, node * nodesize, nodesize)
        flink, _, ntype, _, nrecs = struct.unpack(">IIbbH", nd[:12])
        if ntype != -1: die(f"catalog node {node} is not a leaf")
        for r in range(nrecs):
            off = struct.unpack(">H", nd[nodesize - 2 * (r + 1):nodesize - 2 * r])[0]
            klen = nd[off]
            parid = struct.unpack(">I", nd[off + 2:off + 6])[0]
            name = nd[off + 7:off + 7 + nd[off + 6]]
            yield parid, name, nd[off + ((klen + 2) & ~1):]
        node = flink

def lookup(parid, name):
    name = name.encode("mac_roman").lower()
    for p, n, d in leaves():
        if p == parid and n.lower() == name: return d
    return None

if not blessed: die("volume has no blessed System Folder")
prefs = lookup(blessed, "Preferences")
if not prefs or prefs[0] != 1: die("no Preferences folder in the System Folder")
dp = lookup(struct.unpack(">I", prefs[6:10])[0], "Display Preferences")
if not dp or dp[0] != 2:
    die("no Display Preferences file (boot the disk once and change Monitors, then Restart)")
rlen = struct.unpack(">I", dp[36:40])[0]
rext = [struct.unpack(">HH", dp[86 + 4 * i:90 + 4 * i]) for i in range(3)]

# --- resource fork ----------------------------------------------------------
r = fork_read(rext, 0, rlen)
dofs, mofs = struct.unpack(">II", r[:8])
m = r[mofs:]
tl = struct.unpack(">H", m[24:26])[0]
ntypes = struct.unpack(">H", m[tl:tl + 2])[0] + 1
res = {}                                    # (type, id) -> (ref entry offset in fork, data offset)
for i in range(ntypes):
    t, cnt, rl = struct.unpack(">4sHH", m[tl + 2 + 8 * i:tl + 10 + 8 * i])
    for j in range(cnt + 1):
        eo = tl + rl + 12 * j
        e = m[eo:eo + 12]
        rid = struct.unpack(">h", e[:2])[0]
        res[(t, rid)] = (mofs + eo, dofs + (struct.unpack(">I", e[4:8])[0] & 0xFFFFFF))

def rdata(key):
    pos = res[key][1]
    n = struct.unpack(">I", r[pos:pos + 4])[0]
    return pos + 4, r[pos + 4:pos + 4 + n]

cur = None
if (b"dmpg", 0) in res:
    _, d = rdata((b"dmpg", 0))
    cur = struct.unpack(">h", d[6:8])[0]
basilisk = None
for (t, rid) in sorted(res):
    if t != b"scrn": continue
    _, d = rdata((t, rid))
    hw, slot, devbase, mode, mask, flags = struct.unpack(">HHIHHH", d[2:16])
    top, left, bottom, right = struct.unpack(">hhhh", d[20:28])
    name = d[d.find(b".Display"):].split(b"\0")[0].decode("latin-1") if b".Display" in d else "?"
    print(f"scrn {rid:6d}{' (in use)' if rid == cur else '         '} hw {hw:#06x} slot {slot} base {devbase:#010x} "
          f"mode {mode:#x} flags {flags:#06x} ({'colour' if flags & FLAG_COLOR else 'grays'}) "
          f"{right - left}x{bottom - top} {name}")
    if hw == 0x4232 and (basilisk is None or rid == cur):
        basilisk = rid
if not write:
    sys.exit(0)

try:
    w, h = (int(x) for x in a.size.lower().split("x"))
except ValueError:
    die(f"--size {a.size!r}: want WxH, e.g. 640x480")
if not (64 <= w <= 4096 and 64 <= h <= 4096): die(f"--size {w}x{h} out of range")
if (b"dmpg", 0) not in res: die("no 'dmpg' 0 resource")
if basilisk is None: die("no Basilisk ('B2') 'scrn' entry to reuse")

pos, d = rdata((b"scrn", basilisk))
d = bytearray(d)
struct.pack_into(">I", d, 6, 0xC1012E00)    # dCtlDevBase as Mac OS recorded it (not used for matching)
struct.pack_into(">H", d, 10, MODE_8BIT)
fl = struct.unpack(">H", d[14:16])[0]
struct.pack_into(">H", d, 14, fl | FLAG_COLOR if a.colors else fl & ~FLAG_COLOR)
struct.pack_into(">hhhh", d, 20, 0, 0, h, w)
d[43] = MODE_8BIT                           # depth mode in the Display Manager record
fork_write(rext, pos, bytes(d))
dpos, dd = rdata((b"dmpg", 0))
fork_write(rext, dpos + 6, struct.pack(">h", basilisk))
f.flush()
print(f"wrote scrn {basilisk} ({w}x{h}, 256 {'colours' if a.colors else 'grays'}) and pointed dmpg at it")

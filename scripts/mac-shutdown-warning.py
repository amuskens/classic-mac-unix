#!/usr/bin/env python3
"""Turn System 7.5's "This computer may not have been shut down properly"
warning off (or on) in a Mac disk image, in place.

The warning comes from General Controls 7.5.x (not from the HFS "volume
cleanly unmounted" bit). Its INIT installs .GCDriver, which at startup calls
FSpCreate on an invisible file "Shutdown Check"; a proper Shut Down deletes
that file again. If the file already exists (dupFNErr) AND bit 0x40 of the
General Controls flags is set, the dialog is shown. The flags are the 'Smrt'
resource, ID 0, in System Folder:Preferences:General Controls Prefs (0x40 when
the resource is missing). Clearing bit 0x40 is exactly what unchecking "Warn me
if computer was shut down improperly" in General Controls does.

This script walks the HFS catalog, finds that resource and rewrites the one
byte in place (no allocation changes, the volume stays consistent). It works
on a raw HFS volume or a disk with an Apple partition map (first Apple_HFS
partition, or --partition N).

  scripts/mac-shutdown-warning.py DISK            # show state
  scripts/mac-shutdown-warning.py DISK --off      # never show the warning
  scripts/mac-shutdown-warning.py DISK --on       # restore Apple's default
"""
import argparse, struct, sys

ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
ap.add_argument("disk")
g = ap.add_mutually_exclusive_group()
g.add_argument("--off", action="store_true", help="disable the warning")
g.add_argument("--on", action="store_true", help="enable the warning")
ap.add_argument("--partition", type=int, help="partition map entry number (1-based) of the HFS volume")
a = ap.parse_args()

WARN = 0x40
f = open(a.disk, "r+b" if (a.off or a.on) else "rb")

def rd(off, n):
    f.seek(off); b = f.read(n)
    if len(b) != n: sys.exit(f"short read at {off:#x}")
    return b

def die(msg): sys.exit(f"mac-shutdown-warning: {msg}")

# --- locate the HFS volume ---------------------------------------------------
base = 0
if rd(0, 2) == b"ER":                                   # Apple partition map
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
    print(f"partition {found[0]} ({found[2]}) at block {found[1]}")
mdb = rd(base + 1024, 162)
if mdb[:2] != b"BD": die("not an HFS volume (no BD signature)")
alblksiz = struct.unpack(">I", mdb[0x14:0x18])[0]
alblst = struct.unpack(">H", mdb[0x1C:0x1E])[0]
blessed = struct.unpack(">I", mdb[0x5C:0x60])[0]
ct_ext = [struct.unpack(">HH", mdb[0x96 + 4 * i:0x9A + 4 * i]) for i in range(3)]

def ext_offset(exts, pos):
    """Byte offset on disk of byte `pos` of a fork described by 3 extents."""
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

# --- catalog B-tree: iterate leaf records ----------------------------------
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
            data = nd[off + ((klen + 2) & ~1):]
            yield parid, name, data
        node = flink

def lookup(parid, name):
    name = name.encode("mac_roman").lower()
    for p, n, d in leaves():
        if p == parid and n.lower() == name: return d
    return None

if not blessed: die("volume has no blessed System Folder")
prefs = lookup(blessed, "Preferences")
if not prefs or prefs[0] != 1: die("no Preferences folder in the System Folder")
prefs_id = struct.unpack(">I", prefs[6:10])[0]
gcp = lookup(prefs_id, "General Controls Prefs")
check = lookup(2, "Shutdown Check")
print(f"'Shutdown Check' marker file: {'present (last session was not shut down)' if check else 'absent'}")
if not gcp:
    panels = lookup(blessed, "Control Panels")
    if a.off and panels and panels[0] == 1 and not lookup(struct.unpack(">I", panels[6:10])[0], "General Controls"):
        print("General Controls is absent from Control Panels, no shutdown warning to disable")
        sys.exit(0)
    print("General Controls Prefs: missing -> General Controls uses its default (warning ON)")
    if a.off: die("cannot disable: the prefs file does not exist yet (open General Controls once)")
    sys.exit(0)
if gcp[0] != 2: die("General Controls Prefs is not a file")
rlen = struct.unpack(">I", gcp[36:40])[0]
rext = [struct.unpack(">HH", gcp[86 + 4 * i:90 + 4 * i]) for i in range(3)]

# --- resource fork: find 'Smrt' 0 -------------------------------------------
r = fork_read(rext, 0, rlen)
dofs, mofs = struct.unpack(">II", r[:8])
m = r[mofs:]
tl = struct.unpack(">H", m[24:26])[0]
ntypes = struct.unpack(">H", m[tl:tl + 2])[0] + 1
pos = None
for i in range(ntypes):
    t, cnt, rl = struct.unpack(">4sHH", m[tl + 2 + 8 * i:tl + 10 + 8 * i])
    if t != b"Smrt": continue
    for j in range(cnt + 1):
        e = m[tl + rl + 12 * j:tl + rl + 12 * j + 12]
        rid = struct.unpack(">h", e[:2])[0]
        if rid == 0:
            pos = dofs + (struct.unpack(">I", e[4:8])[0] & 0xFFFFFF)
if pos is None:
    print("'Smrt' 0 resource missing -> default flags 0x40 (warning ON)")
    if a.off: die("cannot disable: no 'Smrt' resource (toggle the checkbox in General Controls once)")
    sys.exit(0)
if struct.unpack(">I", r[pos:pos + 4])[0] != 4: die("unexpected 'Smrt' size")
flags = struct.unpack(">I", r[pos + 4:pos + 8])[0]
print(f"General Controls flags: {flags:#010x} -> shut-down warning {'ON' if flags & WARN else 'OFF'}")
if a.off or a.on:
    new = (flags & ~WARN) if a.off else (flags | WARN)
    if new != flags:
        byte = pos + 4 + 3                                  # low byte of the flags long
        f.seek(ext_offset(rext, byte)); f.write(bytes([new & 0xFF])); f.flush()
        print(f"wrote flags {new:#010x}: shut-down warning {'OFF' if a.off else 'ON'}")
    else:
        print("already set, nothing written")

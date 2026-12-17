#!/usr/bin/env python3 -I
"""Make Penguin 19's settings for a disk built by scripts/make-hda.sh, with no
clicking: a "Penguin Prefs" file whose kernel/ramdisk aliases point at files
on a given HFS volume, and optionally a Finder alias file to the Penguin application.
(make-hda.sh does not put that alias in Startup Items: inside macbox the
"Linux Boot" volume is missing and the Finder stops with an alert; it uses
tools/bootlinux instead.)

  penguin-setup.py --vol BOOT.hfs --template Penguin-Prefs.macbin \\
      --cmdline 'root=/dev/sda5 ...' [--ramdisk] [--delay SECS] \\
      --prefs-out Prefs.macbin [--alias-out Alias.macbin] \\
      [--kernel vmlinux] [--initrd initrd.gz] [--penguin Penguin]

BOOT.hfs is a bare HFS volume image (no partition map) that holds the
kernel, the initrd and the Penguin application in its root folder. The alias
records are built from that volume's catalog (volume name and creation date,
parent directory ID, file number, creation date, type/creator, absolute
path), the way the Alias Manager's NewAlias would make them for a file on
another volume, so they resolve on any Mac that mounts the volume.

The prefs template is a "Penguin Prefs" file saved once through Penguin's GUI
(scripts/snow/penguin/*.macbin): its data-fork records are kept and edited
(Cmdl = command line, Rb01 bit 31 = "Ram Disk", BDly = boot delay), its
'alis' 128 (kernel) and 129 (ramdisk) resources replaced. Both outputs are
MacBinary II, for hfsutils' `hcopy -m`.
"""
import argparse
import struct
import sys

BS = 512


# ------------------------------------------------------------------ HFS (read only)
class HFS:
    def __init__(self, path):
        self.f = open(path, "rb")
        mdb = self.rd(1024, 162)
        if mdb[:2] != b"BD":
            sys.exit(f"{path}: not a bare HFS volume")
        self.crdate = struct.unpack(">I", mdb[2:6])[0]
        self.name = mdb[0x24 + 1:0x24 + 1 + mdb[0x24]]
        self.alblksiz = struct.unpack(">I", mdb[0x14:0x18])[0]
        self.alblst = struct.unpack(">H", mdb[0x1C:0x1E])[0]
        self.ct_ext = [struct.unpack(">HH", mdb[0x96 + 4 * i:0x9A + 4 * i]) for i in range(3)]
        hdr = self.fork_read(0, 512)
        self.first_leaf = struct.unpack(">I", hdr[24:28])[0]
        self.nodesize = struct.unpack(">H", hdr[32:34])[0]

    def rd(self, off, n):
        self.f.seek(off)
        return self.f.read(n)

    def fork_read(self, pos, n):
        out = b""
        while n:
            p, o = pos, None
            for start, count in self.ct_ext:
                span = count * self.alblksiz
                if p < span:
                    o = self.alblst * BS + start * self.alblksiz + p
                    break
                p -= span
            if o is None:
                sys.exit("catalog continues in the extents overflow file (not supported)")
            chunk = min(n, self.alblksiz - (pos % self.alblksiz))
            out += self.rd(o, chunk)
            pos += chunk
            n -= chunk
        return out

    def records(self):
        node = self.first_leaf
        ns = self.nodesize
        while node:
            nd = self.fork_read(node * ns, ns)
            flink, _, ntype, _, nrecs = struct.unpack(">IIbbH", nd[:12])
            for r in range(nrecs):
                off = struct.unpack(">H", nd[ns - 2 * (r + 1):ns - 2 * r])[0]
                klen = nd[off]
                parid = struct.unpack(">I", nd[off + 2:off + 6])[0]
                name = nd[off + 7:off + 7 + nd[off + 6]]
                yield parid, name, nd[off + ((klen + 2) & ~1):]
            node = flink

    def file(self, name, parid=2):
        """Catalog info of file NAME in directory PARID (2 = root)."""
        want = name.encode("mac_roman").lower()
        for p, n, d in self.records():
            if p == parid and n.lower() == want and d[0] == 2:
                return {
                    "parid": parid,
                    "name": n,
                    "type": d[4:8],
                    "creator": d[8:12],
                    "cnid": struct.unpack(">I", d[20:24])[0],
                    "crdate": struct.unpack(">I", d[44:48])[0],
                }
        sys.exit(f"no file {name!r} in directory {parid} of {self.name!r}")


# ------------------------------------------------------------------ alias records
def pstr(b, size):
    assert len(b) < size
    return bytes([len(b)]) + b + bytes(size - 1 - len(b))


def alias_record(vol, fi):
    """Version-2 alias record (Aliases.h AliasRecord + Alias Manager private
    layout) for file FI in the root folder of VOL."""
    body = bytearray()
    body += struct.pack(">H", 2)                    # version
    body += struct.pack(">H", 0)                    # kind: file
    body += pstr(vol.name, 28)                      # volume name
    body += struct.pack(">I", vol.crdate)           # volume creation date
    body += b"BD"                                   # HFS
    body += struct.pack(">H", 0)                    # drive type: fixed disk
    body += struct.pack(">I", fi["parid"])          # parent directory ID
    body += pstr(fi["name"], 64)                    # file name
    body += struct.pack(">I", fi["cnid"])           # file number
    body += struct.pack(">I", fi["crdate"])         # file creation date
    body += fi["type"] + fi["creator"]
    body += struct.pack(">hh", -1, -1)              # nlvlFrom/To: other volume
    body += struct.pack(">I", 0)                    # volume attributes
    body += struct.pack(">H", 0)                    # volume FS ID
    body += bytes(10)                               # reserved

    def extra(tag, data):
        nonlocal body
        body += struct.pack(">hH", tag, len(data)) + data
        if len(data) & 1:
            body += b"\0"
    extra(0, vol.name)                              # parent folder name (root = volume)
    extra(2, vol.name + b":" + fi["name"])          # absolute path
    body += struct.pack(">hH", -1, 0)               # end
    rec = bytes(4) + struct.pack(">H", 6 + len(body)) + bytes(body)
    return rec


# ------------------------------------------------------------------ resource forks
def parse_rsrc(r):
    doff, moff, _, ml = struct.unpack(">IIII", r[:16])
    m = r[moff:moff + ml]
    tlo, nlo = struct.unpack(">HH", m[24:28])
    nt = struct.unpack(">H", m[tlo:tlo + 2])[0] + 1
    res = []
    for i in range(nt):
        t, c, ro = struct.unpack(">4sHH", m[tlo + 2 + 8 * i:tlo + 10 + 8 * i])
        for j in range(c + 1):
            rid, no, ad = struct.unpack(">hhI", m[tlo + ro + 12 * j:tlo + ro + 8 + 12 * j])
            d = ad & 0xFFFFFF
            ln = struct.unpack(">I", r[doff + d:doff + d + 4])[0]
            name = None if no == -1 else m[nlo + no + 1:nlo + no + 1 + m[nlo + no]]
            res.append([t, rid, name, ad >> 24, r[doff + d + 4:doff + d + 4 + ln]])
    return res


def build_rsrc(res):
    types = []
    for t, *_ in res:
        if t not in types:
            types.append(t)
    data = bytearray()
    names = bytearray()
    reflists = []
    for t in types:
        refs = bytearray()
        for rt, rid, name, attr, body in res:
            if rt != t:
                continue
            noff = -1
            if name is not None:
                noff = len(names)
                names += bytes([len(name)]) + name
            refs += struct.pack(">hhI", rid, noff, (attr << 24) | len(data)) + bytes(4)
            data += struct.pack(">I", len(body)) + body
        reflists.append(refs)
    tl = bytearray(struct.pack(">H", len(types) - 1))
    roff = 2 + 8 * len(types)
    for t, refs in zip(types, reflists):
        tl += struct.pack(">4sHH", t, len(refs) // 12 - 1, roff)
        roff += len(refs)
    tl += b"".join(reflists)
    doff = 256
    moff = doff + len(data)
    mhdr = bytearray(28)
    struct.pack_into(">HH", mhdr, 24, 28, 28 + len(tl))
    m = mhdr + tl + names
    hdr = struct.pack(">IIII", doff, moff, len(data), len(m))
    struct.pack_into(">IIII", m, 0, doff, moff, len(data), len(m))
    return hdr + bytes(doff - 16) + bytes(data) + bytes(m)


# ------------------------------------------------------------------ MacBinary II
def crc16(b):
    crc = 0
    for x in b:
        crc ^= x << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc


def macbinary(name, ftype, creator, fflags, data, rsrc, date=0):
    h = bytearray(128)
    h[1] = len(name)
    h[2:2 + len(name)] = name
    h[65:69] = ftype
    h[69:73] = creator
    h[73] = fflags >> 8
    struct.pack_into(">II", h, 83, len(data), len(rsrc))
    struct.pack_into(">II", h, 91, date, date)
    h[101] = fflags & 0xFF
    h[122] = h[123] = 129
    struct.pack_into(">H", h, 124, crc16(h[:124]))
    pad = lambda b: b + bytes(-len(b) % 128)
    return bytes(h) + pad(data) + pad(rsrc)


def read_macbinary(path):
    buf = open(path, "rb").read()
    dlen, rlen = struct.unpack(">II", buf[83:91])
    roff = 128 + (dlen + 127) // 128 * 128
    return buf, buf[128:128 + dlen], buf[roff:roff + rlen]


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vol", required=True)
    ap.add_argument("--template", required=True)
    ap.add_argument("--cmdline", required=True)
    ap.add_argument("--ramdisk", action="store_true")
    ap.add_argument("--delay", type=int, default=None, help="Penguin boot delay (BDly)")
    ap.add_argument("--kernel", default="vmlinux")
    ap.add_argument("--initrd", default="initrd.gz")
    ap.add_argument("--penguin", default="Penguin")
    ap.add_argument("--prefs-out", required=True)
    ap.add_argument("--alias-out", help="also write a Finder alias file to Penguin")
    a = ap.parse_args()

    vol = HFS(a.vol)
    k = vol.file(a.kernel)
    i = vol.file(a.initrd)
    p = vol.file(a.penguin)

    hdr, data, rsrc = read_macbinary(a.template)
    data = bytearray(data)
    if data[:4] != b"jim\xa6":
        sys.exit("template is not a Penguin prefs file")
    pos, recs = 8, {}
    while pos + 8 <= len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        recs[bytes(data[pos + 4:pos + 8])] = (pos + 8, ln)
        pos += 8 + ln
    off, ln = recs[b"Cmdl"]
    cmd = a.cmdline.encode("mac_roman")
    if len(cmd) >= ln:
        sys.exit(f"command line too long ({len(cmd)} >= {ln})")
    data[off:off + ln] = cmd + bytes(ln - len(cmd))
    off, _ = recs[b"Rb01"]
    data[off] = (data[off] | 0x80) if a.ramdisk else (data[off] & 0x7F)
    if a.delay is not None:
        off, _ = recs[b"BDly"]
        struct.pack_into(">I", data, off, a.delay)

    res = parse_rsrc(rsrc)
    for r in res:
        if r[0] == b"alis" and r[1] == 128:
            r[4] = alias_record(vol, k)
        if r[0] == b"alis" and r[1] == 129:
            r[4] = alias_record(vol, i)
    name = hdr[2:2 + hdr[1]]
    fflags = (hdr[73] << 8) | hdr[101]
    open(a.prefs_out, "wb").write(
        macbinary(name, hdr[65:69], hdr[69:73], fflags, bytes(data), build_rsrc(res)))

    # Finder alias file to the application: type 'adrp', the app's creator,
    # isAlias (0x8000) in the Finder flags, the record in 'alis' 0.
    if a.alias_out:
        al = build_rsrc([[b"alis", 0, None, 0, alias_record(vol, p)]])
        open(a.alias_out, "wb").write(macbinary(b"Penguin alias", b"adrp", p["creator"], 0x8000, b"", al))
    print(f"volume {vol.name.decode('mac_roman')!r} created {vol.crdate:#x}: "
          f"kernel #{k['cnid']}, initrd #{i['cnid']}, Penguin #{p['cnid']}")
    print(f"cmdline: {a.cmdline}\nramdisk: {'on' if a.ramdisk else 'off'}")


if __name__ == "__main__":
    main()

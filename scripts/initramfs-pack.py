#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compress a newc cpio archive as a series of gzip members.

  initramfs-pack.py [--chunk KB] [--level N] IN.cpio OUT.cpio.gz

The archive is cut only between cpio records, and each piece of about
--chunk KB (uncompressed) becomes its own gzip member.  `gzip -dc` of the
result gives back IN.cpio byte for byte, so `gzip -dc | cpio -i` and every
other reader see one archive with one trailer.

The kernel unpacks an initramfs member by member.  With kernel patch
0175 it frees the pages of each finished member while the next one
unpacks, so the compressed copy and the unpacked files no longer have to
fit in RAM together (docs/known-issues.md, "Initramfs at 32 MB").
A record is never split, so a member can be larger than --chunk when one
file is.
"""
import argparse
import subprocess
import sys


def records(data):
    """Yield (start, end) of each newc record, then of the trailing padding."""
    off = 0
    n = len(data)
    while off < n:
        if data[off:off + 6] not in (b"070701", b"070702"):
            # GNU cpio pads the archive after the trailer with zeros.
            if data[off:].strip(b"\0"):
                sys.exit(f"initramfs-pack: no cpio header at offset {off}")
            yield off, n
            return
        if off & 3:
            sys.exit(f"initramfs-pack: record at unaligned offset {off}")
        hdr = data[off:off + 110]
        filesize = int(hdr[54:62], 16)
        namesize = int(hdr[94:102], 16)
        name_end = (off + 110 + namesize + 3) & ~3
        end = (name_end + filesize + 3) & ~3
        if end > n:
            sys.exit(f"initramfs-pack: record at {off} runs past the end")
        yield off, end
        off = end


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--chunk", type=int, default=512, help="uncompressed KB per member (default 512)")
    ap.add_argument("--level", type=int, default=9, help="gzip level (default 9)")
    ap.add_argument("inp")
    ap.add_argument("out")
    a = ap.parse_args()
    data = open(a.inp, "rb").read()
    limit = a.chunk * 1024
    pieces, start, last = [], 0, 0
    for s, e in records(data):
        if s > start and e - start > limit:
            pieces.append((start, s))
            start = s
        last = e
    if last != len(data):
        sys.exit("initramfs-pack: archive ends inside a record")
    pieces.append((start, len(data)))
    with open(a.out, "wb") as out:
        for s, e in pieces:
            gz = subprocess.run(["gzip", f"-{a.level}", "-n", "-c"], input=data[s:e],
                                stdout=subprocess.PIPE, check=True).stdout
            out.write(gz)
    print(f"initramfs-pack: {len(data)} bytes in {len(pieces)} gzip members", file=sys.stderr)


if __name__ == "__main__":
    main()

# SPDX-License-Identifier: GPL-2.0-or-later
"""Read-only access to the ext2 root of a Copland disk image, so that a
system set can be made from a finished image on the build machine without
mounting it and without root. Only what mke2fs -t ext2 makes is read:
block maps (no extents), linear directories (an htree index is read as the
plain directory it also is), fast and slow symlinks, sparse files."""
import stat
import struct

S_IFMT = 0o170000
INCOMPAT_FILETYPE = 0x0002
INCOMPAT_FLEX_BG = 0x0200


class Ext2Error(Exception):
    pass


class Inode:
    __slots__ = ("ino", "mode", "uid", "gid", "size", "mtime", "links", "blocks", "raw", "acl")


class Ext2:
    def __init__(self, f, offset=0, length=None):
        self.f, self.off = f, offset
        sb = self._read(1024, 1024)
        if struct.unpack_from("<H", sb, 56)[0] != 0xEF53:
            raise Ext2Error("no ext2 superblock")
        self.bs = 1024 << struct.unpack_from("<I", sb, 24)[0]
        self.first_data = struct.unpack_from("<I", sb, 20)[0]
        self.ipg = struct.unpack_from("<I", sb, 40)[0]
        self.ninodes = struct.unpack_from("<I", sb, 0)[0]
        rev = struct.unpack_from("<I", sb, 76)[0]
        self.isize = struct.unpack_from("<H", sb, 88)[0] if rev else 128
        incompat = struct.unpack_from("<I", sb, 96)[0]
        if incompat & ~(INCOMPAT_FILETYPE | INCOMPAT_FLEX_BG):
            raise Ext2Error(f"unsupported ext2 features 0x{incompat:x} (extents or 64bit: not mke2fs -t ext2)")
        self.label = sb[120:136].split(b"\0")[0].decode("latin-1")
        ngroups = (self.ninodes + self.ipg - 1) // self.ipg
        gdt = self._read((self.first_data + 1) * self.bs, ngroups * 32)
        self.itables = [struct.unpack_from("<I", gdt, 32 * g + 8)[0] for g in range(ngroups)]

    def _read(self, pos, n):
        self.f.seek(self.off + pos)
        b = self.f.read(n)
        if len(b) != n:
            raise Ext2Error("image ends early")
        return b

    def inode(self, ino):
        if not 1 <= ino <= self.ninodes:
            raise Ext2Error(f"bad inode number {ino}")
        g, i = divmod(ino - 1, self.ipg)
        raw = self._read(self.itables[g] * self.bs + i * self.isize, 128)
        n = Inode()
        n.ino, n.raw = ino, raw
        n.mode = struct.unpack_from("<H", raw, 0)[0]
        n.uid = struct.unpack_from("<H", raw, 2)[0] | struct.unpack_from("<H", raw, 120)[0] << 16
        n.gid = struct.unpack_from("<H", raw, 24)[0] | struct.unpack_from("<H", raw, 122)[0] << 16
        n.size = struct.unpack_from("<I", raw, 4)[0]
        if stat.S_ISREG(n.mode):
            n.size |= struct.unpack_from("<I", raw, 108)[0] << 32
        n.mtime = struct.unpack_from("<I", raw, 16)[0]
        n.links = struct.unpack_from("<H", raw, 26)[0]
        n.blocks = struct.unpack_from("<I", raw, 28)[0]
        n.acl = struct.unpack_from("<I", raw, 104)[0]
        return n

    def _blockmap(self, inode):
        """Yields the physical block number (0 for a hole) of each block."""
        nblocks = (inode.size + self.bs - 1) // self.bs
        ptrs = struct.unpack_from("<15I", inode.raw, 40)
        per = self.bs // 4
        out = 0

        def indirect(blk, depth):
            nonlocal out
            if blk == 0:
                count = per ** depth
                for _ in range(count):
                    if out >= nblocks:
                        return
                    out += 1
                    yield 0
                return
            table = struct.unpack(f"<{per}I", self._read(blk * self.bs, self.bs))
            for p in table:
                if out >= nblocks:
                    return
                if depth == 1:
                    out += 1
                    yield p
                else:
                    yield from indirect(p, depth - 1)

        for p in ptrs[:12]:
            if out >= nblocks:
                return
            out += 1
            yield p
        for depth, p in ((1, ptrs[12]), (2, ptrs[13]), (3, ptrs[14])):
            if out >= nblocks:
                return
            yield from indirect(p, depth)

    def chunks(self, inode):
        """Yields the contents of a regular file or slow symlink in blocks."""
        left = inode.size
        zero = bytes(self.bs)
        for p in self._blockmap(inode):
            n = min(left, self.bs)
            yield zero[:n] if p == 0 else self._read(p * self.bs, n)
            left -= n
        if left:
            raise Ext2Error(f"inode {inode.ino}: short block map")

    def symlink(self, inode):
        ea = (self.bs // 512) if inode.acl else 0
        if inode.blocks - ea == 0:
            return inode.raw[40:40 + inode.size].decode("utf-8", "surrogateescape")
        return b"".join(self.chunks(inode)).decode("utf-8", "surrogateescape")

    def listdir(self, inode):
        data = b"".join(self.chunks(inode))
        pos = 0
        while pos + 8 <= len(data):
            ino, rec, nlen = struct.unpack_from("<IHB", data, pos)
            if rec < 8 or pos + rec > len(data):
                raise Ext2Error(f"directory inode {inode.ino}: bad entry")
            if ino:
                name = data[pos + 8:pos + 8 + nlen].decode("utf-8", "surrogateescape")
                if name not in (".", ".."):
                    yield name, ino
            pos += rec

    def walk(self):
        """Yields (path, inode) for every entry below the root, parents
        before children, names sorted. The root itself is path ""."""
        root = self.inode(2)
        yield "", root
        stack = [("", root)]
        while stack:
            path, d = stack.pop()
            entries = sorted(self.listdir(d))
            subdirs = []
            for name, ino in entries:
                n = self.inode(ino)
                p = f"{path}/{name}" if path else name
                yield p, n
                if stat.S_ISDIR(n.mode):
                    subdirs.append((p, n))
            stack.extend(reversed(subdirs))


def partitions(f):
    """Apple partition map entries of a disk image: list of dicts."""
    f.seek(0)
    b0 = f.read(512)
    if b0[:2] != b"ER":
        raise Ext2Error("no driver descriptor map in block 0")
    f.seek(512)
    first = f.read(512)
    if first[:2] != b"PM":
        raise Ext2Error("no Apple partition map")
    count = struct.unpack_from(">I", first, 4)[0]
    out = []
    for i in range(1, count + 1):
        f.seek(512 * i)
        e = f.read(512)
        if e[:2] != b"PM":
            raise Ext2Error(f"partition map entry {i} is damaged")
        start, blocks = struct.unpack_from(">II", e, 8)
        out.append({
            "number": i,
            "name": e[16:48].split(b"\0")[0].decode("latin-1"),
            "type": e[48:80].split(b"\0")[0].decode("latin-1"),
            "start": start,
            "blocks": blocks,
        })
    return out

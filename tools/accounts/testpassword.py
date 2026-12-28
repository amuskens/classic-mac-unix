"""A test password for QEMU runs of the initramfs (docs/accounts.md, "Tests").

The image's mac account starts without a password, and the desktop then asks
for one, full screen, before anything runs as mac. The QEMU tests that are
not about that step boot a COPY of the initramfs with one more cpio archive
appended, whose /etc/shadow gives every account without a password the test
password below (the kernel unpacks the archives in order, so the later file
wins). Nothing on the kernel command line does this, and a disk made by
make-hda.sh never gets it: only whoever chooses the initramfs QEMU boots,
who could put anything in it anyway.

    python3 tools/accounts/testpassword.py IN.cpio.gz OUT.cpio.gz

or, from Python, initrd_with_password(initrd, out_dir) -> path.
Tests that drive the step itself (tools/desktop/users-test.py,
tools/accounts/first-password-test.py) boot the image as it is.
"""
import gzip
import os
import sys

TEST_PASSWORD = "Copland-test1"
# openssl passwd -5 -salt coplandqemutest Copland-test1 (SHA-256 crypt, 5000 rounds)
TEST_HASH = "$5$coplandqemutest$IoSbrGj9F1XfEwx85OwnwHQmyszo/liU0BwpREf7YRB"


def _entries(data):
    """(name, mode, uid, gid, content) of each file in a newc cpio archive"""
    i = 0
    while i + 110 <= len(data) and data[i:i + 6] in (b"070701", b"070702"):
        f = [int(data[i + 6 + 8 * k:i + 14 + 8 * k], 16) for k in range(13)]
        mode, uid, gid, size, namesize = f[1], f[2], f[3], f[6], f[11]
        name = data[i + 110:i + 110 + namesize - 1].decode()
        i = (i + 110 + namesize + 3) & ~3
        if name == "TRAILER!!!":
            return
        yield name, mode, uid, gid, data[i:i + size]
        i = (i + size + 3) & ~3


def _newc(name, mode, uid, gid, content):
    b = name.encode() + b"\0"
    head = "070701" + "".join(f"{v:08x}" for v in (1, mode, uid, gid, 1, 0, len(content), 0, 0, 0, 0, len(b), 0))
    out = head.encode() + b
    out += b"\0" * (-len(out) % 4) + content
    return out + b"\0" * (-len(out) % 4)


def with_password(initrd_bytes):
    """The initramfs with an archive appended that sets TEST_HASH for every
    account whose password field is empty."""
    data = gzip.decompress(initrd_bytes)
    for name, mode, uid, gid, content in _entries(data):
        if name.lstrip("./") == "etc/shadow":
            break
    else:
        raise RuntimeError("no etc/shadow in the initramfs")
    lines = []
    for line in content.decode().splitlines():
        f = line.split(":")
        if len(f) > 1 and f[0] and f[1] == "":
            f[1] = TEST_HASH
        lines.append(":".join(f))
    shadow = ("\n".join(lines) + "\n").encode()
    extra = _newc(name, mode, uid, gid, shadow) + _newc("TRAILER!!!", 0, 0, 0, b"")
    extra += b"\0" * (-len(extra) % 512)
    return initrd_bytes + gzip.compress(extra)


def initrd_with_password(initrd, out_dir):
    """Write OUT_DIR/initrd-test-password.cpio.gz from INITRD; return its path."""
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(os.path.abspath(out_dir), "initrd-test-password.cpio.gz")
    with open(initrd, "rb") as f:
        data = with_password(f.read())
    with open(path, "wb") as f:
        f.write(data)
    return path


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as f:
        data = with_password(f.read())
    with open(sys.argv[2], "wb") as f:
        f.write(data)

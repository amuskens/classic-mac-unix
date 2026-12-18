"""Check fork preservation, checksums and extraction boundaries on the host."""
import base64
import binascii
from pathlib import Path
import struct
import subprocess
import tempfile
import zipfile


def checked(data):
    return data + struct.pack(">H", binascii.crc_hqx(data, 0))


def sit_crc(data):
    c = 0
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c >> 1) ^ (0xa001 if c & 1 else 0)
    return c


with tempfile.TemporaryDirectory() as work:
    root = Path(work)
    exe = root / "macexpand"
    subprocess.run(["cc", "-O2", "macbox/macexpand.c", "-o", exe], check=True)

    def expand(name, data, valid=True):
        src = root / name
        src.write_bytes(data)
        dest = root / (name + ".out")
        result = subprocess.run([exe, src, dest], capture_output=True)
        assert (result.returncode == 0) == valid, (name, result.stderr)
        return dest

    def forks(dest):
        assert (dest / "App").read_bytes() == b"text"
        assert (dest / ".rsrc/App").read_bytes() == b"fork"
        assert (dest / ".finf/App").read_bytes()[:8] == b"APPLTEST"

    binary = bytearray(128)
    binary[1:5] = b"\x03App"
    binary[65:73] = b"APPLTEST"
    struct.pack_into(">II", binary, 83, 4, 4)
    forks(expand("app.bin", binary + b"text".ljust(128, b"\0") + b"fork"))
    expand("short.bin", binary, False)

    standard = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
    hqx = b"""!"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr"""
    header = b"\x03App\0APPLTEST" + struct.pack(">HII", 0, 4, 4)
    raw = checked(header) + checked(b"text") + checked(b"fork")
    encoded = base64.b64encode(raw.replace(b"\x90", b"\x90\0")).rstrip(b"=")
    forks(expand("app.hqx", b":" + encoded.translate(bytes.maketrans(standard, hqx)) + b":"))

    item = bytearray(110)
    item[2:6] = b"\x03App"
    item[66:74] = b"APPLTEST"
    struct.pack_into(">IIIIHH", item, 84, 4, 4, 4, 4, sit_crc(b"fork"), sit_crc(b"text"))
    archive = struct.pack(">4sHI4s8x", b"SIT!", 1, 142, b"rLau") + item
    archive += struct.pack(">H", sit_crc(item)) + b"forktext"
    forks(expand("app.sit", archive))
    expand("bad.sit", archive[:-1] + b"!", False)

    side = struct.pack(">II16xH6I", 0x51607, 0x20000, 2, 9, 50, 32, 2, 82, 4)
    side += b"APPLTEST".ljust(32, b"\0") + b"fork"
    with zipfile.ZipFile(root / "mac.zip", "w") as z:
        z.writestr("App", b"text")
        z.writestr("__MACOSX/._App", side)
    forks(expand("mac-zip", (root / "mac.zip").read_bytes()))

    for name in ("folder/item", "../escape", "/absolute", ".rsrc/item"):
        with zipfile.ZipFile(root / "test.zip", "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr(name, b"Hello")
        ok = name == "folder/item"
        dest = expand(name.replace("/", "_"), (root / "test.zip").read_bytes(), ok)
        if ok:
            assert (dest / name).read_bytes() == b"Hello"
    assert not (root / "escape").exists()
print("Archive checks passed")

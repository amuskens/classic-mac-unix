"""Stage explicit local downloads on a read-only QEMU disk. Never expose a host directory."""
from pathlib import Path
import subprocess
import tarfile
import tempfile


def add(inbox, src, name):
    if not src.is_file() or src.is_symlink() or src.stat().st_size > 64 << 20:
        raise ValueError(f"Expected a regular file up to 64 MiB: {src}")
    entry = tarfile.TarInfo(name)
    entry.size = src.stat().st_size
    entry.mode = 0o600
    with src.open("rb") as f:
        inbox.addfile(entry, f)


def expand_host(inbox, src):
    # For post-classic StuffIt use the host's optional unar. Its AppleDouble
    # output lets us keep the resource forks even on a non-HFS host.
    with tempfile.TemporaryDirectory() as work:
        subprocess.run(["unar", "-q", "-k", "hidden", "-o", work, str(src.resolve())], check=True)
        for f in Path(work).rglob("*"):
            if f.is_symlink():
                raise ValueError("Links in imports are unsupported")
            if not f.is_file() or f.name.startswith("._"):
                continue
            name = Path(src.stem) / f.relative_to(work)
            if set(name.parts) & {".", "..", ".rsrc", ".finf"}:
                raise ValueError("Unsafe Mac file name")
            add(inbox, f, str(name))
            side = f.with_name("._" + f.name)
            if side.is_file() and not side.is_symlink():
                import struct
                import io
                data = side.read_bytes()
                if not data.startswith(b"\0\x05\x16\x07"):
                    raise ValueError("Invalid AppleDouble file")
                for i in range(int.from_bytes(data[24:26], "big")):
                    typ, off, size = struct.unpack_from(">III", data, 26 + 12*i)
                    if typ not in (2, 9):
                        continue
                    if off + size > len(data):
                        raise ValueError("Truncated AppleDouble file")
                    entry = tarfile.TarInfo(str(name.parent / (".rsrc" if typ == 2 else ".finf") / name.name))
                    entry.size = size if typ == 2 else min(32, size)
                    entry.mode = 0o600
                    inbox.addfile(entry, io.BytesIO(data[off:off+entry.size]))


def prepare(out, downloads):
    dest = Path(out) / "inbox.tar"
    with tarfile.open(dest, "w", format=tarfile.USTAR_FORMAT) as inbox:
        for path in downloads:
            f = Path(path)
            if f.name.startswith(".") or f.is_symlink() or not f.is_file():
                raise ValueError(f"Select a regular non-hidden file: {f}")
            with f.open("rb") as stream:
                header = stream.read(16)
            if f.suffix.lower() == ".sitx" or header.startswith(b"StuffIt (c)"):
                expand_host(inbox, f)
            else:
                add(inbox, f, f.name)
    return str(dest.resolve())

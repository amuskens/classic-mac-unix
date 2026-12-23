#!/usr/bin/env python3
"""Populate Quadra app caches on a fresh HDA and verify a separate boot."""
import argparse
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import tempfile
import time

APPS = ("SimpleText", "OpenTransport")

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_KERNEL = ROOT / "out/vmlinux"


def check_palette(snapshot):
    """System 7 can save a grayscale palette even with an 8-bit screen."""
    # Read only the monitor and screen metadata. The test boot below checks
    # the complete snapshot with MacBox's own snapshot_format.cpp validator.
    with open(snapshot, "rb") as f:
        magic, version, offset, length = struct.unpack(">8sI20xQQ", f.read(48))
        if (magic, version, offset) != (b"MBXSNAP2", 2, 4096) or length > 16 << 20:
            raise ValueError(f"{snapshot}: invalid snapshot header")
        f.seek(offset)
        end = offset + length
        screen = palette = None
        while f.tell() + 8 <= end:
            tag, size = struct.unpack(">4sI", f.read(8))
            following = f.tell() + ((size + 3) & ~3)
            if following > end:
                raise ValueError(f"{snapshot}: invalid snapshot chunk {tag!r}")
            if tag == b"VIDE" and size == 820:
                # One monitor, slot, mode and frame base, then the active
                # RGB table and luminance_mapping (video.cpp snapshot_io).
                count, palette, gray = struct.unpack(">I9x768sB", f.read(782))
                if count != 1:
                    raise ValueError(f"{snapshot}: expected one monitor")
            elif tag == b"SCRN" and size >= 28:
                screen = struct.unpack(">8xIII", f.read(20))
            f.seek(following)
    if not screen or screen[2] != 8 or not palette:
        raise ValueError(f"{snapshot}: missing 8-bit screen or palette")
    colors = sum(r != g or g != b for r, g, b in struct.iter_unpack("BBB", palette))
    if gray or not colors:
        raise ValueError(f"{snapshot}: grayscale display (luminance mapping {gray}, {colors} color entries)")
    print(f"{Path(snapshot).stem}: {screen[0]}x{screen[1]} 8-bit, {colors} non-gray palette entries")


def boot(disk, cmdline, prepare, apps, test_hfs=None, *, kernel=DEFAULT_KERNEL):
    with tempfile.TemporaryDirectory() as d:
        path = str(Path(d) / "serial")
        drive = f"file={disk},format=raw,if=none,id=drive0"
        if not prepare:
            drive += ",snapshot=on"
        extra = []
        if test_hfs:
            extra = ["-drive", f"file={test_hfs},format=raw,if=none,id=ext,snapshot=on",
                     "-device", "scsi-hd,drive=ext,scsi-id=5"]
        q = subprocess.Popen(["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", "48",
                              "-kernel", str(kernel), "-append", cmdline,
                              "-display", "none", "-g", "640x480x8", "-monitor", "none",
                              "-serial", f"unix:{path},server=on,wait=on",
                              "-nic", "user,restrict=on,model=dp83932",
                              "-drive", drive, "-device", "scsi-hd,drive=drive0,scsi-id=3", *extra])
        try:
            with socket.socket(socket.AF_UNIX) as s:
                for _ in range(150):
                    if q.poll() is not None:
                        raise RuntimeError("QEMU exited during boot")
                    if os.path.exists(path):
                        break
                    time.sleep(.1)
                s.connect(path)

                def shell(command="", timeout=900):
                    if command:
                        s.sendall((command+"\n").encode())
                    data = bytearray()
                    end = time.monotonic()+timeout
                    while b"mac@copland:~$" not in data:
                        s.settimeout(max(.1, end-time.monotonic()))
                        chunk = s.recv(8192)
                        if not chunk:
                            raise EOFError("guest disconnected")
                        data.extend(chunk)
                    return data.decode(errors="replace").replace("\r", "")

                shell(timeout=420)
                shell("stty -echo")
                if test_hfs:
                    result = shell('for f in /Volumes/SCSI/*/"System Folder/Photoshop"; do desk app-size "$f"; done')
                    if "6:5" not in result.strip().splitlines():
                        print(shell('grep " /Volumes/SCSI" /proc/mounts; id; ls -l /dev/loop*'))
                        raise RuntimeError(f"external Photoshop SIZE resource missing: {result}")
                    print("external HFS Photoshop SIZE 6:5", flush=True)
                for app in apps:
                    if prepare:
                        r = shell(f"doas -n /usr/sbin/macbox-app {app} --prepare")
                        if f"{app} Ready" not in r:
                            print(shell(f"tail -25 /var/log/macbox-prepare-mac-{app}.log"))
                            raise RuntimeError(r[-500:])
                        print(app, "prepared", flush=True)
                    else:
                        log = f"/var/log/macbox-app-mac-{app}-1.log"
                        shell(f"desk-app {app} >/tmp/launcher 2>&1 &")
                        r = shell(f'f={log}; for i in $(seq 1 90); do grep -q "restore: first idle" $f 2>/dev/null && break; sleep 1; done; grep -E "cold boot|restore: first idle|restore: .*differ|startup phases" $f')
                        if "cold boot" in r or "restore: first idle" not in r:
                            raise RuntimeError(r[-600:])
                        print(app, r.strip(), flush=True)
                        r = shell(f"doas -n /usr/sbin/macbox-app {app}")
                        if "already running or starting" not in r:
                            raise RuntimeError(f"duplicate launch not blocked: {r[-300:]}")
                        print(app, "duplicate blocked", flush=True)
                shell("sync")
        finally:
            q.terminate()
            q.wait(timeout=20)


def prepare_image(src, dst, cmdline, apps, test_hfs=None, *, kernel=DEFAULT_KERNEL):
    # Boot a throwaway copy. Only carry over the prepared snapshot files,
    # never guest logs, host keys, leases, user preferences or boot state.
    with src.open("rb") as f:
        f.seek(5*512)
        sig, start, count, label = struct.unpack(">2s6xII32s", f.read(48))
    if sig != b"PM" or label.rstrip(b"\0").decode() not in cmdline or start+count > src.stat().st_size//512:
        raise ValueError("wrong HDA or boot command")
    with tempfile.TemporaryDirectory(dir=dst.parent) as tmp:
        tmp = Path(tmp)
        warm = tmp/"warm.hda"
        clean = tmp/"clean.hda"
        for path in (warm, clean):
            if subprocess.call(["cp", "-c", src, path], stderr=subprocess.DEVNULL):
                shutil.copyfile(src, path)
        boot(warm, cmdline, True, apps, kernel=kernel)
        zeros = bytes(65536)
        for hda in (warm, clean):
            with hda.open("rb") as f, hda.with_suffix(".ext2").open("wb") as target:
                f.seek(start*512)
                for pos in range(0, count*512, len(zeros)):
                    size = min(len(zeros), count*512-pos)
                    block = f.read(size)
                    if len(block) != size:
                        raise ValueError("short root partition")
                    if block == zeros:
                        target.seek(size, 1)
                    else:
                        target.write(block)
                target.truncate(count*512)
        subprocess.run(["docker", "run", "--rm", "-e", "APPS="+" ".join(apps), "-v", f"{tmp}:/w",
                        "-v", f"{Path(__file__).resolve()}:/tmp/precache.py:ro", "apple-linux-build",
                        "bash", "-ec", r"""
set -eu
mkdir /tmp/cache
cd /tmp/cache
cache=/var/lib/macbox/apps/mac/snap
debugfs -R "rdump $cache ." /w/warm.ext2
test -d snap
if debugfs -R "stat $cache" /w/clean.ext2 2>&1 | grep -q 'Inode:'; then
    echo 'Expected a fresh image without an existing cache' >&2
    exit 1
fi
for dir in /var/lib/macbox/apps /var/lib/macbox/apps/mac "$cache"; do
    echo "mkdir $dir"
    echo "set_inode_field $dir mode 040755"
done >commands
for app in $APPS; do
    files=(snap/$app-desk-8-ram[0-9]*/$app.msnap)
    test "${#files[@]}" = 1
    PYTHONPATH=/tmp python3 -B -c 'import precache, sys; precache.check_palette(sys.argv[1])' "${files[0]}"
    variant=$(basename "$(dirname "${files[0]}")")
    [[ "$variant" =~ ^[A-Za-z0-9_-]+$ ]]
    dir=$cache/$variant
    echo "mkdir $dir" >>commands
    for name in "$app.msnap" "$app.msnap.layer"; do
        test -s "snap/$variant/$name"
        echo "write snap/$variant/$name $dir/$name" >>commands
    done
    for entry in "$dir" "$dir/$app.msnap" "$dir/$app.msnap.layer"; do
        if [ "$entry" = "$dir" ]; then mode=040700; else mode=0100600; fi
        echo "set_inode_field $entry mode $mode"
        echo "set_inode_field $entry uid 501"
        echo "set_inode_field $entry gid 20"
    done >>commands
done
debugfs -w -f commands /w/clean.ext2 >/dev/null
e2fsck -fn /w/clean.ext2
"""], check=True)
        with clean.open("r+b") as f, (tmp/"clean.ext2").open("rb") as root:
            if os.fstat(root.fileno()).st_size != count*512:
                raise ValueError("root size changed")
            # Preserve the clone's shared extents. Only the snapshot
            # files and filesystem metadata should have changed.
            with src.open("rb") as original:
                original.seek(start*512)
                while block := root.read(65536):
                    offset = original.tell()
                    if block != original.read(len(block)):
                        f.seek(offset)
                        f.write(block)
        boot(clean, cmdline, False, APPS, test_hfs, kernel=kernel)
        if "Photoshop" in apps:
            boot(clean, cmdline, False, ("Photoshop",), kernel=kernel)
        os.link(clean, dst)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("source", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--photoshop", action="store_true")
    p.add_argument("--kernel", type=Path, default=DEFAULT_KERNEL,
                   help="kernel for cache preparation and verification (default out/vmlinux)")
    p.add_argument("--test-hfs", type=Path, help="attach a disposable Photoshop app disk on SCSI 5 for verification")
    args = p.parse_args()
    if args.output.exists():
        p.error("output already exists")
    lines = args.source.with_name("build.log").read_text(errors="replace").splitlines()
    cmd = next(line[9:] for line in lines if line.startswith("cmdline: "))
    prepare_image(args.source.resolve(), args.output.absolute(), cmd, APPS + (("Photoshop",) if args.photoshop else ()),
                  args.test_hfs, kernel=args.kernel.resolve(strict=True))

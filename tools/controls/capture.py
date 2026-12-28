"""Pack the local Control Manager samples drawn by capture.c: eight
checkbox and radio button masks (CDE2), then eleven 16x16 RGB parts of
System 7.5's colour scroll bar (SBC1), in the order of rom_controls.h."""
from pathlib import Path
import subprocess
import sys
import time

work = Path(sys.argv[1])
root = Path("out").resolve()
screen = work / "controls.ppm"


def capture():
    # The Mac disk copy and Linux initramfs are entirely inside
    # QEMU. The monitor reads the display without any guest shell access.
    cmd = ["qemu-system-m68k", "-M", "q800,audiodev=asc", "-audiodev", "none,id=asc",
           "-m", "128", "-g", "640x480x8",
           "-kernel", root / "vmlinux", "-initrd", root / "initramfs.cpio.gz",
           "-append", "console=tty0 console=ttyS0 macbox", "-nic", "none",
           "-drive", "file=boot.dsk,format=raw,if=none,id=mac,snapshot=on",
           "-device", "scsi-hd,drive=mac,scsi-id=0", "-display", "none",
           "-serial", "null", "-monitor", "stdio"]
    guest = subprocess.Popen(cmd, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, bufsize=0)
    try:
        deadline = time.monotonic() + 600
        while time.monotonic() < deadline and guest.poll() is None:
            time.sleep(2)
            try:
                guest.stdin.write(b"screendump controls.ppm\n")
            except BrokenPipeError:
                break
            time.sleep(.5)
            if not screen.is_file():
                continue
            rgb = screen.read_bytes()
            if not rgb.startswith(b"P6\n640 480\n255\n"):
                continue
            rgb = rgb[len(b"P6\n640 480\n255\n"):]
            if len(rgb) != 640*480*3:
                continue

            def row(x, y, width):
                offset = 3 * (640*y + x)
                bits = 0
                for v in rgb[offset:offset+width*3:3]:
                    bits = (bits << 1) | (v < 128)
                return bits.to_bytes(width // 8, "big")

            if row(50, 128, 32) != b"CDE2" or row(50, 129, 32) != b"CDE2":
                continue
            masks = []
            for i in range(8):
                x, y = 50 + (i % 4) * 34, 70 + (i // 4) * 34
                masks.append(b"".join(row(x, y + j, 16) for j in range(16)))
            if len(set(masks)) != 8 or not all(any(mask) for mask in masks):
                raise SystemExit("Empty or duplicate control masks")

            def part(bar, top):
                x, y = 200 + 24 * bar, 70 + top
                return b"".join(rgb[3 * (640 * (y + j) + x):3 * (640 * (y + j) + x + 16)] for j in range(16))

            # (bar, first row): SB_UP, SB_UP_DOWN, SB_DOWN, SB_DOWN_DOWN,
            # SB_THUMB, SB_THUMB_DOWN, SB_TRACK, SB_TRACK_IDLE, SB_UP_DIM,
            # SB_DOWN_DIM, SB_TRACK_DIM
            where = [(0, 0), (1, 0), (0, 104), (2, 104), (0, 16), (5, 16),
                     (0, 32), (3, 32), (4, 0), (4, 104), (4, 32)]
            parts = [part(b, t) for b, t in where]
            # (System 7 draws a pressed thumb as it is and drags an outline.)
            for a, b in ((0, 1), (2, 3), (0, 8), (6, 7)):
                if parts[a] == parts[b]:
                    raise SystemExit(f"Scroll bar parts {a} and {b} are the same: the capture did not take")
            return b"CDE2" + b"".join(masks) + b"SBC1" + b"".join(parts)
        raise SystemExit("Control Manager capture failed. Check the Mac disk, ROM and Linux build.")
    finally:
        if guest.poll() is None:
            guest.terminate()
            guest.wait()


result = work / "widgets.bin"
result.write_bytes(capture())
result.replace(root / "rom-check/widgets.bin")
print("Saved System 7 Control Manager masks and scroll bar parts in out/rom-check/widgets.bin")

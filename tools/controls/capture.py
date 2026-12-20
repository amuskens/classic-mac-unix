"""Pack the eight local Control Manager samples drawn by capture.c."""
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
            return b"CDE2" + b"".join(masks)
        raise SystemExit("Control Manager capture failed. Check the Mac disk, ROM and Linux build.")
    finally:
        if guest.poll() is None:
            guest.terminate()
            guest.wait()


result = work / "widgets.bin"
result.write_bytes(capture())
result.replace(root / "rom-check/widgets.bin")
print("Saved eight System 7 Control Manager masks in out/rom-check/widgets.bin")

"""Exercise the installed m68k kernel's window tracking using two local processes."""
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/dirty-test")
out.mkdir(parents=True, exist_ok=True)
binary = out / "test-dirty"
subprocess.run(["docker", "run", "--rm", "-v", f"{Path.cwd()}:/src", "-w", "/src",
                "apple-linux-build", "m68k-linux-gnu-gcc", "-m68030", "-Os", "-static", "-Wall",
                "-Wextra", "-o", str(binary), "tools/desktop/test-dirty.c"], check=True)
# Import the binary from a throwaway disk rather than installing it in the image.
disk = out / "probe.bin"
disk.write_bytes(binary.read_bytes().ljust((binary.stat().st_size + 511) & ~511, b"\0"))
d = Desk(str(out), [str(disk)], geometry="640x480x8", ram=48, append="desktop rootshell")
try:
    if not d.wait_for(lambda: "rcS: done" in d.log_text(), 200, 1):
        raise RuntimeError("guest did not boot")
    d.serial().sendall(b"\n")
    if not d.wait_for(lambda: "root@copland:" in d.log_text(), 90, 1):
        raise RuntimeError("serial console not ready")
    r = d.sh("cat /dev/sda >/tmp/probe && chmod 700 /tmp/probe && /tmp/probe && echo probe-ok")
    d.note(r)
    if "probe-ok" not in r.splitlines():
        raise RuntimeError("PMMU check failed")
finally:
    d.finish()

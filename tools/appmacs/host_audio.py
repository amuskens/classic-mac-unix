"""Private, per-session macOS Core Audio endpoint for QEMU's user NIC."""
import atexit
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def start_audio():
    if sys.platform != "darwin" or os.environ.get("COPLAND_AUDIO") == "0":
        return None
    directory = tempfile.TemporaryDirectory(prefix="copland-audio-", dir="/tmp")
    path = Path(directory.name) / "device"
    bridge = Path("out/audio/copland-audio")
    proc = None

    def stop():
        if proc is not None and proc.poll() is None:
            proc.terminate()
            proc.wait()
        directory.cleanup()

    try:
        if not bridge.exists() or any(p.stat().st_mtime > bridge.stat().st_mtime
                                      for p in Path("tools/audio").glob("*") if p.is_file()):
            subprocess.run(["tools/audio/build.sh"], check=True)
        proc = subprocess.Popen([bridge, path], stdin=subprocess.DEVNULL)
        for _ in range(100):
            if proc.poll() is not None:
                break
            if path.is_socket():
                atexit.register(stop)
                return str(path)
            time.sleep(.05)
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"Copland audio helper failed ({error})", file=sys.stderr)
    stop()
    print("Continuing without host audio", file=sys.stderr)
    return None

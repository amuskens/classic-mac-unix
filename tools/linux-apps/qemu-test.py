"""Test on a 20 MiB Quadra, with a disposable overlay over an ext2 root."""
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import shlex
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/iicx")
out.mkdir(parents=True, exist_ok=True)
root = str(out / "root.img")
subprocess.run(["scripts/snow/make-rootfs-disk.sh", root, "96"], check=True)
repo = out / "test-repo"
repo.mkdir(exist_ok=True)
(repo / "lua").write_bytes(b"invalid")
server = ThreadingHTTPServer(("127.0.0.1", 0), partial(SimpleHTTPRequestHandler, directory=str(repo)))
threading.Thread(target=server.serve_forever, daemon=True).start()
d = Desk(str(out / "apps"), [root], ram=20, geometry="640x480x8", initrd=None,
         append="root=/dev/sda rootfstype=ext2 ro rootwait init=/init desktop rootshell")
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    versions = d.sh("free; nano --version; tree --version; copland-app list")
    d.note(versions)
    assert "nano, version 8.7" in versions and "tree v2.2.1" in versions and "lua" in versions
    url = f"http://10.0.2.2:{server.server_port}"
    install = f"su mac -c 'COPLAND_REPO={url} copland-app install lua'"
    failed = d.sh(install + " || test ! -f /home/mac/.local/bin/lua && echo checked")
    assert "FAILED" in failed and "checked" in failed, failed
    (repo / "lua").write_bytes(Path("out/apps/lua").read_bytes())
    result = d.sh(install + " && su mac -c '~/.local/bin/lua -v'")
    assert "Cannot install" in d.sh(install)
    d.note(result)
    d.key("meta_l-shift-o")
    d.key("meta_l-shift-t")
    time.sleep(2)
    d.type("nano test.txt")
    d.key("ret", 1)
    d.type("copland")
    d.screen("nano")
    d.key("ctrl-o")
    d.key("ret")
    d.key("ctrl-x")
    d.type("tree -a")
    d.key("ret", 1)
    d.type("lua -v")
    d.key("ret", 1)
    d.screen("terminal")
    text = d.sh("find /home/mac -name test.txt -exec cat {} ';'")
    d.note(text)
    assert text.strip() == "copland"
    assert "Lua 5.4.8" in result

    assert "python3" in versions.splitlines()
    (repo / "python3").write_bytes(Path("out/apps/python3").read_bytes())
    result = d.sh(f"su mac -c 'COPLAND_REPO={url} copland-app install python3' 2>&1 | tail -4", 180)
    d.note(result)
    assert "Installed /home/mac/.local/bin/python3" in result
    script = """import csv, datetime, json, math, pathlib, random, resource, socket, sys, zlib
assert sys.version_info[:3] == (3, 13, 18)
assert zlib.decompress(zlib.compress(b'copland')) == b'copland'
assert pathlib.Path('test.txt').read_text().strip() == 'copland'
print(json.dumps({'answer': math.factorial(7) // 120}))
print('Peak RSS (KiB)', resource.getrusage(0).ru_maxrss)
"""
    # Keep each line below the serial console's input buffer.
    for line in script.splitlines():
        cmd = f"echo {shlex.quote(line)} >> ~/Documents/check.py"
        d.sh(f"su mac -c {shlex.quote(cmd)}")
    output = d.sh("su mac -c 'cd ~/Documents && ~/.local/bin/python3 -I check.py'")
    d.note(output)
    assert '{"answer": 42}' in output and "Peak RSS" in output
    d.type("python3 -i check.py")
    d.key("ret", 4)
    d.type("6")
    d.key("shift-8")
    d.type("7")
    d.key("ret", 1)
    d.screen("python")
    d.key("ctrl-d")
finally:
    server.shutdown()
    d.finish()

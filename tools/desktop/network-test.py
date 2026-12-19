"""Finder guest-share smoke test against an explicitly supplied test server.

Example: python3 tools/desktop/network-test.py smb://10.0.2.2:14455/Public
The server must allow guest reads. This test never submits a password.
"""
import argparse
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("url")
parser.add_argument("--out", default="out/network-test")
args = parser.parse_args()
match = re.fullmatch(r"(smb|afp)://[a-zA-Z0-9.-]+(:[0-9]+)?/([a-zA-Z0-9.-]+)", args.url)
if not match or match[3].startswith("."):
    parser.error("Use a guest smb://host/share or afp://host/volume with a simple name")
path = "/run/desk/Network/" + match[3]
d = Desk(args.out, [], geometry="800x600x8", append="desktop rootshell")
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, .5)
    d.serial().sendall(b"\n")
    time.sleep(2)
    d.ptr_home()
    d.ptr_to(208, 9)
    d.press()
    d.screen("go")
    d.ptr_to(281, 188)  # Go > Connect to Server
    d.release()
    time.sleep(.8)
    d.screen("connect")
    specials = {":": "shift-semicolon", "/": "slash", ".": "dot", "-": "minus"}
    for c in args.url:
        d.key(specials.get(c, "shift-" + c.lower() if c.isupper() else c), .13)
    d.key("ret", 1)
    assert d.wait_for(lambda: path in d.sh("cat /proc/mounts"), 35, .5)
    time.sleep(1)
    d.screen("volume")
    assert f'"{match[3]}"' in d.desk_log()
    print("PASS: Finder mounted and opened", path)
    d.key("meta_l-shift-k", .8)
    d.screen("network")
    windows = re.findall(r'"Network" 430x236 at (\d+),(\d+)', d.desk_log())
    x, y = map(int, windows[-1])
    d.click(x+270, y+209)
    assert d.wait_for(lambda: "gone" in d.sh(f"test ! -e {path} && echo gone"), 10, .3)
    print("PASS: Finder disconnected", path)
finally:
    d.finish()

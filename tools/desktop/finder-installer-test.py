"""Double-click an expanded Netscape 2.0 installer outside ~/Mac in disposable QEMU.
Pass the console disk, private System 7 base and Netscape2.0.hqx as arguments.
"""
import sys
import tarfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

console, base, archive = sys.argv[1:]
out = Path("out/finder-installer")
out.mkdir(exist_ok=True)
with tarfile.open(out / "download.tar", "w", format=tarfile.USTAR_FORMAT) as tar:
    tar.add(archive, "browser.hqx")
d = Desk(str(out), [console, base, console, str(out / "download.tar")],
         geometry="800x600x8", append="desktop macbox rootshell finder-hfs")
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    result = d.sh("cd /tmp && tar xf /dev/sdd && chmod 644 browser.hqx && "
                  "su mac -c 'macexpand /tmp/browser.hqx /home/mac/Downloads/Browser' && echo expanded")
    assert "expanded" in result, result
    d.ptr_home()
    d.key("alt-meta_l-l", .8)
    d.screen("downloads")
    d.click(82, 122, double=True)
    time.sleep(.8)
    d.screen("folder")
    d.click(114, 158, double=True)
    assert d.wait_log("/run/desk/desk.log", "Mac window .*Netscape 2.0 Installer", 60, 1)
    assert "match" in d.sh("cd /home/mac && cmp Downloads/Browser/.rsrc/* Mac/Launch.*/.rsrc/* && echo match")
    time.sleep(15)
    d.screen("installer")
finally:
    d.finish()

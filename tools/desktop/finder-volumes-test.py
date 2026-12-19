"""Desktop selection and mount changes with disposable QEMU mount points."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/finder-volumes", [], geometry="800x600x8", append="desktop rootshell")


def desktop_strip(name):
    time.sleep(2.5)
    w, _, pixels = d.screen(name)
    return b"".join(pixels[3*(w*y+700):3*w*(y+1)] for y in range(95, 475))


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, .5)
    d.serial().sendall(b"\n")
    time.sleep(2)
    d.ptr_home()
    empty = desktop_strip("initial")
    # Simulate the mount table entries, without accessing hardware or a LAN.
    for source, path in [("/dev/sdb", "/Volumes/Archive"), ("/dev/fd0", "/media/Floppy"),
                         ("test", "/run/desk/Network/Public")]:
        assert "mounted" in d.sh(f"mkdir -p '{path}' && mount -t tmpfs {source} '{path}' && echo mounted")
    assert desktop_strip("mounted") != empty
    d.click(750, 49, True)
    time.sleep(.8)
    assert '"Everything" 470x292' in d.desk_log()
    w, _, before = d.screen("everything")
    d.click(88, 117)
    d.ptr_to(10, 300)
    _, _, after = d.screen("selected")
    # Applications darkens inside its silhouette. Its top-left corner stays white.
    def tile(pixels):
        return b"".join(pixels[3*(w*y+72):3*(w*y+104)] for y in range(101, 133))
    old, new = tile(before), tile(after)
    assert old != new and old[:3] == new[:3] and all(a <= b for a, b in zip(new, old))
    d.click(201, 183, True)
    time.sleep(.8)
    assert '"Archive" 470x292' in d.desk_log()
    d.screen("disks")
    d.key("meta_l-w", .5)
    d.click(314, 117, True)
    time.sleep(.8)
    assert '"Network"' in d.desk_log()
    d.screen("network")
    assert "gone" in d.sh("umount /run/desk/Network/Public && umount /media/Floppy && umount '/Volumes/Archive' && echo gone")
    d.ptr_to(10, 300)
    assert desktop_strip("removed") == empty
finally:
    d.finish()

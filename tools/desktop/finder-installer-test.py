"""Double-click an expanded Netscape 2.0 installer outside ~/Mac in disposable QEMU.
Use --clean753 for the fresh System 7.5.3 install dialog.
Pass the console disk, private System 7 base and Netscape2.0.hqx as arguments.
"""
import sys
import tarfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

clean = "--clean753" in sys.argv
if clean:
    sys.argv.remove("--clean753")
console, base, archive = sys.argv[1:]
out = Path("out/finder-installer")
out.mkdir(exist_ok=True)
with tarfile.open(out / "download.tar", "w", format=tarfile.USTAR_FORMAT) as tar:
    tar.add(archive, "browser.hqx")
d = Desk(str(out), [console, base, console, str(out / "download.tar")],
         geometry="800x600x24", append="desktop macbox rootshell finder-hfs")
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    result = d.sh("cd /tmp && tar xf /dev/sdd && chmod 644 browser.hqx && "
                  "su mac -c 'macexpand /tmp/browser.hqx /home/mac/Downloads/Browser' && echo expanded")
    assert "expanded" in result, result
    assert d.wait_log("/var/log/macbox-warm501.log", "snapshot taken", 150, 1)
    assert 'app Installer:' not in d.desk_log()
    d.ptr_home()
    d.key("alt-meta_l-l", .8)
    d.screen("downloads")
    d.click(82, 122, double=True)
    time.sleep(.8)
    d.screen("folder")
    d.click(114, 158, double=True)
    # Finder asks where the installer installs: Return is Own MacBox.
    time.sleep(1.5)
    d.screen("install-where")
    d.key("ret")
    assert d.wait_log("/run/desk/desk.log", "Mac window .*Netscape 2.0 Installer", 60, 1)
    assert "match" in d.sh("cd /home/mac && cmp Downloads/Browser/.rsrc/* Mac/Launch.*/Browser/.rsrc/* && echo match")
    assert d.wait_log("/run/desk/desk.log", "app Netscape 2.0 Installer: [1-9].*surfaces", 45, 1)
    assert "seeded installer disk" in d.sh("grep seeded /var/log/macbox-box*.log")
    time.sleep(1)
    d.screen("installer")
    d.click(400, 464)  # Continue
    time.sleep(1)
    d.click(560, 420)  # Easy Install to the private System volume
    assert d.wait_for(lambda: "Navigator" in d.sh("cat /home/mac/Mac/Applications/*.macapp"), 50, 2)
    time.sleep(2)
    # Finder switches during Easy Install should not withdraw the window.
    assert "app Netscape 2.0 Installer: 0 surfaces" not in d.desk_log()
    d.screen("installed")
    if clean:
        # A fresh system offers Continue, Quit and Restart.
        d.click(485, 356)
    else:
        d.click(565, 340)  # Quit
        time.sleep(1)
        d.click(487, 354)  # Continue Setup Later
    assert d.wait_log("/var/log/macbox-box*.log", "Mac shut down", 45, 1)
    time.sleep(3)
    d.sh("mv /run/desk/installer-501 /run/desk/removed-cache")
    assert d.wait_log("/run/desk/desk.log", "client Finder.*window .*Applications", 18, 1)
    sidecars = d.sh("cd /home/mac/Mac/Applications && "
                    "test -s .rsrc/Netscape*.macapp && cat .rsrc/Netscape*.macapp | tr -d '\\000' | grep -q ICN# && "
                    "test \"$(head -c4 .finf/Netscape*.macapp)\" = APPL && echo icon-ok")
    assert "icon-ok" in sidecars, sidecars
    d.screen("applications")
    d.click(152, 190, double=True)  # Newly revealed Navigator launcher
    assert d.wait_log("/run/desk/desk.log", "app Netscape Navigator.*: [1-9].*surfaces", 70, 1)
    time.sleep(2)
    width, _, before = d.screen("navigator")
    d.click(487, 354)  # Navigator itself asks about setup before entering its idle loop
    time.sleep(9)
    _, _, after = d.screen("aftersetup")
    # Ignore the cursor and the animated Dock. The setup text and logo
    # must leave the screen when the button accepts input.
    assert before[230*width*3:300*width*3] != after[230*width*3:300*width*3], "Setup dialog ignored the click"
finally:
    d.finish()

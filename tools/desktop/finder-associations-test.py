"""Check Finder Open with and Apple event delivery in a disposable System 7 guest.

The fixture is a test receiver named MoviePlayer. It opens the file and reports
its type and contents. This checks routing, not QuickTime decoding.
"""
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/finder-associations")
out.mkdir(parents=True, exist_ok=True)
retro = Path(os.environ.get("RETRO68", Path.home() / "repo/toolchain/Retro68-build/toolchain"))
code, app = out / "MoviePlayer.code.bin", out / "MoviePlayer.bin"
subprocess.run([retro / "bin/m68k-apple-macos-gcc", "-O2", "-Wall", "-Wno-multichar",
                "-o", code, Path(__file__).with_name("open-receiver.c")], check=True)
# Use the same high-level-event-aware SIZE flags as Linux Toolbox.
resources = out / "receiver.r"
resources.write_text(Path("tools/toolbox/toolbox.r").read_text().split("resource 'MENU'")[0])
subprocess.run([retro / "bin/Rez", resources, "-I", retro / "RIncludes", "--copy", code,
                "-o", app, "-t", "APPL", "-c", "TVOD"], check=True)

console = "out/system753/console.dsk"
d = Desk(str(out), [console, "out/system753/finder.dsk"], hfs=console, geometry="800x600x8", downloads=[app])


def select(name):
    d.click(653, 524)
    d.key("meta_l-shift-o", .7)
    d.key("meta_l-f")
    d.type(name)
    d.key("ret")


def check(title, ok):
    d.step(title, ok)
    if not ok:
        raise RuntimeError(title)


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
    d.serial().sendall(b"\n")
    time.sleep(1)
    d.import_files()
    d.ptr_home()
    setup = d.sh("su mac -c 'cd ~ && : > Mac/OpenReport && mkdir Documents/.finf Documents/.rsrc && "
                 "printf FILM > Documents/First.MOV && dd if=/dev/zero bs=1024 count=1025 >> Documents/First.MOV && "
                 "printf CLIP > Documents/Second.qt && printf FORK > Documents/.rsrc/Third && "
                 "printf DATA > Documents/Third && printf MooVTEST12345678 > Documents/.finf/Third && "
                 "printf NOTE > Documents/Document.zzz && printf NEXT > Documents/Copy.ZZZ' && echo ready")
    check("Documents ready", "ready" in setup)
    select("first")
    d.key("meta_l-o")
    d.screen("no-player")
    d.key("ret")
    check("No viewer fallback", "First.MOV" not in d.desk_log())
    setup = d.sh("su mac -c 'cd ~/Mac && macexpand Downloads/MoviePlayer.bin Player' && echo ready")
    check("Receiver unpacked", "ready" in setup)
    d.key("meta_l-shift-g", .6)
    d.type("/home/mac/Mac/Player")
    d.key("ret", .8)
    check("Player folder", d.wait_log("/run/desk/desk.log", 'client Finder: window .*"Player"', 8, 1))
    d.key("right")
    d.key("meta_l-c")
    d.key("meta_l-shift-a", .8)
    d.key("meta_l-v", .8)
    check("Paste registers an alias", d.sh("readlink /home/mac/Mac/Applications/MoviePlayer").strip()
          == "/home/mac/Mac/Player/MoviePlayer")
    d.key("meta_l-w")
    d.key("meta_l-w")
    select("document")
    d.key("meta_l-i")
    d.screen("get-info")
    d.key("tab")
    d.key("spc")
    d.screen("open-with")
    d.key("down")
    d.key("ret")
    d.key("ret")
    pref = "/home/mac/.finder-open/ext-7a7a7a"
    check("Saved viewer for .zzz", d.sh("cat " + pref).strip() == "viewer")
    select("copy")
    d.key("meta_l-i")
    d.screen("persisted")
    d.key("tab")
    d.key("spc")
    d.key("up")
    d.key("ret")
    d.key("esc")
    check("Cancel preserves association", d.sh("cat " + pref).strip() == "viewer")
    d.key("meta_l-i")
    d.key("tab")
    d.key("spc")
    d.key("down")
    d.key("ret")
    d.key("ret")
    check("Selected application for .ZZZ", d.sh("cat " + pref).strip() == "app/MoviePlayer")
    for item, result in [("first", "1 First.MOV MooV FILM"), ("second", "2 Second.qt MooV CLIP"),
                         ("third", "3 Third MooV DATA"), ("document", "4 Document.zzz .*NOTE"),
                         ("first", "5 First.MOV MooV FILM")]:
        select(item)
        d.key("meta_l-o")
        check(result, d.wait_log("/home/mac/Mac/OpenReport", result, 60, 1))
    check("Imported movie reused", d.sh("ls /home/mac/Mac/Imports/*/First.MOV | wc -l").strip() == "1")
    check("Resource fork preserved", d.sh("cat /home/mac/Mac/Imports/*/.rsrc/Third").strip() == "FORK")
    select("copy")
    d.key("meta_l-i")
    d.key("tab")
    d.key("spc")
    d.key("home")
    d.key("ret")
    d.key("ret")
    check("Restored Automatic", "reset" in d.sh("test ! -e " + pref + " && echo reset"))
    d.screen("delivered")
except Exception:
    d.screen("failure")
    d.note(d.sh("cat /home/mac/Mac/OpenReport; ls -lR /home/mac/.finder-open /home/mac/Mac/Player; "
                "tail -35 /var/log/macbox-box*.log; ls -l /var/lib/macbox/box*"))
    raise
finally:
    d.finish()

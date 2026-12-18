"""Check Word 5 window stability on a disposable System 7 World desktop."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/finder-word-test")
out.mkdir(parents=True, exist_ok=True)
ready = "app Microsoft Word: 2 surfaces"


def check(name, passed):
    d.step(name, passed)
    if not passed:
        d.screen("failed")
        raise SystemExit(1)


with tempfile.TemporaryDirectory(dir=out) as tmp:
    console, apps, word = (str(Path(tmp) / n) for n in ("console.dsk", "apps.dsk", "Word.bin"))
    subprocess.run(["scripts/install-mac-apps.sh", "--copy", console], check=True)
    subprocess.run(["python3", "scripts/mac-display-colors.py", console, "--colors", "--size", "512x384"], check=True)
    subprocess.run(["tools/appmacs/mkfinderbase.sh", "images/system753.dsk", apps, "800x600"], check=True)
    env = dict(os.environ, HOME=str(Path(tmp).resolve()))
    subprocess.run(["hmount", console], env=env, check=True)
    try:
        subprocess.run(["hcopy", "-m", ":Applications:Microsoft Word 5:Microsoft Word", word],
                       env=env, check=True)
    finally:
        subprocess.run(["humount"], env=env, check=True)

    d = Desk(str(out), [console, apps], geometry="800x600x24", hfs=console, downloads=[word])
    try:
        check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
        d.serial().sendall(b"\n")
        time.sleep(1)
        d.import_files()
        d.sh("su mac -c 'cd ~/Mac && macexpand Downloads/Word.bin Word && "
             "desk-import app \"/home/mac/Mac/Word/Microsoft Word\"' >/tmp/word.log 2>&1 & true")
        d.ptr_home()
        check("Document and toolbar", d.wait_log("/run/desk/desk.log", ready, 120))
        # Leave Word idle while the Toolbox background process runs.
        # Sampling screenshots alone misses single-frame disappearances.
        time.sleep(20)
        d.screen("idle")
        d.click(155, 146)
        for key in "testing":
            d.key(key, .18)
        d.screen("typed")
        history = d.desk_log().split(ready, 1)[1]
        check("Word stayed visible", "app Microsoft Word: 0 surfaces" not in history
              and 'window "Microsoft Word" closed' not in history)
        d.key("meta_l-w", 1)
        check("Save dialog", d.wait_log("/run/desk/desk.log", "app Microsoft Word: 3 surfaces", 10))
        d.screen("save")
        d.key("esc", 1)
    finally:
        d.finish()

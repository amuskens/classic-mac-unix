#!/usr/bin/env python3 -I
"""Send one or more commands to a running snowdrive and wait for each ack.

  scripts/snow/snowcmd.py DIR 'wait 5000' 'shot /tmp/x.png' 'click 10 10'

DIR holds cmd.fifo and ack.log (run-snow.py --outdir DIR, or a snowdrive
started by hand: docs/se30-boot.md, "Making Penguin prefs").
"""
import sys
import time
from pathlib import Path

d = Path(sys.argv[1])
fifo, ack = d / "cmd.fifo", d / "ack.log"
for line in sys.argv[2:]:
    before = ack.read_text(errors="replace")
    n0 = before.count("ok: ") + before.count("error: ")
    with open(fifo, "w") as f:
        f.write(line + "\n")
    while True:
        txt = ack.read_text(errors="replace")
        if txt.count("ok: ") + txt.count("error: ") > n0:
            print(txt[len(before):].strip())
            break
        time.sleep(0.05)

#!/usr/bin/env python3
"""Interactive SE/30 Linux test with disposable copies of both SCSI disks."""
import argparse
from collections import deque
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import threading
import tkinter as tk

ROOT = Path(__file__).resolve().parents[2]
EM = Path.home() / "repo/retro-writer/emulation"
SNOW = ROOT / "tools/snowdrive/target/linux/target/release/snowdrive"
W, H = 512, 342
KEYS = {ch: i for i, ch in enumerate("asdfhgzxcv bqweryt123465=97-80]ou[ip lj'k;\\,/nm.")}
KEYS.update({"return": 36, "escape": 53, "space": 49, "backspace": 51, "tab": 48,
             "left": 123, "right": 124, "down": 125, "up": 126, "grave": 50,
             "minus": 27, "equal": 24, "slash": 44, "period": 47, "comma": 43,
             "f9": 101, "f12": 111})
MODS = [(1, "shift"), (4, "ctrl"), (8, "cmd"), (16, "opt")]


def viewer(proc, fifo):
    # The reader must drain stdout even while Tk is tracking a window drag.
    frames = deque(maxlen=1)

    def read_frames():
        while len(data := proc.stdout.read(W * H)) == W * H:
            frames.append(data)

    threading.Thread(target=read_frames, daemon=True).start()
    root = tk.Tk()
    root.title("Snow — Macintosh SE/30 · Copland OS · 8 MB · Live")
    root.resizable(False, False)
    scale = 2 if root.winfo_screenheight() >= 740 else 1
    canvas = tk.Canvas(root, width=W*scale, height=H*scale, highlightthickness=0, cursor="none")
    canvas.pack()
    item = canvas.create_image(0, 0, anchor="nw")
    canvas.create_text(W*scale//2, H*scale//2, text="Starting SE/30…", tags="loading")

    def refresh():
        if proc.poll() is not None:
            root.destroy()
            return
        if frames:
            frame = tk.PhotoImage(data=b"P5\n512 342\n255\n" + frames.pop(), format="PPM")
            canvas.image = frame.zoom(scale)
            canvas.itemconfigure(item, image=canvas.image)
            canvas.delete("loading")
        root.after(16, refresh)

    def send(line):
        if proc.poll() is None:
            os.write(fifo, (line + "\n").encode())

    pos = [W//2, H//2]
    aligned = False

    def align():
        # Mac OS and Linux each initialize their own pointer at boot.
        send(f"rel {-W} {-H}\nwait 500\nrel {pos[0]} {pos[1]}")

    def mouse(e, button=None):
        nonlocal aligned
        target = [max(0, min(limit-1, n//scale)) for n, limit in ((e.x, W), (e.y, H))]
        if button == "down" and not aligned:
            pos[:] = target
            align()
            aligned = True
        elif pos != target:
            send(f"rel {target[0]-pos[0]} {target[1]-pos[1]}")
            pos[:] = target
        if button:
            # Give the guest at least one ADB poll per transition.
            send(button + "\nwait 35")

    def key(e):
        if e.keysym == "F6":
            align()
            return "break"
        code = KEYS.get(e.keysym.lower(), KEYS.get(e.char.lower()))
        if code is not None:
            mods = " ".join(name for bit, name in MODS if e.state & bit)
            send(f"key {code} {mods}")
            return "break"

    canvas.bind("<Motion>", mouse)
    canvas.bind("<ButtonPress-1>", lambda e: mouse(e, "down"))
    canvas.bind("<ButtonRelease-1>", lambda e: mouse(e, "up"))
    root.bind("<KeyPress>", key)
    refresh()
    root.mainloop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--disk", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--rom", type=Path, default=EM / "se30rom.rom")
    parser.add_argument("--vrom", type=Path, default=EM / "se30vrom.uk6")
    parser.add_argument("--return-at", type=int, default=35000, help="Penguin warning time in guest ms, 0 disables")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="snow-se30-") as tmp:
        run = Path(tmp)
        for src, dst in ((args.disk, "boot.hda"), (args.root, "root.img")):
            shutil.copyfile(src, run / dst)
        os.mkfifo(run / "cmd.fifo")
        fifo = os.open(run / "cmd.fifo", os.O_RDWR | os.O_NONBLOCK)
        proc = subprocess.Popen([SNOW, "--model", "se30", "--rom", args.rom.resolve(),
                                 "--vrom", args.vrom.resolve(), "--ram-mb", "8", "--speed", "uncapped",
                                 "--scsi", "0:boot.hda", "--scsi", "1:root.img", "--se30-live",
                                 "--fifo", "cmd.fifo", "--ack", "ack.log"], cwd=run, stdout=subprocess.PIPE)
        try:
            if args.return_at:
                os.write(fifo, f"wait {args.return_at}\nkey 36\n".encode())
            viewer(proc, fifo)
        finally:
            if proc.poll() is None:
                os.write(fifo, b"quit\n")
            os.close(fifo)
            # Continue draining video while the core processes Quit.
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait()
            proc.stdout.close()


if __name__ == "__main__":
    main()

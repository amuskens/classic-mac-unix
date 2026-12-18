"""SimpleText recording and playback through a synthetic QEMU guestfwd peer.
Run after building the guest and preparing a Finder demo disk pair.
The test neither opens an audio device nor connects to the macOS helper.
"""
import argparse
import math
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("console")
parser.add_argument("base")
parser.add_argument("--out", default="out/sound-test")
args = parser.parse_args()
frames = 368
played = bytearray()
requests = []


def bridge(listener):
    conn, _ = listener.accept()
    offset = 0
    with conn:
        with conn.makefile("rb") as stream:
            while True:
                block = stream.read(frames + 1)
                if len(block) != frames + 1:
                    return
                op = chr(block[0])
                requests.append(op)
                if op == 'P':
                    played.extend(block[1:])
                elif op == 'M':
                    tone = bytes(int(128 + 75 * math.sin(2 * math.pi * 550 * i / 22050))
                                 for i in range(offset, offset + frames))
                    conn.sendall(b'M' + tone)
                    offset += frames
                elif op in ('?', 'A'):
                    conn.sendall((b'!' if op == '?' else b'A') + bytes([128]) * frames)


def tone_at(start, hz):
    data = played[start:]
    # Count crossings only in blocks containing sound, allowing for
    # startup silence and scheduling jitter on a loaded QEMU host.
    active = [data[i:i+frames] for i in range(0, len(data), frames)
              if max(data[i:i+frames]) > 140 and min(data[i:i+frames]) < 116]
    if len(active) < 12:
        return False
    crossings = sum(a < 128 <= b for block in active for a, b in zip(block, block[1:]))
    return abs(crossings * 22050 / (len(active) * frames) - hz) < 15


def choose_sound(y):
    d.ptr_to(255, 9)
    d.press()
    d.ptr_to(270, y)
    d.release()
    time.sleep(.8)


def check(name, passed):
    d.step(name, bool(passed))
    if not passed:
        d.screen("failed")
        raise SystemExit(1)


with tempfile.TemporaryDirectory(dir="/tmp") as tmp, socket.socket(socket.AF_UNIX) as listener:
    path = str(Path(tmp) / "sound")
    listener.bind(path)
    listener.listen()
    threading.Thread(target=bridge, args=(listener,), daemon=True).start()
    d = Desk(args.out, [args.console, args.base], geometry="800x600x8",
             hfs=args.console, audio_socket=path)
    try:
        check("Linux boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, .5))
        d.serial().sendall(b"\n")
        time.sleep(2)
        d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText; "
             "su mac -c 'desk-app SimpleText' >/tmp/open.log 2>&1 & true")
        d.ptr_home()
        log = "/var/log/macbox-app-mac-SimpleText-1.log"
        check("SimpleText snapshot restores", d.wait_log(log, "restore: first idle", 70, 1))
        d.click(710, 285)
        d.ptr_to(13, 10)
        d.press()
        d.ptr_to(70, 60)
        d.ptr_to(205, 60)
        d.ptr_to(245, 124)
        d.release()
        time.sleep(.5)
        d.screen("sound")
        check("No input before consent", '?' in requests and 'A' not in requests and 'M' not in requests)
        start = len(played)
        d.click(527, 121)
        check("Sound panel 440 Hz", d.wait_for(lambda: tone_at(start, 440), 5, .2))
        d.click(223, 123)
        start = len(played)
        d.click(527, 121)
        check("Mute", len(played) > start and set(played[start:]) == {128})
        d.click(223, 123)
        d.click(346, 180)
        check("Input enabled without recording", 'A' in requests and 'M' not in requests)
        d.click(216, 42)
        d.click(111, 153)
        choose_sound(29)
        d.screen("dialog")
        d.click(125, 75)
        check("Sound Input Manager requests samples", d.wait_for(lambda: requests.count('M') > 45, 5, .1))
        d.screen("record")
        d.click(161, 75)
        d.screen("stop")
        stopped = requests.count('M')
        start = len(played)
        d.click(235, 75)
        check("Play recorded 550 Hz", d.wait_for(lambda: tone_at(start, 550), 5, .1))
        check("Stop releases input", stopped == requests.count('M'))
        time.sleep(3)
        d.click(363, 126)
        d.screen("saved")
        start = len(played)
        choose_sound(43)
        check("Play saved document audio", d.wait_for(lambda: tone_at(start, 550), 5, .1))
    finally:
        d.finish()

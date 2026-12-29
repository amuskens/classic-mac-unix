#!/usr/bin/env python3
"""desk with no usable screen (docs/desktop.md, "No monitor"), in Docker.

    python3 tools/desktop/headless-screen-test.py [--out out/headless-screen-test]

Builds desk for the apple-linux-build container's own CPU (not m68k) and
runs it there, where there is no /dev/fb0:

  1. -f on a missing device: desk logs "no usable screen (...)", runs on
     a 640x480 screen in memory and makes its socket
  2. DESK_HEADLESS=0: desk exits 1, as before
  3. -f none and DESK_HEADLESS_SIZE=800x600: the forced screen, its size;
     a size below 512x342 falls back to 640x480
  4. -B (the boot splash): exits 1, nothing to paint for
  5. a session user (uid 501) with Remote Access on (/etc/remote/mode 3)
     and the Linux Finder: an RFB viewer on /run/desk/screen gets a
     640x480 picture of the desktop (remote-finder.ppm in OUT)

The container has no SSH server for Remote Access: a stand-in desk-ssh
that only sleeps keeps desk's SSH switch on. Nothing here opens a real
frame buffer; a screen smaller than 512x342 (the 32x32 screen Mac OS
keeps with no monitor) needs a real device and is not tested here.
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

RFB = r'''
import socket, struct, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1]); s.settimeout(10)
def rd(n):
    b = b''
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c: raise SystemExit('rfb: closed after %d bytes' % len(b))
        b += c
    return b
assert rd(12) == b'RFB 003.008\n'
s.sendall(b'RFB 003.008\n')
rd(rd(1)[0]); s.sendall(b'\x01'); assert rd(4) == b'\0\0\0\0'
s.sendall(b'\x01')
w, h = struct.unpack('>HH', rd(4)); rd(16); rd(struct.unpack('>I', rd(4))[0])
print('rfb: server init %dx%d' % (w, h))
s.sendall(b'\0\0\0\0' + bytes([32, 24, 0, 1]) + struct.pack('>HHH', 255, 255, 255) + bytes([16, 8, 0, 0, 0, 0]))
s.sendall(struct.pack('>BBHHHH', 3, 0, 0, 0, w, h))
rd(4); x, y, rw, rh, enc = struct.unpack('>HHHHi', rd(12))
px = rd(rw * rh * 4)
print('rfb: update %dx%d, %d colours' % (rw, rh, len(set(px[i:i+3] for i in range(0, len(px), 4)))))
with open(sys.argv[2], 'wb') as f:
    f.write(b'P6\n%d %d\n255\n' % (rw, rh))
    f.write(bytes(b for i in range(0, len(px), 4) for b in (px[i+2], px[i+1], px[i])))
'''

INNER = r'''
set -u
B=$OUT/bin; D=$B/desk
cd /src/desktop && make DESK_CROSS= CPUFLAGS= OBJ=/tmp/hobj OUT=$B -j6 >/tmp/build.log 2>&1 || { tail -20 /tmp/build.log; exit 2; }
run() { name=$1; shift; "$@" > $OUT/$name.log 2>&1 & p=$!; sleep 1.5; kill $p 2>/dev/null; wait $p; echo "$name exit $?"; }
run missing $D -f /dev/nofb -S /tmp/s1
DESK_HEADLESS=0 $D -f /dev/nofb -S /tmp/s2 > $OUT/optout.log 2>&1; echo "optout exit $?"
# a device that is there but no usable frame buffer is not "no monitor"
$D -f /dev/null -S /tmp/s9 > $OUT/notfb.log 2>&1; echo "notfb exit $?"
run none $D -f none -S /tmp/s3
run size env DESK_HEADLESS_SIZE=800x600 $D -f /dev/nofb -S /tmp/s4
run badsize env DESK_HEADLESS_SIZE=100x100 $D -f /dev/nofb -S /tmp/s5
$D -B -f /dev/nofb > $OUT/splash.log 2>&1; echo "splash exit $?"
for f in $B/*; do ln -sf $f /usr/bin/; done
useradd -u 501 -m mac 2>/dev/null; echo mac:pw | chpasswd
mkdir -p /etc/remote /run/desk && echo "ssh-ed25519 AAAA test" > /etc/remote/authorized_keys && echo 3 > /etc/remote/mode
printf '#!/bin/sh\necho $$ > /run/desk/ssh.pid\nexec sleep 600\n' > /usr/sbin/desk-ssh; chmod +x /usr/sbin/desk-ssh
echo deskfinder > /tmp/session
HOME=/root /usr/bin/desk -v -u mac -s /tmp/session -f /dev/nofb > $OUT/remote.log 2>&1 & p=$!
sleep 8
python3 /tmp/rfb.py /run/desk/screen $OUT/remote-finder.ppm
kill $p; wait $p; echo "remote exit $?"
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="out/headless-screen-test")
    ap.add_argument("--image", default="apple-linux-build")
    a = ap.parse_args()
    out = os.path.abspath(os.path.join(ROOT, a.out))
    if not out.startswith(ROOT + os.sep):
        sys.exit("--out must be inside the checkout (it is mounted at /src)")
    os.makedirs(out, exist_ok=True)
    rel = "/src/" + os.path.relpath(out, ROOT)
    script = "cat > /tmp/rfb.py <<'RFB_EOF'\n%sRFB_EOF\nOUT=%s\n%s" % (RFB, rel, INNER)
    r = subprocess.run(["docker", "run", "--rm", "-v", ROOT + ":/src", a.image, "sh", "-c", script],
                       capture_output=True, text=True)
    text = r.stdout + r.stderr
    log = lambda n: open(os.path.join(out, n + ".log"), errors="replace").read()
    mem = "no usable screen (%s): running on a %s screen in memory; use Remote Access to see it"
    checks = [
        ("missing device: memory screen, runs", mem % ("cannot open /dev/nofb: No such file or directory", "640x480") in log("missing")
         and "running, socket /tmp/s1" in log("missing") and "missing exit 0" in text),
        ("DESK_HEADLESS=0 exits 1", "optout exit 1" in text and "no usable" not in log("optout")),
        ("a device that is no frame buffer exits 1", "notfb exit 1" in text and "no usable" not in log("notfb")),
        ("-f none forces it", mem % ("-f none", "640x480") in log("none") and "running" in log("none")),
        ("DESK_HEADLESS_SIZE=800x600", "800x600 screen in memory" in log("size")),
        ("bad size falls back to 640x480", "DESK_HEADLESS_SIZE=100x100" in log("badsize")
         and "640x480 screen in memory" in log("badsize")),
        ("-B exits 1", "splash exit 1" in text),
        ("no frame buffer ioctl on the memory screen", not re.search(r"FBIO|fb ioctl", log("remote"))),
        ("the Finder connects", "client Finder" in log("remote")),
        ("RFB viewer gets 640x480", "rfb: server init 640x480" in text and "rfb: update 640x480" in text),
    ]
    with open(os.path.join(out, "report.txt"), "w") as f:
        f.write(text + "\n")
        for name, ok in checks:
            line = "%s  %s" % ("PASS" if ok else "FAIL", name)
            print(line)
            f.write(line + "\n")
    if not all(ok for _, ok in checks):
        print(text)
        sys.exit(1)


if __name__ == "__main__":
    main()

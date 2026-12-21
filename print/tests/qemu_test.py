#!/usr/bin/env python3
"""The print service in QEMU's Quadra 800 (docs/printing.md, "Tests").

Boots an existing kernel and initramfs with an overlay that adds the m68k
macprintd, S47macprint, a printers.conf whose network printers are fake
ones on this host (slirp: 10.0.2.2), and the test pictures. Then, on the
serial root shell: prints a PICT as root and as the user "mac" to the PDF
printer, PostScript to a raw (9100-style) printer and a PICT to an IPP
printer, fetches the PDFs and checks them.

  make -C print OBJ=obj                      (m68k build, in the container)
  make -C print test-pict                    (makes the .pict files)
  print/tests/qemu_test.py --kernel out/vmlinux --initrd out/initramfs.cpio.gz \\
      --bin print/obj/bin/macprintd --picts print/obj/host/pdf --out out/print-qemu

QEMU timings are not measurements of a real 68k Mac.
"""
import argparse, os, re, socket, subprocess, sys, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tools", "appmacs"))
import qemulib  # noqa: E402


def newc(entries):
    """A cpio archive (newc) from (name, mode, data) with owner root."""
    out = bytearray()
    ino = 900000
    for name, mode, data in entries + [("TRAILER!!!", 0, b"")]:
        ino += 1
        nb = name.encode() + b"\0"
        hdr = "070701" + "".join("%08X" % v for v in (
            ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0))
        out += hdr.encode() + nb
        out += b"\0" * ((4 - len(out) % 4) % 4)
        out += data
        out += b"\0" * ((4 - len(out) % 4) % 4)
    return bytes(out)


class Capture(threading.Thread):
    """A fake printer: raw TCP, or IPP over HTTP answering successful-ok."""

    def __init__(self, ipp):
        super().__init__(daemon=True)
        self.ipp = ipp
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(("127.0.0.1", 0))
        self.s.listen(4)
        self.port = self.s.getsockname()[1]
        self.got = []

    def run(self):
        while True:
            c, _ = self.s.accept()
            c.settimeout(120)
            data = b""
            try:
                if not self.ipp:
                    while True:
                        d = c.recv(65536)
                        if not d:
                            break
                        data += d
                else:
                    while b"\r\n\r\n" not in data:
                        data += c.recv(65536)
                    head, _, body = data.partition(b"\r\n\r\n")
                    n = int(re.search(rb"Content-Length: (\d+)", head).group(1))
                    while len(body) < n:
                        body += c.recv(65536)
                    data = head + b"\r\n\r\n" + body
                    c.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: 9\r\n\r\n"
                              b"\x01\x01\x00\x00\x00\x00\x00\x01\x03")
            except OSError:
                pass
            c.close()
            self.got.append(data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--initrd", required=True)
    ap.add_argument("--bin", required=True, help="m68k macprintd")
    ap.add_argument("--picts", required=True, help="folder with test_pict's .pict files")
    ap.add_argument("--out", required=True)
    ap.add_argument("--ram", type=int, default=128)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    raw, ipp = Capture(False), Capture(True)
    raw.start()
    ipp.start()
    conf = ("printer PDF pdf -\n"
            f"printer Laser socket 10.0.2.2:{raw.port}\n"
            f"printer Office ipp ipp://10.0.2.2:{ipp.port}/ipp/print\n"
            "default Laser\n").encode()
    ps = b"%!PS-Adobe-3.0\n/Times-Roman findfont 24 scalefont setfont 72 720 moveto (Copland) show showpage\n"
    ent = [
        ("usr/bin/macprintd", 0o100755, open(a.bin, "rb").read()),
        ("usr/bin/macprint", 0o120777, b"macprintd"),
        ("etc/init.d/S47macprint", 0o100755, open(os.path.join(REPO, "rootfs/etc/init.d/S47macprint"), "rb").read()),
        ("etc/macprint", 0o040755, b""),
        ("etc/macprint/printers.conf", 0o100644, conf),
        ("usr/share/macprint-test", 0o040755, b""),
        ("usr/share/macprint-test/test.ps", 0o100644, ps),
    ]
    for f in sorted(os.listdir(a.picts)):
        if f.endswith(".pict"):
            ent.append(("usr/share/macprint-test/" + f, 0o100644, open(os.path.join(a.picts, f), "rb").read()))
    import gzip
    initrd = os.path.join(a.out, "initramfs+print.cpio.gz")
    with open(initrd, "wb") as o:
        o.write(open(a.initrd, "rb").read())
        o.write(gzip.compress(newc(ent)))

    q = qemulib.Qemu(a.out, [], ram=a.ram, kernel=a.kernel, initrd=initrd)
    results = []

    def check(ok, what):
        results.append((ok, what))
        q.note(("PASS " if ok else "FAIL ") + what)

    try:
        if not q.pump(b"rcS: done", 900):
            check(False, "boot")
            return 1
        q.pump(b"# ", 30)
        time.sleep(2)
        out = q.sh("cat /var/log/macprint.log; ls -ld /run/macprint /run/macprint/socket /var/spool/macprint")
        check("started (pid" in (out or ""), "macprintd started at boot")
        check("srw-rw-rw-" in (out or "") and "drwx------" in (out or ""), "socket 0666, spool 0700")
        out = q.sh("macprint list")
        check("no print jobs" in (out or ""), "macprint list")

        def wait_idle(who=""):
            for _ in range(240):
                o = q.sh(f"{who}macprint list", 60) or ""
                if "no print jobs" in o:
                    return True
                if "failed" in o:
                    return False
                time.sleep(2)
            return False

        t0 = time.time()
        out = q.sh("macprint send /usr/share/macprint-test/text-color.pict")
        check("queued" in (out or ""), "root: macprint send PICT")
        check(wait_idle(), "root: job done")
        out = q.sh("ls -l /root/Documents/Printed/")
        check("text-color.pict.pdf" in (out or ""), "root: PDF in ~/Documents/Printed")

        su = "su mac -s /bin/sh -c "
        out = q.sh(su + "\"id; macprint send -J 'Mac job' /usr/share/macprint-test/bitmaps.pict\"")
        check("uid=501" in (out or "") and "queued" in (out or ""), "user mac: macprint send PICT")
        check(wait_idle(), "user mac: job done")
        out = q.sh("ls -ln /home/mac/Documents/Printed/")
        check(re.search(r"\s501\s+\d+\s+\d+.*Mac job\.pdf", out or "") is not None, "PDF owned by mac (uid 501)")
        q.fetch("'/home/mac/Documents/Printed/Mac job.pdf'", os.path.join(a.out, "mac-job.pdf"))
        q.fetch("/root/Documents/Printed/text-color.pict.pdf", os.path.join(a.out, "text-color.pdf"))

        out = q.sh("macprint send -P Laser /usr/share/macprint-test/test.ps")
        check("queued" in (out or ""), "PostScript to the raw printer")
        check(wait_idle(), "PostScript job done")
        for _ in range(20):
            if raw.got:
                break
            time.sleep(1)
        check(raw.got and raw.got[0] == ps, "raw printer received the PostScript unchanged")

        out = q.sh(su + "'macprint send -P Office /usr/share/macprint-test/shapes-v1.pict'")
        check("queued" in (out or ""), "PICT to the IPP printer")
        check(wait_idle(), "IPP job done")
        for _ in range(20):
            if ipp.got:
                break
            time.sleep(1)
        body = ipp.got[0] if ipp.got else b""
        check(b"POST /ipp/print" in body and b"application/pdf" in body and b"%PDF-1.4" in body and b"\x00\x03mac" in body,
              "IPP printer received Print-Job with a PDF from mac")
        if b"%PDF" in body:
            open(os.path.join(a.out, "ipp.pdf"), "wb").write(body[body.index(b"%PDF"):])

        out = q.sh("time macprint pict2pdf /usr/share/macprint-test/bitmaps.pict /tmp/b.pdf; "
                   "time macprint pict2pdf /usr/share/macprint-test/text-color.pict /tmp/t.pdf; ls -l /tmp/*.pdf")
        q.note("conversion times in QEMU (not a real Mac):\n" + (out or ""))
        out = q.sh("cat /var/log/macprint.log")
        check("seccomp" not in (out or "") and "failed" not in (out or ""), "no failures, converter under seccomp")
        q.note(f"total {time.time() - t0:.0f}s")
    finally:
        q.quit()
    bad = [w for ok, w in results if not ok]
    print("qemu_test: %d checks, %d failed%s" % (len(results), len(bad), (": " + "; ".join(bad)) if bad else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

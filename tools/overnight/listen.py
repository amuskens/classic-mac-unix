#!/usr/bin/env python3
"""Collect overnight results that Copland Macs push over the LAN.

    python3 tools/overnight/listen.py [--port 8765] [--bind ADDR] [--out out/overnight]

copland-overnight (docs/overnight-tests.md) sends each changed result file as
POST /<card>/<run>/<file>. Files land in OUT/<card>/<run>/<file>. Also:
  GET  /blob/<N>M   N MiB of zeros (N <= 8), for the Wi-Fi receive test
  POST /sink        discards the body, for the Wi-Fi send test
Every 60 s it prints the age of the newest heartbeat per card, so a machine
that has stopped reporting is easy to see. Standard library only. Bind to
the LAN address (not 0.0.0.0) where possible; the results hold no secrets.
"""
import argparse
import http.server
import os
import re
import sys
import threading
import time

MAX_FILE = 5 * 1024 * 1024
PART = re.compile(r"^[A-Za-z0-9._-]{1,64}$")
seen = {}  # card -> (time of last heartbeat, run)
lock = threading.Lock()


def clean(part):
    part = re.sub(r"[^A-Za-z0-9._-]", "_", part)[:64]
    if not PART.match(part) or part in (".", "..") or part.startswith("."):
        return None
    return part


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "copland-overnight/1"

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s %s\n" % (time.strftime("%H:%M:%S"), self.client_address[0], fmt % args))

    def reply(self, code, body=b""):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def do_GET(self):
        m = re.match(r"^/blob/([1-8])M$", self.path)
        if not m:
            return self.reply(404)
        n = int(m.group(1)) << 20
        self.send_response(200)
        self.send_header("Content-Length", str(n))
        self.end_headers()
        chunk = bytes(65536)
        while n > 0:
            self.wfile.write(chunk[: min(n, len(chunk))])
            n -= len(chunk)

    def do_POST(self):
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            return self.reply(411)
        if length < 0 or length > MAX_FILE:
            return self.reply(413)
        body = self.rfile.read(length)
        if self.path == "/sink":
            return self.reply(200, b"%d\n" % len(body))
        parts = [clean(p) for p in self.path.strip("/").split("/")]
        if len(parts) != 3 or None in parts:
            return self.reply(400)
        card, run, name = parts
        d = os.path.join(self.server.out, card, run)
        os.makedirs(d, exist_ok=True)
        tmp = os.path.join(d, "." + name + ".part")
        with open(tmp, "wb") as f:
            f.write(body)
        os.replace(tmp, os.path.join(d, name))
        if name == "heartbeat":
            with lock:
                seen[card] = (time.time(), run, body.split(b"\n", 1)[0].decode("ascii", "replace"))
        self.reply(200)


def report():
    while True:
        time.sleep(60)
        with lock:
            rows = sorted(seen.items())
        for card, (t, run, line) in rows:
            age = int(time.time() - t)
            flag = "  <-- STALE" if age > 300 else ""
            print("%s card %s run %s: heartbeat %d s ago (%s)%s" % (time.strftime("%H:%M"), card, run, age, line, flag), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "..", "out", "overnight"))
    a = ap.parse_args()
    srv = http.server.ThreadingHTTPServer((a.bind, a.port), Handler)
    srv.out = os.path.abspath(a.out)
    os.makedirs(srv.out, exist_ok=True)
    threading.Thread(target=report, daemon=True).start()
    print("listening on %s:%d, writing %s" % (a.bind, a.port, srv.out), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()

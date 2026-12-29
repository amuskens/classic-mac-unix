#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Serve an update repository folder over HTTP for a local test, with
byte ranges (which python3 -m http.server lacks) and, for testing resume
on a bad link, connections that break or crawl.

  python3 tools/update/serve.py REPO [--bind 127.0.0.1] [--port 8080]
        [--drop-every BYTES] [--rate BYTES_PER_S] [--delay SECONDS] [--log FILE]

--drop-every N closes each response after N bytes of its body, so a client
has to continue with Range requests. --rate limits each response, --delay
waits before each answer (a ping of seconds, as seen over Wi-Fi on a IIcx).
For a test only: a real server (nginx, Apache, Caddy) does ranges itself.
"""
import argparse
import http.server
import os
import re
import socketserver
import sys
import time
from pathlib import Path


def handler(root, drop_every, rate, delay, log):
    class H(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            if log:
                with open(log, "a") as f:
                    f.write("%s %s\n" % (time.strftime("%H:%M:%S"), fmt % args))

        def do_HEAD(self):
            self.answer(head=True)

        def do_GET(self):
            self.answer(head=False)

        def answer(self, head):
            if delay:
                time.sleep(delay)
            rel = self.path.split("?", 1)[0].lstrip("/")
            p = (root / rel).resolve()
            if root not in p.parents or not p.is_file() or ".." in rel.split("/"):
                self.send_error(404)
                return
            size = p.stat().st_size
            start, end = 0, size - 1
            status = 200
            rng = self.headers.get("Range")
            if rng:
                m = re.match(r"bytes=(\d*)-(\d*)$", rng.strip())
                if not m or (not m.group(1) and not m.group(2)):
                    self.send_error(416)
                    return
                if m.group(1):
                    start = int(m.group(1))
                    end = int(m.group(2)) if m.group(2) else size - 1
                else:
                    start = max(0, size - int(m.group(2)))
                if start >= size:
                    self.send_response(416)
                    self.send_header("Content-Range", f"bytes */{size}")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                end = min(end, size - 1)
                status = 206
            self.send_response(status)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Length", str(end - start + 1))
            if status == 206:
                self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
            self.send_header("Cache-Control", "no-cache" if "/channels/" in "/" + rel else "max-age=31536000")
            if drop_every:
                self.send_header("Connection", "close")
            self.end_headers()
            if head:
                return
            sent, budget = 0, drop_every or None
            with open(p, "rb") as f:
                f.seek(start)
                left = end - start + 1
                while left:
                    n = min(left, 4096)
                    if budget is not None:
                        n = min(n, budget - sent)
                        if n <= 0:
                            self.close_connection = True
                            self.wfile.flush()
                            self.connection.shutdown(2)
                            return
                    b = f.read(n)
                    self.wfile.write(b)
                    sent += len(b)
                    left -= len(b)
                    if rate:
                        time.sleep(len(b) / rate)

    return H


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("repo")
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--drop-every", type=int, default=0)
    ap.add_argument("--rate", type=int, default=0)
    ap.add_argument("--delay", type=float, default=0)
    ap.add_argument("--log")
    a = ap.parse_args()
    root = Path(a.repo).resolve()
    if not (root / "repo.conf").exists():
        sys.exit(f"serve: {root} is not an update repository")
    srv = Server((a.bind, a.port), handler(root, a.drop_every, a.rate, a.delay, a.log))
    print(f"serving {root} on http://{a.bind}:{srv.server_address[1]}/", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()

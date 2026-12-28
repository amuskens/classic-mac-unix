#!/usr/bin/env python3
"""A tiny IMAPS + SMTPS + STARTTLS test server for Mutt (docs/mail.md).

    python3 tools/linux-apps/mail-test-server.py DIR [--host 0.0.0.0]

Serves one account (user `copland`, password `macintosh`) with a mailbox
INBOX in memory, seeded with three messages. IMAPS listens on 9993, SMTPS
(implicit TLS) on 9465 and SMTP with STARTTLS on 9587; every message
submitted is written to DIR/sent/N.eml. The certificate is self-signed
(DIR/test.crt, CN and subjectAltName 10.0.2.2) so that the test has to
tell Mutt to trust it. It implements only what Mutt uses, is not secure
and is for testing only. Python 3.11 or newer, openssl on PATH.
"""
import argparse
import re
import socketserver
import ssl
import subprocess
import sys
import threading
from email import message_from_bytes
from pathlib import Path

USER, PASSWORD = "copland", "macintosh"
CRLF = b"\r\n"
SEED = [
    (b"From: Grace Hopper <grace@example.org>\r\nTo: copland@example.org\r\n"
     b"Subject: Welcome to Copland mail\r\nDate: Mon, 21 Dec 2026 09:00:00 +0000\r\n"
     b"Message-ID: <1@example.org>\r\nMIME-Version: 1.0\r\nContent-Type: text/plain; charset=us-ascii\r\n\r\n"
     b"Hello from a 68k Mac.\r\n\r\nIf you can read this, Mutt, OpenSSL and the\r\nnetwork stack all work.\r\n"),
    (b"From: Alan Kay <alan@example.org>\r\nTo: copland@example.org\r\n"
     b"Subject: Second message\r\nDate: Tue, 22 Dec 2026 10:30:00 +0000\r\n"
     b"Message-ID: <2@example.org>\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n"
     b"The best way to predict the future is to invent it.\r\n"),
    (b"From: Bill Atkinson <bill@example.org>\r\nTo: copland@example.org\r\n"
     b"Subject: Third message\r\nDate: Wed, 23 Dec 2026 11:45:00 +0000\r\n"
     b"Message-ID: <3@example.org>\r\nContent-Type: text/plain; charset=us-ascii\r\n\r\n"
     b"QuickDraw says hi.\r\n"),
]

lock = threading.Lock()
box = [{"uid": i + 1, "flags": set(), "data": m} for i, m in enumerate(SEED)]
next_uid = [len(SEED) + 1]
sent_dir = Path(".")
sent_n = [0]


def log(*a):
    print(*a, file=sys.stderr, flush=True)


def make_cert(d):
    key, cert = d / "test.key", d / "test.crt"
    if not cert.exists():
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "3", "-subj", "/CN=10.0.2.2",
                        "-addext", "subjectAltName=IP:10.0.2.2,IP:127.0.0.1", "-keyout", str(key), "-out", str(cert)],
                       check=True, capture_output=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    return ctx


# ---- IMAP -------------------------------------------------------------

def tokens(s):
    """Split an IMAP argument string into atoms, quoted strings and nested lists."""
    out, stack, i = [], [], 0
    cur = out
    while i < len(s):
        c = s[i]
        if c in " \t":
            i += 1
        elif c == "(":
            new = []
            cur.append(new)
            stack.append(cur)
            cur = new
            i += 1
        elif c == ")":
            cur = stack.pop()
            i += 1
        elif c == '"':
            m = re.match(r'"((?:[^"\\]|\\.)*)"', s[i:])
            cur.append(re.sub(r"\\(.)", r"\1", m.group(1)))
            i += len(m.group(0))
        else:
            m = re.match(r"[^ ()\"\[]+(?:\[[^\]]*\])?(?:<\d+(?:\.\d+)?>)?", s[i:])
            cur.append(m.group(0))
            i += len(m.group(0))
    return out


def seqset(spec, top):
    got = set()
    for part in spec.split(","):
        a, _, b = part.partition(":")
        lo = top if a == "*" else int(a)
        hi = lo if not b else (top if b == "*" else int(b))
        got.update(range(min(lo, hi), max(lo, hi) + 1))
    return got


def header_part(data):
    return data.split(b"\r\n\r\n", 1)[0] + b"\r\n\r\n"


def fields(data, names):
    want = {n.lower() for n in names}
    keep, take = [], False
    for line in header_part(data)[:-4].split(CRLF):
        if line[:1] in (b" ", b"\t"):
            if take:
                keep.append(line)
            continue
        take = line.split(b":", 1)[0].decode("latin-1").lower() in want
        if take:
            keep.append(line)
    return CRLF.join(keep) + b"\r\n\r\n"


class Imap(socketserver.StreamRequestHandler):
    def send(self, b):
        self.wfile.write(b if isinstance(b, bytes) else b.encode())
        self.wfile.flush()

    def handle(self):
        self.auth = False
        self.selected = False
        self.send("* OK [CAPABILITY IMAP4rev1 UIDPLUS] copland test server ready\r\n")
        while True:
            line = self.rfile.readline()
            if not line:
                return
            line = line.rstrip(b"\r\n").decode("latin-1")
            log("imap <", line[:200])
            tag, _, rest = line.partition(" ")
            cmd, _, args = rest.partition(" ")
            cmd = cmd.upper()
            try:
                if cmd == "UID":
                    sub, _, args = args.partition(" ")
                    self.dispatch(tag, "UID " + sub.upper(), args, uid=True)
                else:
                    if self.dispatch(tag, cmd, args, uid=False) == "bye":
                        return
            except Exception as e:  # keep serving
                log("imap error", repr(e))
                self.send(f"{tag} BAD {e}\r\n")

    def ok(self, tag, text="done"):
        self.send(f"{tag} OK {text}\r\n")

    def dispatch(self, tag, cmd, args, uid):
        with lock:
            if cmd == "CAPABILITY":
                self.send("* CAPABILITY IMAP4rev1 UIDPLUS\r\n")
            elif cmd == "LOGIN":
                u, p = tokens(args)[:2]
                if (u, p) != (USER, PASSWORD):
                    self.send(f"{tag} NO [AUTHENTICATIONFAILED] bad login\r\n")
                    return
                self.auth = True
                self.send(f"{tag} OK [CAPABILITY IMAP4rev1 UIDPLUS] logged in\r\n")
                return
            elif cmd in ("LIST", "LSUB"):
                a = tokens(args)
                if a[1] == "":
                    self.send(f'* {cmd} (\\Noselect) "/" ""\r\n')
                else:
                    self.send(f'* {cmd} () "/" "INBOX"\r\n')
            elif cmd in ("SELECT", "EXAMINE"):
                self.selected = True
                self.send(f"* {len(box)} EXISTS\r\n* 0 RECENT\r\n* FLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft)\r\n"
                          f"* OK [PERMANENTFLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft \\*)] ok\r\n"
                          f"* OK [UIDVALIDITY 1] ok\r\n* OK [UIDNEXT {next_uid[0]}] ok\r\n")
                self.send(f"{tag} OK [READ-WRITE] selected\r\n")
                return
            elif cmd == "STATUS":
                unseen = sum(1 for m in box if "\\Seen" not in m["flags"])
                self.send(f'* STATUS "INBOX" (MESSAGES {len(box)} RECENT 0 UIDNEXT {next_uid[0]} UIDVALIDITY 1 UNSEEN {unseen})\r\n')
            elif cmd in ("FETCH", "UID FETCH"):
                self.fetch(args, uid)
            elif cmd in ("STORE", "UID STORE"):
                self.store(args, uid)
            elif cmd in ("SEARCH", "UID SEARCH"):
                self.send("* SEARCH" + "".join(f" {m['uid'] if uid else i + 1}" for i, m in enumerate(box)) + "\r\n")
            elif cmd in ("EXPUNGE", "CLOSE"):
                n = 0
                for i in range(len(box) - 1, -1, -1):
                    if "\\Deleted" in box[i]["flags"]:
                        del box[i]
                        n += 1
                        if cmd == "EXPUNGE":
                            self.send(f"* {i + 1} EXPUNGE\r\n")
            elif cmd == "APPEND":
                self.append(tag, args)
                return
            elif cmd in ("CREATE", "SUBSCRIBE", "NOOP", "UID COPY", "COPY", "CHECK"):
                pass
            elif cmd == "LOGOUT":
                self.send(f"* BYE bye\r\n{tag} OK done\r\n")
                return "bye"
            else:
                self.send(f"{tag} BAD unknown command {cmd}\r\n")
                return
            self.ok(tag)

    def sel(self, spec, uid):
        if uid:
            top = max([m["uid"] for m in box] or [0])
            ids = seqset(spec, top)
            return [(i + 1, m) for i, m in enumerate(box) if m["uid"] in ids]
        ids = seqset(spec, len(box))
        return [(i + 1, m) for i, m in enumerate(box) if i + 1 in ids]

    def fetch(self, args, uid):
        spec, _, items = args.partition(" ")
        items = tokens(items)
        items = items[0] if len(items) == 1 and isinstance(items[0], list) else items
        if uid and "UID" not in items:
            items = ["UID"] + items
        for seq, m in self.sel(spec, uid):
            out = []
            data = m["data"]
            i = 0
            while i < len(items):
                it = items[i]
                u = it.upper()
                if u == "UID":
                    out.append(f"UID {m['uid']}".encode())
                elif u == "FLAGS":
                    out.append(("FLAGS (" + " ".join(sorted(m["flags"])) + ")").encode())
                elif u == "RFC822.SIZE":
                    out.append(f"RFC822.SIZE {len(data)}".encode())
                elif u == "INTERNALDATE":
                    out.append(b'INTERNALDATE "21-Dec-2026 09:00:00 +0000"')
                elif u.startswith("BODY.PEEK[") or u.startswith("BODY["):
                    sect = it[it.index("[") + 1:it.rindex("]")]
                    echo = sect
                    if sect.upper().startswith("HEADER.FIELDS"):
                        names = re.search(r"\((.*)\)", sect).group(1).split()
                        echo = "HEADER.FIELDS (" + " ".join(names) + ")"
                        body = fields(data, names)
                    elif sect.upper() == "HEADER":
                        body = header_part(data)
                    elif sect.upper() == "TEXT":
                        body = data.split(b"\r\n\r\n", 1)[1] if b"\r\n\r\n" in data else b""
                    else:
                        body = data
                    part = re.search(r"<(\d+)(?:\.(\d+))?>$", it)
                    out.append(f"BODY[{echo}] {{{len(body)}}}\r\n".encode() + body)
                    if "\\Seen" not in m["flags"] and u.startswith("BODY["):
                        m["flags"].add("\\Seen")
                elif u == "RFC822":
                    out.append(f"RFC822 {{{len(data)}}}\r\n".encode() + data)
                i += 1
            self.send(f"* {seq} FETCH (".encode() + b" ".join(out) + b")\r\n")

    def store(self, args, uid):
        spec, _, rest = args.partition(" ")
        t = tokens(rest)
        op, flags = t[0].upper(), t[1] if len(t) > 1 and isinstance(t[1], list) else [t[1]]
        for seq, m in self.sel(spec, uid):
            if op.startswith("+"):
                m["flags"].update(flags)
            elif op.startswith("-"):
                m["flags"].difference_update(flags)
            else:
                m["flags"] = set(flags)
            if not op.endswith(".SILENT"):
                self.send(f"* {seq} FETCH (FLAGS ({' '.join(sorted(m['flags']))}))\r\n")

    def append(self, tag, args):
        m = re.search(r"\{(\d+)\+?\}$", args)
        n = int(m.group(1))
        flags = set(re.findall(r"\\\w+", re.search(r"\(([^)]*)\)", args).group(1))) if "(" in args else set()
        if not args.rstrip().endswith("+}"):
            self.send("+ go ahead\r\n")
        data = self.rfile.read(n)
        self.rfile.readline()
        uid = next_uid[0]
        next_uid[0] += 1
        box.append({"uid": uid, "flags": flags, "data": data})
        self.send(f"{tag} OK [APPENDUID 1 {uid}] appended\r\n")


# ---- SMTP -------------------------------------------------------------

class Smtp(socketserver.StreamRequestHandler):
    starttls = False

    def send(self, s):
        self.wfile.write(s.encode())
        self.wfile.flush()

    def handle(self):
        ctx = self.server.ctx
        self.send("220 copland.test ESMTP\r\n")
        tls = self.starttls is False
        while True:
            line = self.rfile.readline()
            if not line:
                return
            line = line.rstrip(b"\r\n").decode("latin-1")
            log("smtp <", line[:200])
            verb = line.split(" ", 1)[0].upper()
            if verb in ("EHLO", "HELO"):
                caps = ["250-copland.test", "250-AUTH PLAIN LOGIN", "250-8BITMIME"]
                if self.starttls and not tls:
                    caps.append("250-STARTTLS")
                caps.append("250 SIZE 1000000")
                self.send("\r\n".join(caps) + "\r\n")
            elif verb == "STARTTLS" and self.starttls and not tls:
                self.send("220 go ahead\r\n")
                sock = ctx.wrap_socket(self.connection, server_side=True)
                self.rfile = sock.makefile("rb")
                self.wfile = sock.makefile("wb")
                self.connection = sock
                tls = True
            elif verb == "AUTH":
                parts = line.split()
                import base64
                if parts[1].upper() == "PLAIN":
                    cred = parts[2] if len(parts) > 2 else self.ask("")
                    _, u, p = base64.b64decode(cred).decode().split("\0")
                else:
                    u = base64.b64decode(self.ask("VXNlcm5hbWU6")).decode()
                    p = base64.b64decode(self.ask("UGFzc3dvcmQ6")).decode()
                self.send("235 ok\r\n" if (u, p) == (USER, PASSWORD) else "535 bad credentials\r\n")
            elif verb in ("MAIL", "RCPT", "RSET", "NOOP"):
                self.send("250 ok\r\n")
            elif verb == "DATA":
                self.send("354 end with <CRLF>.<CRLF>\r\n")
                body = []
                while True:
                    l = self.rfile.readline()
                    if l.rstrip(b"\r\n") == b".":
                        break
                    body.append(l[1:] if l.startswith(b"..") else l)
                with lock:
                    sent_n[0] += 1
                    p = sent_dir / f"{sent_n[0]}.eml"
                    p.write_bytes(b"".join(body))
                    log("smtp stored", p)
                self.send("250 queued\r\n")
            elif verb == "QUIT":
                self.send("221 bye\r\n")
                return
            else:
                self.send("502 not implemented\r\n")

    def ask(self, prompt):
        self.send(f"334 {prompt}\r\n")
        return self.rfile.readline().rstrip(b"\r\n").decode()


class TlsServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, addr, handler, ctx, implicit):
        self.ctx, self.implicit = ctx, implicit
        super().__init__(addr, handler)

    def get_request(self):
        sock, addr = super().get_request()
        if self.implicit:
            try:
                sock = self.ctx.wrap_socket(sock, server_side=True)
            except (ssl.SSLError, OSError) as e:
                log("tls handshake failed:", e)
                sock.close()
                raise OSError(e)
        return sock, addr


class Starttls(Smtp):
    starttls = True


def main():
    global sent_dir
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--host", default="127.0.0.1")
    a = ap.parse_args()
    d = Path(a.dir)
    sent_dir = d / "sent"
    sent_dir.mkdir(parents=True, exist_ok=True)
    ctx = make_cert(d)
    for port, handler, implicit in ((9993, Imap, True), (9465, Smtp, True), (9587, Starttls, False)):
        s = TlsServer((a.host, port), handler, ctx, implicit)
        threading.Thread(target=s.serve_forever, daemon=True).start()
    log("ready: imaps 9993, smtps 9465, starttls 9587; cert", d / "test.crt")
    threading.Event().wait()


if __name__ == "__main__":
    main()

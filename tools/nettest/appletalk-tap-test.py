#!/usr/bin/env python3
"""Linux test of macpapd on a real tap (docs/appletalk.md), without QEMU.

Runs as root on any Linux with /dev/net/tun (tools/nettest/appletalk-tap-test.sh
starts it in the build container). Plays both neighbours of macpapd:

  - a Mac: makes the tap "atmacN" the way macbox does (owner uid 1000) and
    speaks EtherTalk on it, as the Chooser and LaserWriter 8 do: AARP, an
    NBP lookup, PAP status, a query job, then a print job;
  - macprintd: a SOCK_SEQPACKET listener speaking the protocol of
    docs/printing-spec.md 3.1, which records what arrives and who sent it.

  appletalk-tap-test.py MACPAPD [OUTDIR]
"""
import fcntl, os, socket, struct, subprocess, sys, tempfile, threading, time

MACPAPD = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else tempfile.mkdtemp()
os.makedirs(OUT, exist_ok=True)
results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(("PASS" if ok else "FAIL") + ": " + name + (" - " + detail if detail else ""), flush=True)


# ----------------------------------------------------------------- macprintd
run = tempfile.mkdtemp(prefix="mp")
os.chmod(run, 0o755)
sock_path = os.path.join(run, "socket")
lsock = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
lsock.bind(sock_path)
os.chmod(sock_path, 0o666)
lsock.listen(4)
jobs = []


def serve():
    while True:
        c, _ = lsock.accept()
        pid, uid, gid = struct.unpack("3i", c.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
        job = {"uid": uid, "data": b"", "types": []}
        jobs.append(job)
        while True:
            p = c.recv(70000)
            if not p:
                break
            t, n = p[:4], struct.unpack("=I", p[4:8])[0]
            body = p[8:]
            job["types"].append(t)
            assert len(body) == n, (t, n, len(body))
            if t == b"JOB ":
                kind, pages, w, h = struct.unpack("=IIii", body[:16])
                name, app, printer = (body[16:80], body[80:112], body[112:144])
                job.update(kind=kind, w=w, h=h, name=name.rstrip(b"\0"), app=app.rstrip(b"\0"),
                           printer=printer.rstrip(b"\0"))
            elif t == b"DATA":
                job["data"] += body
            elif t == b"END ":
                c.send(b"OK  " + struct.pack("=I", 4) + struct.pack("=I", 42))
            elif t == b"ABRT":
                break
        c.close()


threading.Thread(target=serve, daemon=True).start()

# ----------------------------------------------------------------- the tap
TUNSETIFF, TUNSETOWNER, TUNSETGROUP = 0x400454ca, 0x400454cc, 0x400454ce
IFF_TAP, IFF_NO_PI, IFF_UP, IFF_NOARP = 0x0002, 0x1000, 0x1, 0x80
tap = os.open("/dev/net/tun", os.O_RDWR)
ifr = fcntl.ioctl(tap, TUNSETIFF, struct.pack("16sH", b"atmac%d", IFF_TAP | IFF_NO_PI))
ifname = ifr[:16].rstrip(b"\0").decode()
fcntl.ioctl(tap, TUNSETOWNER, 1000)
fcntl.ioctl(tap, TUNSETGROUP, 1000)
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
flags = struct.unpack("16sH", fcntl.ioctl(s, 0x8913, struct.pack("16sH", ifname.encode(), 0)))[1]
fcntl.ioctl(s, 0x8914, struct.pack("16sH", ifname.encode(), flags | IFF_UP | IFF_NOARP))
print(f"tap {ifname} up", flush=True)

conf = os.path.join(run, "printers.conf")
with open(conf, "w") as f:
    f.write('# test\nprinter Office ipp ipp://x/\nappletalk "Linux Printer" Office\nappletalk Lab\n')
os.chmod(conf, 0o644)
log = open(os.path.join(OUT, "macpapd.log"), "w")
daemon = subprocess.Popen([MACPAPD, "-f", conf, "-s", sock_path, "-v"], stdout=log, stderr=subprocess.STDOUT)

# ----------------------------------------------------------------- the Mac
MYMAC = bytes.fromhex("525400123456")
BCAST = bytes.fromhex("090007ffffff")
DDP_SNAP = bytes.fromhex("aaaa03080007809b")
AARP_SNAP = bytes.fromhex("aaaa0300000080f3")
NET, NODE = 0xFF3A, 77
os.set_blocking(tap, False)
peer_mac = None


def send(dst, snap, payload):
    f = dst + MYMAC + struct.pack(">H", len(payload) + 8) + snap + payload
    os.write(tap, f.ljust(60, b"\0"))


def cksum(b):
    ck = 0
    for x in b:
        ck = (ck + x) & 0xFFFF
        ck = ((ck << 1) | (ck >> 15)) & 0xFFFF
    return ck or 0xFFFF


def ddp(dnet, dnode, dsock, ssock, typ, data):
    h = struct.pack(">HHHHBBBBB", 13 + len(data), 0, dnet, NET, dnode, NODE, dsock, ssock, typ)
    c = cksum(h[4:] + data)
    h = h[:2] + struct.pack(">H", c) + h[4:]
    send(BCAST if dnode == 255 or not peer_mac else peer_mac, DDP_SNAP, h + data)


def frames(timeout=2.0):
    """Every frame from the tap until TIMEOUT passes quietly"""
    out, end = [], time.time() + timeout
    while time.time() < end:
        try:
            f = os.read(tap, 2000)
        except BlockingIOError:
            time.sleep(0.01)
            continue
        out.append(f)
        end = time.time() + 0.3
    return out


def parse(f):
    n = struct.unpack(">H", f[12:14])[0]
    if n > 1500 or f[14:22] not in (DDP_SNAP, AARP_SNAP):
        return None
    p = f[22:14 + n]
    if f[14:22] == AARP_SNAP:
        return ("aarp", f, p)
    ln = struct.unpack(">H", p[:2])[0] & 0x3FF
    ck = struct.unpack(">H", p[2:4])[0]
    assert ck == 0 or ck == cksum(p[4:ln]), "bad DDP checksum"
    dnet, snet = struct.unpack(">HH", p[4:8])
    return ("ddp", f, dict(dnet=dnet, snet=snet, dnode=p[8], snode=p[9], dsock=p[10], ssock=p[11], type=p[12],
                           data=p[13:ln]))


time.sleep(1.0)  # (macpapd finds the tap)

# AARP: who has ff00.253?
send(BCAST, AARP_SNAP, struct.pack(">HHBBH", 1, 0x809B, 6, 4, 1) + MYMAC + bytes((0, NET >> 8, NET & 255, NODE))
     + bytes(6) + bytes((0, 0xFF, 0, 253)))
got = [parse(f) for f in frames()]
aarp = [g for g in got if g and g[0] == "aarp"]
check("AARP: macpapd answers for ff00.253", len(aarp) == 1 and aarp[0][2][7] == 2 and aarp[0][1][:6] == MYMAC,
      f"{len(got)} frames")
peer_mac = aarp[0][2][8:14] if aarp else None
check("AARP: its Ethernet address is not the tap's", peer_mac is not None and
      peer_mac != open(f"/sys/class/net/{ifname}/address").read().strip().replace(":", "").encode()
      and peer_mac[0] & 2)

# NBP: =:LaserWriter@*, broadcast as the Chooser does
ent = struct.pack(">HBBB", NET, NODE, 0xFD, 0)
ddp(0, 255, 2, 0xFD, 2, bytes((0x21, 7)) + ent + b"\x01=" + b"\x0bLaserWriter" + b"\x01*")
got = [parse(f) for f in frames()]
nbp = [g[2] for g in got if g and g[0] == "ddp" and g[2]["type"] == 2]
names = []
if nbp:
    d = nbp[0]["data"]
    i = 2
    while i < len(d):
        net, node, sk, en = struct.unpack(">HBBB", d[i:i + 5])
        i += 5
        o = d[i + 1:i + 1 + d[i]]; i += 1 + d[i]
        t = d[i + 1:i + 1 + d[i]]; i += 1 + d[i]
        z = d[i + 1:i + 1 + d[i]]; i += 1 + d[i]
        names.append((o.decode(), t.decode(), z.decode(), net, node, sk))
check("NBP: the Chooser finds both printers", [n[0] for n in names] == ["Linux Printer", "Lab"], str(names))
lw = names[0] if names else ("", "", "", 0xFF00, 253, 0x80)

# PAP
WS, RS = 0xFC, 0xFB
tid = [1000]


def atp_req(user, data=b"", xo=True, bitmap=1):
    tid[0] += 1
    ddp(lw[3], lw[4], lw[5], WS, 3, bytes((0x60 if xo else 0x40, bitmap)) + struct.pack(">H", tid[0]) + user + data)
    return tid[0]


def atp(g):
    d = g["data"]
    return dict(ctrl=d[0], bm=d[1], tid=struct.unpack(">H", d[2:4])[0], user=d[4:8], data=d[8:], dsock=g["dsock"],
                ssock=g["ssock"])


def ddps(timeout=2.0):
    return [atp(g[2]) for g in map(parse, frames(timeout)) if g and g[0] == "ddp" and g[2]["type"] == 3]


atp_req(bytes((0, 8, 0, 0)), xo=False)
st = ddps()
check("PAP SendStatus", len(st) == 1 and st[0]["user"][1] == 9 and st[0]["data"][5:5 + st[0]["data"][4]] ==
      b"status: idle", str(st))


def job(connid, payload):
    """One PAP connection: open, answer macpapd's reads, read its answer"""
    t = atp_req(bytes((connid, 1, 0, 0)), bytes((RS, 8, 0, 0)))
    pk = ddps(1.0)
    reply = [p for p in pk if p["user"][1] == 2]
    reads = [p for p in pk if p["user"][1] == 3]
    ok = len(reply) == 1 and reply[0]["data"][2:4] == b"\0\0" and len(reads) == 1
    ddp(lw[3], lw[4], lw[5], WS, 3, bytes((0xC0, 0)) + struct.pack(">H", t) + bytes(4))  # TRel
    off, sent_eof = 0, False
    while reads and not sent_eof:
        r = reads[-1]
        assert r["dsock"] == RS
        for i in range(8):
            chunk = payload[off:off + 512]
            off += len(chunk)
            sent_eof = off >= len(payload)
            ctrl = 0x80 | (0x10 if sent_eof or i == 7 else 0)
            ddp(lw[3], lw[4], lw[5], RS, 3, bytes((ctrl, i)) + struct.pack(">H", r["tid"]) +
                bytes((connid, 4, int(sent_eof), 0)) + chunk)
            if sent_eof:
                break
        pk = ddps(1.5)
        rels = [p for p in pk if p["ctrl"] & 0xC0 == 0xC0 and p["tid"] == r["tid"]]
        ok = ok and len(rels) == 1
        reads = [p for p in pk if p["ctrl"] & 0xC0 == 0x40 and p["user"][1] == 3]
    # read macpapd's output until EOF
    out, eof = b"", False
    for i in range(1, 20):
        t = atp_req(bytes((connid, 3, 0, i)), bitmap=0xFF)
        for p in ddps(1.5):
            if p["ctrl"] & 0xC0 == 0x80 and p["tid"] == t:
                out += p["data"]
                eof = eof or bool(p["user"][2])
        ddp(lw[3], lw[4], lw[5], WS, 3, bytes((0xC0, 0)) + struct.pack(">H", t) + bytes(4))
        if eof:
            break
    atp_req(bytes((connid, 6, 0, 0)))
    closed = [p for p in ddps(1.0) if p["user"][1] == 7]
    return ok and eof and len(closed) == 1, out


query = (b"%!PS-Adobe-3.0 Query\r%%?BeginFeatureQuery: *LanguageLevel\r(code)\r%%?EndFeatureQuery: Unknown\r"
         b"%%?BeginFontQuery: Times-Roman Chicago\r%%?EndFontQuery: *\r"
         b"%%?BeginPrinterQuery\r%%?EndPrinterQuery: Unknown\r%%EOF\r")
ok, out = job(1, query)
check("PAP query job: answered", ok and out == b'"2"\r/Times-Roman:Yes\n/Chicago:No\n*\n1\r(2014.106)\r'
      b'(LaserWriter 16/600 PS)\r', repr(out))
check("PAP query job: not printed", not jobs)

body = b"".join(b"%d 0 moveto (line %d) show\r" % (i, i) for i in range(900))
ps = (b"%!PS-Adobe-3.0\r%%Title: (Report.txt)\r%%Creator: (SimpleText)\r%%BoundingBox: 0 0 612 792\r"
      b"%%EndComments\r" + body + b"showpage\r%%EOF\r")
ok, out = job(2, ps)
time.sleep(0.5)
check("PAP print job: complete, no error back", ok and out == b"", repr(out[:100]))
j = jobs[0] if jobs else {}
check("macprintd: one job, JOB DATA.. END", len(jobs) == 1 and j["types"][0] == b"JOB " and
      j["types"][-1] == b"END " and all(t == b"DATA" for t in j["types"][1:-1]), str(j.get("types")))
check("macprintd: kind 2, printer Office, title and app", j.get("kind") == 2 and j.get("printer") == b"Office" and
      j.get("name") == b"Report.txt" and j.get("app") == b"SimpleText" and (j.get("w"), j.get("h")) == (612, 792))
check("macprintd: the PostScript arrived unchanged", j.get("data") == ps, f"{len(j.get('data', b''))} of {len(ps)}")
check("macprintd: sent as the Mac's user (SO_PEERCRED uid 1000)", j.get("uid") == 1000, str(j.get("uid")))
with open(os.path.join(OUT, "job.ps"), "wb") as f:
    f.write(j.get("data", b""))

# macpapd's privileges
st = open(f"/proc/{daemon.pid}/status").read()
uid = [l for l in st.splitlines() if l.startswith("Uid:")][0].split()[1:]
capeff = int([l for l in st.splitlines() if l.startswith("CapEff:")][0].split()[1], 16)
check("macpapd's frame parser runs as nobody with CAP_NET_RAW only",
      uid == ["65534"] * 4 and capeff == 1 << 13, f"uid {uid} caps {capeff:#x}")
kids = open(f"/proc/{daemon.pid}/task/{daemon.pid}/children").read().split()
bst = open(f"/proc/{kids[0]}/status").read() if kids else ""
buid = [l for l in bst.splitlines() if l.startswith("Uid:")][0].split()[1:] if bst else []
bcap = int([l for l in bst.splitlines() if l.startswith("CapEff:")][0].split()[1], 16) if bst else -1
check("macpapd's broker runs as nobody with CAP_SETUID and CAP_SETGID only",
      len(kids) == 1 and buid == ["65534"] * 4 and bcap == (1 << 7) | (1 << 6), f"children {kids} uid {buid} caps {bcap:#x}")

# the Mac goes away: the link is dropped
os.close(tap)
time.sleep(1.0)
text = open(os.path.join(OUT, "macpapd.log")).read()
check("macpapd: link dropped when the tap went", f"{ifname}: link gone" in text)

# macbox starts again: the tap comes back, down at first (macpapd binds to
# it then) and up a moment later, as NetMacboxPrepare makes it
tap = os.open("/dev/net/tun", os.O_RDWR)
fcntl.ioctl(tap, TUNSETIFF, struct.pack("16sH", ifname.encode(), IFF_TAP | IFF_NO_PI))
fcntl.ioctl(tap, TUNSETOWNER, 1000)
time.sleep(1.0)
flags = struct.unpack("16sH", fcntl.ioctl(s, 0x8913, struct.pack("16sH", ifname.encode(), 0)))[1]
fcntl.ioctl(s, 0x8914, struct.pack("16sH", ifname.encode(), flags | IFF_UP | IFF_NOARP))
os.set_blocking(tap, False)
time.sleep(0.5)
send(BCAST, AARP_SNAP, struct.pack(">HHBBH", 1, 0x809B, 6, 4, 1) + MYMAC + bytes((0, NET >> 8, NET & 255, NODE))
     + bytes(6) + bytes((0, 0xFF, 0, 253)))
got = [parse(f) for f in frames()]
check("macpapd answers on a tap that was down when it bound to it",
      any(g and g[0] == "aarp" for g in got), f"{len(got)} frames")
os.close(tap)
daemon.terminate()
daemon.wait(5)
log.close()
text = open(os.path.join(OUT, "macpapd.log")).read()
print(text)
print(f"{sum(results)}/{len(results)} passed")
sys.exit(0 if all(results) else 1)

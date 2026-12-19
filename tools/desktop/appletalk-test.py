"""Network-isolated EtherTalk smoke test with a tiny AFP guest server.

Run from the repo root after scripts/build.sh. Only the test peer and
the virtual SONIC NIC see the AppleTalk traffic. No host shares needed.
"""
from pathlib import Path
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

MAC = bytes.fromhex("020000000007")
DDP = bytes.fromhex("aaaa03080007809b")
AARP = bytes.fromhex("aaaa0300000080f3")
ADDRESS = bytes.fromhex("00002a07")
TEXT = b"AppleTalk!\n"
peer = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
peer.bind(("127.0.0.1", 0))


def reply(dest, addr, snap, data):
    frame = dest + MAC + struct.pack("!H", len(data) + 8) + snap + data
    peer.sendto(frame, addr)


def serve():
    while True:
        msg, addr = peer.recvfrom(2048)
        src, snap, p = msg[6:12], msg[14:22], msg[22:]
        if snap == AARP and p[24:28] == ADDRESS:
            reply(src, addr, AARP, p[:6] + b"\0\2" + MAC + ADDRESS + src + p[14:18])
        if snap != DDP or len(p) < 21 or p[12:14] != b"\x03\x60":
            continue
        op, code, data = p[17], bytes(4), b""
        if op == 4:  # ASP OpenSession
            code = bytes((137, 2, 0, 0))
        elif op == 2:
            assert p[10] == 137 and p[18] == 2
            cmd = p[21]
            if cmd == 18:
                assert b"No User Authent" in p
            elif cmd == 24:
                assert p[26:32] == b"Public"
                data = bytes.fromhex("00200001")
            elif cmd == 9:
                if p[35:37] == b"\0\1":
                    data = bytes.fromhex("024001400001100000060000000b06") + b"ReadMe\0"
                else:
                    code = struct.pack("!i", -5018)  # end of enumeration
            elif cmd == 26:
                assert p[35:41] == b"ReadMe"
                data = bytes.fromhex("00000008")
            elif cmd == 27:
                data = TEXT
            else:
                assert cmd == 4  # CloseFork
        else:
            assert op == 1
        atp = b"\x03\x90\0" + p[15:17] + code + data
        header = struct.pack("!HH", 12 + len(atp), 0) + p[6:8] + p[4:6]
        reply(src, addr, DDP, header + bytes((p[9], p[8], p[11], p[10])) + atp)


threading.Thread(target=serve, daemon=True).start()
port = peer.getsockname()[1]
nic = f"socket,model=dp83932,udp=127.0.0.1:{port},localaddr=127.0.0.1:0"
d = Desk("out/appletalk-test", [], geometry="800x600x8",
         append="desktop rootshell nodhcp", ethernet=nic)
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 60, .5)
    d.serial().sendall(b"\n")
    time.sleep(1)
    d.sh("ifconfig eth0 up")
    for address, action in [("atalk://42.7:4/Public", 0), ("Public", 1)]:
        # m68k struct net_request: 512 bytes of strings and one big-endian int.
        d.sh(f"printf '%-512s' {address} | tr ' ' '\\000' >/tmp/r; "
             f"printf '\\000\\000\\000\\00{action}' >>/tmp/r")
        status = d.sh("su mac -c 'doas -n /usr/bin/desk netmount' </tmp/r | od -tx1")
        assert "0000000 00 00 00 00" in status, status
        if not action:
            result = d.sh("su mac -c 'cat /run/desk/Network/Public/ReadMe'")
            assert TEXT.decode() in result, result
            print("PASS: AppleShare login, directory listing and file read via EtherTalk")
    assert "gone" in d.sh("test ! -e /run/desk/Network/Public && echo gone")
    print("PASS: disconnect")
finally:
    d.finish()

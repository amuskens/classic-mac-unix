"""Exercise Users and Special on a disposable QEMU initramfs with mock audio."""
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

requests = []


def bridge(listener):
    conn, _ = listener.accept()
    with conn, conn.makefile("rb") as stream:
        while len(block := stream.read(369)) == 369:
            requests.append(chr(block[0]))
            if block[:1] == b'?':
                conn.sendall(b'!' + bytes([128]) * 368)


def special(row):
    d.ptr_home()
    d.ptr_to(266, 10)
    d.press()
    d.ptr_to(266, 28 + row * 16)
    d.release()
    time.sleep(.5)


def enter(*fields):
    for i, field in enumerate(fields):
        if i:
            d.key('tab', .14)
        for c in field:
            d.key(c, .12)
    d.key('ret', 1)


def check_session(user):
    assert d.sh("stat -c %U /run/desk/socket").strip() == user
    assert user in d.sh("ps | grep '[d]eskfinder$'")
    print('Finder running as', user)


def exercise():
    assert d.wait_for(lambda: 'rcS: done' in d.log_text(), 90, .5)
    d.serial().sendall(b'\n')
    # The image's mac has no password: the desktop asks for one first, and
    # nothing runs as mac until then (docs/accounts.md, "First password").
    assert d.wait_for(lambda: 'first password' in d.desk_log(), 30, 1)
    time.sleep(2)
    d.screen('first-password')
    assert not d.sh("ps -o user,args | grep -v grep | grep '^mac'").strip()
    d.key('tab')    # keep the user name, mac
    enter('short', 'short')
    enter('testpass', 'testpass')
    assert d.wait_for(lambda: 'yes' in d.sh('pidof deskfinder >/dev/null && echo yes'), 60, 2)
    check_session('mac')
    time.sleep(3)
    d.ptr_home()
    d.point_to_panel("Users")
    d.release()
    time.sleep(.5)
    d.click(240, 402)
    enter('alice', 'testpass', 'passtest', 'passtest')
    d.screen('created')
    # Check the lock eligibility probe, including account expiry.
    probe = "desk-auth alice </dev/null; echo $?"
    assert d.sh(probe).strip() == '3'
    d.sh("cp -p /etc/shadow /root/saved; sed -i '/^alice:/s/:::$/::1:/' /etc/shadow")
    assert d.sh(probe).strip() == '1'
    d.sh("mv /root/saved /etc/shadow")
    assert 'staff' in d.sh('id alice')
    for expected in ('disabled', 'enabled'):
        d.key('down')
        d.click(453, 402)
        enter('testpass')
        assert d.sh("""grep -q '^alice:!' /etc/shadow && echo disabled || echo enabled""").strip() == expected
        print('alice', expected)
    d.key('ret')
    special(5)
    enter('wrong')
    locked = d.screen('wrong')
    d.key('esc')
    assert d.screen() == locked
    enter('testpass')
    assert d.screen() != locked
    special(6)
    enter('alice', 'passtest')
    check_session('alice')
    special(7)
    d.key('ret', 1)
    d.screen('login')
    assert d.sh('test ! -S /run/desk/socket && echo gone').strip() == 'gone'
    enter('mac', 'testpass')
    check_session('mac')
    print('Audio requests', requests)
    assert requests.count('?') >= 3 and not {'A', 'M'}.intersection(requests)


with tempfile.TemporaryDirectory(dir='/tmp') as tmp, socket.socket(socket.AF_UNIX) as listener:
    path = tmp + '/audio'
    listener.bind(path)
    listener.listen()
    threading.Thread(target=bridge, args=(listener,), daemon=True).start()
    d = Desk('out/users-test', [], geometry='800x600x8', append='desktop rootshell',
             audio_socket=path, test_password=False)
    try:
        exercise()
    except Exception:
        d.screen('failure')
        raise
    finally:
        d.finish()

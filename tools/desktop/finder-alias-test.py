"""Desktop drops in disposable QEMU. Add --apps for a SimpleText launch."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'appmacs'))
from deskqemu import Desk

apps = '--apps' in sys.argv
disks = ['out/across-console.dsk', 'out/appbase.dsk'] if apps else []
d = Desk('out/finder-alias-test', disks, geometry='800x600x8', append='desktop rootshell')


def drop(x, y):
    d.ptr_to(x, 117)
    d.press()
    d.ptr_to(610, y)
    d.release()
    time.sleep(.6)


def check(expr):
    assert d.sh('cd /home/mac && ' + expr + ' && echo ok').strip() == 'ok', expr


try:
    assert d.wait_for(lambda: 'rcS: done' in d.log_text(), 90, .5)
    d.serial().sendall(b'\n')
    time.sleep(2)
    d.ptr_home()
    check("""su mac -c 'cd ~/Documents && mkdir .finf && touch Alpha Beta.macapp Note &&
        echo APPLTEST12345678 >.finf/Alpha'""".replace('\n', ' '))
    d.key('meta_l-shift-o', 1)
    drop(88, 125)
    drop(88, 215)
    drop(201, 305)
    drop(314, 395)
    d.screen('dropped')
    check('test -f Documents/Alpha && test -f Documents/.finf/Alpha && '
          'test -f Documents/Beta.macapp && test ! -e Documents/Note && test -f Desktop/Note')
    for leaf, target in [('Alpha alias', 'Alpha'), ('Alpha alias 2', 'Alpha'),
                         ('Beta.macapp alias', 'Beta.macapp')]:
        check(f"""test "$(readlink 'Desktop/{leaf}')" = "/home/mac/Documents/{target}" """)
    d.click(610, 215)
    d.key('meta_l-backspace', .7)
    check("test -L '.Trash/Alpha alias 2' && test -f Documents/Alpha && test -L 'Desktop/Alpha alias'")
    if apps:
        d.click(150, 260)
        d.key('meta_l-w')
        d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText")
        d.key('meta_l-shift-a', 1)
        x = 201 if d.sh('test -f /etc/macbox/apps/Photoshop && echo yes').strip() else 88
        drop(x, 490)
        check("""test "$(readlink 'Desktop/SimpleText alias')" = /etc/macbox/apps/SimpleText""")
        d.click(610, 490, True)
        assert d.wait_log('/run/desk/desk.log', 'app SimpleText.*surfaces', 90)
        d.screen('launched')
except Exception:
    d.screen('failure')
    raise
finally:
    d.finish()

"""Drag apps to the Dock in a disposable QEMU guest. --apps launches SimpleText."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'appmacs'))
from deskqemu import Desk

apps = '--apps' in sys.argv
disks = ['out/across-console.dsk', 'out/appbase.dsk'] if apps else []
d = Desk('out/finder-dock-test', disks, geometry='800x600x8', append='desktop rootshell')


def drag(x, y, tx, ty):
    d.ptr_to(x, y)
    d.press()
    d.ptr_to(tx, ty)
    d.release()
    time.sleep(.6)


def check(expr):
    assert d.sh('cd /home/mac && ' + expr + ' && echo ok').strip() == 'ok', expr


def menu(y):
    # Show in Finder opens a folder, hiding the Dock before the next menu.
    d.ptr_to(417, d.sh_ - 1)
    d.press()
    time.sleep(.75)
    d.ptr_to(417, y)
    d.screen('menu')
    d.release()
    time.sleep(.8)


try:
    assert d.wait_for(lambda: 'rcS: done' in d.log_text(), 90, .5)
    d.serial().sendall(b'\n')
    time.sleep(2)
    d.ptr_home()
    check("su mac -c 'cd ~/Documents && mkdir .finf && touch Alpha Beta.macapp && "
          "echo APPLttxt12345678 >.finf/Alpha'")
    d.key('meta_l-shift-o', 1)
    drag(88, 117, 610, 190)
    # With Documents open, the drag must reach the bottom edge to reveal the Dock.
    drag(610, 190, 400, d.sh_ - 1)
    check("test -f Documents/Alpha && test -L 'Desktop/Alpha alias' && "
          'test "$(cat .dock-pins)" = /home/mac/Documents/Alpha')
    drag(88, 117, 400, d.sh_ - 1)
    check('test "$(cat .dock-pins)" = /home/mac/Documents/Alpha')
    d.screen('pinned')
    check('kill $(pidof deskfinder)')
    time.sleep(1)
    d.sh("su mac -c deskfinder >/tmp/finder.log 2>&1 & true")
    time.sleep(2)
    d.ptr_to(417, 575)
    d.screen('restarted')
    menu(494)
    assert d.desk_log().count('"Documents" 470x292') == 2
    d.screen('revealed')
    menu(510)
    check('test ! -s .dock-pins && test -f Documents/Alpha')
    d.key('f12')  # Always visible, even without reaching the edge.
    drag(201, 117, 400, 575)
    check('test "$(cat .dock-pins)" = /home/mac/Documents/Beta.macapp && test -f Documents/Beta.macapp')
    d.key('f12')  # Restore automatic hiding.
    drag(88, 117, 400, d.sh_ - 1)
    check('test "$(tail -n 1 .dock-pins)" = /home/mac/Documents/Alpha')
    if apps:
        d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText")
        # The real SimpleText profile follows both test pins, Beta and Alpha.
        d.click(480, 575)
        assert d.wait_log('/var/log/macbox-app-mac-SimpleText-1.log', 'sent first active window layout', 90)
        d.screen('launched')
except Exception:
    d.screen('failure')
    raise
finally:
    d.finish()

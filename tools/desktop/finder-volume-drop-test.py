"""Verify local desktop placement and reversible Trash on a second filesystem."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'appmacs'))
from deskqemu import Desk

d = Desk('out/finder-volume-drop', [], geometry='800x600x8', append='desktop rootshell')


def drop(x, y, tx, ty):
    d.ptr_to(x, y)
    d.press()
    d.ptr_to(tx, ty)
    d.release()
    time.sleep(.8)


def check(expr):
    assert d.sh('cd /home/mac && ' + expr + ' && echo ok').strip() == 'ok', expr


try:
    assert d.wait_for(lambda: 'rcS: done' in d.log_text(), 90, .5)
    d.serial().sendall(b'\n')
    time.sleep(2)
    check("mkdir Downloads/Share && mount -t tmpfs -o uid=501,gid=20,mode=700 tmpfs Downloads/Share && "
          "su mac -c 'cd ~/Downloads/Share && echo sample > alpha && echo test > beta'")
    d.ptr_home()
    d.key('alt-meta_l-l', .8)
    d.click(88, 118, True)
    time.sleep(.8)
    drop(120, 154, 610, 245)
    d.screen('copy')
    check('cmp Downloads/Share/alpha Desktop/alpha')
    drop(234, 154, 750, 550)
    d.screen('remote')
    check('test ! -e Downloads/Share/beta && grep -q test Downloads/Share/.Trash-501/beta')
    drop(610, 245, 750, 550)
    d.screen('local')
    check('test ! -e Desktop/alpha && cmp Downloads/Share/alpha .Trash/alpha')
    d.click(750, 550, True)
    time.sleep(.8)
    d.screen("trash")
    d.click(264, 190, True)
    time.sleep(.8)
    d.screen("volume")
    d.click(184, 226)
    d.key("meta_l-y", .8)
    check("grep -q test Downloads/Share/beta && test ! -e Downloads/Share/.Trash-501/beta")
finally:
    d.finish()

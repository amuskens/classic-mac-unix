"""Exercise Finder's hold and Control-click menus using disposable files in QEMU."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'appmacs'))
from deskqemu import Desk

d = Desk('out/finder-context-test', [], geometry='800x600x8', append='desktop rootshell')


def check(expr):
    assert d.sh('cd /home/mac && ' + expr + ' && echo ok').strip() == 'ok', expr


def choose(x, y, row, name, control=False):
    d.ptr_to(x, y)
    if control:
        d.monitor('sendkey ctrl 450', .08)
        d.monitor('mouse_button 1', .12)
        d.release()
    else:
        d.press()
        time.sleep(.65)
    d.screen(name)
    if control:
        d.click(x+60, y+12+row*16)
    else:
        d.ptr_to(x+60, y+12+row*16)
        d.release()
    time.sleep(.55)


try:
    assert d.wait_for(lambda: 'rcS: done' in d.log_text(), 90, .5)
    d.serial().sendall(b'\n')
    time.sleep(2)
    d.ptr_home()
    check("su mac -c 'cd ~/Documents && mkdir Box .rsrc && echo original >Alpha && "
          "echo fork >.rsrc/Alpha && touch CutMe'")
    d.key('meta_l-shift-o', 1)
    choose(88, 117, 4, 'copy')
    choose(201, 117, 5, 'paste-into', True)
    check('cmp Documents/Alpha Documents/Box/Alpha && cmp Documents/.rsrc/Alpha Documents/Box/.rsrc/Alpha')
    choose(314, 117, 3, 'cut')
    check('test -f Documents/CutMe')
    choose(201, 117, 5, 'move')
    check('test ! -e Documents/CutMe && test -f Documents/Box/CutMe')
    choose(88, 117, 8, 'rename', True)
    d.type('apple')
    d.key('ret', .5)
    check('test -f Documents/apple && test -f Documents/.rsrc/apple')
    choose(88, 117, 1, 'info')
    d.screen('get-info')
    d.key('esc')
    choose(88, 117, 11, 'share')
    assert '"Sharing" 430x236' in d.desk_log()
    d.screen('sharing')
    d.key('ret', 1)
    check('cmp Documents/apple Mac/apple && cmp Documents/.rsrc/apple Mac/.rsrc/apple')
    d.screen('shared')
except Exception:
    d.screen('failure')
    raise
finally:
    d.finish()

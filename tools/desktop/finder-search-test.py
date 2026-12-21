"""Indexed Finder search in disposable QEMU (docs/search.md).

Makes 20,000 files in nested folders in the mac account, waits for
deskindex to index them, times queries on the m68k guest, checks that the
indexer uses no CPU while nothing changes, and drives the search window
and Quick Search. QEMU timings are not real-Mac measurements.

Run from the repository root with out/vmlinux and out/initramfs.cpio.gz.
"""
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'appmacs'))
from deskqemu import Desk

FILES = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
d = Desk('out/finder-search-test', [], geometry='800x600x8', ram=256, append='desktop rootshell')
INDEX = '/home/mac/.cache/finder/index'


def sh(cmd, timeout=600):
    return d.sh(cmd, timeout)


def status():
    return sh(f'deskindex --status {INDEX} 2>&1').strip()


def entries():
    m = re.match(r'(\d+) entries', status())
    return int(m.group(1)) if m else 0


def cpu(pid):
    """utime + stime of a process, in clock ticks"""
    out = sh(f'cut -d" " -f14,15 /proc/{pid}/stat').split()
    return sum(int(x) for x in out) if len(out) == 2 else -1


def finder_window(title, after=0):
    """Finder logs its windows as 'client Finder: window N "TITLE"'."""
    return d.wait_for(lambda: len(re.findall(f'window \\d+ "{re.escape(title)}"', d.desk_log())) > after, 20, 1)


def windows_named(title):
    return len(re.findall(f'window \\d+ "{re.escape(title)}"', d.desk_log()))


def stop_indexer():
    sh('kill $(pidof deskindex) 2>/dev/null; sleep 2')


def restart_indexer():
    stop_indexer()
    sh("su mac -c 'cd ~ && setsid deskindex </dev/null >/dev/null 2>&1 &'; sleep 1")
    return sh('pidof deskindex').strip().split()[0]


def wait_written(after_mtime, timeout=1800):
    """Wait for a complete index written after after_mtime; seconds taken."""
    t0 = time.time()
    def done():
        m = sh(f'stat -c %Y {INDEX} 2>/dev/null').strip()
        return m.isdigit() and int(m) > after_mtime and 'complete' in status()
    return time.time() - t0 if d.wait_for(done, timeout, 2) else None


try:
    assert d.wait_for(lambda: 'rcS: done' in d.log_text(), 120, .5)
    d.serial().sendall(b'\n')
    time.sleep(2)
    d.ptr_home()
    pid = d.wait_for(lambda: sh('pidof deskindex').strip(), 60, 2)
    d.step('deskindex runs in the session', pid)
    pid = pid.split()[0]
    owner = sh(f'stat -c %U /proc/{pid}').strip()
    policy = sh(f'cut -d" " -f41 /proc/{pid}/stat').strip()	# 5 = SCHED_IDLE
    d.step('deskindex runs as the user at idle priority', owner == 'mac' and policy == '5',
           f'owner {owner}, policy {policy}')
    d.wait_for(lambda: 'complete' in status(), 120, 3)
    base = entries()
    d.note(f'first index: {status()}')

    # 20,000 files: 100 projects x 10 folders x FILES/1000 files, made by
    # shell builtins (no fork per file).
    per = FILES // 1000
    t0 = time.time()
    sh("su mac -c 'cd ~/Documents && mkdir -p Archive && cd Archive && p=0; while [ $p -lt 100 ]; do "
       "f=0; while [ $f -lt 10 ]; do d=\"Project $p/Folder $f\"; mkdir -p \"$d\"; n=0; "
       f"while [ $n -lt {per} ]; do : > \"$d/Report $p-$f-$n.txt\"; n=$((n+1)); done; f=$((f+1)); done; "
       "p=$((p+1)); done; : > \"Project 42/Folder 7/Annual Quadra Summary.txt\"'", 3600)
    made = int(sh("find /home/mac/Documents/Archive -type f | wc -l").strip() or 0)
    d.note(f'made {made} files in {time.time() - t0:.0f} s')
    t0 = time.time()
    ok = d.wait_for(lambda: entries() >= base + made + 1000 and 'complete' in status(), 1800, 10)
    d.step(f'{made} new files indexed', ok, f'{status()} after {time.time() - t0:.0f} s')
    d.note(sh(f'ls -l {INDEX}'))

    # Query time on the m68k guest (QEMU: not a real-Mac measurement).
    for q in ['quadra', 'rep', 'report 42', 'r', 'xyzzy']:
        d.note('query: ' + sh(f'deskindex --query {INDEX} "{q}" | head -1').strip())
    # The host test's synthetic 50,000-item index, when built for m68k and
    # copied to the guest as /usr/bin/test_findindex (not part of the image).
    d.note(sh('test -x /usr/bin/test_findindex && cd /tmp && test_findindex', 900).strip())
    out = sh(f'deskindex --query {INDEX} quadra')
    d.step('query finds the file by a word prefix', 'Annual Quadra Summary.txt' in out)

    # Idle: no CPU while nothing changes.
    time.sleep(10)
    a = cpu(pid)
    time.sleep(30)
    b = cpu(pid)
    state = sh(f'cut -d" " -f3 /proc/{pid}/stat').strip()
    d.step('deskindex uses no CPU when idle', a >= 0 and a == b and state == 'S', f'{a} -> {b} ticks, state {state}')
    d.note(sh(f'grep -E "VmRSS|RssAnon" /proc/{pid}/status').strip().replace('\n', ', '))

    # The search window: Command-F on the desktop, then type.
    d.click(400, 300)
    d.key('meta_l-f', 1.5)
    w = finder_window('Search')
    d.step('Command-F opens the search window', w)
    d.type('quadra')
    time.sleep(4)
    d.screen('search-quadra')
    for _ in range(6):
        d.key('backspace', .15)
    d.type('report')
    time.sleep(8)
    d.screen('search-report')
    # Live update: a new file appears in the results.
    sh("su mac -c 'echo hi > ~/Documents/Zebra\\ Unicorn.txt'")
    time.sleep(12)
    for _ in range(6):
        d.key('backspace', .15)
    d.type('zebra uni')
    time.sleep(4)
    d.screen('search-live')
    d.key('down', .5)
    d.key('meta_l-r', 2)
    d.screen('search-reveal')
    front = d.front()
    d.step('Command-R shows the item in its folder', front == 'Documents', str(front))
    d.key('meta_l-w', 1)

    # Filters and scopes: This Mac, Kind = Folders, "fold".
    d.key('meta_l-f', 1.5)
    d.key('meta_l-a', .3)		# clear the field (Esc would close a new window)
    d.type('fold 4')
    time.sleep(4)
    d.click(130, 120)		# This Mac
    d.click(470, 120)		# Kind menu
    time.sleep(.5)
    d.screen('search-kind-menu')
    d.click(470, 195)		# Folders (the menu opens with a scroll arrow on top)
    time.sleep(4)
    d.screen('search-folders')
    # Quick Look on a result: Tab to the list, Down, Space.
    d.key('tab', .3)
    d.key('down', .3)
    d.key('spc', 2)
    d.step('Space shows Quick Look', finder_window('Quick Look'))
    d.screen('search-look')
    d.key('esc', .5)
    d.key('meta_l-w', 1)

    # Quick Search: top hits from the index.
    n = windows_named('Quick Search')
    d.key('meta_l-spc', 1.5)
    if finder_window('Quick Search', n):
        d.type('quadra')
        time.sleep(3)
        d.screen('quick-search')
        d.key('esc', .5)
    else:
        d.note('Quick Search did not open (Command-Space may not reach QEMU)')

    # A restart reads only changed folders; without an index it crawls.
    stop_indexer()
    m = int(sh(f'stat -c %Y {INDEX}').strip())
    sh("su mac -c 'echo x > ~/Documents/Archive/Project\\ 7/Restart\\ Marker.txt'")
    pid = restart_indexer()
    took = wait_written(m)
    ticks = cpu(pid)
    found = 'Restart Marker' in sh(f'deskindex --query {INDEX} marker')
    d.step('restart picks up a change made while it was stopped', found and took is not None,
           f'{took and round(took)} s, {ticks} ticks of CPU')
    m = int(sh(f'stat -c %Y {INDEX}').strip())
    sh(f'rm -f {INDEX}')
    pid = restart_indexer()
    took = wait_written(0)
    d.step('full crawl from nothing', took is not None, f'{status()} in {took and round(took)} s, {cpu(pid)} ticks')

    # A folder outside the index (/etc): search reads the folders itself.
    n = windows_named('etc')
    d.key('meta_l-shift-g', 1.5)
    d.type('/etc')
    d.key('ret', 2)
    d.step('Go to Folder opens /etc', finder_window('etc', n))
    d.key('meta_l-f', 1.5)
    d.key('meta_l-a', .3)		# clear the field (Esc would close a new window)
    d.type('passwd')
    time.sleep(10)
    d.screen('search-walk')
    d.key('meta_l-w', 1)

    idle = d.wait_for(lambda: sh(f'cut -d" " -f3 /proc/{pid}/stat').strip() == 'S', 30, 2)
    a = cpu(pid)
    time.sleep(20)
    d.step('deskindex idle again after the changes', idle and cpu(pid) == a)
    d.note(sh('deskstat 2>/dev/null | head -12'))
except Exception:
    d.screen('failure')
    raise
finally:
    d.finish()
failed = [n for n, ok in d.results if not ok]
print('FAILED: ' + ', '.join(failed) if failed else 'all passed')
sys.exit(1 if failed else 0)

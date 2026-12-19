"""Install survey item 026 in a disposable guest and check its launcher."""
import argparse
import csv
from pathlib import Path
import time

import garden


def install(app_id, desk):
    # File Buddy 5.3.8, 800x600. Continue, Easy Install, Continue, Quit.
    desk.ptr_home()
    for step, (x, y) in enumerate([(568, 432), (557, 422), (533, 351), (485, 357)]):
        desk.click(x, y)
        time.sleep(3)
        desk.screen(f'step-{step}')
    check = '''cd /home/mac/Mac/Applications &&
    for app in File*Buddy*.macapp; do
        [ -s "$app" ] && [ -s ".rsrc/$app" ] && [ -s ".finf/$app" ] &&
        grep -q ':File Buddy 5.3.8:File Buddy' "$app" && echo launcher-ready
    done'''
    if not desk.wait_for(lambda: 'launcher-ready' in desk.sh(check, 10).splitlines(), 60, 2):
        raise RuntimeError('No File Buddy launcher with icon after shutdown')
    if 'exit 80' not in desk.sh('tail -15 /var/log/macbox-box*.log', 10):
        raise RuntimeError('Expected a clean Mac shutdown')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--finder-disk', default='out/system753/finder.dsk')
    parser.add_argument('--initrd', default='out/initramfs.cpio.gz')
    parser.add_argument('--output', type=Path, default=garden.OUT / 'installer-test')
    args = parser.parse_args()
    with garden.MANIFEST.open(encoding='utf-8') as stream:
        row = next(r for r in csv.DictReader(stream) if r['id'] == '026')
    garden.test(dict(row, **vars(args)), install)

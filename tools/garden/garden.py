"""Reproduce the 68k application launch survey on disposable Copland guests."""
import argparse
import csv
import ftplib
import hashlib
import io
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'out/garden'
FILES = OUT / 'files'
MANIFEST = Path(__file__).resolve().with_name('apps.csv')


def forks(side):
    raw = side.read_bytes()
    if raw[:4] != b'\x00\x05\x16\x07':
        return {}
    result = {}
    for i in range(int.from_bytes(raw[24:26], 'big')):
        kind, start, size = struct.unpack_from('>III', raw, 26 + 12*i)
        if start + size > len(raw):
            raise ValueError('bad AppleDouble entry')
        result[kind] = raw[start:start+size]
    return result


def classic(resource):
    # Resource map -> type list -> CODE references. Ignore PPC-only files.
    try:
        table = struct.unpack_from('>I', resource, 4)[0]
        types = table + struct.unpack_from('>H', resource, table+24)[0]
        count = struct.unpack_from('>H', resource, types)[0]+1
        for i in range(count):
            name, n, offset = struct.unpack_from('>4sHH', resource, types+2+8*i)
            if name == b'CODE' and n and types+offset+(n+1)*12 <= len(resource):
                ids = [struct.unpack_from('>H', resource, types + offset + j*12)[0]
                       for j in range(n+1)]
                return 0 in ids and any(ids)
    except struct.error:
        pass
    return False


def unpack(archive, work):
    subprocess.run(['unar', '-q', '-k', 'hidden', '-o', str(work), str(archive.resolve())],
                   check=True, timeout=30, stdin=subprocess.DEVNULL)
    apps = []
    for side in work.rglob('*'):
        if side.is_symlink():
            raise ValueError('archive contains a link')
        if not side.is_file() or not side.name.startswith('._'):
            continue
        data = forks(side)
        if data.get(9, b'')[:4] == b'APPL' and classic(data.get(2, b'')):
            apps.append(side.with_name(side.name[2:]))
    return apps


def verify(row):
    src = FILES / row['archive']
    if hashlib.sha256(src.read_bytes()).hexdigest() != row['sha256']:
        raise ValueError(f'checksum mismatch: {src}')
    return src


def package(row, dest):
    # Reconstitute resource-only files too. unar may emit only ._Name.
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        app, = [a for a in unpack(verify(row), work) if a.name == row['application']]
        parts = {}
        for f in work.rglob('*'):
            if not f.is_file():
                continue
            path = f.relative_to(work)
            if f.name.startswith('._'):
                path = path.with_name(f.name[2:])
                data = forks(f)
                for key, sub in [(9, '.finf'), (2, '.rsrc')]:
                    if key in data:
                        parts[path.parent / sub / path.name] = data[key]
                parts.setdefault(path, b'')
            else:
                parts[path] = f.read_bytes()
                if sys.platform == 'darwin':
                    attr = subprocess.run(['/usr/bin/xattr', '-px', 'com.apple.FinderInfo', str(f)],
                                          capture_output=True, text=True)
                    if attr.returncode == 0:
                        info = bytes.fromhex(attr.stdout)
                        parts.setdefault(path.parent / '.finf' / path.name, info)

        def mac(path):
            return '/'.join(re.sub(r'[^A-Za-z0-9 ._()-]', '_', s)[:31] for s in path.parts)

        target = mac(app.relative_to(work))
        seen = set()
        with tarfile.open(dest, 'w', format=tarfile.USTAR_FORMAT) as tar:
            for path, data in parts.items():
                name = mac(path)
                if name in seen or '..' in name.split('/'):
                    raise ValueError(f'unsafe or duplicate path: {name}')
                seen.add(name)
                entry = tarfile.TarInfo(name)
                entry.size = len(data)
                entry.mode = 0o600
                tar.addfile(entry, io.BytesIO(data))
        return target


def requirement(log):
    match = re.search(r'macbox: toolbox agent: ([^\n]*(?: requires |: optional )[^\n]*)', log)
    return match[1] if match else ''


def test(row, probe=None):
    sys.path.insert(0, str(ROOT / 'tools/appmacs'))
    from deskqemu import Desk
    work = row.get('output', OUT) / (('probe-' if probe else '') + row['id'])
    work.mkdir(exist_ok=True, parents=True)
    for file in ('result.log', 'early.png', 'late.png', 'after.png'):
        (work / file).unlink(missing_ok=True)
    inbox = work / 'files.tar'
    target = package(row, inbox)
    (work / 'target').write_text(target)
    d = Desk(str(work), ['out/system753/console.dsk', row.get('finder_disk', 'out/system753/finder.dsk'), str(inbox)],
             initrd=row.get('initrd', 'out/initramfs.cpio.gz'),
             geometry='800x600x8', ram=128, append='desktop rootshell finder-hfs nodhcp',
             ethernet='user,restrict=on,model=dp83932')
    try:
        if not d.wait_for(lambda: 'rcS: done' in d.log_text(), 90, .25):
            raise TimeoutError('Copland did not boot')
        d.serial().sendall(b'\n')
        time.sleep(.6)
        root = '/home/mac/Mac/Applications/Test'
        result = d.sh(f"mkdir -p {root} && cd {root} && tar xf /dev/sdc && "
                      f"chown -R mac:staff . && test -f '{target}' && echo ready", 20)
        if 'ready' not in result.splitlines():
            raise RuntimeError(result)
        d.sh(f"""su mac -c 'desk-import app "{root}/{target}"' >/tmp/testlog 2>&1 & true""", 10)
        time.sleep(5)
        for i in range(12):
            log = d.sh('tail -15 /var/log/macbox-box*.log; tail -7 /run/desk/desk.log; cat /tmp/testlog', 5)
            (work / f'log{i}').write_text(log)
            if ('Launch event sent' in log or 'recent traps' in log or
                    ' requires ' in requirement(log)):
                break
            time.sleep(2)
        time.sleep(1)
        d.screen('early')
        time.sleep(5)
        d.screen('late')
        if probe:
            probe(row['id'], d)
            d.screen('after')
        log = d.sh('tail -100 /var/log/macbox-box*.log; tail -20 /run/desk/desk.log; cat /tmp/testlog; deskstat -u', 8)
        (work / 'result.log').write_text(log)
        if 'stats:' not in log:
            raise RuntimeError('missing final desktop statistics')
        print(row['id'], target, 'captured', flush=True)
    finally:
        if d.qemu.poll() is None:
            d.qemu.terminate()
            d.qemu.wait(10)
        d.cleanup()


def exercise(app_id, d):
    """Short input checks for specific builds. Review after.png for the result."""
    d.ptr_home()
    if app_id in ('005', '074'):
        # Recording Settings OK or Install T-Minus Ten Extension.
        x, y = (230, 260) if app_id == '005' else (536, 326)
        d.click(x, y)
        time.sleep(5)
        return
    if app_id == '006':
        d.click(518, 249)  # BBEdit Lite: New
    if app_id in ('006', '014', '090'):
        d.type('Copland test 123')
    elif app_id == '013':
        d.type('print 123')
        d.key('ret')
    elif app_id in ('036', '086'):
        d.type('2')
        d.key('shift-equal')
        d.type('3')
        d.key('equal')
    time.sleep(2)


def check_launch(work):
    """Require a live application window at the final sample."""
    log = (work / 'result.log').read_text()
    target = Path((work / 'target').read_text()).name
    error = re.search(r'macbox: (?:SIG[A-Z]+|system error box).*', log)
    if error:
        raise RuntimeError(error[0])
    _, stats, final = log.rpartition('stats:')
    if ('Launch event sent to Finder' not in log or not stats or
            not re.search(r'window [0-9]+ "' + re.escape(target) + r'" at ', final) or
            f'client {target} pid ' not in final):
        raise RuntimeError(f'no confirmed live launch of {target}')


def run_one(row):
    try:
        test(row, exercise if row.get("probe") else None)
        if row.get('check'):
            check_launch(row.get('output', OUT) / row['id'])
            print(row['id'], 'launch check passed', flush=True)
        return True
    except Exception as error:
        print(row['id'], 'ERROR', repr(error), flush=True)
        return False


def run(rows, jobs):
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(run_one, rows))
        return all(results)


def fetch(rows):
    """Use one public mirror session. Never overwrite a mismatched archive."""
    FILES.mkdir(parents=True, exist_ok=True)
    missing = []
    for row in rows:
        if (FILES / row['archive']).exists():
            verify(row)
        else:
            missing.append(row)
    if not missing:
        return
    with ftplib.FTP('ftp.macintosh.garden', timeout=60) as ftp:
        ftp.login('mirror', 'mirror')
        ftp.cwd('apps')
        for row in missing:
            name = row['archive']
            print('Downloading', name, flush=True)
            with tempfile.NamedTemporaryFile(dir=FILES, delete=False) as f:
                tmp = Path(f.name)
                try:
                    def receive(block):
                        if f.tell() + len(block) > int(row['bytes']):
                            raise ValueError(f'oversized archive: {name}')
                        f.write(block)
                    ftp.retrbinary('RETR ' + name, receive)
                    f.flush()
                    if hashlib.sha256(tmp.read_bytes()).hexdigest() != row['sha256']:
                        raise ValueError(f'checksum mismatch: {name}')
                    tmp.replace(FILES / name)
                finally:
                    tmp.unlink(missing_ok=True)


def summarize(rows, output=None):
    # Transport and compositor signals only. Inspect the images for dialogs.
    output = output or OUT
    dest = output / 'observations.csv'
    with dest.open('w', newline='') as stream:
        writer = csv.writer(stream)
        writer.writerow(['id', 'application', 'launch_sent', 'surface_seen', 'front', 'error_signal', 'screenshot', 'requirement'])
        for row in rows:
            work = output / row['id']
            if not (work / 'result.log').exists():
                writer.writerow([row['id'], row['application'], 'no result'])
                continue
            log = (work / 'result.log').read_text()
            front = re.search(r'window \d+ "([^"]+)" at .*? front ', log)
            signal = re.search(r'macbox: (SIG[A-Z]+[^\n]*|system error box[^\n]*)', log)
            writer.writerow([row['id'], row['application'], 'Launch event sent' in log,
                             bool(re.search(r'app .*: [1-9]\d* surfaces', log)),
                             front[1] if front else '', signal[1] if signal else '', f"{row['id']}/late.png",
                             requirement(log)])
    print(dest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['list', 'fetch', 'test', 'exercise', 'check', 'summary'])
    parser.add_argument('ids', type=int, nargs='*', help='optional application numbers (check defaults to 82 and 83, others to all)')
    parser.add_argument('--jobs', type=int, default=2, choices=range(1, 9))
    parser.add_argument('--finder-disk', default='out/system753/finder.dsk')
    parser.add_argument('--initrd', default='out/initramfs.cpio.gz')
    parser.add_argument('--output', type=Path, default=OUT, help='result directory, independent of the archive cache')
    args = parser.parse_args()
    with MANIFEST.open(encoding='utf-8') as stream:
        rows = list(csv.DictReader(stream))
    for row in rows:
        if not re.fullmatch(r'[0-9]{3}', row['id']) or not re.fullmatch(
                r'[A-Za-z0-9][A-Za-z0-9._-]*', row['archive']):
            parser.error('invalid manifest path')
    if any(not 1 <= i <= len(rows) for i in args.ids):
        parser.error('unknown application number')
    if args.ids:
        rows = [r for r in rows if int(r['id']) in args.ids]
    os.chdir(ROOT)
    if args.action == 'list':
        for row in rows:
            print(row['id'], row['application'], row['archive'], sep='\t')
        return
    if args.action == 'fetch':
        OUT.mkdir(exist_ok=True, parents=True)
        fetch(rows)
        return
    args.output.mkdir(exist_ok=True, parents=True)
    if args.action in ('test', 'exercise', 'check'):
        if args.action == 'check':
            rows = [dict(r, check=True) for r in rows
                    if args.ids or r['id'] in ('082', '083')]
        if args.action == 'exercise':
            rows = [dict(r, probe=True) for r in rows
                    if r['id'] in ('006', '013', '014', '036', '086', '090')
                    or (args.ids and r['id'] in ('005', '074'))]
            if not rows:
                parser.error('no exercise defined for the selected apps')
        for path in ('out/vmlinux', args.initrd, 'out/system753/console.dsk', args.finder_disk):
            if not Path(path).is_file():
                parser.error(f'missing {path} (see docs/system753.md)')
        for row in rows:
            verify(row)
            row.update(output=args.output, finder_disk=args.finder_disk, initrd=args.initrd)
        ok = run(rows, args.jobs)
        if args.action == "test":
            summarize(rows, args.output)
        sys.exit(0 if ok else 1)
    summarize(rows, args.output)


if __name__ == '__main__':
    main()

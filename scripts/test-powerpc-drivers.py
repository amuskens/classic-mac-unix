#!/usr/bin/env python3
"""Boot the live system with disks attached: the drivers find them, and
nothing mounts them, opens them to the desktop user or writes to them.

test-powerpc-drivers.py [OUT]     OUT holds vmlinux and initramfs.cpio.gz
"""
import hashlib
import pathlib
import re
import subprocess
import sys
import tempfile
import time

root = pathlib.Path(__file__).resolve().parents[1]
out = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'out/powerpc'
MB = 1 << 20
failed = 0


def check(what, ok):
    global failed
    failed += not ok
    print(('ok      ' if ok else 'FAILED  ') + what)


def be(value, size):
    return value.to_bytes(size, 'big')


def mac_disk():
    """An Apple partition map with one HFS partition, and recognisable data."""
    disk = bytearray(bytes(range(256)) * (4 * MB // 256))
    blocks = len(disk) // 512
    disk[:512] = b'ER' + be(512, 2) + be(blocks, 4) + bytes(504)
    parts = [(1, 63, b'Apple', b'Apple_partition_map'), (64, blocks - 64, b'Test', b'Apple_HFS')]
    for i, (start, count, name, kind) in enumerate(parts):
        entry = b'PM' + bytes(2) + be(len(parts), 4) + be(start, 4) + be(count, 4)
        entry += name.ljust(32, b'\0') + kind.ljust(32, b'\0') + be(0, 4) + be(count, 4) + be(0x33, 4)
        disk[512 * (i + 1):512 * (i + 2)] = entry.ljust(512, b'\0')
    return bytes(disk)


with tempfile.TemporaryDirectory() as tmp:
    disks = {}
    for name in ('ata', 'usb', 'scsi'):
        path = pathlib.Path(tmp) / name
        path.write_bytes(mac_disk())
        disks[name] = (path, hashlib.sha256(path.read_bytes()).digest())
    cmd = ['qemu-system-ppc', '-audio', 'none', '-M', 'mac99', '-cpu', 'G4', '-m', '256',
           '-kernel', out / 'vmlinux', '-initrd', out / 'initramfs.cpio.gz',
           '-append', 'console=ttyS0,38400 video=ofonly copland_live copland_drivers',
           '-display', 'none', '-serial', 'stdio', '-monitor', 'none', '-no-reboot',
           '-nic', 'user,model=sungem,restrict=on', '-device', 'usb-kbd', '-device', 'usb-mouse',
           '-drive', f'file={disks["ata"][0]},format=raw,if=ide',
           '-drive', f'file={disks["usb"][0]},format=raw,if=none,id=u', '-device', 'usb-storage,drive=u',
           '-device', 'lsi53c895a,id=lsi',
           '-drive', f'file={disks["scsi"][0]},format=raw,if=none,id=s', '-device', 'scsi-hd,drive=s,bus=lsi.0']
    log = pathlib.Path(tmp) / 'log'
    with log.open('wb') as trace, subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=trace,
                                                   stderr=subprocess.STDOUT) as vm:
        def text():
            return log.read_bytes().decode('latin1').replace('\r', '')

        def wait_for(pattern, limit=60):
            end = time.monotonic() + limit
            while not re.search(pattern, text()):
                if vm.poll() is not None or time.monotonic() > end:
                    print(text()[-3000:])
                    sys.exit(f'Missing {pattern!r}')
                time.sleep(.2)

        def run(command, limit=20):
            """A command's output from the serial root shell."""
            run.n += 1
            mark = len(text())
            vm.stdin.write(f'{command}; echo end-$((1000+{run.n}))\n'.encode())
            vm.stdin.flush()
            end = time.monotonic() + limit
            while f'\nend-{1000 + run.n}' not in text()[mark:]:
                if time.monotonic() > end:
                    print(text()[mark:])
                    sys.exit(f'No answer to {command!r}')
                time.sleep(.1)
            return text()[mark:].split(f'\nend-{1000 + run.n}')[0]
        run.n = 0

        try:
            wait_for('client Finder: window|Please press Enter')
            vm.stdin.write(b'\n')
            vm.stdin.flush()
            time.sleep(8)               # USB disks appear late, and the desktop has opened
            run('stty -echo')
            names = run('cat /proc/partitions')
            found = re.findall(r'\b(sd[a-z]\d*)\n', names + '\n')
            whole = [d for d in found if len(d) == 3]
            check(f'three disks found: {" ".join(whole)}', len(whole) == 3)
            check('each with its Apple partition map', all(d + '2' in found for d in whole))
            hosts = run('for h in /sys/class/scsi_host/*/proc_name; do cat $h; done')
            check('built-in ATA (pata_macio)', 'pata_macio' in hosts)
            check('USB storage', 'usb-storage' in hosts)
            check('PCI SCSI (sym53c8xx)', 'sym53c8xx' in hosts)
            check('built-in Ethernet (gem)', 'gem' in run('ls -l /sys/class/net/*/device/driver'))
            mounts = run('cat /proc/mounts')
            check('no disk is mounted', not re.search(r'^/dev/', mounts, re.M))
            nodes = run('ls -l /dev/sd? /dev/sg? /dev/loop0')
            modes = re.findall(r'^[bc]\S+\s+\d+\s+\S+', nodes, re.M)
            check('only root can open them', len(modes) >= 7 and all(re.match(r'[bc]rw------- +\d+ root', m) or
                  re.match(r'[bc]rw------- +\d+ 0', m) for m in modes))
            check('a read reaches the disk', '45 52' in run('hexdump -C -n 2 /dev/' + whole[0]))
            bad = re.findall(r'.*(?:Oops|BUG:|WARNING:|Unable to handle|Call Trace).*', text())
            check('no kernel error' + (': ' + bad[0] if bad else ''), not bad)
            files = run('for f in hfs hfsplus iso9660 ext4 vfat; do grep -w $f /proc/filesystems; done')
            check('Mac and other file systems', len(files.split()) >= 5)
        finally:
            vm.terminate()
            vm.wait(timeout=5)
            (out / 'drivers.log').write_bytes(log.read_bytes())
    for name, (path, before) in disks.items():
        check(f'the {name} disk is unchanged', hashlib.sha256(path.read_bytes()).digest() == before)
print('failed: %d' % failed)
sys.exit(failed != 0)

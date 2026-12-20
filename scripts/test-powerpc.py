#!/usr/bin/env python3
"""Boot the diskless mac99 image and exercise Finder, USB and Terminal."""
import pathlib
import subprocess
import time

root = pathlib.Path(__file__).resolve().parents[1]
out = root / 'out/powerpc'
log = out / 'smoke.log'
shot = out / 'terminal.ppm'

with log.open('wb') as trace, subprocess.Popen(
        [root / 'scripts/run-powerpc.sh', '--headless'], cwd=root,
        stdin=subprocess.PIPE, stdout=trace, stderr=subprocess.STDOUT) as vm:
    def wait_for(marker):
        deadline = time.monotonic() + 30
        while marker not in log.read_bytes():
            if vm.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f'Missing {marker!r}, see {log}')
            time.sleep(.1)

    def send(data, delay=.15):
        vm.stdin.write(data)
        vm.stdin.flush()
        time.sleep(delay)

    def monitor(cmd, delay=.15):
        send(cmd.encode() + b'\n', delay)

    try:
        wait_for(b'client Finder: window')
        time.sleep(2)
        send(b'\x01c')
        monitor('screendump out/powerpc/finder.ppm')
        # From the 800x600 screen centre to the Terminal icon.
        monitor('mouse_move 17 55')
        for _ in range(4):
            monitor('mouse_move 0 55')
        monitor('mouse_button 1')
        monitor('mouse_button 0', .5)
        wait_for(b'client Terminal: window')
        # Save a copy through the guest keyboard so the serial shell can
        # verify the command actually ran inside the graphical Terminal.
        for key in ['u', 'n', 'a', 'm', 'e', 'spc', 'minus', 'a', 'spc',
                    'shift-backslash', 'spc', 't', 'e', 'e', 'spc', 'a', 'r', 'c', 'h', 'ret']:
            monitor('sendkey ' + key)
        time.sleep(.5)
        monitor('screendump out/powerpc/terminal.ppm', .5)
        send(b'\x01c\n')
        send(b'cat /home/mac/arch\n')
        wait_for(b'ppc GNU/Linux')
        print(f'Finder, USB input and Terminal passed. Screenshot in {shot}')
    finally:
        vm.terminate()
        try:
            vm.wait(timeout=3)
        except subprocess.TimeoutExpired:
            vm.kill()

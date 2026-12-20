#!/usr/bin/env python3
"""Copy installed Photoshop 3 and its plug-ins onto a private app base using MacBinary."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
from standard_fonts import prepare as prepare_fonts


def add(source, base, output):
    if output.exists():
        raise FileExistsError(output)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        work = Path(tmp)
        image = work / 'photoshop.dsk'
        shutil.copyfile(base, image)
        env = dict(os.environ, HOME=tmp, LC_ALL='C')

        def run(*cmd):
            return subprocess.check_output(cmd, env=env)

        files = []
        folders = []

        def collect(path, target):
            for name in run('hls', '-1F', path).splitlines():
                if name.endswith(b':'):
                    folder = target + b':' + name[:-1]
                    folders.append(folder)
                    collect(path + b':' + name[:-1], folder)
                else:
                    if name.endswith(b'*'):
                        name = name[:-1]
                    data = work / str(len(files))
                    run('hcopy', '-m', path + b':' + name, data)
                    files.append((data, target + b':' + name))

        run('hmount', source)
        try:
            src = b':Applications:Adobe Photoshop 3.0'
            app = work / 'Photoshop.bin'
            run('hcopy', '-m', src + b':Adobe Photoshop*', app)
            folders.append(b':System Folder:Plug-ins')
            collect(src + b':Plug-ins', folders[0])
        finally:
            run('humount')
        run('hmount', image)
        try:
            run('hcopy', '-m', app, ':System Folder:Photoshop')
            for folder in folders:
                run('hmkdir', folder)
            for data, target in files:
                run('hcopy', '-m', data, target)
            if b'APPL/8BIM' not in run('hls', '-l', ':System Folder:Photoshop'):
                raise ValueError('missing Photoshop application')
        finally:
            run('humount')
        prepare_fonts(image, Path(os.environ.get('FONT_SOURCE') or source))
        image.chmod(0o444)
        os.link(image, output)


if __name__ == '__main__':
    add(*(Path(arg).resolve() for arg in sys.argv[1:]))

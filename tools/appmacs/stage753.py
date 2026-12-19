#!/usr/bin/env python3
"""Stage Apple's North American System 7.5.3 installer on private HFS disks."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

URL = ("https://download.info.apple.com/Apple_Support_Area/Apple_Software_Updates/"
       "English-North_American/Macintosh/System/Older_System/System_7.5_Version_7.5.3/")
ROOT = Path(__file__).resolve().parents[2]


def download(cache):
    cache.mkdir(parents=True, exist_ok=True)
    hashes = Path(__file__).with_name("system753.sha256").read_text().splitlines()
    if len(hashes) != 19:
        raise ValueError("Incomplete System 7.5.3 manifest")
    for number, digest in enumerate(hashes, 1):
        part = cache / f"{number:02}.bin"
        suffix = "smi" if number == 1 else "part"
        url = URL + f"System_7.5.3_{number:02}of19.{suffix}.bin"
        if not part.exists():
            with tempfile.NamedTemporaryFile(dir=cache) as tmp:
                subprocess.run(["curl", "--proto", "=https", "-fsSL", "--retry", "2", url],
                               stdout=tmp, check=True)
                tmp.seek(0)
                data = tmp.read()
                if hashlib.sha256(data).hexdigest() != digest:
                    raise ValueError(f"Unexpected download for {url}")
                with part.open("xb") as dest:
                    dest.write(data)
        if hashlib.sha256(part.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Invalid cached part {part}")
        yield part


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bootstrap", type=Path, default=ROOT / "images/system753.dsk")
    parser.add_argument("--out", type=Path, default=ROOT / "out/clean753")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    parts = list(download(args.out / "apple"))
    staging = args.out / "staging.dsk"
    target = args.out / "target.dsk"
    if staging.exists() or target.exists():
        parser.error("Choose a fresh --out directory to preserve existing installation disks")
    with tempfile.TemporaryDirectory(dir=args.out) as temp:
        env = dict(os.environ, HOME=str(Path(temp).resolve()))

        def run(*cmd):
            subprocess.run(cmd, check=True, env=env)

        source = Path(temp) / staging.name
        blank = Path(temp) / target.name
        shutil.copyfile(args.bootstrap, source)
        run("hmount", source)
        try:
            run("hmkdir", ":Install")
            for part in parts:
                run("hcopy", "-m", part, ":Install:")
            subprocess.run(["hdel", ":Shutdown Check"], env=env, stderr=subprocess.DEVNULL)
        finally:
            run("humount")
        with blank.open("xb") as disk:
            disk.truncate(224 * 1024 * 1024)
        run("hformat", "-l", "Copland System", blank)
        run("humount")
        source.rename(staging)
        blank.rename(target)
    print(f"Boot {staging} with {target} as a second disk. Install onto Copland System.")


if __name__ == "__main__":
    main()

# Linux applications on Copland OS

Open a folder in Finder and press Command-Shift-T to start Terminal there.
Try `nano notes.txt`, type a line, press Control-O and Return to save,
then Control-X to exit. Run `tree -a` to see the file.

The base system uses BusyBox. Run `busybox --list` for the installed
applets, including vi, less, awk, wget, tar, unzip, top and dpkg.
The default build adds [GNU nano 8.7](https://www.nano-editor.org/dist/v8/)
in tiny mode (single-byte text, no UTF-8) and
[tree 2.2.1](https://deb.debian.org/debian/pool/main/t/tree/).
Both use static m68k musl builds. Nano also links ncurses.
`LINUX_APPS=0 scripts/build.sh` skips these extras on a minimal image.

## Try the local repository

The build places Git 2.56.1, its HTTPS helper, Lua 5.4.8, CPython
3.13.18 and the Mutt mail client (see [mail.md](mail.md)) in `out/apps`. It stores their SHA-256 digests in the guest’s
`/etc/copland-apps.sha256`. Use the
repository and image from the same build. From the project root on the
QEMU host run

```sh
python3 -m http.server 8080 --bind 127.0.0.1 --directory out/apps
```

QEMU user networking reaches this server at 10.0.2.2. In Copland Terminal
as your regular user run

```sh
copland-app list
copland-app install lua
lua -e 'print(6 * 7)'
copland-app install python3
python3 -c 'import math; print(math.factorial(6))'
```

The installer verifies the download against the local catalog before
publishing the executable under `~/.local/bin`. It refuses to overwrite an
existing file. Remove an app with `rm ~/.local/bin/lua` or
`rm ~/.local/bin/python3`. On an initramfs or disposable emulator overlay,
changes disappear when you discard the session.
Use a writable disk for persistence.

On hardware, serve only `out/apps` on a reachable LAN address. For example,
if the host address is 192.168.1.20, change the bind address above to
192.168.1.20 and run `COPLAND_REPO=http://192.168.1.20:8080 copland-app install lua`
in the guest. The example uses plain HTTP. The expected digest comes from
the boot image. There is no public repository or remote catalog update.

## Git on a small Mac

Install the native command-line client from the same local server.
The core executable is about 2.7 MiB and uses nano for editing.
Run these commands from a writable folder on an ext2 disk.

```sh
copland-app install git
git init -b main demo
cd demo
echo "Hello from Copland" > hello.txt
git add hello.txt
git -c user.name=Tester -c user.email=test@example.invalid commit -m initial
git status
```

For HTTPS remotes install the additional 1.6 MiB transport. It uses
libcurl and Mbed TLS with the system CA bundle copied from the build
image. Check the Mac's clock before connecting. For a small checkout
of your own project, replace the example URL below.

```sh
copland-app install git-remote-https
git clone --depth 1 https://example.org/project.git
```

Allow space for the working tree and Git objects in addition to the tools.
The build skips threaded packing and omits the GUI, Perl and Python tools.
SSH requires a separate SSH client. The ordinary Git commands run under
your own account. To remove the downloads, delete `~/.local/bin/git` and
`~/.local/bin/git-remote-https`.

## Python on a small Mac

Use a disk-backed root with at least 8 MiB free for the download.
The interpreter, selected built-in extensions and compressed bytecode
share a single executable of about 6.9 MiB. Only the checksum goes into
the boot image. CPython reads its bundled library through `/proc/self/exe`,
so keep procfs mounted. The installer uses a hard link on the same
filesystem to publish the verified file.

Run `python3` for the basic interactive prompt, or edit a script with
`nano hello.py` and run `python3 hello.py`. Press Control-D at an empty
prompt to exit. The build supports local scripts and pure Python modules
whose dependencies are present. It omits pip, venv, TLS, SQLite, Tk,
ctypes, multiprocessing and third-party native extensions.

The build uses [CPython 3.13.18](https://www.python.org/downloads/release/python-31318/)
and [zlib](https://zlib.net/). The Debian trixie builder provides a matching
Python 3.13 host interpreter for freezing modules and compiling bytecode.
The cross-build is cached in the Docker volume. The upstream CPython
configure script flags m68k Linux as an unsupported target. Test new
interpreter builds in QEMU before installing them on physical machines.

## Debian Ports and APT

[Debian m68k](https://www.debian.org/ports/m68k/) is an unofficial port.
Its [unstable package index](https://deb.debian.org/debian-ports/dists/unstable/main/binary-m68k/Packages.xz)
lists apt, bash, curl, gcc, git, nano, openssh-client, python3, tree and vim.
These are package listings, not compatibility tests. Copland has its own
BusyBox root, static executables and no Debian base package database or
shared glibc runtime. Unpacking .deb files over this root can replace
system files. For APT, use a separate disk with a Debian Ports m68k
root, its loader, libraries, archive keyring and dpkg database. Budget
disk space and memory for dependency resolution. This build does not
include that environment.

## Reproduce the test

After building, run `python3 tools/linux-apps/qemu-test.py` from the project
root. It uses a 20 MiB QEMU Quadra with an ext2 disk overlay, starts a
loopback server, checks corrupted and duplicate downloads, runs Lua,
saves a file in nano and runs a Python script that reads it. It also
reports the Python process's peak resident memory. Screenshots go in
`out/iicx/apps`. The test uses no Mac system disk.

Run `python3 tools/linux-apps/git-test.py` for the separate Git test.
It uses host Git and OpenSSL to serve a temporary repository over
loopback HTTPS. It checks a local commit, clone, fsck and push,
certificate verification, an HTTPS clone and a fetch. The guest trusts the test
certificate only for the two commands targeting that fixture.

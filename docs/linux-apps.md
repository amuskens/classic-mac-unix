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

The build places Lua 5.4.8 in `out/apps` and its SHA-256 digest in the
guest's `/etc/copland-apps.sha256`. Use the repository and image from
the same build. From the project root on the QEMU host run

```sh
python3 -m http.server 8080 --bind 127.0.0.1 --directory out/apps
```

QEMU user networking reaches this server at 10.0.2.2. In Copland Terminal
as your regular user run

```sh
copland-app list
copland-app install lua
lua -e 'print(6 * 7)'
```

The installer verifies the download against the local catalog before
publishing the executable under `~/.local/bin`. It refuses to overwrite an
existing file. Remove Lua with `rm ~/.local/bin/lua`. On an initramfs or
disposable emulator overlay, changes disappear when you discard the session.
Use a writable disk for persistence.

On hardware, serve only `out/apps` on a reachable LAN address. For example,
if the host address is 192.168.1.20, change the bind address above to
192.168.1.20 and run `COPLAND_REPO=http://192.168.1.20:8080 copland-app install lua`
in the guest. The example uses plain HTTP. The expected digest comes from
the boot image. There is no public repository or remote catalog update.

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
loopback server, checks corrupted and duplicate downloads, runs Lua, and
saves a file in nano through the native Terminal. Screenshots go in
`out/iicx/apps`. The test uses no Mac system disk.

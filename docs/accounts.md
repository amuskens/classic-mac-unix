# User accounts and the unprivileged Mac

Every person has their own Linux account, as on Mac OS X. The console logs
in automatically as the default user `mac`. Root has no password and cannot
log in. Administrators use `doas` with their own password. The Mac desktop
(macbox) runs as the user who is logged in on the console, not as root.

## Finder sessions

Open **Apple > Control Panels > Users** to set your password. Choose at
least eight characters using the US keyboard layout. If the initial
account has no password, Finder also asks you to choose one the first
time you lock, switch users or log out.

Administrators can create standard or administrator accounts, reset a
password, and disable or enable another account. These actions require
the administrator's own password. Disabling preserves the home folder.
Setting a new password on a disabled account enables it. The current
account and the automatic login account cannot be disabled here.

Finder's **Special** menu includes three session commands.

- **Lock Screen** keeps apps running and turns off microphone sharing.
  Enter your own password to return.
- **Switch User** checks the next account's credentials before closing
  the current desktop. Only one desktop runs at a time to conserve RAM.
- **Log Out** closes the desktop and displays a login dialog.

Save work before switching users or logging out. Disconnect mounted
shares in **Go > Network** and quit visible Mac apps first. Finder asks
the hidden console Mac to shut down normally. A new desktop starts with
the selected Linux account's home directory and group memberships.

The screen lock applies to the running desktop. Rebooting still uses
`/etc/autologin`. Changes on an initramfs-only boot are lost at reboot.
After building, run `python3 tools/desktop/users-test.py` from the repo
root to test with a disposable QEMU guest and simulated audio peer.

## Accounts

| account | uid | groups | home | password |
|---|---|---|---|---|
| `root` | 0 | root | `/root` (0700) | locked (`!` in `/etc/shadow`): no login, no `su` |
| `mac` | 501 | `staff` (20, primary), `admin` (80) | `/home/mac` (0700) | none until set (see below) |
| `nobody` | 65534 | `nogroup` | none | locked |

The numbers follow Mac OS X: the first person is uid 501, everyone's primary
group is `staff` (gid 20), and administrators are in `admin` (gid 80). `tty`
(5) and `wheel` (10) exist but are unused. Files: `rootfs/etc/passwd`,
`group`, `shadow` (0600), `doas.conf` (0400), `autologin`, `profile`.
Ownership and modes are set at build time by `tools/accounts/rootfs-perms.sh`:
everything is root's except home folders, which belong to their users. The
initramfs keeps those owners (no `--owner=0:0` any more), and so does the
ext2 root that `scripts/make-hda.sh` makes from it.

The Mac's "Unix" volume is the folder `Mac` in the user's home
(`/home/mac/Mac`; `extfs ~/Mac` in `/etc/macbox/prefs`: `~` is the home
folder of the user the Mac runs as). It used to be the whole home folder;
the sandbox review (docs/sandbox.md) showed that Mac code could then write
`~/.profile` and the other startup files, which run later as the user with
no sandbox. Now the share is a dedicated folder: macbox makes it (0700, the
user's) and gives the Mac, and the Linux Terminal's shells, only that
subtree; a link in its place is refused. It is still a shared folder in the
same sense: what Mac programs save there is the user's, and Linux sees it at
`~/Mac`. Dot files in it do not appear on the Mac: Basilisk's extfs hides
names that start with a dot.

### Console login (autologin)

`/etc/inittab` runs `getty -n -l /usr/sbin/autologin` on tty1 (screen and
keyboard) and ttyS0 (serial). `autologin` runs `login -f USER` for the user
named on the first line of `/etc/autologin` (`mac` by default), with no
password, as Mac OS X's automatic login does. It never logs in root.

**To turn autologin off**, empty the file: `doas sh -c ': > /etc/autologin'`.
The next login on each console is then the usual `login:` prompt. To log in
someone else automatically, put their name in the file instead.

`rootshell` on the kernel command line gives a root shell on the serial
console instead (development and tests), but only while `/etc/rootshell`
exists. The initramfs has it (QEMU `-kernel` tests); a disk made by
`make-hda.sh` has it only with `ROOTSHELL=1`. It is also ignored when the
command line is not the expected one (below, "Boot volume").

### Boot volume (BlueSCSI .hda)

On a real Mac the kernel command line comes from Penguin's prefs in the
System Folder of the Mac volume the machine boots from. Anything that can
write that volume owns the next boot, and not only through the command line
(`init=/bin/sh`, `rootshell`): a Startup Items application or an INIT on the
boot volume runs on the bare machine with Mac OS, before Linux, and can
write any disk block through the SCSI Manager.

Until round 3 that volume (`sda3`) was also macbox's disk, so the user's Mac,
running as `mac` with no capabilities, could still become root at the next
boot. Now `make-hda.sh` makes two System 7.5.3 volumes:

| partition | type | used by | writable by |
|---|---|---|---|
| `sda3` "MacOS" | `Apple_HFS` | the real Mac's boot: Penguin prefs, `Startup Items:Boot Linux` | root only (`/dev/sda3` is 0600 root; macbox never opens it) |
| `sda6` "Mac" | `Linux_macbox` | macbox (`disk /dev/sda6` in `/etc/macbox/prefs`) | the user's Mac |

`sda6`'s partition type is not `Apple_HFS`, so the real Mac's SCSI driver
does not mount it: nothing the user's Mac writes there runs outside macbox.
It has no Penguin prefs and no Boot Linux. `macbox-start` also refuses to
start the Mac when the prefs' `disk` is the boot volume named in
`/etc/macbox/bootvol`.

A tripwire for the case that the boot volume is changed anyway (someone at
the machine boots Mac OS alone, with Shift held, and edits the prefs):
`make-hda.sh` writes the command line it put into Penguin's prefs to
`/etc/boot-cmdline` on the ext2 root (root's, 0644). rcS compares it with
`/proc/cmdline`. If they differ it prints both lines on the serial console
and on the screen, and for that boot:

- autologin asks for a user name instead of logging in;
- `rootshell` is ignored;
- `macbox-start` refuses to start the Mac.

An administrator who changed the line on purpose runs `doas boot-cmdline
accept` and restarts. `boot-cmdline` alone shows both lines.

Diagnostic words are the one exception. `boot-cmdline check`, which rcS
runs, accepts the recorded line with any of a fixed list of words added
or taken away: the card report (`nubus.populate_procfs=1 cardreport`),
pseudo-DMA off (`mac5380=-1,-1,-1,-1,-1,0`), `video=macfb:vidtest`, a
serial console at 38400 (`console=ttyS0` or `console=ttyS0,38400`, or
no `console=ttyS0`), greys or colours on the screen (`copland.grays`,
`copland.colors`) and safe mode (`copland.safe`: no desktop and no Mac).
The list is in `rootfs/usr/sbin/boot-cmdline`; docs/cards-runbook.md,
section 5, tells testers about it. These words only report, slow the SCSI
bus, move the kernel console, choose greys or colours or turn something off. None of them changes
what runs as root, the root filesystem or what the Mac may do. The other
recorded words must stay as they are and in the same order, and a line
with a quote (`"`) must match exactly, because quotes can join words into
one value. So `cardreport init=/bin/sh`, `rootshell`, `lsm=...`,
`MACBOX_...=`, another `mac5380=` or `video=` value and anything after
`--` still make the boot untrusted. `tools/accounts/test-boot-cmdline.sh`
tests the list under BusyBox.

What is left, precisely:

- **`init=` is not covered.** The kernel runs `init=PROGRAM` before rcS
  exists, so the tripwire never sees such a boot. Only keeping the boot
  volume out of the box protects against it, which is what the separate
  partition does.
- **Physical access is root.** Whoever can boot Mac OS on the machine can
  change the prefs, run any Mac program and write any disk block. That is
  true of every Mac and every disk boot without a locked firmware; the
  tripwire only makes it visible.
- **The QEMU `-kernel` boot** has no boot volume: QEMU's `-append` sets the
  command line, and the initramfs has `/etc/rootshell`. Only whoever runs
  QEMU can change either.
- **Disk images made before round 3** still give the Mac `sda3`. Rebuild
  them with `make-hda.sh`.

### First password, and doas

`mac` starts with an **empty password**: autologin needs none, and the user
chooses one with `passwd`, which does not ask for an old password while
there is none. Until then **doas refuses** with a message:

```
mac@copland:~$ doas id
doas: mac has no password yet. Choose one with passwd, then try again.
mac@copland:~$ passwd
Changing password for mac
New password:
Retype password:
passwd: password for mac changed by mac
mac@copland:~$ doas id
doas (mac@copland) password:
uid=0(root) gid=0(root) groups=0(root)
```

Hashes are SHA-256 crypt (`$5$`, BusyBox `FEATURE_DEFAULT_PASSWD_ALGO`).
SHA-512 needs 64-bit arithmetic, which a 68030 does in software. A 5000-round
hash took 0.07 s in QEMU (not timed on a real 68030; see "Not done").

While the password is empty, anyone at the serial port can log in as `mac`
without one. Physical access to the serial port is like access to the
keyboard, which autologin already logs in. Ordinary builds have no network login.
[Remote test disks](remote-access.md) explicitly opt into public-key SSH
for mac. The account password cannot be used for SSH.

`doas` is OpenDoas 6.8.2 (`tools/accounts/build.sh`), built without PAM and
without timestamps, so every `doas` asks for the password again. One patch
(`tools/accounts/opendoas-no-password.patch`) prints the message above
instead of a bare "Authentication failed" when the password is empty or
locked. `/etc/doas.conf`:

```
permit :admin
permit nopass :staff as root cmd /usr/sbin/macbox-start args
```

The second rule lets whoever is logged in on the console start their own
Mac (below). `args` with nothing after it means no arguments are allowed.

The only set-user-ID programs are `/usr/bin/doas` and `/usr/bin/passwd`. The
second is a 9 KB front end (`tools/accounts/passwd-suid.c`) that runs BusyBox's
`passwd` applet with a fixed environment. BusyBox itself is not set-user-ID,
so `su` says "must be suid to work properly", and root's password is locked
anyway. BusyBox's passwd applet is built for this: it uses the real uid to
decide whose password may change. Both programs are static musl binaries.
glibc's static `getpwnam`/`getspnam` would load NSS modules at run time, and
glibc no longer has `crypt`. musl reads `/etc/passwd` and `/etc/shadow`
itself. doas is 99 KB, against about 500 KB for a static glibc program.

### More people

`doas mkuser NAME ["Full Name"] [--admin]` (`/usr/sbin/mkuser`, a wrapper
around BusyBox `adduser`):

- gives the account the next free uid from 501 and group `staff`
- makes `/home/NAME` (0700), which is also that user's "Unix" volume
- leaves the password locked
- `--admin` also adds the user to `admin`, so they can use doas

Then, as an administrator:

- `doas passwd NAME` sets the password.
- `doas passwd -d NAME` empties it instead, and the user chooses one.
- `doas deluser NAME` removes the account. The home folder stays.

Tested: `doas mkuser bob "Bob Test"` gave `bob:x:502:20:Bob Test:/home/bob`,
`/home/bob` as `drwx------ 502 20`, and `mac` cannot list it.

## macbox runs as the user

At a login on tty1, `/etc/profile` runs `doas /usr/sbin/macbox-start`, which
the `nopass` rule allows. That replaces the old `/etc/init.d/S50macbox`,
which started macbox as root from `rcS` at boot. The Mac is now part of the
user's login session, as the Finder is on Mac OS X. When macbox exits, the
user is at their shell on tty1, and `doas macbox-start` opens the Mac again.

`macbox-start` runs as root. It refuses unless one of these holds:

- it was given a user name by root
- it was called through doas from tty1 by the user who owns `/dev/tty1`
  (login gives the console to that user)

It also refuses when a macbox is already running. Then it does what
`S50macbox` did: marks the disk clean, removes the Shutdown Check file, and
picks up `MACBOX_*` variables from init's environment (the kernel command
line), because login and doas clear the environment. Finally it runs
`macbox --config /etc/macbox/prefs --user USER` in the foreground. The log is
still `/var/log/macbox.log`.

macbox (`macbox/basilisk/user_macbox.cpp`) does the privileged work as root
and then becomes USER:

1. **Before any thread exists** (`MacboxUserInit`, right after `PrefsInit`):
   - looks USER up in `/etc/passwd` (its own parser; static glibc has no NSS)
   - refuses uid 0
   - sets `PR_SET_NO_NEW_PRIVS`
   - empties the capability bounding set and the ambient set
   - sets HOME, USER and LOGNAME
   - expands `~` in the extfs pref

   Every thread created later inherits these.
2. **As root** it then does what needs privileges, all at start-up:
   - maps Mac RAM and ROM at address 0
   - opens `/dev/fb0`, the input devices, `/dev/tty0` and the Mac disk
   - on the kernel-personality branch, enables the personality, whose
     cache flag needs `CAP_SYS_ADMIN` at enable time
3. **Just before the Mac's first instruction** (`MacboxDropPrivileges`):
   - `setgroups(1, {gid})`, `setresgid`, `setresuid` to USER. glibc applies
     these to every thread.
   - checks the result and exits rather than run the Mac privileged:
     `getresuid`/`getresgid`, `getgroups`, that `setuid(0)`, `seteuid(0)` and
     `setgid(0)` fail with EPERM, and in `/proc/self/status` and every
     `/proc/self/task/*/status` all uids/gids USER's and all five capability
     sets zero.
   - logs `macbox: running as mac (uid 501 gid 20, 6 threads checked): no
     capabilities, no new privileges` (6 with the Remote Toolbox thread
     since round 3; the test record below is from before it, with 5).

Nothing maps low memory again later. A Mac restart ends the process (on the
robustness branch), and macbox-start does not loop.

**Mac RAM at address 0 without `vm.mmap_min_addr=0`.** In 6.18.68 without
`CONFIG_SECURITY`, `security_mmap_addr()` is `cap_mmap_addr()`
(`include/linux/security.h`). That function lets an address below
`dac_mmap_min_addr` be mapped only with `CAP_SYS_RAWIO`
(`security/commoncap.c:1459-1471`, checked from `mm/mmap.c:862` for MAP_FIXED
too). macbox has that capability while it is root, and the mapping stays
after the drop. So `rcS` no longer writes `vm.mmap_min_addr`, and the kernel
default (`CONFIG_DEFAULT_MMAP_MIN_ADDR=4096`) holds for every other program.
`/usr/bin/lowmap` tries it: `lowmap: uid 501: mmap(0, MAP_FIXED) failed:
Operation not permitted (vm.mmap_min_addr 4096)`.

**What macbox writes, as the user:**
- `/var/lib/macbox/main/USER/xpram` (the `statedir` pref,
  `/var/lib/macbox/%i/%u`; the folder is the user's, 0700, in root's
  `/var/lib/macbox/main`, so the user cannot swap it for a link; it was
  `~/.macbox` until the sandbox review, and `/etc/macbox/.basilisk_ii_xpram`
  before that; an old `~/.macbox` is not read any more). It is read only
  after the drop, with `O_NOFOLLOW`. The boot drive and screen mode bytes
  still come from the prefs, as before.
- the Unix volume, `~/Mac` (`.finf/`, `.rsrc/`, `Desktop`, and whatever the
  Mac saves)
- slirp's sockets

The log is opened by `macbox-start` (root) and inherited. Basilisk's
`SavePrefs` at exit can no longer overwrite `/etc/macbox/prefs`, which used
to lose its comments.

**What macbox reads as root** is root-controlled only: `/etc/passwd`,
`/etc/macbox/prefs` and the devices and files it names. Keep the prefs file
root-owned. Name only devices, and files in folders users cannot write. A
user could replace a disk image in their own folder with a link to
`/dev/sda` or `/etc/shadow` before root opens it. Per-user disks belong in a
root-owned folder (below).

**No new privileges, and the Linux Terminal.** Mac code can read and write
all of macbox's memory: there is no protection inside the box, and Mac OS 7
has none between applications. A password typed into any Mac application,
the Linux Terminal app included, can be read by any other Mac program. So
the box gets `NO_NEW_PRIVS` and an empty bounding set: nothing it starts can
become root, and `doas` in the Linux Terminal fails. Administration belongs
on a real console (tty1 after quitting the Mac, or the serial port).

**Devices.** The kernel's devtmpfs creates `fb0`, `input/event*`, `sd*` and
`tty1` as `root:root 0600`, and macbox opens them while it is root. The only
world-writable nodes are the usual `null`, `zero`, `full`, `random`,
`urandom`, `tty` and `ptmx`. No device group is needed for console users,
and none was added. `login` gives the login tty to the user (0600).

macbox keeps the console in graphics mode while it runs and puts it back to
text when it exits. `KDSETMODE` needs `CAP_SYS_TTY_CONFIG`, or the VT must be
the caller's controlling tty (`drivers/tty/vt/vt_ioctl.c:741-743`). macbox
inherits tty1 as its controlling tty from the login session, so this still
works after the drop. A macbox started by root from elsewhere (`macbox-start
USER` over serial) cannot restore text mode. Switch VTs, or start it from
tty1.

**Inspecting macbox.** After the uid change the kernel marks macbox
non-dumpable. Other processes of the same user (for example a shell in the
Linux Terminal) cannot ptrace it or read `/proc/PID/mem`. `mbpeek`, and
`mbload`/`mbwatch` on the personality branch, need `doas`. `kill -USR2`
(the sampler) still works for the user, and `/proc/PID/status` is readable.

## Tests

`tools/accounts/run-test.sh OUTDIR` boots QEMU (q800, 128 MB, `out/vmlinux`
and `out/initramfs.cpio.gz`) with a copy of system753.dsk that has NetTest
(tools/nettest) and UnixTest (`tools/accounts/unixtest`) in Startup Items.
The serial console is logged in automatically as mac; the script types the
checks and passwords there, and the Mac runs on the framebuffer. Output:
`OUTDIR/session.txt` (serial console) and screenshots.

Results on this branch alone (main's kernel, 2026-12-17, `out/acct-final` and,
for the Unix volume with the current UnixTest, `out/acct-final2`; `out/` is
not committed):

| check | result |
|---|---|
| serial login | autologin as `mac`: `uid=501(mac) gid=20(staff) groups=20(staff),80(admin)` |
| `vm.mmap_min_addr` | 4096 (the kernel default; rcS no longer writes 0) |
| page 0 as a user | `lowmap: uid 501: mmap(0, MAP_FIXED) failed: Operation not permitted` |
| devices | fb0, sda, console, input/* are `0600 root`; tty1 belongs to mac (login); world-writable: only full, null, ptmx, random, tty, urandom, zero |
| modes | doas and passwd `-rwsr-xr-x root`, shadow 0600, doas.conf 0400, /root 0700, /home/mac 0700 501:20 |
| doas before a password | `doas: mac has no password yet. Choose one with passwd, then try again.` |
| `passwd` (no old password) | `passwd: password for mac changed by mac`; shadow then has `mac:$5$...` (sha256) and still `root:!` |
| doas | wrong password: `doas: Authentication failed`; right one: `uid=0(root)` |
| su | `su: must be suid to work properly` (root is reached only through doas) |
| `doas mkuser bob "Bob Test"` | uid 502, `/home/bob` 0700 502:20, and mac gets "Permission denied" there |
| autologin off | `aux68 login:` prompt; `root` refused (`login: bad salt`, known-issues.md); `mac` logs in with the new password |
| macbox-start from the serial console | `macbox-start: only from a login on the console (tty1)` |
| macbox (started by tty1's login) | `macbox: running as mac (uid 501 gid 20, 5 threads checked): no capabilities, no new privileges`; all 5 tasks Uid 501, Gid 20, Groups 20, CapInh/Prm/Eff/Bnd/Amb 0, NoNewPrivs 1; `ps`: macbox-start root, macbox mac |
| XPRAM | `~/.macbox/xpram` at the time (now `/var/lib/macbox/main/mac/xpram`), 256 bytes, 501:20, in a 0700 folder |
| networking as mac | NetTest's report on Linux: BOOTP 10.0.2.15, TCP to Linux, DNS, HTTP/1.1 200 OK, ICMP echo, 256 KB down at 178 KB/s, 256 KB up at 110 KB/s (262144 bytes arrived) |
| Unix volume, Linux to Mac | `from-linux.txt`, written on Linux by mac; read by UnixTest without error (`read 0`), and its text came back inside `from-mac.txt` |
| Unix volume, Mac to Linux | files the Mac creates are mac's (501:20): the Finder's `Desktop`, `.finf`, `.rsrc`, UnixTest's `from-mac.txt`. Its content arrived (94 bytes): `hello from Mac OS; from-linux.txt said: "hello from Linux, written by mac" (read 0, create 0)`; result file name `uv0r0c0o0w0n94p0` (all calls noErr, also an open by full pathname) |
| `cryptpw -m sha256` | 0.07 s in QEMU (no timing on a real 68030 yet) |

After merging main (round-2 integration and the Linux Terminal) into this
branch, with main's kernel: `tools/terminal/qemu-test.py` passed 15/15
(`out/acct-term`), with the Terminal's shell running as mac
(`mac@aux68:~$` in `04-ls-cpuinfo.png`) and XPRAM in `~/.macbox`.
`tools/accounts/run-test.sh` on the merged tree (`out/acct-merge`) passed
every check in the table again, with `macbox: kernel personality on (A-line
and SR fast path, flags f, ...)` before `macbox: running as mac (uid 501
gid 20, 5 threads checked)`: the personality is enabled while still root,
then the drop. Unix volume both ways (`uv0r0c0o0w0n94p0`), NetTest
complete (HTTP 200, 256 KB down at 228 KB/s and up at 77 KB/s).

Two bugs found by these tests and fixed:

- glibc changes the uid of every thread by signalling them (SIGSETXID).
  That interrupted the Ethernet receive thread's `poll()` with EINTR, and
  the thread treated it as an error and ended: MacTCP then failed
  (`OpenDriver .IPP: -23004`). `ether_unix.cpp` now retries on EINTR.
- UnixTest's first versions used `HOpenDF`; Basilisk's extfs has no OpenDF
  (paramErr). With the Retro68 glue for `HCreate`/`HOpen`, the file was
  created but every later call answered fnfErr (-43) and `from-mac.txt`
  stayed empty; the glue fills in only some fields of the parameter block.
  UnixTest now calls `PBHCreate`/`PBHOpen`/`PBRead`/`PBWrite` with zeroed
  parameter blocks, and every call succeeds. This was a test-program bug,
  not an extfs or permissions one.

## Per-user Macs (plan, not built)

Each person gets their own Mac, the way each Mac OS X user gets a home
folder:

- **Disk.** `/var/lib/macbox/disks/USER.dsk`, owned by USER, in a root-owned
  folder (0755). `mkuser` would copy it from a template:
  `/var/lib/macbox/template.dsk`, a clean System 7.5.3 volume. That is a full
  copy, so 20-200 MB each. With the snapshot stream's copy-on-write overlays,
  it becomes a per-user overlay on a shared read-only base, which is cheap.
  The Mac's own boot volume on the hda (`/dev/sda3`) stays the machine's
  disk, used for booting Linux, and no user's Mac writes it (already true
  since round 3: the one Mac today uses `sda6`).
- **Prefs.** A root-owned `/etc/macbox/users/USER.prefs` with the user's
  `disk`, `ramsize` and screen, read before the drop. Never a prefs file the
  user can write, because macbox reads prefs while it is root. Per-user state
  that only matters after the drop (XPRAM) is already per user, in
  `/var/lib/macbox/main/USER`.
- **Shared:** the ROM, the macbox binary, `/etc/macbox/prefs` defaults,
  read-only shared Mac volumes (a CD-ROM image, an "Applications" volume)
  that every box opens read-only, and the network (each box has its own
  slirp NAT, so boxes cannot see each other's traffic).
- **Not shared:** the boot disk, XPRAM, and the Unix volume (each user's
  home).
- **Several at once.** Only one box can own the screen today. Fast user
  switching needs the window-server or VT plan from the README, plus a
  macbox per logged-in user, each on its own VT, with the input devices
  handed over on switch (EVIOCGRAB is per open file). `macbox-start`'s "one
  Mac at a time" check would become per-user.
- **Memory.** On the LC II (10 MB) one box is the limit. Per-user Macs are
  for the Quadra 610 (68 MB) and up.

## Merging with the other branches

- **Kernel personality (2b5-1).**
  - Its `prctl(PR_M68K_MACOS, ENABLE, ..., M68K_MACOS_F_CACHE)` needs
    `CAP_SYS_ADMIN`. It runs before the drop, which is called right before
    `FlushCodeCache`/`macbox_start_rom`, after the personality block. Keep it
    there.
  - The personality survives `setresuid`: it is cleared only on exec and for
    CLONE_VM children.
  - The kernel's mmap_min_addr idea in `docs/kernel-personality.md` (section
    6, item 4) is not needed any more.
  - `mbload` reads `/proc/PID/mem` and now needs doas.
- **ext2 root and .hda (2b5-2).**
  - `make-hda.sh` unpacks the initramfs as root with `cpio -idm`, and
    `mke2fs -d` keeps owners and modes. So `/home/mac` (501:20), set-user-ID
    doas and passwd, and `/etc/shadow` 0600 come out right on the ext2 root.
  - `/etc/passwd`, `/etc/shadow` and `/home` are then persistent: a password
    set with `passwd` survives reboots, and so do users added with mkuser.
    `rootfs-perms.sh` runs only at build time, so it never resets a user's
    files on the disk.
  - The Penguin prefs that hold the kernel command line are on the Mac
    boot volume (`System Folder:Preferences:Penguin Prefs` on sda3). Until
    round 3 that volume was also macbox's disk, so the Mac could get root at
    the next boot. Fixed in round 3: macbox has its own volume (sda6), see
    "Boot volume" above.
- **Round-2 integration branch.** A test merge gave conflicts only in
  `docs/known-issues.md` (keep both sections) and `macbox-start` (keep the
  integration branch's `nomacpers`, `ulimit` and `ramsize` lines, drop the
  old SHARE/mkdir lines, and end with `nice -n 5 /usr/bin/macbox --config
  /etc/macbox/prefs --user "$user" $ramarg > /var/log/macbox.log 2>&1`).
  `scripts/qemu-test.py` here only adds the `$ ` prompt for non-root shells.
- **Robustness (2b5-4).** A dirty volume now boots. `macbox-start` (formerly
  S50macbox) needs that branch's hfsclean `-d` logic merged in; git should
  follow the rename (55 % similar).
- **Linux Terminal (d93, now on main).** `pty_macbox.cpp` hard-coded
  `HOME=/root`, `USER=root` and `chdir("/root")` for its shells. The merge
  of main into this branch changes it to `MacboxUserHome()`/`MacboxUserName()`
  (`user_macbox.h`), falling back to root's values only when macbox itself
  runs as root. devpts is mounted by `/init`. With `NO_NEW_PRIVS`, doas does
  not work in the Terminal, as intended (above).

## Not done

- Per-user Macs: plan only (above).
- sha256 password hashing was timed only in QEMU (0.07 s); not yet on a real
  68030 (LC II, IIcx).
- A macbox started by root from outside tty1 (`macbox-start USER` over
  serial) cannot put the console back into text mode (above).
- Known gaps listed in known-issues.md: "login: bad salt" for root, `init=`
  on a disk boot whose boot volume someone at the machine changed (see "Boot
  volume"), root mounting the user-written HFS volume.
- Not run on the ext2 root from `make-hda.sh`; the ownership reasoning is in
  the merge notes, untested.


### Remaining risk: an admin account's own Mac

User `mac` is an admin (group `admin`, may use `doas`), and Mac code runs
as `mac`. Through the Linux Terminal, Mac code can run any command as `mac`,
for example rewrite `~/.profile` to wrap `doas` and capture the password the
next time `mac` uses it. This is the same risk as any sudo-style admin
account. A separate non-admin account for daily use avoids it (`mkuser NAME`
without `--admin`).

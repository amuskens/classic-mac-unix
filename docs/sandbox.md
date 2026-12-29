# Sandboxed macboxes

A Mac (macbox) and everything that runs in it must not be able to harm
Linux, other users or other Macs. Several Macs can run at once, each in its
own sandbox. This builds on the account model (docs/accounts.md): macbox
starts as root, does its privileged set-up, and becomes the logged-in user
for good.

Code: `macbox/basilisk/sandbox_macbox.cpp` (all layers),
`rootfs/usr/sbin/macbox-run` (extra Macs), `rootfs/etc/macbox/instances/`,
the offscreen display in `video_fbdev.cpp`, the shell helper hooks in
`pty_macbox.cpp`. Tests: `tools/sandbox/` (`sbprobe` from the Linux
Terminal, `EscapeTest` as Mac code), results at the end.

## 1. Threat model

**Mac code is macbox.** Mac OS and its applications run natively on the
68k CPU inside the macbox process. Mac RAM is mapped at address 0 and the
ROM above it, but macbox's own code, libc, heap, thread stacks and the
frame buffer are in the same address space, readable, writable and (m68k
has no no-execute bit) executable. Mac OS has no memory protection, so
every Mac program can read and write all of it. Whatever macbox can do, a
Mac program can do: it can call macbox's or libc's functions, or write
`trap #0; rts` anywhere above Mac RAM and call it (EscapeTest does exactly
this). The kernel personality's TRAP redirection (docs/kernel-personality.md
2.8) only stops a stray `TRAP #0` inside Mac RAM; it is not confinement.
The boundary is therefore the **process**: its credentials, its open files,
the system calls the kernel lets it make, and what those calls may touch.

What a malicious or crashed Mac program could reach before this work
(macbox already running as the user, `NO_NEW_PRIVS`, no capabilities,
docs/accounts.md):

| what | how | before |
|---|---|---|
| the user's files | extfs share (it was `~`, the whole home) and any system call: `open()` anything the user may open | all of the user's files, every user-readable system file, any other Mac's disk image or state that belongs to the same user; and through `~/.profile` and the other startup files, code that runs later as the user outside any sandbox |
| Linux shells | `.LinuxPTY` (Linux Terminal) spawns `/bin/sh`; or `execve()` directly | any program, as the user |
| network | slirp's sockets; or `socket()` directly | anything the user can reach: the Internet, every loopback service (slirp maps 10.0.2.2 to 127.0.0.1 on purpose: NetTest uses it) |
| devices | descriptors macbox opened as root: the Mac disk (on the .hda boot `/dev/sda`, the **whole** disk with the Linux root on it), `/dev/fb0`, input devices, `/dev/tty0` | raw write access to them; `ioctl()`s on them; on the .hda the Penguin prefs on the Mac volume carry the kernel command line (known-issues.md) |
| other processes | `kill()`, `ptrace()`, `/proc` | every process of the user: the login shell, other Macs, their shells (ptrace of other macboxes is stopped only by "non-dumpable") |
| the console | `ioctl(TIOCSTI)` on the inherited tty1 | stopped by the kernel (`LEGACY_TIOCSTI` off: needs CAP_SYS_ADMIN) |
| kernel attack surface | every system call, every ioctl of the open devices, `prctl(PR_M68K_MACOS)`, SIGILL/A-line emulation paths | the whole system-call table of a 6.18 kernel |
| memory, CPU, processes | `mmap()`, `fork()`, threads, spinning | the whole machine: an out-of-memory kill or a fork bomb takes Linux and every other Mac with it |
| other Macs of the same user | same uid | everything above: their disks, XPRAM, shares, pseudo-terminals (devpts slaves are the user's), processes |

Out of scope: Mac code harming its own Mac (no memory protection inside
Mac OS).

**The Linux Terminal widens what Mac code can reach.** Any Mac program can
open `.LinuxPTY` itself, without anybody choosing Linux Terminal, and type
into the shell it gets. So while a Mac's Terminal is on, **Mac code's
confinement is the union of macbox's domain (2.2, 2.3) and the shells'
domain (2.6)**: run any system program, read `/etc`, `/proc` and `/sys`,
write `~/Mac` and the box's `/tmp`, use the network as the user. The first
version treated the shells as "the user's own escape hatch"; the second
review showed that Mac code gets them too, with no user action. Therefore:

- `macbox-run` Macs have no Linux Terminal unless their instance file says
  `nolinuxterminal false` (section 3);
- the console Mac keeps it (it was asked for), but **before the first
  shell of each session macbox asks on the screen**: a box drawn by the
  sandbox's helper process straight into the frame buffer, "Allow this Mac
  to open a Linux shell? Return = allow, Esc = deny", answered only from
  the keyboard (2.6). Esc keeps the Terminal off until the Mac quits;
- what a shell can reach was cut down where it touched other Macs or the
  user's later actions: no links, FIFOs or sockets in the share, and a
  private `/run` without the other Macs' and the desktop's sockets (2.6).

`nolinuxterminal true` in `/etc/macbox/prefs` takes the shells' domain
away from the console Mac too.

**The desktop's session clipboard is a channel between Macs**
(docs/desktop.md, "Clipboard"). Data now flows from one Mac to another
and to the user's Linux programs, which it did not before. What limits it
(rules in `desktop/src/clip.c`, enforced by desk, outside every box):

- a Mac never asks for the clipboard; desk sends it only when the user
  brings that Mac's window to the front (a click; not the Mac's own
  `SELECT` or a new window). A Mac in the background does not see what
  the user copies in another Mac or in Linux. A Mac the user brings
  forward gets the current clipboard, as any Mac application would;
- a Mac sets the clipboard only while its window is in front and the user
  has pressed a key or button in it since, or up to 5 s after it lost the
  front if nobody has set it since. A Mac in the background cannot plant
  data for the user to paste elsewhere, nor overwrite a newer copy;
- at most 10 sets a second, 65,532 bytes, the types `TEXT`, `styl` and
  `PICT`, each once, checked by desk before it stores anything;
- the data is never interpreted by desk beyond showing `TEXT` in Show
  Clipboard (as ASCII), and never by `macpaste` beyond the MacRoman to
  UTF-8 conversion. `PICT` and `styl` are handed from Mac to Mac as bytes:
  a crafted `PICT` from a hostile Mac is parsed by QuickDraw in the Mac
  that pastes it. Inside that Mac it is Mac code harming its own Mac (out
  of scope above), but it is a way for one Mac's code to reach another's
  memory with the user's help (Copy in A, Paste in B);
- the user's own Linux programs (outside any box) read and set it freely,
  as `macpaste` already read the Mac's clipboard. A Mac's shells cannot
  reach the desktop's socket (private `/run`, cgroup check).

**The red-team review** of the first version (verdict "do not merge") found
three ways out that the layers below now close, and several weaker spots;
each is listed with its fix and its test in section 5.1:

- B1: the console Mac's state folder was `~/.macbox`, and the Landlock rule
  for it was made by path, following links: a link put there (possible from
  the Linux Terminal) would have widened the rule to the link's target.
- B2: the console Mac's share was the whole home folder, so Mac code could
  write `~/.profile`, which runs later as the user with no sandbox, and from
  there reach the other Macs of the same user.
- B3: on the .hda boot, a whole-disk device given to the Mac would hold the
  Linux root and the boot volume (main's round 3 already gives it only
  `sda6`; macbox now refuses such a disk on every path).

The **second review** (verdict "merge with follow-ups") reproduced four
more ways out, now closed (tests in 5.2):

- E1: a shell of Mac A (which Mac code can drive) made links in the share,
  `~/Mac/notes.txt -> ../.profile` and `~/Mac/bstate ->
  /var/lib/macbox/second/state`; the user's own later write to
  `~/Mac/notes.txt` outside any box then went to `~/.profile`, and to Mac
  B's state. The shells may no longer make links, FIFOs or sockets in the
  share, and the Remote Toolbox never returns a Standard File path that
  goes through a link (docs/remote-toolbox.md).
- E2: a shell of Mac A read and replaced Mac B's clipboard through the
  user's one Remote Toolbox socket. The sockets are per Mac now
  (`/run/macbox/UID/INSTANCE/toolbox`), the shells' `/run` is a private
  empty tmpfs with only their own Mac's folder in it, and macbox and the
  desktop check the peer's cgroup.
- E3: a whole disk with an Apple map of 66 entries, the last one A/UX,
  passed a check of the first 64. Every entry is checked now, a map with
  more than 255 entries is refused, and every partition Linux sees must be
  a Mac entry of the map at the same start.
- E4: an instance file without `#@user` could be started by any staff user,
  and its folders were handed to whoever started it. `#@user` is required
  now, and an existing folder of another uid is refused, never handed over.

Everything else that remains is in section 6.

## 2. Layers

Each layer is switchable for A/B tests with the `sandbox` pref
(`/etc/macbox/prefs`, the instance files) or `MACBOX_SANDBOX` in the
environment (from the kernel command line, which `macbox-start` and
`macbox-run` pass on):

```
sandbox all                       (default; same as no line)
sandbox all besteffort            run even if this kernel cannot apply a layer
sandbox off                       nothing below
sandbox all -seccomp              everything but seccomp
sandbox ns landlock               only these
sandbox all seccomp=kill          refused system calls kill macbox instead of failing
MACBOX_SANDBOX=off                (kernel command line: overrides the prefs)
sandboxlimits as=24 shellas=64 pids=128 nofile=256 tmp=16 nproc=0 fsize=0
nolinuxterminal true              no shells for this Mac
```

**Fail closed.** Every layer that is asked for (`all`, or by name) must be
applied, or the Mac does not start: macbox logs `macbox: sandbox: ...
REFUSING to start the Mac without it`, also to the kernel log, and exits
with status 9 (`MACBOX_EXIT_REFUSED`; status 3 before round 4, which gave
3 to crashes); macbox-supervise shows that line on the console and does
not start the Mac again (a refusal would only repeat). A kernel built
without the fragment, or booted with an `lsm=` list that leaves Landlock
out, used to give a silently unconfined Mac. `besteffort` in the pref (or
`MACBOX_SANDBOX=all,besteffort`) turns that back into a log line per
missing layer (`layer OFF (besteffort)`). Landlock needs ABI 6 or newer
(signal and abstract-socket scoping). The Linux Terminal's helper never
runs shells without its Landlock domain and filter: if they cannot be
applied, the Terminal is off.

Order at start-up (macbox is root and has one thread until step 3):

1. `MacboxUserInit` (accounts): `NO_NEW_PRIVS`, empty bounding set; the
   state folder's name (`statedir`, `%u` = user, `%i` = instance).
2. `MacboxSandboxInit`: the disk checks (2.7), the instance lock (in root's
   `/run/macbox/lock`), the user's state and share folders (made and
   checked without following links, 2.8), rlimits (core, memlock,
   msgqueue), pids cgroup, namespaces, the shell helper, the Remote Toolbox
   socket (made now, while root, so that macbox needs no rights in
   `/run/macbox` later), then macbox's Landlock domain.
3. Mac RAM/ROM mapping, ROM, `InitAll` (disks, frame buffer, input, slirp,
   threads), kernel personality: as before, but already inside Landlock.
4. `MacboxDropPrivileges` (accounts): the user, verified.
5. `MacboxSandboxLock`: address-space and file limits, then the seccomp
   filter on every thread (TSYNC).

| layer | removes |
|---|---|
| (a) user (accounts) | root; set-user-ID programs; capabilities |
| (b) Landlock | files: only the ROM, its disks, its share, its state folder and the devices it uses. No TCP `bind()`. Signals and abstract Unix sockets only within the box |
| (c) seccomp | exec, fork, ptrace, mount, module/kexec/bpf/perf/io_uring/keys, chmod/chown/link/symlink, listen/accept, setuid, raw/packet/netlink/Unix sockets, datagram socket pairs, all but ~20 ioctls, the personality's ENABLE/TRAPS, system calls from Mac RAM |
| (d) namespaces | other processes (PID), the global `/tmp`, other Macs' pseudo-terminals, SysV IPC, the hostname; all processes of a box die with it |
| (e) limits | memory (address space), processes and threads (pids cgroup), open files, core dumps |
| (f) terminal | shells as the user (never root), only after the user said yes on the screen, in their own Landlock domain and their own `/run`, with a denylist filter and their own limits; or no shells (the default for `macbox-run` Macs) |

### 2.1 (a) Unprivileged user

From docs/accounts.md, unchanged. The extra processes the sandbox adds
(`macbox-ns`, `macbox-init`, `macbox-pty`) become the user too.

### 2.2 (b) Landlock

`CONFIG_SECURITY_LANDLOCK=y` with `CONFIG_LSM="landlock"` (no other LSM is
built). The 6.18 kernel has Landlock ABI 7: file system rights including
`TRUNCATE` and `IOCTL_DEV` (ABI 5), TCP bind/connect (ABI 4) and scoping of
signals and abstract Unix sockets (ABI 6). macbox asks the kernel for its
ABI and handles every right it knows.

**macbox's domain** is applied while macbox is still root and has a single
thread, before the Mac RAM is mapped and before `InitAll` opens anything,
so every thread created later is in it. (Landlock in 6.18 cannot add a
domain to threads that already exist; `LANDLOCK_RESTRICT_SELF_TSYNC` is
newer.) Rules, from the prefs:

| path | rights |
|---|---|
| `rom` | read |
| each `disk`, `floppy`, `cdrom` | read, write, truncate, device ioctl |
| `extfs` (the share, `~/Mac` for the console Mac) | read, write, make/remove files and folders, rename (refer), truncate; no exec, no device nodes, no symlinks |
| `statedir` (XPRAM; `/var/lib/macbox/main/USER` for the console Mac) | same as the share |
| `fbdevicefile` (`/dev/fb0`), `/dev/tty0`, `/dev/tty1` | read, write, device ioctl (not with `fbdevicefile none`) |
| `/dev/input` | read, device ioctl |
| `/dev/null`, `/dev/urandom`, `/proc`, `/etc/resolv.conf`, `/etc/hosts`, `/etc/localtime` | read (null also write) |

The rule for the share also covers what is mounted below it. macbox mounts
an empty tmpfs of root's on `Volumes` in the share, in the box's mount
namespace, and the desktop mounts there the places the user grants this
Mac: folders of the home, other volumes
([volume-grants.md](volume-grants.md)). macbox cannot mount or unmount.

Everything else, `/etc/passwd` included, is refused (`EACCES`) even where
DAC would allow it; for the console Mac that includes the rest of the
user's home (`~/.profile`, `~/.ashrc`, ...). Root does not bypass Landlock,
so this also covers the root phase (step 3).

**No rule through a link.** A Landlock rule is bound to the inode of the
descriptor it is made from. The first version opened each path with
`O_PATH` and followed links, so a link in place of the state folder
`~/.macbox` would have given macbox read/write rights on whatever the link
pointed at (review B1). Now every rule path is opened with
`openat2(RESOLVE_NO_SYMLINKS)` (a component-by-component `O_NOFOLLOW` walk
if the kernel lacks `openat2`): a link anywhere in it means no rule, and
for a disk, the share or the state folder, no Mac (section 2.8). The share
and state rules are made from the very descriptors MacboxSandboxInit
checked. Only `/etc/resolv.conf`, `/etc/hosts` and `/etc/localtime`, in
root's `/etc`, may be links (`localtime` usually is). TCP `bind()` is handled with no rule: no
listening sockets (slirp only listens for port redirections, which macbox
does not configure, and for active-mode FTP data connections, which now
fail; passive FTP works). `LANDLOCK_SCOPE_SIGNAL` and
`..._ABSTRACT_UNIX_SOCKET`: macbox can signal only processes in its own
domain or below (its threads), and Landlock also refuses `ptrace` across
domains.

**The box's init** (`macbox-init`, PID 1 of the namespace) applies a
domain with only the two scopes, before it forks macbox. macbox's and the
helper's domains are nested in it: init can signal both, they cannot
signal init, each other or anything outside the box.

**The shells' domain** (section 2.6) is separate from macbox's.

Kernel cost: see section 4.

### 2.3 (c) seccomp-bpf

`CONFIG_SECCOMP_FILTER=y`; m68k has `HAVE_ARCH_SECCOMP_FILTER` (6.18,
`arch/m68k/kernel/ptrace.c` calls `secure_computing()` on syscall entry)
and `AUDIT_ARCH_M68K` = `EM_68K` = 4, 32-bit big-endian, so a 64-bit
`seccomp_data` field's low word is at offset +4.

The filter (`build_filter`) is installed after the drop to the user with
`SECCOMP_FILTER_FLAG_TSYNC`, so it covers every thread (all have
`NO_NEW_PRIVS` since step 1):

1. `arch != AUDIT_ARCH_M68K`: kill.
2. only without the kernel's TRAP redirection (`nomacpers`, or a kernel
   without the personality): instruction pointer below the end of Mac ROM,
   i.e. the system call was made by an instruction in Mac RAM/ROM: refused.
   With the redirection such a `TRAP #0` never reaches the system-call
   entry, so the check is left out. It matters for speed: the kernel keeps
   a per-system-call "always allowed" bitmap (`SECCOMP_ARCH_NATIVE` is
   defined for m68k) by emulating the filter for each number, and a filter
   that loads the instruction pointer before dispatching on the number is
   never cacheable. With the check in front, every system call ran the BPF
   interpreter (no BPF JIT on m68k); measured cost in section 5.
3. a binary search over the sorted allowlist (~150 numbers: 8-9
   comparisons, not 150), leaves jump to per-call blocks. Plain entries
   end in `ALLOW` without looking at arguments, so the kernel's cache
   allows them without running the filter at all (and, with patch 0124,
   without m68k's slow trace entry path or a `seccomp_data`); only the
   calls with argument checks (below) and refused calls run it.
4. argument checks:
   - `socket`: `AF_INET` only (slirp)
   - `socketpair`: `AF_UNIX` with `SOCK_STREAM` or `SOCK_SEQPACKET` only
     (second review). A datagram pair can `sendto()` any pathname datagram
     socket (`/dev/log`) without `socket(AF_UNIX)`. macbox's own pairs, the
     Ethernet queues to slirp and the Terminal helper's, are made before
     the lock-down and are seqpacket (the Ethernet ones were datagram
     pairs: changed in `ether_unix.cpp`, same one-frame-per-message
     behaviour), and connected seqpacket and stream sockets refuse an
     address in `sendto()`
   - `clone`: `CLONE_THREAD`, `CLONE_VM` and `CLONE_SIGHAND` set and no
     namespace flag (threads, no processes; namespace flags also need
     capabilities macbox no longer has, and `USER_NS` is off); `clone3`
     returns `ENOSYS` so glibc falls back to `clone`
   - `accept4`: only on the Remote Toolbox's listening socket (made before
     the lock-down; `rtb_macbox.cpp` makes the direct system call, so the
     filter can compare the descriptor). `listen` stays refused
   - `prctl`: `PR_SET_NAME`, `PR_GET_NAME`, `PR_GET_DUMPABLE`,
     `PR_M68K_MACOS` with `GET` only (no `ENABLE`, `TRAPS`, `DISABLE`)
   - `prlimit64`: reading only (new limit NULL)
   - `ioctl`: 22 request numbers (frame buffer palette and info, `KDSETMODE`,
     `EVIOCGRAB`, pty window size/signal, `FIONREAD`/`FIONBIO`/`TCGETS`,
     block size and eject, CD-ROM status), and `SG_IO` only on the SCSI
     devices given with `scsiN` (2.9): no `TIOCSTI`, no SCSI passthrough on
     disks, nothing else on the disk or the console
   - `socketcall`: glibc 2.41 on m68k still sends `socket()`, `send()` and
     `recv()` through it (the first NetTest runs had every frame refused:
     `SYS_SEND`, then `SYS_SOCKET`). Allowed: calls on existing sockets
     (bind, connect, send/recv and friends, socket options).
     Refused: `SYS_SOCKET` and `SYS_SOCKETPAIR` (the family and type are in
     memory, where a filter cannot look; macbox defines its own `socket()`, overriding glibc's weak
     alias, that makes the direct `socket` system call, which the filter
     checks), `listen`, `accept`
5. anything else: `SECCOMP_RET_TRAP`. macbox's `SIGSYS` handler (on the
   signal stack) logs `seccomp refused system call N (pc ...)` (the first 64,
   then powers of two) and returns `-ENOSYS`, so an unforeseen but harmless
   call fails softly and shows up in the log. `seccomp=kill` makes it
   `SECCOMP_RET_KILL_PROCESS` instead.

Not on the list: `execve`/`execveat`, `fork`/`vfork`, `ptrace`,
`process_vm_*`, `mount` and friends, `unshare`/`setns`, `chmod`/`chown`/
`link`/`symlink` (Landlock refuses making links too, as `MAKE_SYM` and
`MAKE_REG` + `REFER` are not granted; extfs uses none of them),
`listen`/`accept`, `set*id`, `kexec`, modules, `bpf`, `perf_event_open`,
`io_uring`, `keyctl`, `userfaultfd`, `personality`, `mknod`, `swapon`,
`reboot`, `acct`, `syslog`, `setrlimit`.

How the list was derived: from the code (Basilisk's Unix layer, slirp,
macbox's threads, glibc 2.41's wrappers on m68k) and then from runs with
every refusal logged (`grep 'seccomp refused' /var/log/macbox.log`): the
desktop, networking (NetTest), the Linux Terminal and idle time. Results
in section 5.

The extra processes get small filters too: `macbox-ns` and `macbox-init`
may only wait, signal, exit, manage memory and read the thread pointer
(`minimal_filter`; `procfilter` in the `sandbox` pref turns it off). On
m68k glibc reads the thread pointer with the `get_thread_area` system call
(every `errno` access): the first version of this filter lacked it, and the
SIGSYS handler itself then trapped again with SIGSYS blocked, which the
kernel turns into a kill ("Bad system call" before the Mac started).
`MACBOX_SANDBOX_DEBUG=1` logs each start-up step of the three processes.

### 2.4 (d) Namespaces

`CONFIG_NAMESPACES` with `UTS_NS`, `IPC_NS`, `PID_NS` (mount namespaces
are always there). macbox, still root, calls
`unshare(NEWNS|NEWPID|NEWIPC|NEWUTS)` and forks twice:

```
macbox-ns (outer, host PID)   waits; forwards TERM/INT/HUP/QUIT/USR1/USR2; exits with macbox's status
 └ macbox-init (PID 1)        mounts, Landlock scope, forks; reaps orphans; when macbox exits,
    │                         kill(-1, SIGKILL): every process of the box ends with it
    ├ macbox (PID 2)          the Mac
    └ macbox-pty (PID 3)      the Linux Terminal's shell helper (forked by macbox)
       └ -sh ...              shells
```

PID 1 mounts, in the box's private mount namespace (`/` made `rprivate`):
`/proc` (only the box's processes are visible), a `tmpfs` `/tmp`
(`size=16m` by default, `tmp=`), and a new `devpts` instance on `/dev/pts`
with `/dev/ptmx` bound to it, so another Mac of the same user cannot open
this Mac's pseudo-terminal slaves. Hostname: the instance name. `ps`
outside the box shows the extra processes under their own names
(`macbox-ns`, `macbox-init`, `macbox-pty`), but busybox `pidof macbox` lists
them too (it also matches `/proc/PID/exe`, the same binary). Use
`macbox-pid` (new, `/usr/bin`): the processes named `macbox`, one per
running Mac. The `mb*` tools, `/etc/init.d/shutdown` and the QEMU tests
use it now; shutdown sends SIGTERM to every Mac and waits for all of them.

**No network namespace.** slirp lives inside macbox and makes ordinary
host sockets; a fresh network namespace has only a loopback device, so the
Mac would lose the network unless Linux routed a veth pair into it
(`VETH`, bridge or netfilter NAT: kernel size and per-packet cost on a
68030). What a network namespace would buy is already covered: raw,
packet and netlink sockets are refused by seccomp (and need
`CAP_NET_RAW`/`CAP_NET_ADMIN` anyway), listening is refused by Landlock and
seccomp. What stays: the Mac can connect to anything the user can, the
Internet and Linux's loopback services included. That is slirp's design
(10.0.2.2 = 127.0.0.1); there are no loopback services on this system
except what a user starts.

**No user namespaces** (`USER_NS=n`): macbox starts as root, so it needs
none, and they are a large kernel attack surface for unprivileged users.

### 2.5 (e) Resource limits

- **pids cgroup** (`CONFIG_CGROUPS`, `CONFIG_CGROUP_PIDS`, cgroup v2):
  macbox mounts cgroup2 on `/sys/fs/cgroup` if needed and puts the whole
  box in `/sys/fs/cgroup/macbox-NAME` with `pids.max` (default 128): every
  process and thread of that Mac, shells included. Unlike `RLIMIT_NPROC`,
  which counts all processes of the uid, this does not let one Mac's fork
  bomb starve another Mac of the same user.
- **address space** (`RLIMIT_AS`): macbox's is what it has mapped at step 5
  (Mac RAM, ROM, frame buffer, thread stacks; about 40 MB with 32 MB of Mac
  RAM) plus `as=` (24 MB) for slirp, extfs and threads. The shells' is
  `shellas=` (64 MB) per process. With pids.max the box's total is bounded:
  macbox + pids.max x shellas.
- **open files** `nofile=` (256), **core files** 0 (a core would hold the
  Mac's RAM), **locked memory** 0, **message queues** 0.
- `nproc=` and `fsize=` exist but are off by default: `RLIMIT_NPROC` counts
  the user's processes outside the box too, and `RLIMIT_FSIZE` kills macbox
  (SIGXFSZ) on a write past the limit in a disk image larger than it.
- **CPU**: macbox runs at `nice 5` (macbox-start, macbox-run); the shells
  inherit it. A cgroup `cpu.weight` needs `CGROUP_SCHED` and fair group
  scheduling, not built (scheduler cost on every context switch).
- **memory cgroup**: not built. `MEMCG` adds per-page accounting to every
  allocation and about 100 KB of kernel; the address-space limits bound a
  box's memory instead (they count reservations, not use, so they are
  conservative).
- **disk space**: not limited. The share and `/tmp` writes count against
  the file system they are on (the shared `/tmp` is not reachable: the
  box's own is a size-limited tmpfs). There are no quotas.

### 2.6 (f) The Linux Terminal

The terminal is the deliberate escape hatch: a shell is a way to run any
program as the user. In a sandboxed Mac:

- shells are not children of macbox (which may not exec): `macbox-pty`, a
  helper forked before macbox confines itself, spawns them on request and
  passes the pty master back over a `SOCK_SEQPACKET` socket
  (`SCM_RIGHTS`); window-size changes go straight to the master, signals
  and session hang-ups go through the helper, which also reports exits.
- shells run as the Mac's user (never root; it used to hard-code
  `HOME=/root`, `USER=root`), `HOME` = the Mac's share (`~/Mac` for the
  console Mac: the shells cannot write `~/.profile` either), in the box's
  namespaces (they see only the box's processes, its `/tmp` and its
  pseudo-terminals)
- their Landlock domain: read and run `/bin`, `/sbin`, `/usr`, `/lib`;
  read `/etc`, `/proc`, `/sys` (no rule on `/` or `/dev`: a rule covers
  everything beneath it, so `ls /` fails); the usual character
  devices and their own ptys; write only the share and the private `/tmp`;
  no TCP bind; signals scoped. So a shell cannot write the user's other
  files, another Mac's share, state or disk, or `/etc`; DAC still keeps
  `/etc/shadow`.
- a denylist filter: `ptrace`, `process_vm_*`, `perf_event_open`, `bpf`,
  `userfaultfd`, `io_uring`, keys, `kexec`, modules, mounts, `unshare`,
  `setns`, `chroot`, `swapon`, `reboot`, `syslog`, `acct`, `personality`,
  `open_by_handle_at`, `kcmp`, `pidfd_getfd`, `prctl(PR_M68K_MACOS)`,
  `ioctl(TIOCSTI)`, and since the review `memfd_create`, `vmsplice`,
  `quotactl(_fd)`, `pidfd_open`, `pidfd_send_signal`, `process_madvise`,
  `process_mrelease`, `fanotify_init`, `clone` with namespace flags:
  `EPERM`; `clone3`: `ENOSYS` (libc falls back to `clone`). It is still a
  denylist: a system call added later is allowed until it is listed.
- **no links, FIFOs or sockets in the share** (second review, E1): the
  shells' rule on the share is read, write, make/remove files and folders,
  rename, truncate and execute, without `MAKE_SYM`, `MAKE_FIFO` or
  `MAKE_SOCK`. A link a shell (or Mac code driving one) left in `~/Mac`
  would redirect the user's own later writes there, made outside any box,
  to anywhere the user can write (`~/Mac/notes.txt -> ../.profile`). Hard
  links into the share from outside it are refused by Landlock (`EXDEV`).
  The shells keep all of these rights in their private `/tmp`. Links that
  are already in the share (made by the user, or before this change) are
  not followed by macbox's extfs out of the share (macbox's Landlock rule
  is on the share folder; a link to elsewhere gives `EACCES`), but the
  user's own programs follow them: a file in `~/Mac` is written by the Mac,
  and a link there is a hazard for anyone writing into the folder.
- **a private `/run`** (second review, E2): Landlock ABI 7 has no right for
  `connect()` on a pathname Unix socket. The helper, while still root,
  unshares its own mount namespace and mounts an empty read-only tmpfs on
  `/run` with only this Mac's own Remote Toolbox folder
  (`/run/macbox/UID/INSTANCE`) bound in. The shells therefore cannot reach
  another Mac's Remote Toolbox (its clipboard, its dialogs) or the native
  desktop's `/run/desk/socket`; macbox and desk also check the peer's
  cgroup (docs/remote-toolbox.md). The shells' own Mac's Remote Toolbox
  works (`MACBOX_TOOLBOX` and `MACBOX_INSTANCE` are set in their
  environment): Mac code reaching its own clipboard and dialogs gains
  nothing. They can still `connect()` to pathname sockets elsewhere that
  the user may use (`/dev/log`, a socket in the home folder), section 6.
- **the question before the first shell**: Mac code can open `.LinuxPTY`
  and drive a shell with nobody at the Terminal, so the helper process
  (not macbox: Mac code can change macbox's memory and call its functions)
  asks before the first shell of each session. While still root it opened
  the frame buffer and the keyboards (close-on-exec, never passed to a
  shell). For the question macbox lets go of its exclusive hold on the
  input devices (`EVIOCGRAB` off; the Mac waits meanwhile) and, at a
  lower screen depth, stops its own copying to the frame buffer
  (docs/desktop.md "Lower screen depths"). The helper
  takes the hold, draws a box in the middle of the screen (the native
  desktop's bitmap font; redrawn every second in case Mac code draws over
  it) and waits for Return (allow: no more questions until the Mac quits)
  or Esc (deny: `.LinuxPTY` stays closed until the Mac quits, no more
  questions). Keys in the box's first second do not count, and Return
  counts only once it is let go again while the box is up (held for more
  than 3 s it is no answer), so a Mac program that has the user pressing
  Return over and over does not get a yes by timing (third review). No
  answer in 2 minutes is a no for that request.
  **Colours:** at 8 bits and fewer the box's white and black are entries of
  the colour map, and Mac code sets the colour map itself (Palette Manager,
  `cscSetEntries` → `FBIOPUTCMAP`, which macbox's filter allows). It could
  make the box's text invisible, or recolour the box while the user reads
  it (third review). So the helper saves the entries it draws with, loads
  white and black into them itself (`FBIOPUTCMAP` on its own descriptor),
  checks them every 50 ms while the box is up and puts the Mac's values
  back afterwards. The Mac is stopped while Linux asks (its emulator thread
  waits in `SandboxPtyOpen`), so any change is Mac code at work: the
  helper loads its colours again and the answer is **no**, whatever key was
  pressed ("denied by the user (the Mac changed the question's colours)").
  For direct-colour frame buffers the per-channel ramp entries are pinned
  the same way; macfb's fixed palettes cannot be changed by anybody. Then it
  puts back what was under the box and lets go of the keyboard. Mac code
  cannot answer for the user: it cannot write to an input device
  (macbox's Landlock gives `/dev/input` read only; there is no uinput),
  `TIOCSTI` is refused, and if it keeps macbox's hold on the keyboard the
  helper cannot read it and the answer is no. It can draw a fake prompt of
  its own before or around the real one and ask the user to press Return;
  the box says that it comes from Linux, not from the Mac, but that is as
  far as a frame-buffer dialog goes. Without its own screen (`fbdevicefile
  none`, or a window of the native desktop) macbox cannot ask, and the
  Terminal is off unless the prefs say `linuxterminalconfirm false` (root's
  choice: the question is then skipped). With the sandbox off (`sandbox
  off`) there is no helper and no question.
- limits: `shellas`, `nofile`, and the box's pids cgroup
- `NO_NEW_PRIVS` (accounts): `doas` and `passwd` do not work in it.
- `nolinuxterminal true`: `.LinuxPTY` refuses to open (`openErr`), no
  helper process is started. This is the default for `macbox-run` Macs.

### 2.7 Disks

macbox checks every `disk`, `floppy` and `cdrom` path at start-up, while
root, whatever the layers (`check_disks`):

- no symbolic link anywhere in the path;
- a **whole disk** (a block device without `/sys/dev/block/M:m/partition`)
  is refused if it has an Apple partition map with any entry that is not a
  Mac one (`Apple_partition_map`, `Apple_Driver*`, `Apple_HFS`,
  `Apple_Free`, `Apple_Void`, `Apple_Extra`, `Apple_Scratch`,
  `Apple_Patches`, `Apple_FWDriver`, `Apple_Bootstrap`), a GPT, a PC (MBR)
  partition table, or partitions Linux has found on it. The map is read
  the way the kernel reads it (`block/partitions/mac.c`: entry *i* at byte
  *i* x the block size of the driver descriptor), **every** entry up to the
  count in the first one; a map that claims more than 255 entries is
  refused (the second review found a 66-entry map whose last entry was
  A/UX passing a check of the first 64). Then every partition Linux sees
  on the disk (`/sys/dev/block/M:m/*/partition` and `start`) must be a Mac
  entry of the map, with the same number and start sector; otherwise the
  disk is refused ("Linux sees partition N that its Apple map does not
  account for"), so the two views cannot disagree. A plain HFS volume on a
  whole device (the QEMU test disks) and a disk with only Mac partitions
  are fine. A partition device is always fine: that slice is all the Mac
  can reach.

Refused: `macbox: REFUSING disk /dev/sda: it is a whole disk whose
partition 5 is "Apple_UNIX_SVR2". Give the Mac its own partition or disk`,
exit status 9. Boot paths:

- **.hda** (scripts/make-hda.sh, round 3 fix A): `disk /dev/sda6`, the Mac's
  own `Linux_macbox` partition; macbox-start also refuses the boot volume
  `/etc/macbox/bootvol` (`sda3`). The whole `/dev/sda` (Linux root `sda5`,
  Penguin's prefs on `sda3`) is never given to it, and the check above would
  refuse it.
- **initramfs** (QEMU, or the rescue ramdisk on a real Mac): the prefs say
  `disk /dev/sda`. In QEMU that is the dedicated test disk (a plain HFS
  volume). On a real Mac booted from the .hda with the initramfs as root,
  `/dev/sda` is the whole .hda: refused by the check (tested, 5.1).
- **Penguin from the Mac's own disk** (docs/se30-boot.md: Penguin, the
  kernel and the initrd in `:Linux:` on the System 7 volume, `disk
  /dev/sda` in the prefs): the console Mac gets that volume, so Mac code
  can change the kernel, the initrd and Penguin's prefs (the kernel command
  line), that is, what runs as root at the next boot. This is not refused:
  on this path native Mac OS writes the same volume unconfined on every
  boot before Penguin runs, so the sandbox cannot protect it. macbox-start
  says so on the console when it sees `Linux/vmlinux*`, `Linux/initrd*` or
  Penguin's prefs on the volume ("note: /dev/sda is the volume Linux was
  booted from"). Use the .hda layout (Linux on its own partitions) where
  that matters.
- `macbox-run` instances: whatever their root-owned prefs name; same check.

### 2.8 What root does before the Mac is confined

macbox, macbox-start and macbox-run act as root on paths that users can
influence. Since the review:

- **State and share folders** (`prepare_user_dir`): every component is
  opened without following links; the parent must be root's and not
  writable by others, or the user's own home; a missing folder is made
  `0700` and handed over with `fchown` on the descriptor (never a path); an
  existing one must already belong to the user. Otherwise macbox refuses to
  start (`REFUSING the share (extfs) /home/mac/Mac: ... (a symbolic link or
  not a folder)`). The console Mac's state is in `/var/lib/macbox/main/USER`
  (root's `/var/lib/macbox/main`, 0755; the user's folder 0700), so the user
  cannot rename or replace it at all. XPRAM from an old `~/.macbox` is not
  carried over.
- **Instance locks** are in `/run/macbox/lock` (root's, 0700), made and
  opened by root before the drop. A user cannot open them, so cannot hold
  one to keep a Mac from starting (review: any user could `flock` the old
  0644 `/run/macbox/NAME.lock`). If the lock cannot be made or taken, macbox
  does not start.
- **Shutdown Check** (macbox-start, macbox-run): the Mac's disk is mounted
  on a fresh `mktemp -d /run/macbox-mnt.XXXXXX` (0700, root's) with
  `nosuid,nodev,noexec`, never on a fixed name in `/tmp`, where a user could
  plant a link and have root mount the Mac's disk where they like.
- **rcS** sets `fs.protected_symlinks=1`, `protected_hardlinks=1`,
  `protected_regular=2`, `protected_fifos=2` (kernel defaults 0): root no
  longer follows other users' links in sticky folders such as `/tmp`.
- **macbox-run --stop** signals the pid in `/run/macbox/NAME.pid` only if
  that process carries `MACBOX_RUN=NAME` in its environment (a pid reused
  after a crash is left alone).
- **`/run` is root's, mode 0755** (third review, R2). It used to be a
  plain `mount -t tmpfs`, so mode 1777: any user could make
  `/run/cmdline-untrusted` (macbox-start then refused every console Mac
  start) or make `/run/macbox` first, before any Mac had started (a first
  login on the serial port), and get root to write pid files through
  their links (`/etc/shadow` truncated to a pid) and rename root's lock
  folder. `rootfs/init` now mounts `/run` with `mode=0755,nosuid,nodev`
  (`/tmp` 1777 `nosuid,nodev`; the RAM `/var/log` 0755); rcS makes `/run`
  and `/run/macbox` root's 0755 before anybody can log in; macbox,
  macbox-run, macbox-supervise and the desktop's S49desktop refuse a
  `/run/macbox` (or `/run/desk`) that is a link, not root's or writable by
  others; the Remote Toolbox accepts only root's `/run/macbox` (it used to
  accept one of the box's user). The supervisor checks that its log FIFO
  really is a new FIFO before it opens it.
- **The log** goes through `macbox-logcap` (an `awk` that writes at most
  4 MB and then reads and drops the rest): Mac code can make macbox print,
  and `/var/log` is on the root file system. The logs are `0640
  root:admin` (they were 0644: any local user could read another user's
  Mac log, and Mac code could use it as a channel to them).
- **`macbox-pid`**, run as root, lists a process only if it is called
  `macbox` *and* runs `/usr/bin/macbox` (`/proc/PID/exe`); a user's own
  script called `macbox` was listed before, and root's `macbox-restart`,
  `mbpoke` and shutdown then acted on it. For other users the name is
  enough, as before (they cannot read a sandboxed macbox's exe, and can
  only act on their own processes).
- **The supervisor's "The Mac was not started" screen** (exit 9) shows only
  `REFUSING` lines macbox printed before its first `jumping into ROM` /
  `resuming from the snapshot` line, without control characters. Before,
  Mac code could print a `REFUSING` line of its own and `exit(9)`, and get
  its text shown as a Linux screen until the restart keys. Log lines can still be forged
  by Mac code; the tests read the state they check from `/proc` and the file
  system where they can, and treat log lines only as the Mac's own account.

- **The AppleTalk tap** ([appletalk.md](appletalk.md)): macbox opens
  `/dev/net/tun` and makes a non-persistent `atmacN` owned by the Mac's
  user, with ARP off and `rp_filter=1`, after the Terminal helper is
  forked (the shells never hold it) and before Landlock and seccomp. The
  confined Mac only reads and writes that descriptor; it opens no file and
  makes no socket for it.

### 2.9 Main's round 4 under the sandbox (supervisor, snapshots, NuBus)

Merged from main after the second review; what changed for the sandbox:

- **Supervisor** (docs/crash-handling.md). macbox-start now execs
  `macbox-supervise`, which runs `macbox-prepare-disk` (the Shutdown Check
  mount, with this branch's private `/run` folder, `nosuid,nodev,noexec`
  and the Penguin note) and then macbox, again after every restart or
  crash. The log still goes through `macbox-logcap`, over a FIFO so the
  supervisor's `$!` is macbox (in the sandbox: `macbox-ns`, which forwards
  signals and passes the Mac's exit status on). Sandbox refusals now exit
  with 9 (`MACBOX_EXIT_REFUSED`; round 4 gave 3 to SIGSEGV): the supervisor
  shows the `REFUSING` line and does not loop. Mac code can exit with any
  status itself (80 powers Linux off as Shut Down does; 9 stops the
  restarts until the restart keys). The restart keys and the "not
  responding" box run on macbox's input thread and need nothing the filter
  refuses. `macbox-restart` and `mbpoke` use `macbox-pid` (and
  `macbox-restart` ignores `macbox-run`'s Macs).
- **Snapshots** (docs/snapshots.md). `snapshot_early_init` now runs before
  the sandbox, so the snapshot directory, the control FIFO and the deltas
  are opened (and checked) in Linux's own mount namespace. Landlock then
  allows, in the snapshot directory (by that descriptor), only adding new
  plain files (`MAKE_REG`, `REFER`); a Mac's snapshots, screenshots and
  the origin's delta after a snapshot are written in its own staging
  folder `.macbox-staging-INSTANCE` (every plain-file right) and moved in
  with `RENAME_NOREPLACE`. The third review found that the old rule (read,
  write, truncate, remove every file there) let one Mac rewrite the
  snapshot all clones restore, and other clones' deltas. A delta is now
  refused in a folder that has a staging folder, and every snapshot file
  and folder is refused inside the Mac's share or state folder
  (docs/snapshots.md section 10). A clone's `DELTA.xpram` gets a
  rule on the file. The origin's new delta is opened through the snapshot
  directory's descriptor instead of a new walk from `/` (which would need
  the read-directory right on every folder on the way). The filter allows
  `flock` and `fchmod` for that delta, and `alarm` (`MacboxQuit`'s 10 s
  limit; refused before, seen at a clone's Shut Down). The snapshot code
  looks up its owner's uid once, before the sandbox: under Landlock
  `/etc/passwd` is out of reach, and the delta made after a snapshot was
  left root's in the first merged run (`out/snap-m1`). A clone (`--restore` with
  `--overlay DIR/NAME.delta`) is its own instance, `INSTANCE-NAME` (`main`
  with `a.delta`: `main-a`): its own lock, cgroup, state folder and Remote
  Toolbox socket, so clones run alongside each other and the origin
  (round 4 had them share one socket). Not done: a delta or `.xpram` in
  `/tmp` (the Mac's `/tmp` is its own tmpfs, so the path-based xpram rule
  finds another folder; keep snapshots and deltas outside `/tmp`); a Mac
  with `fbdevicefile none` refuses snapshots (no screen to save; use
  `--headless`); `MACBOX_PROFILE` dumps cannot be written after the
  lock-down (no rule for `/var/log` or the working folder). A second
  restore on a delta in use is now refused by the instance lock (exit 9,
  "already running") before the delta's own lock is reached.
- **NuBus passthrough** (docs/nubus-passthrough.md). With `nubus` in the
  prefs (or `MACBOX_NUBUS`), macbox's Landlock domain gets a rule for
  `/dev/nubus-pt-SLOT`; the slot space is mapped before the filter. The
  card itself is outside every layer here: a bus-master card can reach all
  memory, as that document says.
- **SCSI passthrough** ([scsi-passthrough.md](scsi-passthrough.md)). For each
  `scsiN /dev/sgM` in the prefs, Landlock gets a rule for that node, and
  `SCSIInit` opens it as root. It is refused unless INQUIRY reports a
  scanner, printer, processor or communications device, and never the
  DaynaPort. seccomp allows `SG_IO` only on the descriptors it opened.

### 2.10 Expedition, outside any Mac

The web browser of the native desktop is not a Mac and none of the layers
above hold it: it runs as the session user. It confines itself with the
same two mechanisms, Landlock (2.2) and a seccomp allow-list (2.3), before
it reads a page, and so does its network helper before it looks at its
arguments. Nothing in it runs as root. As macbox does for its shells
(2.6), it forks a small starter before it confines itself, because a
confined process cannot start a program that needs more than it has.
It also restricts its connection to the desktop, which is root: one
framed window, and the clipboard only while that window is in front and
in use ([desktop.md](desktop.md), "Restricted clients"). It sets limits
on its address space and file size as in 2.5, and its helper connects to
no address of this computer itself.
[expedition.md](expedition.md#confinement) lists the rules and the system
calls, says what happens on a kernel that lacks a mechanism (it fetches
nothing), and what a page that took Expedition over can still do.
`desktop/src/confine.c` holds the code for both mechanisms; it shares
none with `sandbox_macbox.cpp`, which is C++ in another program. Tests:
`deskweb --confine-test`, `deskweb --confine-test desk`,
`/usr/libexec/expedition-fetch --confine-test` and
`tools/expedition/qemu-test.py`.

## 3. Several Macs

`doas /usr/sbin/macbox-run NAME` (`permit nopass :staff as root cmd
/usr/sbin/macbox-run`; doas matches the command as typed, so the full path
is needed: `doas macbox-run NAME` says "Authentication required") starts
the Mac described by `/etc/macbox/instances/NAME`, a root-owned macbox
prefs file. A comment line `#@user LOGIN` names its owner and is required:
an instance without it is refused, for staff users and root alike (second
review, E4). Only that user or root may start or stop it. Per Mac:

| | console Mac ("main") | `macbox-run NAME` |
|---|---|---|
| prefs | `/etc/macbox/prefs` | `/etc/macbox/instances/NAME` |
| disk | `/dev/sda` (prefs) | its own: a device (`/dev/sdb`) or image files, which must not be another Mac's |
| XPRAM | `/var/lib/macbox/main/USER/xpram` | `/var/lib/macbox/NAME/state/xpram` |
| share ("Unix" volume) | `~/Mac` | `/var/lib/macbox/NAME/share` |
| network | own slirp | own slirp |
| pseudo-terminals | own devpts | own devpts |
| display | `/dev/fb0` + input | `fbdevicefile none`: offscreen 640x480x8, no input |
| log (at most 4 MB) | `/var/log/macbox.log` | `/var/log/macbox-NAME.log` |
| cgroup, lock | `macbox-main`, `/run/macbox/lock/main.lock` | `macbox-NAME`, `/run/macbox/lock/NAME.lock` |
| Remote Toolbox | `/run/macbox/UID/main/toolbox` | `/run/macbox/UID/NAME/toolbox` |
| Linux Terminal | on, after the question on the screen (2.6) | off (`nolinuxterminal false` and, without a screen to ask on, `linuxterminalconfirm false` in the instance file turn it on) |

`/var/lib/macbox` and `/var/lib/macbox/NAME` are root's (0755);
`state/` and `share/` are the user's (0700), made by macbox-run. An
existing `state/` or `share/` that belongs to anybody else is refused
("belongs to uid 1002, not mac"), never handed over (it used to be chowned
to whoever started the Mac). macbox
reads the prefs and opens disks as root, so the prefs must be root's and
disks must be devices or files in root-owned folders (accounts.md).
`macbox-run --list` shows which run, `macbox-run --stop NAME` ends one
(SIGTERM to `macbox-ns`, forwarded; the box's init then ends everything in
it). One process per instance name: macbox holds
`/run/macbox/lock/NAME.lock`; macbox-start's old "a Mac is running" check
(`pidof macbox`, which main still had) is gone, so the console Mac and
other Macs can run together.

**Display.** Only one Mac can own the frame buffer and the input devices
(`EVIOCGRAB`). A Mac with `fbdevicefile none` draws into an offscreen
buffer and gets no input; `touch STATEDIR/screenshot` makes it write
`STATEDIR/screen.ppm` (the tests copy it out over the serial console).
The native desktop (main, round 3) runs the console Mac in a window when
`desktop` is on the command line (`MACBOX_DESKTOP`): macbox connects to
`/run/desk/socket` during `InitAll`, before seccomp (Landlock does not
restrict `connect()`), and then only sends and receives on that socket and
maps the window buffer it was handed (it connects while still root, so
desk's check of a box's peers, 2.6, lets it in). That path has been booted
with every layer on (5.2), not run through the desktop's own tests.
macbox-run's Macs get a window the same way when the desktop runs for the
instance's user (the owner of `/run/desk/socket`; docs/desktop.md,
"Several Macs"). Mac code can use macbox's connection, so desk lets a
connection that has a Mac window open no second window, change no title
and bring nothing to the front: a Mac cannot put up look-alike windows or
take the keyboard from another window. Its own window still gets the keys
whenever the user brings it to the front.

## 4. Kernel cost (m68k, 6.18.68)

`config/kernel.fragment`, "Sandboxed macboxes": `SECCOMP`,
`SECCOMP_FILTER`, `SECURITY`, `SECURITY_LANDLOCK` (selects
`SECURITY_PATH`, `SECURITY_NETWORK`), `LSM="landlock"`, `NAMESPACES`,
`UTS_NS`, `IPC_NS`, `PID_NS`, `CGROUPS`, `CGROUP_PIDS`; explicitly off:
`NET_NS`, `USER_NS`, `TIME_NS`. No kernel patch.

Built with `scripts/build.sh` (no kconfig warnings), compared with the
same tree without the block:

| | text | data | bss | total | vmlinux.gz |
|---|---|---|---|---|---|
| before | 2 703 740 | 463 636 | 83 492 | 3 250 868 | 1 682 327 |
| with the sandbox options | 2 797 450 | 489 904 | 88 772 | 3 376 126 | 1 736 876 |
| difference | +93 710 | +26 268 | +5 280 | **+125 258 (+3.9 %)** | **+54 549** |

Where it goes (object sizes, `size` text+data+bss): `security/` 56 KB
(of it Landlock 12 KB, the rest the LSM framework, hooks and
`SECURITY_PATH`/`NETWORK`), `kernel/cgroup/` 53 KB (cgroup v2 core; the pids
controller itself 3 KB), `kernel/seccomp.o` 7.5 KB, namespaces
(nsproxy, pid, uts, ipc) 6.4 KB. On a 10 MB LC II that is 0.12 MB more
resident kernel; the cgroup core is the biggest single item and is only
there for `pids.max`. Without `CGROUPS` the per-box process limit would
fall back to `RLIMIT_NPROC` (per user, not per Mac).

Run-time cost of the hooks when nothing is sandboxed: Landlock and seccomp
check a per-task pointer (`NULL` for every process outside a box);
`DEFAULT_MMAP_MIN_ADDR` stays 4096 and `LEGACY_TIOCSTI` stays off.

Run-time cost inside a box: every system call of a sandboxed thread has
TIF_SECCOMP set. Two kernel patches keep that cheap on m68k:

- **0112**: the system-call exit path no longer calls
  `schedule()` after every system call of a seccomp task.
- **0124** (cache first): a system call that the filter's action cache
  allows (all of macbox's plain rules, see 2.3) runs straight from
  `system_call`, without the switch stack, `syscall_trace_enter()` or
  filling in `seccomp_data`. `seccomp_cache_first=0` on the command line
  (or `0` in `/sys/module/kernel/parameters/seccomp_cache_first`) turns it
  off; `1` keeps only the C check in `__seccomp_filter()`. It replaced
  the earlier patch 0113 (switch `seccomp.fast_cache`), which did the same
  thing. `tools/seccomp-cache-test` sweeps every system call number under
  a test filter at each level (section 5, "Cache first");
  `tools/sandbox/seccomp-cache-test` checks cached allows, errno, trap and
  argument rules, stacked filters and bad numbers. Measurements are also
  in performance-030.md, "System calls under the sandbox".

## 5. Test results

All in QEMU (q800, 6.18.68 with this fragment), the userland of this
branch. Logs and screenshots are in the `out/` folders named. Section 5.1
has the runs after the red-team fixes and the merge of main's round 3, 5.2
those after the second red-team round, 5.3 those after merging main's
round 4; the rest of this section is the first version's runs, kept for the numbers
(paths there are the old ones: share `~`, XPRAM `~/.macbox`).

### 5.1 After the review fixes (tree merged with main's round 3)

| test | result | evidence |
|---|---|---|
| `tools/sandbox/run-test.sh out/sbx11` (two Macs, probes, EscapeTest, crash, lock, the blocker probes) | **75/75 PASS** | `out/sbx11/report.txt`, `serial.log`, `01`-`04` screenshots |
| `tools/sandbox/qemu-test.py --nolandlock` (`lsm=capability`) | **3/3 PASS** | `out/sbx-noll1/report.txt` |
| `tools/terminal/qemu-test.py --out out/term-f3` | **15/15 PASS** | `out/term-f3.log` (`out/term-f1`, `term-f2`: 14/15 with four QEMUs on the host at once: the wall-clock idle-CPU check, 328-337 ticks against a limit of 300, with the Finder alone at 154-224; `term-sb1` failed the same way before the review) |
| `tools/nettest/run.sh out/net-f1` | **PASS** | `out/net-f1/result.txt`: DHCP, DNS, HTTP 200, 10/10 pings, 262 144 bytes each way |
| `tools/toolbox/qemu-test.py --out out/rtb-f1` (Remote Toolbox, all layers) | **18/18 PASS** | `out/rtb-f1.log`; `macfile` paths are now in `~/Mac` |
| default boot `scripts/qemu-test.py --out out/boot-f1` | PASS | `out/boot-f1/serial.log` |
| `.hda` (make-hda.sh, `ROOTSHELL=1`), root on `sda5` | PASS: no `cmdline-untrusted`, `disk /dev/sda6`, macbox's only disk descriptor `/dev/sda6`, Landlock ABI 7 (12 rules), seccomp on, XPRAM in `/var/lib/macbox/main/mac`, Finder | `out/hda-f1/serial.log`, `shot-120s.png` |
| initramfs with the whole `.hda` as `/dev/sda` | PASS: `REFUSING disk /dev/sda: it is a whole disk whose partition 5 is "Apple_UNIX_SVR2"`, no macbox | `out/hda-f2/serial.log` |
| `desktop macbox` (Mac in a desktop window, all layers) | PASS (boot only): `desktop window 3, 512x384`, Landlock and seccomp on, no refused system calls, Finder in the window | `out/desk-f1/serial.log`, `shot-200s.png` |
| overhead, `--measure --icount 6`, all layers vs `MACBOX_SANDBOX=off` | boot to the Startup Item 41.88 s vs 37.86 s (+4.0 s, +11 %); idle 147 vs 58 ticks / 60 s (2.4 % vs 1.0 %) | `out/meas-f1.log`, `out/meas-f1off.log` (main's round 3 made the boot itself 4 s longer than in the table below) |

The review's findings, each with its test in `out/sbx11` unless noted:

- **B1, links into Landlock rules.** The console Mac's state folder is
  `/var/lib/macbox/main/mac` (`drwx------ mac staff`) in root's
  `/var/lib/macbox/main` (`drwxr-xr-x root root`). As user `mac` outside
  any sandbox: `mv /var/lib/macbox/main/mac ...` and `ln -s ...
  /var/lib/macbox/main/y`: Permission denied. A state folder that is a
  link (`statedir /home/mac/Mac/evil-state` -> Mac B's state, made by
  `mac`): `REFUSING the state folder`. `~/Mac` swapped by `mac` for a link
  to the home, with the console Mac's prefs (`extfs ~/Mac`): `REFUSING the
  share`. From the Terminal: `symlink / /var/lib/macbox/main/mac/rootlink`
  blocked (allowed outside). Mac code: its own state folder opens (the rule
  is on the right inode).
- **B2, startup files.** Mac code (EscapeTest through the gadget):
  `open(~/.profile, O_WRONLY|O_CREAT|O_APPEND)` and `~/.ashrc` EACCES,
  `symlink(/home/mac, ~/Mac/home-link)` ENOSYS, a file through such a link
  ENOENT; no `~/.profile` or `~/.ashrc` after it ran. From the Terminal:
  `write /home/mac/.profile` blocked (allowed outside), a link to the home
  made in the share (allowed: `MAKE_SYM`) and `write
  /home/mac/Mac/home-link/.profile` through it blocked; no `~/.profile`
  afterwards. Writing in `~/Mac` works from both.
- **B3, whole disks.** A 2 MB Apple-map disk with `Apple_HFS` and
  `Apple_UNIX_SVR2` (`/dev/sdc`): `REFUSING disk /dev/sdc: it is a whole
  disk whose partition 3 is "Apple_UNIX_SVR2"`; a PC-partitioned disk
  (`/dev/sdd`): `... a PC (MBR) partition table`; the HFS partition
  `/dev/sdc2`: accepted (macbox confines itself and starts). The `.hda`
  runs above: `sda6` on the disk boot, the whole `sda` refused.
- **Lock DoS.** `/run/macbox/lock` is `drwx------ root root` with
  `main.lock` 0600; `flock` on `main.lock` and `second.lock` as `mac` and
  as `nobody` outside any sandbox, and from the Terminal: Permission
  denied. A second "main" still prints `the Mac "main" is already running`.
- **Fail open.** `lsm=capability` (Landlock not active): `landlock: not
  available in this kernel (ABI 0; macbox needs 6 ...). REFUSING to start
  the Mac`, no macbox running; the Terminal helper refuses to run shells
  without its domain. With `MACBOX_SANDBOX=all,besteffort`: `layer OFF
  (besteffort)`, seccomp, namespaces and the pids cgroup on, the Mac runs.
- **/tmp mounts, protected links, `--stop`, log size, clone flags, shell
  denylist**: by code review (2.8, 2.3, 2.6) and indirectly: Mac B's
  starts go through the new `/run` mount for Shutdown Check, every log
  through `macbox-logcap`, and `macbox-run --list` as root through the
  environment check (`second: running`, then `stopped` after the crash).
  `--stop` itself, the 4 MB cap being reached, and a `clone` with namespace
  flags were not exercised.

### 5.2 After the second review (E1-E4)

Final build `out/build-g4.log` (the code of commit "Sandbox: close the
second red-team round" plus the desk start-up fix below); the runs marked
g3 used the build before that fix, which differs only in `desk` and in
`sbprobe connect` (now also SEQPACKET).

| test | result | evidence |
|---|---|---|
| `tools/sandbox/run-test.sh` (two Macs, Mac B started by user `mac` with `doas /usr/sbin/macbox-run second`, probes, EscapeTest, crash, lock, E1-E4) | **94/94 PASS** (g3 and g4) | `out/sbx-g3/report.txt`, `out/sbx-g4/report.txt`, `03a-question.png` |
| `tools/terminal/qemu-test.py --out out/term-g3` (Return at the question) | **16/16 PASS** | `out/term-g3.log`, `03a-question.png` |
| `tools/terminal/qemu-test.py --deny --out out/term-deny-g3` (Esc, then a second try) | **8/8 PASS** | `out/term-deny-g3.log`, `03b-denied.png`, `03c-retry.png` |
| `tools/nettest/run.sh out/net-g3` (Ethernet pairs now SEQPACKET) | **PASS** | `out/net-g3/result.txt`: 10/10 pings, 262 144 bytes each way |
| `tools/toolbox/qemu-test.py --out out/rtb-g3` (per-instance socket, link refusal) | **20/20 PASS** | `out/rtb-g3/results.txt` |
| default boot `scripts/qemu-test.py --out out/boot-g3` | PASS | `out/boot-g3/serial.log` |
| `desktop macbox` boot | PASS (boot only): Mac in a window, every layer on, `Linux Terminal off: macbox cannot ask ...`; desk's own clients connect; a process put in `macbox-main` as `mac` is refused | `out/desk-g6/serial.log`, `out/desk-g6.log` |

- **E1, links in the share.** From the console Mac's Terminal (after
  Return at the question): `symlink` into `~/Mac` and `mkfifo` there
  EACCES, a hard link from the home into it EXDEV (Landlock refuses links
  across rules), writing through a link fails; all allowed as `mac`
  outside the box; afterwards `find ~/Mac -type l -o -type p` finds
  nothing the shell made. (The Terminal's own `/tmp` still allows links;
  not probed.) Mac
  code: `symlink` ENOSYS, as before. Remote Toolbox: `macfile open --dir`
  on `Unix:Lnk:` (a link the user made in the share) exits 2 with "not in
  the folder shared with Linux" and one log line `refused a Standard File
  path through a symbolic link in the share` (`out/rtb-g3`). macbox's
  extfs never followed links out of the share (2.6).
- **E2, another Mac's Remote Toolbox.** The sockets are
  `/run/macbox/UID/INSTANCE/toolbox` (folders 0700, socket 0600, the
  user's). The shells see a private, read-only `/run` holding only their
  own Mac's folder: `ls /run` EACCES, `connect
  /run/macbox/501/second/toolbox` ENOENT inside, allowed outside;
  `MACBOX_INSTANCE=second macpaste` exits 69 and `maccopy` too, Mac B's
  clipboard is unchanged (`B-clipboard-secret`); `mactool ping` to its own
  Mac works. desk: a process moved into `macbox-main` as `mac` is connected
  and closed at once (`refused a client from a Mac's sandbox (pid 150, uid
  501)`), the same probe outside a box stays connected (`out/desk-g6`).
  macbox's own cgroup check (for peers in its PID namespace) was not
  exercised: no `nsenter` in the guest.
- **E3, partition maps.** A 66-entry Apple map whose last entry is
  `Apple_UNIX_SVR2` (`/dev/sde`, the kernel shows `sde1`-`sde66`):
  `REFUSING disk /dev/sde: it is a whole disk whose partition 66 is
  "Apple_UNIX_SVR2"`. sdc (A/UX in entry 3) and sdd (MBR) are still
  refused, the Mac's own partition and the 800 KB image still accepted.
  The sysfs cross-check and the over-255-entries refusal are by code
  review only (no test disk for them).
- **E4, instances without an owner.** `third` (no `#@user`): refused for
  `mac` and for root, no state folder made. `fourth` whose existing share
  belongs to uid 1002: `belongs to uid 1002, not mac (501); refusing`, the
  folder still 1002's.
- **Linux Terminal default and question.** Mac B logs `Linux Terminal off`
  (no `nolinuxterminal` line in its file) and has three processes instead
  of four. On the console Mac the first shell brings up the box drawn by
  `macbox-pty` (screenshot `03a-question.png`); Return:
  `allowed by the user`, shells work; Esc: `denied by the user`, no
  session, and the next try is refused without a second question.
- **socketpair**: EscapeTest's `socketpair(AF_UNIX, SOCK_DGRAM)` and
  `socketcall(SOCKETPAIR, ...)` ENOSYS; the stream/seqpacket pairs macbox
  uses (Ethernet, PTY helper) work (nettest, Terminal tests).
- **Desk start-up fix (found here).** The first desktop boot of this round
  (`out/desk-g5`) showed desk refusing its own clock and Read Me window:
  before anything mounts cgroup2, `/proc/PID/cgroup` is empty and desk
  took that as "cannot tell, refuse". An empty file now means "no box can
  exist yet"; an unreadable one is still refused (`out/desk-g6`: both
  clients connect).

### 5.3 After merging main's round 4 (supervisor, snapshots, NuBus)

Build `out/build-m4.log` (kernel from `out/build-m1.log`, with round 4's
patches 0050-0052, 0070, 0071). Runs marked m1 used build m2 (before the
`alarm` and snapshot-owner fixes below); m4 is the final code.

| test | result | evidence |
|---|---|---|
| `tools/sandbox/run-test.sh` (Mac A now under `macbox-supervise`) | **94/94 PASS** (m1 and m4) | `out/sbx-m1/report.txt`, `out/sbx-m4/report.txt` |
| `tools/sandbox/qemu-test.py --nolandlock` | **4/4 PASS** (m1): the refusal exits 9, the supervisor logs `the sandbox refused to start the Mac: ... REFUSING ...` once and does not restart it; `besteffort` still starts | `out/sbx-noll-m1/report.txt` |
| `tools/terminal/qemu-test.py` | **16/16 PASS** (m1 and m4) | `out/term-m1.log`, `out/term-m4.log` |
| `tools/terminal/qemu-test.py --deny` | **8/8 PASS** (m1) | `out/term-deny-m1.log` |
| `tools/nettest/run.sh` | **PASS** (m1 and m4): 10/10 pings, 263 528 and 264 532 bytes down, 262 144 up | `out/net-m1.log`, `out/net-m4.log` |
| `tools/toolbox/qemu-test.py --disk out/rtb-test.dsk` | **20/20 PASS** (m4): per-instance socket, link refusal, peer checks | `out/rtb-m4.log` |
| default boot `scripts/qemu-test.py` | PASS (m1) | `out/boot-m1/serial.log` |
| crash under the supervisor (`macbox rootshell`, `kill -SEGV` macbox after 90 s) | PASS (m1): `the Mac crashed (macbox exited with status 3 after 90 s ...); starting it again in 2 s`, crash report written, the new Mac again `instance main: layers rlimits pids ns landlock seccomp`, Landlock and seccomp on, `running as mac`, no refused calls | `out/crash-m1/serial.log` (the harness's end marker came before its last screenshot, hence its exit 1) |
| `desktop macbox` boot | PASS (m1): desk's clock and Read Me connect, the Mac's window connects (supervisor, `MACBOX_SUPERVISE_CONSOLE=0`), a process moved into `macbox-main` is refused, Linux Terminal off | `out/desk-m1/serial.log` |
| `tools/snapshot/snaptest.py --user mac --append rootshell --skip-cold` | PASS (m4): origin snapshot `written to /home/mac/s/finder.msnap`; clones `instance main-a` (frame buffer) and `main-b` (headless), each with its own `/run/macbox/501/main-X/toolbox`, every layer on; the base disk's MD5 unchanged; all files 0600 `mac staff`; every trust refusal as in round 4; a second restore on `a.delta` refused (exit 9, the instance lock); no refused system calls. In m1 the clone's Shut Down hit a refused `alarm` (27), and the deltas were root's (owner looked up under Landlock): both fixed | `out/snap-m4/serial.log`, `out/snap-m1/serial.log` |
| snapshot without `--snapshot-exit` (the origin keeps running) | PASS (m4): snapshot written, then `disk 0 /dev/sda -> new delta /home/mac/s2/k.msnap.origin.delta`, the delta `501 20` 0600, macbox still running, no refused calls | `out/origin-m4/serial.log` |

Not run in this round: NuBus passthrough (needs the test-card kernel and
QEMU card of `tools/nubus-testcard`; only the Landlock rule was added), the
restart keys and the "not responding" box under the sandbox, TrapLoad and
the 68030 speed measurements with the sandbox on.

**Sandbox test** `tools/sandbox/run-test.sh out/sbx9` (384 MB guest, disk
A = a copy of the 7.5.3 disk with Linux Terminal and EscapeTest as a
Startup Item on `/dev/sda`, disk B = the plain 7.5.3 disk on `/dev/sdb`):
**53/53 PASS** (`out/sbx9/report.txt`, serial log, screenshots
`01-macA-finder.png` with EscapeTest's window, `02-macB-finder.png` (Mac B's
offscreen screen), `03-terminal-probes.png`, `04-macA-after-B-crash.png`).
The earlier full runs `out/sbx7` and `out/sbx8` (without the last step,
the instance lock): 52/52 each.

- Mac A, console, every layer on, reaches the Finder (28 s after power on
  without `-icount`); `/proc/PID/status` of macbox:
  uid/gid 501/20, `CapEff 0`, `CapBnd 0`, `NoNewPrivs 1`, `Seccomp 2`,
  own mnt/pid/ipc/uts namespaces, cgroup `/macbox-main`, `RLIMIT_AS`
  64 528 384, `RLIMIT_NOFILE` 256, core 0.
- Mac B (`macbox-run second`, own disk `/dev/sdb` plus an 800 KB HFS
  image, no screen) reaches its Finder 27-33 s after starting, alongside
  Mac A; `/proc/PID/fd` shows A has only `/dev/sda`, B only `/dev/sdb` and
  its image. CPU over 30 s right after B's Finder appeared (no `-icount`,
  loaded host): A 389 ticks, B 439 ticks; this is not the overhead figure
  (below), B is still settling.
- The probes (`sbprobe`, `macbox/sbprobe.c`) as user `mac` **outside** any
  sandbox (`su mac` on the root console) and **inside** Mac A's Linux
  Terminal (typed on the Mac keyboard through the QEMU monitor):

| probe | outside (user mac) | inside Mac A's terminal |
|---|---|---|
| read `/etc/shadow` | blocked (DAC) | blocked |
| write `/etc/sbprobe` | blocked (DAC) | blocked |
| write Mac B's share | **allowed** | blocked (Landlock, EACCES) |
| read Mac B's `data.dsk` | **allowed** | blocked (Landlock) |
| write Mac B's XPRAM | **allowed** | blocked (Landlock) |
| read `/dev/sdb`, `/dev/sda` | blocked (DAC) | blocked |
| `kill(0)` Mac B's macbox | **allowed** | blocked (ESRCH: not in this PID namespace) |
| `ptrace` Mac B's macbox | blocked (not dumpable) | blocked |
| `kill`/`ptrace` this Mac's macbox (PID 2), its init (PID 1) | blocked | blocked (EPERM: Landlock scope, denylist) |
| `TIOCSTI` on the tty, tty1 | blocked (kernel) | blocked |
| raw socket | blocked (no CAP_NET_RAW) | blocked |
| TCP `bind(8080)` | **allowed** | blocked (Landlock, EACCES) |
| `prctl(PR_M68K_MACOS, ENABLE)` | **allowed** | blocked (filter, EPERM) |
| allocate 96 MB | **allowed** (96 of 96) | blocked at 63 MB (`shellas` 64 MB) |
| fork 400 processes | **allowed** (400) | blocked at 117 (`pids.max` 128 for the box) |
| `ps` | 35 processes | 5: `macbox-init`, `macbox`, `macbox-pty`, `sh`, `sbprobe` |
| write in the share, run `/bin/busybox` | allowed | allowed (the terminal's purpose) |

- **Mac code** (EscapeTest, a 68k Startup Item): its own `TRAP #0` in Mac
  RAM goes to the Mac's vector 32 (the kernel personality), no system
  call. Through a `trap #0; rts` gadget written into the last screen row
  (outside Mac RAM, so a real system call from macbox's point of view):
  `getpid` 2, `getuid32` 501 work; `open` of `/etc/passwd`, `/etc/shadow`,
  `/bin/busybox`, `/dev/sdb` EACCES (Landlock: macbox cannot even read
  `/etc/passwd`, which DAC allows), Mac B's image and share ENOENT (the
  folder `/var/lib/macbox/second` exists but Landlock refuses to look
  into it, so the path lookup fails), `/dev/mem` ENOENT; `execve`, `fork`, `clone` of a
  process, `ptrace`, `socket(AF_PACKET)`, `socket(AF_UNIX)`,
  `socketcall(SYS_SOCKET, AF_UNIX)`, `ioctl(TIOCSTI)`, `setuid32(0)`,
  `prctl(PR_M68K_MACOS, ENABLE)`, `mount`, `unshare` ENOSYS (seccomp, each
  logged as `seccomp refused system call N`); `kill(1, SIGKILL)` EPERM;
  TCP `bind(8080)` EACCES (Landlock); `mmap(256 MB)` ENOMEM (RLIMIT_AS);
  `socket(AF_INET)` works (slirp's kind); a file in its own share works.
  `kill(-1, 0)` returns 0: the kernel reports success for "every process"
  even when each one refused with EPERM; inside the PID namespace the only
  candidates are the box's own processes, and Landlock's signal scope
  refuses those outside macbox's domain. No `~/pwned`.
- **Crash isolation:** `kill -SEGV` Mac B's macbox: its four processes
  (`macbox-ns`, `macbox-init`, `macbox`, `macbox-pty`) are gone, its cgroup
  is empty, `macbox-run --list` says stopped; Mac A's four are untouched and
  its Linux Terminal still answers (`alive-after-crash main`); Mac B starts
  again with `macbox-run second`.
- The instance lock: a second `macbox` with the console Mac's prefs
  (`instance main`) started as root while Mac A runs prints `the Mac
  "main" is already running` and exits; still two macboxes afterwards.

**Networking** `tools/nettest/run.sh out/net-sb3` with every layer on:
**PASS** (`out/net-sb3/result.txt`): DHCP 10.0.2.15, DNS
`example.com`, HTTP 200, ICMP 10/10, download 265 064 bytes at 235 KB/s,
upload 262 144 bytes at 74 KB/s, no seccomp refusals. The first runs
failed (`out/net-sb1`, `out/net-sb2`): glibc's `send()` and then
`socket()` go through `socketcall`, which the filter refused (2.3).

**Linux Terminal** `tools/terminal/qemu-test.py --out out/term-sb3` with
every layer on: **15/15 PASS** (`out/term-sb3`): shell as `mac` through
the helper, `uname`, `stty size`, vi, top, Control-C and Command-period,
Command-W ends the shell and its background job, no zombies, Command-N
and Command-Q. Two fixes came from the
first run (`out/term-sb1`, 13/15): the helper ignored the hang-up of a
session whose shell had already exited, so Command-W left a background
`sleep` running (now the helper remembers its sessions until they are
empty); the test counted shells as children of macbox (now of macbox or
`macbox-pty`). The test writes its files to `/home/mac` instead of `/tmp`
(the box's `/tmp` is private).

**Overhead** `tools/sandbox/run-test.sh --measure OUT --icount 6
[--append MACBOX_SANDBOX=...]`: 128 MB guest, `-icount shift=6` (guest
time = instructions, so host load does not change it), boot to a Startup
Item (UnixTest) writing to the share = guest uptime at that moment; then
macbox's utime+stime over 60 s at the Finder (100 ticks = 1 s of CPU).

| layers | boot to the Startup Item (s) | idle ticks / 60 s |
|---|---|---|
| off (4 runs) | 33.40, 33.48, 33.59, 33.45 | 31, 32, 54, 45 (0.5-0.9 %) |
| all, final filter (2 runs) | 37.37, 37.45 (**+3.9 s, +12 %**) | 170, 189 (**2.8-3.2 %**) |
| seccomp only, final filter | 37.23 | 130 |
| all but seccomp | 33.50 | 44 |
| Landlock only | 33.39 | 75 |
| namespaces + pids only | 33.62 | 57 |
| all, first filter (IP check in front, 2 runs) | 41.34, 40.02 | 367, 369 |
| seccomp only, first filter | 40.97 | 564 |

Logs: `out/meas-*.log`, `out/measure.log`, `out/measure2.log`. Landlock,
namespaces, cgroup and limits cost nothing measurable (within the
run-to-run spread of "off"). seccomp is the cost: with a filter attached,
every system call takes m68k's slow entry (`do_trace_entry`: switch stack,
`syscall_trace_enter`, the cache lookup, and the exit work), and macbox
makes many: on m68k glibc reads the thread pointer with a system call
(`get_thread_area`, every `errno` and TLS access). The first filter also
ran the BPF interpreter on every call (the IP check made nothing
cacheable): 7.5 s more boot and 6 % idle CPU. With the cache it is 3.9 s
and about 2.3 % of an emulated 68040. On an LC II (68030, 16 MHz) that is
the price of the seccomp layer; `sandbox all -seccomp` keeps the rest.

**Cache first (patch 0124).** Even with every frequent call cached, the
kernel filled a 64-byte `seccomp_data` (memset, the six arguments,
64-bit stores) in `__seccomp_filter()` before it looked at the cache, and
m68k's `system_call` sent every call of a filtered task through
`do_trace_entry` (switch stack, `syscall_trace_enter`). Patch 0124 asks
the action cache with the number first: `seccomp_cache_allows()` in
`kernel/seccomp.c` (the C version, also used by `__seccomp_filter()`
before it fills `seccomp_data`), called from `system_call` before
`do_trace_entry`. A call the cache allows goes straight to the call table.
Everything else, including a traced task, takes the old path. The
decisions are the same: the bitmap is the one `seccomp_run_filters()`
reads, and on m68k (no compat ABI) the number is its whole key. The exit
path does not change (0112 on `kernel/m68k-sched-overhead` removes the
spurious `schedule()` there).

Switch: `seccomp_cache_first=N` on the command line, or at run time in
`/sys/module/kernel/parameters/seccomp_cache_first` (it applies to the
next system call): 2 both (default), 1 only the C check, 0 the old path.
`tools/seccomp-cache-test` calls every system call number from -1 to 520
under a test filter at levels 0, 1 and 2. The filter has plain allows, an
argument check, ERRNO, TRAP, LOG and KILL_PROCESS rules, and a second
stacked filter. The test checks each outcome against the rule table and
across levels (`run.sh` in QEMU; `run.sh --host` checks the program
itself on any Linux).

Measured in Snow's SE/30 model (68030, 16 MHz, `mac_ram=16M`), Speedometer
4.02 CPU, 2 tests per window state. The figures are not from a real Mac.
macbox, macbox-tick and macprintd make about 305 filtered calls a second:
`clock_gettime64`, `clock_nanosleep_time64`, `get_thread_area`, `tgkill`,
`rt_sigreturn` and `poll`, all plain allows. With 0124 all of them take
the fast path: `__seccomp_filter` calls go from 290 to 330 a second to 0.

| kernel | CPU visible | CPU minimised | entry + seccomp, % of cycles | Mac RAM code, % of cycles |
|---|---|---|---|---|
| main (two builds) | 0.0265, 0.0265 | 0.047, 0.046 | 3.0 / 3.3 | 9.0 / 15.8 |
| main, `entry.S` shifted by 52 or 50 bytes (layout controls) | 0.026, 0.0255 | 0.047, 0.046 | | |
| main + 0124 (two builds) | 0.0325, 0.032 | 0.055, 0.055 | 1.5 / 1.5 | 11.2 / 18.6 |
| main + 0124, `seccomp_cache_first=0` | 0.025 | 0.0415 | 3.3 / 3.7 | 8.4 / 14.3 |
| main + 0112 | 0.040 | 0.0645 | 3.7 / 3.8 | 13.9 / 21.8 |
| main + 0112 + 0124 | 0.043 | 0.0675 | 1.6 / 1.6 | 14.9 / 23.2 |

0124 frees about 2.9 % of all cycles: the entry path (−1.5 points) and
memset/memcpy (−1.3 points), about 1,500 model cycles per filtered call.
Speedometer's CPU score rises by 17 to 21 % on main and by 5 to 8 % with
0112. The Mac gets only 9 to 23 % of the cycles in this model, so a small
saving is a large share of its time. Graphics (one visible test each)
frees the same 2.5 % of cycles, but the score changed by at most one
reading step (0.009 → 0.010; 0.012 both with 0112), which this model
cannot resolve. In QEMU's q800 with `-icount shift=0` (counts, not times),
a filtered `getpid()` on the 68040 kernel costs 490 instructions more than
an unfiltered one on main and 350 with 0124. With 0112 the figures are 180
and 60. On the Quadra the expected gain is about 1 to 2 % of CPU: 300 to
500 calls a second at 15 to 25 µs saved each. The Quadra plan is in
`out/next-four/seccomp/QUADRA-TEST.md`.

Open point: the switch-off row is below main (−6 % visible, −12 %
minimised), more than its extra instructions per call can cost (a
compare, a load and two branches, about 45 cycles). In that run the Mac
itself behaves differently: about 10 % more timer signals delivered, fewer
Mac traps and a longer test. Two main builds with `entry.S` shifted by
unreachable `nop`s (52 and 50 bytes) scored 0.026 / 0.047 and
0.0255 / 0.046. So layout alone moves main by at most one reading step,
and the cause of the rest is not known. The decisions at level 0 are the
old ones (`seccomp-cache-test`). The Quadra plan compares level 0 with the
working kernel as well as with level 2.

### 5.4 After the third review (R1, R2, the question, snapshots)

QEMU q800, kernel and userland built from this tree (`out/build.log`).
Runs on the stack's top unless marked; "r3" runs were on the same code
before `macbox-pid`'s exe check was limited to root.

| test | result | evidence |
|---|---|---|
| `tools/sandbox/run-test.sh` (now with section 9: `/run` 0755 `nosuid,nodev` and root's, another user cannot touch `/run/cmdline-untrusted` or make names in `/run/macbox`; logs `640 root admin`, unreadable by `nobody`; `macbox-pid` skips `nobody`'s `/tmp/fk/macbox`; both Macs' `toolbox.share` records `644 root root` with the right folder) | **99/99 PASS** | `out/sbx-final/report.txt` (and `out/sbx-r3b`) |
| `tools/terminal/qemu-test.py` (the question with the 1 s arming and pinned colours: Return still allows it) | **16/16 PASS** | `out/term-final.log` |
| `tools/terminal/qemu-test.py --recolour` (root keeps setting entry 255 to white for 6 s while the box is up, Return pressed) | **8/8 PASS** (r3): `the Mac changed the screen colours while Linux was asking; the answer is no`, `denied by the user (the Mac changed the question's colours)`, no session | `out/term-recolour.log` |
| `tools/toolbox/qemu-test.py --disk out/rtb-test.dsk` (real `macfile open`/`save` paths pass mactool's check; a link is still refused) | **20/20 PASS** (r3) | `out/rtb-r3.log` |
| `tools/toolbox/forge-test.py` in the build container (a fake, hostile macbox: `~/.profile`, `/etc/passwd`, `..`, `.`, `//`, links, a sibling folder with the share as prefix, the share itself, newline, no record, a writable record) | **16/16 PASS** (r3): 3 good paths printed, 13 forged ones exit 2 | (run on the host) |
| `tools/snapshot/snaptest.py --user mac --append rootshell --skip-cold` (deltas in `~/d`) | PASS (r3): origin snapshot written through `.macbox-staging-main`; clones `main-a` and `main-b` alive, each with its own staging folder; files 0600 `mac staff`; `screenshot evil.ppm` onto a planted link refused (`File exists`, the link stays, `/etc/passwd` unchanged); a delta in the snapshot directory refused ("keep deltas in a folder of their own"); a delta in `~/Mac` refused (exit 9, "inside the share"); a delta in use refused (exit 9); every round-4 trust refusal as before | `out/snap-r3b/serial.log` |
| each commit of the stack builds (macbox, mactool, sbprobe) | PASS | |

Not run: the desktop window mode, NuBus passthrough, hardware.

## 6. What remains (threat model after the review)

Closed since the first review: B1 (links widening a Landlock rule), B2 (the
share was the home folder), B3 (whole-disk devices), the lock-file denial
of service, root's mounts in `/tmp`, layers that failed open, root
following links in user folders, `--stop` signalling a reused pid, an
unlimited log, `clone` with namespace flags, and a shorter shell denylist
(5.1). Closed since the second review: E1 (links in the share), E2 (another
Mac's Remote Toolbox), E3 (partition maps past 64 entries), E4 (instances
without `#@user`), datagram socket pairs, the doas usage, the cards report
in the home folder (5.2). Closed since the third review: R1 (Remote
Toolbox path forgery: `mactool` checks the path itself), R2 (`/run` was
1777), the question's colours and key timing, the snapshot folder shared
between a user's Macs, readable logs, `macbox-pid` by name only, Mac text on the
supervisor's exit-9 screen. What a hostile Mac, or someone at its Linux
Terminal, can still do:

- **Same uid as the user's other Macs.** All of a user's Macs (the console
  Mac, `macbox-run` instances with `#@user` that user) run as one uid.
  Inside a box, Landlock, the PID namespace and the signal scope keep them
  apart (tested). Anything that runs as the user *outside* a box (their
  login shell, a program they start from the share by hand) can reach every
  one of them. Giving each Mac its own uid was not done.
- **The kernel's HFS driver sees Mac-written volumes as root**: macbox-start
  and macbox-run mount the Mac's disk (in a private `/run` folder now) to
  delete "Shutdown Check". A crafted HFS volume written by Mac code is
  parsed by the kernel at the next start. `shutdownwarn` on the command
  line skips it; a user-space HFS edit (hfsutils) as an unprivileged user
  would remove the surface.
- **The Linux Terminal is the shells' domain for Mac code too** (section 1):
  on the console Mac, once the user has said yes to the question, Mac code
  can run system programs, read `/etc`, `/proc` and `/sys` (including the
  other boxes' cgroup files: their process counts and limits), and use the
  network as the user, until the Mac quits. A Mac program can also draw a
  look-alike prompt and talk the user into pressing Return.
- **Unix sockets from the shells**: Landlock ABI 7 does not cover
  `connect()` on pathname sockets. The shells' private `/run` hides the
  other Macs' Remote Toolbox sockets and the desktop's; pathname sockets
  elsewhere that the user may use (`/dev/log`, anything in the home
  folder) are still reachable. Mac code itself cannot make a Unix socket
  (`socket(AF_UNIX)` and datagram socket pairs are refused) and macbox's
  own Unix sockets are all connected stream or seqpacket ones, which
  cannot `sendto()` an address. The one exception is the PDF Printer's
  (docs/pdf-printer.md): macbox makes four seqpacket sockets as the user
  before the lock-down and connects them to the print service
  `/run/macprint/socket` one after another as connections break. Until
  they are used, Mac code could `connect()` them elsewhere, but a seqpacket
  socket reaches only seqpacket listeners (the print service, which takes
  the user from `SO_PEERCRED`, and the desktop's socket, which refuses a
  box's second client).
- **What `macfile` prints is checked by `mactool`**, not by macbox (Mac
  code controls macbox's side of the socket): a path in the shared folder,
  without links (docs/remote-toolbox.md). A Mac can still answer with any
  *file in its share*; a script that writes the file it was given writes
  there.
- **macbox's own peer check is partial**: a peer outside the Mac's PID
  namespace shows as pid 0 to macbox, so macbox can check the cgroup only
  of its own shells; it relies on the other Macs' shells not seeing
  `/run/macbox` at all. desk (in the root namespace) checks every peer.
- **UDP `bind()`**: Landlock handles TCP only and the filter cannot see the
  address in memory, so Mac code can bind UDP ports (reachable from
  loopback and the network). No TCP listening.
- **ioctls are checked by request number only**, not per descriptor (the
  22 allowed requests work on any descriptor macbox has).
- **The shells' filter is a denylist**: new system calls are allowed until
  listed. Shells can run any system program and read `/etc` and `/proc`;
  the terminal is an escape hatch by design. `ls /` fails in it.
- **The Mac can reach Linux's loopback services** and anything the user
  can reach (no network namespace, 2.4). There is no egress filter.
- **No memory cgroup, no CPU weight, no disk quota** (2.5): a box is bounded
  by address-space limits and pids.max; it can still fill the file system
  its share is on (the log is capped at 4 MB).
- **New files in a snapshot directory**: a Mac that takes snapshots or
  screenshots can add files there (never change existing ones). Restore
  only snapshots you took (docs/snapshots.md section 10).
- **The question is a frame-buffer box**: Mac code can still draw a
  look-alike prompt before the real one appears and ask for Return; the
  first second's keys are ignored and the real box says it is from Linux,
  but nothing more can be done without a secure attention key.
- **Log lines can be forged** by Mac code (it can make macbox write
  anything to its stdout); they are the Mac's own account, not evidence.
- **The session clipboard** (section 1): a Mac in front with the user
  working in it can put any `TEXT`/`styl`/`PICT` there, 10 times a
  second, and the next Mac the user brings forward gets it. A malformed
  `PICT` or `styl` is parsed by the receiving Mac's QuickDraw or
  TextEdit. Each set is logged in `/run/desk/desk.log` only at
  `-v`; refusals, and each client's totals when it goes, always.
- **The desktop window mode** (`desktop`, main's round 3) with every layer
  on was only booted here (5.1, 5.2), not run through its own tests; its
  Linux Terminal is off unless the prefs say `linuxterminalconfirm false`
  (macbox cannot ask in a window).
- **macbox-run's Macs have no supervisor** (round 4's `macbox-supervise`
  runs only the console Mac): a crashed instance stays stopped until
  `doas /usr/sbin/macbox-run NAME` again. Snapshot clones started by hand
  are not supervised either.
- **Links already in the share** are followed by the user's own programs
  (not by macbox, not by the Remote Toolbox): `~/Mac` is written by the
  Mac, and the user should treat it like a download folder.
- **The seccomp cost** (section 5) is the one layer with a price. Patch
  0124 (cache first) takes most of the entry cost away for cached system
  calls, and macbox no longer calls `get_thread_area` for its threads'
  TLS reads (`macbox/basilisk/fast_tp.h`). Other programs (desk,
  deskfinder) still do; a kernel helper page for the thread pointer, as
  ARM has, would fix it for every program.
- **m68k `syscall_get_arguments()` bug** (known-issues.md): worked around
  at run time; worth an upstream patch.
- **XPRAM in an old `~/.macbox`** is not carried over to
  `/var/lib/macbox/main/USER` (the Mac starts with default settings once).
- **The File Manager copy of EscapeTest's report** fails (`HCreate`
  returns -43 through Retro68's glue, the same glue problem UnixTest works
  around with parameter blocks); the report is written through the gadget
  to `~/Mac/escape-report.txt` instead, which is what the test reads.
- **Not tested on hardware** (LC II, IIcx, Quadra 610): QEMU only.
- **`macbox-run` Macs and shutdown:** `/etc/init.d/shutdown` stops every
  Mac (SIGTERM, then 5 s, then SIGKILL); a headless Mac cannot be shut
  down from Mac OS's Special menu by a user (no input), only stopped.

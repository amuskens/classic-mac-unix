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
| the user's files | extfs share (`~`) and any system call: `open()` anything the user may open | all of the user's files, every user-readable system file, any other Mac's disk image or state that belongs to the same user |
| Linux shells | `.LinuxPTY` (Linux Terminal) spawns `/bin/sh`; or `execve()` directly | any program, as the user |
| network | slirp's sockets; or `socket()` directly | anything the user can reach: the Internet, every loopback service (slirp maps 10.0.2.2 to 127.0.0.1 on purpose: NetTest uses it) |
| devices | descriptors macbox opened as root: the Mac disk (on the .hda boot `/dev/sda`, the **whole** disk with the Linux root on it), `/dev/fb0`, input devices, `/dev/tty0` | raw write access to them; `ioctl()`s on them; on the .hda the Penguin prefs on the Mac volume carry the kernel command line (known-issues.md) |
| other processes | `kill()`, `ptrace()`, `/proc` | every process of the user: the login shell, other Macs, their shells (ptrace of other macboxes is stopped only by "non-dumpable") |
| the console | `ioctl(TIOCSTI)` on the inherited tty1 | stopped by the kernel (`LEGACY_TIOCSTI` off: needs CAP_SYS_ADMIN) |
| kernel attack surface | every system call, every ioctl of the open devices, `prctl(PR_M68K_MACOS)`, SIGILL/A-line emulation paths | the whole system-call table of a 6.18 kernel |
| memory, CPU, processes | `mmap()`, `fork()`, threads, spinning | the whole machine: an out-of-memory kill or a fork bomb takes Linux and every other Mac with it |
| other Macs of the same user | same uid | everything above: their disks, XPRAM, shares, pseudo-terminals (devpts slaves are the user's), processes |

Out of scope: Mac code harming its own Mac (no memory protection inside
Mac OS), and the user's own shells (the Linux Terminal is a deliberate
escape hatch, section 3.6).

## 2. Layers

Each layer is switchable for A/B tests with the `sandbox` pref
(`/etc/macbox/prefs`, the instance files) or `MACBOX_SANDBOX` in the
environment (from the kernel command line, which `macbox-start` and
`macbox-run` pass on):

```
sandbox all                       (default; same as no line)
sandbox off                       nothing below
sandbox all -seccomp              everything but seccomp
sandbox ns landlock               only these
sandbox all seccomp=kill          refused system calls kill macbox instead of failing
MACBOX_SANDBOX=off                (kernel command line: overrides the prefs)
sandboxlimits as=24 shellas=64 pids=128 nofile=256 tmp=16 nproc=0 fsize=0
nolinuxterminal true              no shells for this Mac
```

Order at start-up (macbox is root and has one thread until step 5):

1. `MacboxUserInit` (accounts): `NO_NEW_PRIVS`, empty bounding set.
2. `MacboxSandboxInit`: instance lock, rlimits (core, memlock, msgqueue),
   pids cgroup, namespaces, the shell helper, then macbox's Landlock domain.
3. Mac RAM/ROM mapping, ROM, `InitAll` (disks, frame buffer, input, slirp,
   threads), kernel personality: as before, but already inside Landlock.
4. `MacboxDropPrivileges` (accounts): the user, verified.
5. `MacboxSandboxLock`: address-space and file limits, then the seccomp
   filter on every thread (TSYNC).

| layer | removes |
|---|---|
| (a) user (accounts) | root; set-user-ID programs; capabilities |
| (b) Landlock | files: only the ROM, its disks, its share, its state folder and the devices it uses. No TCP `bind()`. Signals and abstract Unix sockets only within the box |
| (c) seccomp | exec, fork, ptrace, mount, module/kexec/bpf/perf/io_uring/keys, chmod/chown/link/symlink, listen/accept, setuid, raw/packet/netlink/Unix sockets, all but ~20 ioctls, the personality's ENABLE/TRAPS, system calls from Mac RAM |
| (d) namespaces | other processes (PID), the global `/tmp`, other Macs' pseudo-terminals, SysV IPC, the hostname; all processes of a box die with it |
| (e) limits | memory (address space), processes and threads (pids cgroup), open files, core dumps |
| (f) terminal | shells as the user (never root), in their own Landlock domain, with a denylist filter and their own limits; or no shells |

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
| `extfs` (the share) | read, write, make/remove files and folders, rename (refer), truncate; no exec, no device nodes, no symlinks |
| `statedir` (XPRAM) | same as the share |
| `fbdevicefile` (`/dev/fb0`), `/dev/tty0`, `/dev/tty1` | read, write, device ioctl (not with `fbdevicefile none`) |
| `/dev/input` | read, device ioctl |
| `/dev/null`, `/dev/urandom`, `/proc`, `/etc/resolv.conf`, `/etc/hosts`, `/etc/localtime` | read (null also write) |

Everything else, `/etc/passwd` included, is refused (`EACCES`) even where
DAC would allow it. Root does not bypass Landlock, so this also covers the
root phase (step 3), and a user who swaps a file in their folder for a link
gains nothing outside these paths. TCP `bind()` is handled with no rule: no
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
2. instruction pointer below the end of Mac ROM, i.e. the system call was
   made by an instruction in Mac RAM/ROM: refused. With the kernel
   personality such a `TRAP #0` never becomes a system call; this covers
   the SIGILL path (`nomacpers`).
3. a binary search over the sorted allowlist (~150 numbers: 8-9
   comparisons, not 150; the BPF interpreter runs on every system call and
   m68k has no BPF JIT), leaves jump to per-call blocks.
4. argument checks:
   - `socket`: `AF_INET` only (slirp)
   - `clone`: `CLONE_THREAD` set (threads, no processes); `clone3` returns
     `ENOSYS` so glibc falls back to `clone`
   - `prctl`: `PR_SET_NAME`, `PR_GET_NAME`, `PR_GET_DUMPABLE`,
     `PR_M68K_MACOS` with `GET` only (no `ENABLE`, `TRAPS`, `DISABLE`)
   - `prlimit64`: reading only (new limit NULL)
   - `ioctl`: 22 request numbers (frame buffer palette and info, `KDSETMODE`,
     `EVIOCGRAB`, pty window size/signal, `FIONREAD`/`FIONBIO`/`TCGETS`,
     block size and eject, CD-ROM status): no `TIOCSTI`, no SCSI/block
     passthrough, nothing else on the disk or the console
   - `socketcall` (if glibc ever uses it): socket-level calls only, no
     `listen`/`accept`
5. anything else: `SECCOMP_RET_TRAP`. macbox's `SIGSYS` handler (on the
   signal stack) logs `seccomp refused system call N (pc ...)` (the first 64,
   then powers of two) and returns `-ENOSYS`, so an unforeseen but harmless
   call fails softly and shows up in the log. `seccomp=kill` makes it
   `SECCOMP_RET_KILL_PROCESS` instead.

Not on the list: `execve`/`execveat`, `fork`/`vfork`, `ptrace`,
`process_vm_*`, `mount` and friends, `unshare`/`setns`, `chmod`/`chown`/
`link`/`symlink` (Landlock cannot restrict those; extfs uses none),
`listen`/`accept`, `set*id`, `kexec`, modules, `bpf`, `perf_event_open`,
`io_uring`, `keyctl`, `userfaultfd`, `personality`, `mknod`, `swapon`,
`reboot`, `acct`, `syslog`, `setrlimit`.

How the list was derived: from the code (Basilisk's Unix layer, slirp,
macbox's threads, glibc 2.41's wrappers on m68k) and then from runs with
every refusal logged (`grep 'seccomp refused' /var/log/macbox.log`): the
desktop, networking (NetTest), the Linux Terminal and idle time. Results
in section 5.

The extra processes get small filters too: `macbox-ns` and `macbox-init`
may only wait, signal and exit (`minimal_filter`).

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
this Mac's pseudo-terminal slaves. Hostname: the instance name. `ps` and
`pidof` outside the box show the extra processes under their own names
(`macbox-ns`, `macbox-init`, `macbox-pty`), so `pidof macbox` is still the
Mac itself.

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
  `HOME=/root`, `USER=root`), `HOME` = the Mac's share, in the box's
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
  `ioctl(TIOCSTI)`: `EPERM`
- limits: `shellas`, `nofile`, and the box's pids cgroup
- `NO_NEW_PRIVS` (accounts): `doas` and `passwd` do not work in it.
- `nolinuxterminal true`: `.LinuxPTY` refuses to open (`openErr`), no
  helper process is started.

## 3. Several Macs

`/usr/sbin/macbox-run NAME` (through doas; `permit nopass :staff as root
cmd /usr/sbin/macbox-run`) starts the Mac described by
`/etc/macbox/instances/NAME`, a root-owned macbox prefs file. A comment
line `#@user LOGIN` names its owner; only that user or root may start or
stop it. Per Mac:

| | console Mac ("main") | `macbox-run NAME` |
|---|---|---|
| prefs | `/etc/macbox/prefs` | `/etc/macbox/instances/NAME` |
| disk | `/dev/sda` (prefs) | its own: a device (`/dev/sdb`) or image files, which must not be another Mac's |
| XPRAM | `~/.macbox/xpram` | `/var/lib/macbox/NAME/state/xpram` |
| share ("Unix" volume) | `~` | `/var/lib/macbox/NAME/share` |
| network | own slirp | own slirp |
| pseudo-terminals | own devpts | own devpts |
| display | `/dev/fb0` + input | `fbdevicefile none`: offscreen 640x480x8, no input |
| log | `/var/log/macbox.log` | `/var/log/macbox-NAME.log` |
| cgroup, lock | `macbox-main`, `/run/macbox/main.lock` | `macbox-NAME`, `/run/macbox/NAME.lock` |

`/var/lib/macbox` and `/var/lib/macbox/NAME` are root's (0755);
`state/` and `share/` are the user's (0700), made by macbox-run. macbox
reads the prefs and opens disks as root, so the prefs must be root's and
disks must be devices or files in root-owned folders (accounts.md).
`macbox-run --list` shows which run, `macbox-run --stop NAME` ends one
(SIGTERM to `macbox-ns`, forwarded; the box's init then ends everything in
it). One process per instance name: macbox holds
`/run/macbox/NAME.lock`; macbox-start's old "a Mac is running" check
(`pidof macbox`) is gone, so the console Mac and other Macs can run
together.

**Display.** Only one Mac can own the frame buffer and the input devices
(`EVIOCGRAB`). The native desktop branch (Macs as windows) is not merged
here. A Mac with `fbdevicefile none` draws into an offscreen buffer and
gets no input; `touch STATEDIR/screenshot` makes it write
`STATEDIR/screen.ppm` (the tests copy it out over the serial console).
When the desktop branch lands, each Mac becomes a window and its own box;
nothing in the sandbox depends on the frame buffer (Landlock simply gets
the desktop's socket path instead of `/dev/fb0`).

## 4. Kernel cost (m68k, 6.18.68)

`config/kernel.fragment`, "Sandboxed macboxes": `SECCOMP`,
`SECCOMP_FILTER`, `SECURITY`, `SECURITY_LANDLOCK` (selects
`SECURITY_PATH`, `SECURITY_NETWORK`), `LSM="landlock"`, `NAMESPACES`,
`UTS_NS`, `IPC_NS`, `PID_NS`, `CGROUPS`, `CGROUP_PIDS`; explicitly off:
`NET_NS`, `USER_NS`, `TIME_NS`. No kernel patch.

RESULTS_KERNEL

## 5. Test results

RESULTS_TESTS

## 6. Not done / open

RESULTS_OPEN

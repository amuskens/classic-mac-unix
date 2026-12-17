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
Mac OS), and the user's own shells (the Linux Terminal is a deliberate
escape hatch, section 2.6).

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
with status 3; macbox-start shows that line on the console. A kernel built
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
| `extfs` (the share, `~/Mac` for the console Mac) | read, write, make/remove files and folders, rename (refer), truncate; no exec, no device nodes, no symlinks |
| `statedir` (XPRAM; `/var/lib/macbox/main/USER` for the console Mac) | same as the share |
| `fbdevicefile` (`/dev/fb0`), `/dev/tty0`, `/dev/tty1` | read, write, device ioctl (not with `fbdevicefile none`) |
| `/dev/input` | read, device ioctl |
| `/dev/null`, `/dev/urandom`, `/proc`, `/etc/resolv.conf`, `/etc/hosts`, `/etc/localtime` | read (null also write) |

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
   allows them without running the filter at all; only the calls with
   argument checks (below) and refused calls run it.
4. argument checks:
   - `socket`: `AF_INET` only (slirp)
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
     block size and eject, CD-ROM status): no `TIOCSTI`, no SCSI/block
     passthrough, nothing else on the disk or the console
   - `socketcall`: glibc 2.41 on m68k still sends `socket()`, `send()` and
     `recv()` through it (the first NetTest runs had every frame refused:
     `SYS_SEND`, then `SYS_SOCKET`). Allowed: calls on existing sockets
     (bind, connect, send/recv and friends, socket options, socketpair).
     Refused: `SYS_SOCKET` (the family is in memory, where a filter cannot
     look; macbox defines its own `socket()`, overriding glibc's weak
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
- shells can `connect()` to any pathname Unix socket the user can reach
  (Landlock ABI 7 has no right for it): the user's Remote Toolbox socket
  (`/run/macbox/UID/toolbox`, served by whichever of the user's Macs
  started first) and the native desktop's socket. Section 6.
- limits: `shellas`, `nofile`, and the box's pids cgroup
- `NO_NEW_PRIVS` (accounts): `doas` and `passwd` do not work in it.
- `nolinuxterminal true`: `.LinuxPTY` refuses to open (`openErr`), no
  helper process is started.

### 2.7 Disks

macbox checks every `disk`, `floppy` and `cdrom` path at start-up, while
root, whatever the layers (`check_disks`):

- no symbolic link anywhere in the path;
- a **whole disk** (a block device without `/sys/dev/block/M:m/partition`)
  is refused if it has an Apple partition map with any entry that is not a
  Mac one (`Apple_partition_map`, `Apple_Driver*`, `Apple_HFS`,
  `Apple_Free`, `Apple_Void`, `Apple_Extra`, `Apple_Scratch`,
  `Apple_Patches`, `Apple_FWDriver`, `Apple_Bootstrap`), a GPT, a PC (MBR)
  partition table, or partitions Linux has found on it. A plain HFS volume
  on a whole device (the QEMU test disks) and a disk with only Mac
  partitions are fine. A partition device is always fine: that slice is all
  the Mac can reach.

Refused: `macbox: REFUSING disk /dev/sda: it is a whole disk whose
partition 5 is "Apple_UNIX_SVR2". Give the Mac its own partition or disk`,
exit status 3. Boot paths:

- **.hda** (scripts/make-hda.sh, round 3 fix A): `disk /dev/sda6`, the Mac's
  own `Linux_macbox` partition; macbox-start also refuses the boot volume
  `/etc/macbox/bootvol` (`sda3`). The whole `/dev/sda` (Linux root `sda5`,
  Penguin's prefs on `sda3`) is never given to it, and the check above would
  refuse it.
- **initramfs** (QEMU, or the rescue ramdisk on a real Mac): the prefs say
  `disk /dev/sda`. In QEMU that is the dedicated test disk (a plain HFS
  volume). On a real Mac booted from the .hda with the initramfs as root,
  `/dev/sda` is the whole .hda: refused by the check (tested, 5.1).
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
- **The log** goes through `macbox-logcap` (an `awk` that writes at most
  4 MB and then reads and drops the rest): Mac code can make macbox print,
  and `/var/log` is on the root file system. Log lines can still be forged
  by Mac code; the tests read the state they check from `/proc` and the file
  system where they can, and treat log lines only as the Mac's own account.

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
| XPRAM | `/var/lib/macbox/main/USER/xpram` | `/var/lib/macbox/NAME/state/xpram` |
| share ("Unix" volume) | `~/Mac` | `/var/lib/macbox/NAME/share` |
| network | own slirp | own slirp |
| pseudo-terminals | own devpts | own devpts |
| display | `/dev/fb0` + input | `fbdevicefile none`: offscreen 640x480x8, no input |
| log (at most 4 MB) | `/var/log/macbox.log` | `/var/log/macbox-NAME.log` |
| cgroup, lock | `macbox-main`, `/run/macbox/lock/main.lock` | `macbox-NAME`, `/run/macbox/lock/NAME.lock` |

`/var/lib/macbox` and `/var/lib/macbox/NAME` are root's (0755);
`state/` and `share/` are the user's (0700), made by macbox-run. macbox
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
maps the window buffer it was handed. That path has not been run with the
sandbox in this round (section 6). macbox-run Macs are not desktop windows
yet.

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

## 5. Test results

All in QEMU (q800, 6.18.68 with this fragment), the userland of this
branch. Logs and screenshots are in the `out/` folders named. Section 5.1
has the runs after the red-team fixes and the merge of main's round 3; the
rest of this section is the first version's runs, kept for the numbers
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

## 6. What remains (threat model after the review)

Closed since the review: B1 (links widening a Landlock rule), B2 (the share
was the home folder), B3 (whole-disk devices), the lock-file denial of
service, root's mounts in `/tmp`, layers that failed open, root following
links in user folders, `--stop` signalling a reused pid, an unlimited log,
`clone` with namespace flags, and a shorter shell denylist (5.1). What a
hostile Mac, or someone at its Linux Terminal, can still do:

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
- **Unix sockets from the shells**: Landlock ABI 7 does not cover
  `connect()` on pathname sockets, so a Linux Terminal shell can talk to the
  user's Remote Toolbox socket (and through it to whichever of the user's
  Macs owns it: dialogs, its clipboard) and to the desktop's socket. Mac
  code itself cannot: `socket(AF_UNIX)` is refused by seccomp.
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
- **Log lines can be forged** by Mac code (it can make macbox write
  anything to its stdout); they are the Mac's own account, not evidence.
- **The desktop window mode** (`desktop`, main's round 3) with every layer
  on was only booted once here (5.1), not run through its own tests.
- **The seccomp cost** (section 5) is the one layer with a price; a
  `get_thread_area`-free thread pointer on m68k (a kernel helper page, as
  ARM has) would remove most of it, for every program, sandboxed or not.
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

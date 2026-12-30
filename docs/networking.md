# Mac networking through Linux (slirp)

macbox now links Basilisk II's Unix Ethernet driver
(`third_party/basilisk/src/Unix/ether_unix.cpp`) and its built-in user-mode
NAT (`third_party/basilisk/src/slirp`, qemu 0.9 slirp) in place of
`ether_dummy.cpp`. With `ether slirp` in `/etc/macbox/prefs` (now the
default), the Mac sees an Ethernet card on a private network:

| address | what |
|---|---|
| 10.0.2.15 | the Mac (slirp hands it out by BOOTP/DHCP; manual config works too) |
| 10.0.2.2 | gateway. TCP/UDP to 10.0.2.2:port goes to Linux's 127.0.0.1:port. Answers ping |
| 10.0.2.3 | DNS. Forwarded to the first `nameserver` in Linux's `/etc/resolv.conf` |
| anything else | NATed through Linux sockets (no root, no tun/tap, no Linux network setup) |

Everything goes through ordinary Linux sockets, so it works on any Mac that
Linux has a network on. In QEMU the outer `-nic user` NATs again, so traffic
crosses two NATs. Delete the `ether` line for no Ethernet (the driver is still
there, as an unplugged card, as in Basilisk II). `redir tcp:8080:10.0.2.15:80`
lines in the prefs forward Linux ports to the Mac (slirp feature, not tested).

## What reached the Mac, and how it was verified

All levels were reached with **MacTCP** (already on the System 7.5.3 disk,
set to "Server" addressing on Ethernet). A small Retro68 test app,
`tools/nettest/nettest.c`, is put in Startup Items on a copy of the disk and
calls MacTCP directly. `tools/nettest/run.sh` boots QEMU with that disk, runs
Linux listeners and prints the results. Final run (`out/net16/`, QEMU 11
q800, 128 MB, `MACBOX_NET_TRACE=1`):

| level | evidence (frame trace in /var/log/macbox.log + NetTest output) |
|---|---|
| .ENET driver opened | `Mac attached protocol handler type 0x0800` and `0x0806` (MacTCP's IP and ARP) |
| BOOTP/DHCP | `tx 342 IP 0.0.0.0 -> 255.255.255.255 UDP 68 -> 67`, `rx 590 ... UDP 67 -> 68`; `ipctlGetAddr: 0, IP 10.0.2.15 netmask 255.255.255.0` |
| ARP | `ARP request 10.0.2.15 -> 10.0.2.2`, `ARP reply 10.0.2.2 -> 10.0.2.15` (also for 10.0.2.3) |
| TCP to Linux | Linux `nc -l -p 7777` got `hello from Mac OS (MacTCP), IP 10.0.2.15`; the Mac got `hello Mac, this is Linux 6.18.68` back |
| UDP DNS | query to 10.0.2.3:53 for example.com: `rcode 0, 2 answers`, `example.com = 172.66.147.243` (slirp -> Linux resolver -> QEMU DNS -> host) |
| TCP to the internet | `HEAD / HTTP/1.0` to that address port 80: `HTTP/1.1 200 OK`, 311 bytes |
| ICMP | `ipctlEchoICMP` to 10.0.2.2: completion called, `round trip 0 ticks, 19 bytes echoed: macbox ping`; trace shows `ICMP type 8 id 1043 seq 0` out and `type 0 id 1043 seq 0` back, checksums ok |
| bulk TCP | download 256 KB from Linux: 264540 bytes in 84 ticks = **184 KB/s** (218 KB/s in `out/net15` without the trace); upload 256 KB: 262144 bytes in 142 ticks = **108 KB/s**, and Linux counted exactly 262144 bytes |

Totals for that run: `ether: tx 291 frames 279146 bytes (0 dropped)  rx 401
frames 297663 bytes (0 no handler, 0 dropped)  irqs 148`.
Screenshot of the Mac side: `out/net16/screen.png`. Full serial log:
`out/net16/serial.log`; the result without the bulk-transfer frames is
in `out/net16.result`. (`out/` is not in git.)

Not tested: Open Transport (not on this disk), AppleTalk/EtherTalk (slirp
only routes IP and ARP; AppleTalk frames now go to a private tap instead,
see [AppleTalk printing](appletalk.md)), the TCP/IP
control-panel GUI, `redir` and real hardware. The start-up path where
Linux gets its DHCP lease only after macbox has opened the network is
tested now (see "Hardening" below).

## Changes to the imported Basilisk code

`third_party/basilisk/src/slirp` and `Unix/ether_unix.cpp` were imported
unmodified from macemu d93287b5 (commit `ae1277c`), then changed (all marked
`macbox` in the source):

- **Signals.** Both helper threads (packet receive, slirp) are created with
  SIGUSR1 (virtual interrupt) and SIGUSR2 (sampler) blocked: the mask is set
  around `pthread_create`, so there is no window. Verified:
  `/proc/<pid>/task/*/status` shows `SigBlk: 0000000000000a00` (signals 10
  and 12) for every macbox thread except the Mac thread. Packet arrival
  uses the existing `SetInterruptFlag(INTFLAG_ETHER)` + `TriggerInterrupt()`,
  and the frames are handed to the Mac in `EtherInterrupt()` from the IRQ
  EMUL_OP, as in Basilisk.
- **Frame boundaries.** Basilisk passed slirp's output to the Mac through a
  pipe. A pipe is a byte stream: two frames queued before the Mac read them
  came out of one `read()` as one frame, and the second was lost. Both
  directions now use `AF_UNIX`/`SOCK_DGRAM` socketpairs (one datagram per
  frame). Both sides send with `MSG_DONTWAIT` and count a drop instead of
  blocking, so neither the Mac thread nor the slirp thread can wedge the
  other.
- **Idle cost.** The original slirp loop polled the Mac's queue with a zero
  timeout and then slept at most 2 ms, so it woke up 500 times a second even
  with no traffic. Now one `select()` covers slirp's sockets and the Mac's
  queue, and slirp's "nothing pending" timeout (-1, previously clamped to
  2 ms in `slirp_select_fill`) means sleep for up to 1 s. Measured: 31
  wakeups in 31 s on an idle desktop.
- **slirp's slow timer back to 500 ms.** Basilisk had cut qemu's
  `SLOW_TIMO` from 500 ms to 5 ms, but the TCP timers count slow-timer calls
  and assume `PR_SLOWHZ` (2) per second: every TCP timer ran 100 times too
  fast (75 s connect timeout became 750 ms, 2*MSL TIME_WAIT 100 ms, maximum
  retransmit timeout 120 ms), and the slirp thread woke up 200 times a second
  whenever any TCP socket (or a recent non-DNS UDP socket) existed. Now
  500 ms again (the select timeout follows from it). `FAST_TIMO` (delayed
  ACKs) stays at Basilisk's 2 ms. See "Hardening" below for measurements.
- **No DNS at start.** `slirp_init` failed (and Ethernet stayed off) when
  `/etc/resolv.conf` did not exist yet. rcS runs DHCP in the background, so
  that is a real race at boot. Now slirp starts anyway and
  `slirp_update_dns()` retries every 5 s.
- **Receive gate (fixes MacTCP ping).** slirp answers the instant the Mac
  sends: the Mac thread's `send()` wakes the slirp thread, which wakes the
  receive thread, which raises the interrupt, all before the Mac thread runs
  again. The reply was delivered when the .ENET write call returned, before
  MacTCP had queued its request, and MacTCP dropped it: every
  `ipctlEchoICMP` timed out after 5 s although a correct reply (same id/seq,
  valid checksums) reached MacTCP's IP handler. A 30 ms delay made it work
  (that confirmed the race). The first fix waited 2 ms of wall time after
  the transmit; that is not enough on a slow single CPU, where the slirp
  thread (or any other process) can use up the 2 ms while the Mac thread is
  still inside `send()`. Now the receive thread (`rx_gate()` in
  `ether_unix.cpp`) waits for the *Mac* to have run since its last transmit
  returned: the Mac thread must not be inside `send()` (a sequence counter
  bumped before and after it) and must have taken 2 virtual interrupts since
  `send()` returned, i.e. executed for at least one 60 Hz tick period after
  the write. Transmits made by a protocol handler while `ether_do_interrupt()`
  hands frames to the Mac (TCP ACKs for received data) only need 2
  traps/EMUL_OPs/privileged instructions at interrupt mask 0: our next
  interrupt cannot be taken before that handler has returned anyway, and this
  keeps downloads from waiting a tick per segment. Both counters
  (`macbox_mac_irqs()`, `macbox_mac_progress()` in `main_macbox.cpp`) only
  move when the Mac thread executes, so a CPU hog or the slirp thread does
  not open the gate. The receive thread polls with `sched_yield()` (any sleep
  lasts one to two jiffies with no high-resolution timers: 16.7-33 ms at
HZ=60, 10-20 ms at HZ=100), then 1 ms
  sleeps; frames that arrive long after the last transmit pass at once; 1 s
  is a counted last resort. The sampler line shows `rx gate: waited N, gave
  up M`. Environment overrides: `MACBOX_NET_TICKS` (interrupts, default 2),
  `MACBOX_NET_PROGRESS` (traps, default 2), `MACBOX_NET_TURNAROUND_US`
  (extra wall-time floor, default 0). Counting a few traps after the write
  instead of interrupts was tried and still lost pings (see "Hardening");
  MacTCP calls the driver with interrupts masked, so the interrupt mask
  cannot tell a ping from an ACK either.
  **Since the round 2 integration** (see "Receive gate with the kernel fast
  path" below) the gate classifies the frame at the head of the queue and
  holds only non-TCP frames (ICMP, UDP, ARP) for the strict condition, which
  now also needs mainline progress after the first interrupt; TCP passes on
  2 traps at mask 0.
- **Thread stacks.** `Set_pthread_attr()` only called `pthread_attr_init`,
  and the slirp thread was created with NULL attributes, so both helper
  threads got glibc's default 8 MB stacks (`RLIMIT_STACK`): only touched
  pages use RAM, but it is 16 MB of address space and commit charge, which
  matters on a 10 MB LC II with strict overcommit. Both now use 128 KB
  (`pthread_attr_setstacksize`); they need a 1.5 KB frame buffer, three
  `fd_set`s and `printf`. macbox `VmSize` 70628 kB -> 54504 kB, RSS
  unchanged. Threads are named `macbox-ether` and `macbox-slirp` (`ps -T`,
  `/proc/<pid>/task/*/comm`).
- **Diagnostics.** Frame counters (`ether: tx/rx frames, bytes, dropped,
  no handler, irqs`) in the SIGUSR2 sampler. A log line for each protocol
  handler the Mac attaches. `MACBOX_NET_TRACE=1` in macbox's environment
  (put it on the kernel command line; init passes it on) logs one line per
  frame: ARP, IP addresses, TCP/UDP ports, ICMP type/id/seq and checksum
  check; transmits from inside the receive interrupt are marked
  `tx (rx irq)`. The decoder checks every field against the frame length (the
  first version trusted the IP header's lengths and read past short or
  malformed frames; `tools/nettest/tracetest.sh` runs it on all truncations
  of a valid frame and 2 million random frames under AddressSanitizer:
  the old code overflows, the new one is clean).

macbox side: `macbox/basilisk/net_macbox.cpp` (`Set_pthread_attr`, the
sampler line, thread stack size), three lines in the sampler and the two
progress counters for the receive gate in `main_macbox.cpp`, five
`HAVE_*` defines in `config.h` (`HAVE_SLIRP`, `HAVE_POLL`,
`HAVE_SYS_POLL_H`, `HAVE_PTHREAD_CANCEL`, `HAVE_PTHREAD_TESTCANCEL`) and
the Makefile. slirp's own settings (`HAVE_STRING_H` ... ) are only in the
Makefile's `SLIRP_DEFS` and do not reach the C++ code; `SLIRP_DEFS` lists
only the ones `slirp_config.h` does not `#undef` or `#define` itself
(dropping the other seven changed no generated code: `objdump -d` of all 17
other slirp objects identical). `-I.../slirp` is only on `ether_unix.o`,
which, like the slirp objects, now depends on the slirp headers.
Endianness: slirp
uses `WORDS_BIGENDIAN`, already in `config.h`; its wire-format structs are
`__attribute__((packed))`, so m68k's 2-byte alignment does not matter.
slirp builds cleanly with `-Wall` apart from two harmless warnings (`-w` in
the Makefile). The static link warns that `gethostbyname` needs glibc's NSS
at run time. That is only used by the `udptunnel` pref and slirp's
`getouraddr()`, which falls back to 127.0.0.1.

## Cost

Idle Finder desktop, same disk, both QEMUs run **at the same time** so they
see the same host load (`out/perf-eth`, `out/perf-noeth`; the no-ether
initramfs is the same build with the `ether` line removed). Each column is
one 30 s sampler window plus a 20 s `top` window:

| | `ether slirp` | no ether |
|---|---|---|
| macbox CPU (top) | 1.4 % | 1.5 % |
| system CPU (top) | 1.1 % sys | 1.4 % sys |
| A-traps / EMUL_OPs / priv / IRQs per s | 391 / 119 / 563 / 53 | 372 / 115 / 538 / 52 |
| macbox RSS | 4248 KB | 4220 KB |
| threads | 5 (receive thread blocked in poll; slirp thread ~1 wakeup/s) | 3 |

That is no measurable difference (single runs on a noisy host). The
stripped binary grew from 990 KB to 1056 KB. Throughput inside QEMU is in
the table above (about 180-220 KB/s down, 105-110 KB/s up; QEMU-emulated
68040, host load average about 6). Real hardware is untested.

## Hardening (second round)

A review found six problems; all are fixed (details in "Changes" above):
the ping fix depended on wall time; slirp's TCP timers ran 100x too fast
and woke the slirp thread 200x/s; 8 MB thread stacks; the trace decoder
read past malformed frames; `run.sh` always exited 0 and all runs shared
one disk path; Makefile flags/dependencies. Also checked: macbox starting
before Linux has a DHCP lease, and with no lease at all.

**Slow-CPU tests.** `QEMU_ARGS="-icount shift=N"` ties the guest clock to
the instruction count, so the guest sees a slow CPU whatever the host load:
shift=6 gives 15.4 BogoMIPS (about 4x an LC II), shift=7 7.6, shift=8 3.7
(LC II class). The CPU hog is `nice -n 5 sh -c 'while :; do :; done'`, the
same weight as macbox (which S50macbox starts at nice 5). "old" is main
(`e85ad7c`, 2 ms wall-time turnaround, `SLOW_TIMO` 5 ms), "new" is this
branch. Each row is one run of `tools/nettest/run.sh` (out dirs in
parentheses, under `out/`; the run.sh output of each is also in
`out/evidence/<name>.log`):

| run | pings answered | download | upload | slirp thread, idle TCP connection open, 30 s |
|---|---|---|---|---|
| shift=6, old (`nSB6`) | **4/10** | 79 KB/s | 77 KB/s | 2639 wakeups, 0.54 s CPU |
| shift=6, new (`nS6`) | **10/10** | 84 KB/s | 53 KB/s | 63 wakeups, 0 CPU ticks |
| shift=6 + hog, old (`nSB6H`) | **0/10** | 48 KB/s | 51 KB/s | 2058 wakeups, 0.17 s CPU |
| shift=6 + hog, new (`nS6H`) | **10/10** | 53 KB/s | 33 KB/s | 63 wakeups, 0 CPU ticks |
| shift=6, new, `MACBOX_NET_TICKS=1` (`nS6T1`) | 6/10 | 79 KB/s | 57 KB/s | 63 wakeups |
| no icount, host load ~40, old (`nB3`) | **2/10** | 119 KB/s | 84 KB/s | (not measured: Linux's nc closed it) |
| no icount, same time, new (`nN3`) | **10/10** | 96 KB/s | 48 KB/s | |
| no icount + hog, new (`nK2`) | 10/10 | 79 KB/s | 40 KB/s | |
| no icount, trace on, new (`nJ2`) | 10/10 | 98 KB/s | 50 KB/s | 60 wakeups |

So the old fix already lost pings on a 15-BogoMIPS guest (and on the
normal guest when the host was overloaded), and lost all of them with a CPU
hog; the gate never lost one (7 runs, 70 pings, `rx gate: ... gave up 0`
in every run). One interrupt instead of two (`MACBOX_NET_TICKS=1`) is not
enough: the first one is often the 60 Hz tick taken right as the write
returns. The price is upload speed: every ACK that answers a segment the
Mac sent from task level waits for 2 ticks, about 30-45 % slower uploads
(53 vs 77 KB/s at shift=6, 33 vs 51 with the hog, 48 vs 84 unthrottled).
Downloads are about the same at shift=6 (84 vs 79, 53 vs 48 KB/s), because
the Mac sends those ACKs from inside the receive interrupt; 19 % lower in
the one unthrottled pair (96 vs 119 KB/s, noisy host). With an idle TCP
connection open the slirp thread now wakes up twice a second (`SLOW_TIMO`)
instead of 70-90 times.

Intermediate designs that failed: 2 traps of any kind plus 2 ms wall time
plus a 20 ms cap lost 1 of 10 pings with the hog (the cap expired while the
hog had the CPU); "2 interrupts or 2 traps at interrupt mask 0" for every
transmit got 8/10 in one unthrottled run (read off the screen; that guest
froze later, see below, so there is no log) and 10/10 in another (`nI`).

**shift=7 and shift=8 (LC II speed) do not get that far, old or new:**
MacTCP's `OpenDriver(".IPP")` never returns. The Mac sends its BOOTP
request, gets the reply, sends one ARP request for its own address
(conflict check), and then spins at 0x000bda3a (`move sr,-(sp)`; `ori
#$xx00,sr`; `move (sp)+,sr`) while a Time Manager task re-primes itself on
every tick (`_PrimeTime`, EMUL_OP 0x7126). Seen with the new code at
shift=7 (`nS7`, with hog) and shift=8 (with and without hog), and with the
old code at shift=8 (with hog): same three frames, same place
(`out/evidence/nS7-icount7-serial.log` has the trap ring). This is the next
thing to look at for the LC II; it is not caused by the gate (it waited
once in that run and never gave up).

**DHCP after macbox (`nL1`).** `NET_APPEND=nodhcp` and `GUEST_CMD='(sleep
40; ifconfig eth0 up; udhcpc ...) &'`: macbox logged `no host DNS yet` at
start and `host DNS server found, Mac DNS 10.0.2.3 forwards to it` once the
lease came; the Mac's DNS query (sent later, after its boot) was answered
(`example.com = 104.20.23.154`), HTTP 200, 10/10 pings, report delivered.
**No lease at all (`nL2`, `nodhcp`, shift=6).** macbox starts with `no
host DNS yet` and keeps retrying every 5 s. Everything that stays inside
the box works: BOOTP, TCP to Linux, 10/10 pings, download 80 KB/s, upload
54 KB/s, idle connection, report. DNS gets no answer (`UDPRead error
-23016`, after MacTCP's timeout) and the HTTP fallback to 1.1.1.1 fails at
once (`TCPActiveOpen ... error -23015`): no hang, no crash.

**Thread stacks.** `VmSize` 70628 kB (old) -> 54504 kB (new) in every run,
`VmRSS` unchanged (4448-4480 kB).

**Trace decoder.** `tools/nettest/tracetest.sh`: old decoder
`AddressSanitizer: heap-buffer-overflow ... in trace_frame`, new one `ok,
1767075 lines` (all truncations of a valid ICMP frame plus 2 million random
frames).

**run.sh.** Exits 1 with `FAIL: no report from the Mac` when the report is
missing (seen in the stalled runs below), 0 with `PASS`.

**Test environment problems (not networking).** During these tests the host
load average was 35-116 (other builds and QEMUs). Several unthrottled runs
froze the whole guest: the serial console stopped echoing, and `info
registers` showed the guest kernel with interrupts masked in
`__hrtimer_run_queues`, `dl_task_timer`, `rb_erase` and `mac_read_clk`
(`out/evidence/nK-stall-pcs.txt`). It happened with the old and the new
macbox, once in rcS before macbox had even started, and never in the
`-icount` runs (where the guest clock does not follow the host). macbox's
tick thread also logged `glitches 1-2 (last 5472-5483 s)`: the guest's
CLOCK_MONOTONIC jumping by 1.5 hours. Looks like a guest-kernel timekeeping
problem when QEMU's vCPU is starved; worth its own investigation.

## Receive gate with the kernel fast path (round 2 integration)

The gate's counters used to be macbox's own: SIGILLs at interrupt mask 0
(`stat_ipl0`) and interrupts its SIGUSR1 handler built (`stat_irq`). With the
kernel personality (docs/kernel-personality.md) A-line traps and SR
instructions never reach the SIGILL handler, and the kernel delivers pending
interrupts itself when the mask drops, so both counters nearly stopped and
the gate would have fallen back to its 1 s last resort. Changes:

- `macbox_mac_progress()` = `stat_ipl0` + the kernel's `n_ipl0` (fast-path
  traps taken at virtual IPL 0, a counter added to patch 0001 in the slot
  that was `reserved`, so the block keeps its size), and
  `macbox_mac_irqs()` = `stat_irq` + the kernel's `n_irq`. The kernel keeps
  them under `M68K_MACOS_F_STATS`, which macbox always sets unless
  `MACBOX_PERSONALITY=nostats`; then `macbox_mac_counters_ok()` is false, a
  line in the log says so, and strict frames wait for 2 tick-thread periods
  instead (TCP passes at once).
- "2 interrupts" was not proof that the Mac ran: a flag set again while
  the first handler runs gives a second interrupt right at its RTE, with no
  mainline code in between. The strict condition is now: 2 interrupts since
  the transmit, at least one 60 Hz tick-thread period, and a trap at mask 0
  seen *after* the first of those interrupts (traps at mask 0 cannot come
  from an interrupt handler). A frame arriving more than 100 ms after the
  transmit needs 2 interrupts and any progress since the transmit.
- Only ICMP, UDP, ARP and other non-TCP frames wait for that (peeked with
  `MSG_PEEK` from the datagram socketpair). TCP segments pass after 2 traps
  at mask 0: MacTCP has queued a segment before it transmits it, and an
  early ACK is not lost. This is what cost uploads 30-45 %. Only the head
  frame is classified; `ether_do_interrupt()` then delivers everything
  queued.
- Last resorts: 1 s for strict frames (`MACBOX_NET_GATE_MAX_US`), 200 ms
  for TCP. The sampler line shows `rx gate: waited N, gave up M (frames: S
  strict, T tcp)`.
- `tools/nettest/run.sh` now fails (exit 1) unless the report arrives with
  10/10 ping replies (`MIN_PINGS`), a download of at least 262144 bytes
  (NetTest reads 4 KB at a time, so it overshoots a little) and 262144
  bytes received by Linux; `make-disk.sh` works with an absolute
  `OUTDIR`.

Results with the fast path: docs/integration-round2.md.

## How to test

```
export BUILD_VOLUME=<your volume> JOBS=4
SKIP_KERNEL=1 scripts/build.sh       # macbox with slirp, initramfs
tools/nettest/run.sh out/nettest-run # builds NetTest (Retro68), makes
                                     # OUTDIR/sys-net.dsk, boots, prints results
TRACE=0 tools/nettest/run.sh ...     # without the per-frame trace
tools/nettest/tracetest.sh           # trace decoder under ASan (host clang)
```

`run.sh` exits 0 only if NetTest's report reached Linux (it ends with
`PASS:` or `FAIL:` and a summary: address, DNS, HTTP, `N/10` pings,
throughput). The disk copy is `OUTDIR/sys-net.dsk` (deleted afterwards
unless `KEEP_DISK=1`), and hfsutils' `~/.hcwd` goes to a directory next to
it, so parallel runs with different OUTDIRs do not collide. Knobs (see the
header of `run.sh`): `QEMU_ARGS` (e.g. `-icount shift=7` for a slower CPU),
`GUEST_CMD` (e.g. a CPU hog `nice -n 5 sh -c 'while :; do :; done' &`),
`NET_APPEND` (kernel command line, e.g. `nodhcp` or `MACBOX_NET_TICKS=1`),
`INITRD`, `WAIT_LOOPS`. NetTest pings 10 times, leaves a TCP connection to
Linux port 7781 open, and after the report `run.sh` counts per-thread
wakeups and CPU ticks over 30 s with that idle connection open.

`tools/nettest/make-disk.sh` copies `images/system753.dsk` to
`$DISK` (default `out/net/sys-net.dsk`; the original is never written), adds
NetTest to Startup Items, and here also deletes the root-level `Shutdown
Check` file (see below). On a running system: `kill -USR2 $(pidof macbox)`
puts the frame and receive-gate counters into `/var/log/macbox.log`.

`scripts/qemu-test.py` gained `--at SECS:CMD` (type a shell command on the
serial console at a given time) and `--wait-for TEXT` (keep running until
TEXT appears, at most `--wait-secs`, default 600), because boot times vary
between 60 s and over 290 s on the loaded host. Fixed timings were
unreliable. `--qemu-arg=ARG` (repeatable) passes extra QEMU arguments.

`nodhcp` on the kernel command line makes rcS skip `udhcpc`, to test macbox
starting before (or without) a Linux DHCP lease.

## Side findings

- **"Not shut down properly" dialog.** `images/system753.dsk` has a 0-byte
  `Shutdown Check` file (type `pref`, creator `MACS`) at the volume root.
  The tests boot through a throw-away qcow2 overlay, so the file is never
  removed and the dialog comes up on every boot. On the disk copies with the
  file deleted (`hdel ":Shutdown Check"`), every run reached the desktop
  with no dialog and no `sendkey` (`out/net4` onwards, `out/perf-*`).
- **F-line crashes macbox.** A test-app bug made MacTCP execute garbage
  (`unhandled SIGILL opcode ffce`): the ICMP completion routine was declared
  pascal (callee pops the argument), but MacTCP calls it C-style (the
  parameter block is in A0 and on the stack, and the caller pops it), so
  MacTCP's stack ended 4 bytes off. macbox quit instead of passing
  the F-line exception to Mac OS (vector 0x2C), which would have shown a
  system error. This is a gap in the SIGILL handler, not in networking.
- On these disk copies the idle desktop took 1.4-1.5 % CPU, much less than
  the 70-80 % measured before. I did not look into why.

## Known gaps

- tun/tap is compiled out (`ENABLE_TUNTAP` unset). slirp needs no setup, so
  it is the default.
- slirp is the 2007 qemu 0.9 code: no IPv6, ICMP only to 10.0.2.2 (pings to
  other addresses become UDP echo requests that usually get no answer), one
  NAT per macbox.
- MacTCP's settings live in the disk image. This disk already had Ethernet +
  "Server" (BOOTP), which slirp answers. Other disks need MacTCP (or Open
  Transport TCP/IP) set to Ethernet + Server/DHCP, or manually to
  10.0.2.15 / 255.255.255.0 / gateway 10.0.2.2 / DNS 10.0.2.3.
- The test app's results come from MacTCP's synchronous calls on an
  emulated CPU. Throughput on a real 68030/040 will be different.
- At LC II speed (`-icount shift=7` or `8`) MacTCP's open never completes
  (see "Hardening"); networking on the LC II is therefore unverified, even
  in emulation.
- The receive gate classifies only the frame at the head of the queue: a
  ping reply queued behind a TCP segment is delivered with it, early.
- slirp's TCP retransmit timeout is now realistic (at least 1 s): a frame
  dropped between slirp and the Mac (`rx ... dropped` in the sampler, never
  seen in these runs) costs a second instead of 10 ms.

## Netscape Navigator 2.0 in the Linux Finder demo

Build the guest, then run this from the repository root with your own installer.

```sh
tools/appmacs/run-across-test.sh --interactive --import "$HOME/Downloads/Netscape2.0.hqx"
```

Open Mac > Downloads and double-click the archive. The tested copy was
a classic StuffIt archive with a .hqx extension. Finder identifies the
contents. Open the expanded folder and launch Netscape 2.0 Installer.
Install onto System 7 World. Wait for Navigator to appear in Linux
Finder's Applications folder, quit the installer and shut down that Mac.
Open the Navigator shortcut and follow its first-run prompts.

To test a local page, run these commands in the Linux guest.

```sh
mkdir -p /tmp/web
echo '<h1>Netscape on Apple Linux</h1>' > /tmp/web/index.html
httpd -h /tmp/web -p 127.0.0.1:8080
```

Enter `http://10.0.2.2:8080/` in Navigator. This reaches the Linux guest's
loopback server through the inner slirp network. Then try
`http://example.com/` to exercise DNS and outbound TCP through QEMU.
Both pages rendered in Navigator 2.0 on System 7.5.3 during testing.
These checks cover plain HTTP. Modern HTTPS and JavaScript compatibility
remain untested. Keep the vintage browser away from sensitive accounts.

## Network control panel

Each Linux network interface except loopback has a separate tab named
by type and device, such as Ethernet (eth0) and Ethernet (eth1).
The arrows move between pairs of tabs. The panel shows the Linux
driver name where available and the Ethernet hardware address.
Use the address to distinguish two cards with the same driver.
Refresh scans for devices again. Switching tabs cancels an unconfirmed
lease request and clears an unsubmitted Wi-Fi password.

Only eth0 starts wired DHCP at boot. To request a lease on another
Ethernet adapter, select its tab and confirm Renew DHCP. This may change
the default route and the system-wide DNS settings. Interface names
can change across boots. Other interface types display status even
when they have no IPv4 address.

## The clock

A Mac keeps the date in its clock chip, powered by the PRAM battery. When
that battery has run down the Mac starts in 1904 or 1956, Linux takes that
date, and every HTTPS certificate looks "not yet valid": Expedition, Git
and the installer's download then fail on every secure site.

When a DHCP lease comes (wired, or Wi-Fi through the BlueSCSI board; both
use `/etc/udhcpc.script`), `/usr/sbin/set-clock` checks the year. If it
is before 2026 it asks NTP for the time once, from the servers the DHCP
server names and then `pool.ntp.org`, with BusyBox's `ntpd -q`, for at
most a minute, in the background. The result is one line in
`/run/set-clock.log`. If no server answers, the next lease tries again.

A clock that reads 2026 or later is left alone: it is the user's, and
stepping the realtime clock under a running MacBox disturbs its Time
Manager and any timed test (see [quadra-speed.md](quadra-speed.md)). So
on a Mac whose battery is good nothing changes. `SET_CLOCK_ALWAYS=1 set-clock`
sets it whatever it reads. The clock chip itself is not written: the
next start reads the chip again, and the date is set again then. Set the
date in Mac OS's Date & Time control panel to keep it.

## BlueSCSI v2 Wi-Fi

The Linux driver runs in user space and uses the kernel's SCSI generic
and TAP interfaces. It works with the DaynaPort protocol in the local
BlueSCSI firmware checkout at 14cf3498. The implementation uses
`lib/SCSI2SD/src/firmware/network.h` and `network.c` for the Wi-Fi and
frame formats, and `src/BlueSCSI_config.h` for the default inquiry fields.

### Set up the board

Use a Wi-Fi capable board with networking firmware. On the BlueSCSI SD
card, configure a network target at an unused SCSI ID. For example, an
empty file named `NE4.hda` selects ID 4. Check for conflicts with the
host and other targets first. Leave the default Dayna vendor and
SCSI/Link product strings in place. Power up with the card installed.

During Linux boot `S15bluescsi` starts a background probe. The driver
checks for SCSI processor devices (type 3), matches the inquiry identity,
requires a valid Wi-Fi INFO response and reads the Ethernet MAC. It
assigns the first target reporting an SSID to `bswifi0` and creates
additional interfaces through `bswifi7`. Each has its own TAP queue,
control socket and worker. If no target reports an SSID, probe order
determines the first interface. The Network panel shows the SCSI ID.
Use distinct MAC addresses on separate boards. Targets with identical
MAC addresses are treated as aliases to avoid competing for a single
firmware packet queue.

Configure WiFiSSID and WiFiPassword
on the board as described in the [BlueSCSI instructions](https://bluescsi.com/docs/WiFi-DaynaPORT).
Linux reuses this connection without a scan, a manual join or access to
the INI file. Check `/var/log/bluescsi-wifi.log` for the selected device
and DHCP decision. The Wi-Fi tab shows the address when assigned.
See [Remote Access](remote-access.md) for SSH and screen sharing. Ordinary disk and CD
targets are skipped. The AmigaNET variant and custom inquiry identities
are outside this driver. The adapter needs a single network owner. Use
MacBox's normal slirp connection for Mac applications.

### Join from Linux

1. Open Apple menu > Control Panels > Network > Wi-Fi (bswifi0).
   A missing adapter displays troubleshooting information.
2. Click Scan. Pick a network or enter an SSID manually. More shows the
   second page when the firmware returns more than five entries.
3. Enter the password and click Join. Use an empty password for an open
   network. Tab switches fields. Escape clears the password. The panel
   supports typed ASCII, SSIDs of up to 32 bytes and passphrases of
   8–63 bytes. The firmware selects the security mode.
4. Check the current network, signal and channel. Click TCP/IP in the Wi-Fi tab to
   check the IPv4 lease. Click Networks to return to the network list.

Scanning and joining require a desktop administrator or root. The CLI
prompts for the password separately. Run these from a Linux terminal.

```sh
doas bluescsi-wifi status
doas bluescsi-wifi scan
doas bluescsi-wifi -i bswifi1 status
doas bluescsi-wifi join 'Network name'
ifconfig bswifi0
```

The April 2026 firmware leaves the access-point address zeroed. An SSID
is enough to attempt DHCP. Check the IPv4 address and test connectivity
separately. The scan reports password requirements. The INFO response
alone cannot distinguish open and protected networks.

Automatic DHCP runs one adapter at a time, skips when eth0 or any
BlueSCSI adapter already has IPv4 and retries after failure. With more
than one adapter, `bswifi0` asks first: a spare does not ask until
`bswifi0` has been without an address for 45 seconds, at boot and after
`bswifi0` loses its link. A spare that joins its network sooner can no
longer take the address and default route meant for `bswifi0`. `bswifi0`
is the first adapter found, or the first one already associated when
the daemon starts. The
`nodhcp` option disables it. Manual Renew DHCP can change routing and DNS.

**Save password** is off by default. When checked, a manually entered
password replaces the one saved for that SCSI host, channel, ID and LUN
once firmware reports the requested SSID. This does not verify the lease.
Use saved reconnects to that network and Forget deletes the file. The
driver tries a saved profile if the board reports no SSID after 12 seconds.
Profiles are plaintext in root-only files in `/etc/bluescsi-wifi/`. Anyone
with offline disk access can read them. Forget a profile before moving a
different adapter to the same SCSI address. The driver never copies the
board's INI credentials or changes its INI file.

### Idle polling

The firmware has no interrupt, so the driver asks each adapter for
received frames with a SCSI READ. On a Quadra 610 every one of those
commands is estimated to take about 9 ms from whatever is running
([measurements](quadra-speed.md#what-takes-time-from-a-computing-process)).
The driver therefore reads as seldom as traffic allows.

* A frame sent, or a frame received for this adapter's own address,
  starts reading every 20 ms. A received one is followed by another read
  at once.
* Without either, the interval grows to 250 ms in about two seconds.
  The first packet to arrive after a silence waits up to that long.
  Every other silent interval of 100 ms or more is 16 ms shorter.
* Broadcast and multicast frames are passed on but do not restart fast
  reading. Four or more in one reply, or a reply that reached the
  firmware's 3048-byte limit, halve the interval.
* The board's queue has 20 slots and holds 19 frames. The 20th frame
  empties it, so a read returns the count modulo 20 and cannot show
  that frames were lost. The driver therefore never waits longer than
  the time in which 8 frames would arrive at the rate of the last read.
  One to three frames after an interval of more than 100 ms may be the
  remainder of a full queue: the driver reads again 40 ms later, at
  most once in two seconds, to see the true rate. On a quiet LAN that
  adds up to one read every two seconds.
* What remains: 20 or more frames that arrive within one idle interval
  are lost whole, frames for this adapter among them, and so are up to
  100 frames at the start of steady broadcast traffic of 77 frames a
  second or more.
* A spare adapter (`bswifi1` and up) whose interface has no IPv4
  address is read once a second while `eth0` or another interface has
  one. It still answers a frame for its own address at once and returns
  to the normal rate within about four seconds when the other interface
  loses its address. Its broadcast frames are dropped by the board when
  20 or more arrive in a second. `bswifi0` is never read at this rate,
  so it stays ready for its own lease whatever the spares do.

Set these in the daemon's environment, in `/etc/init.d/S15bluescsi` or
when starting it by hand.

| Variable | Effect |
|---|---|
| `BLUESCSI_WIFI_IDLE_MS=N` | Longest idle interval, 20 to 2000 ms (default 250) |
| `BLUESCSI_WIFI_STANDBY_MS=N` | Interval for a spare adapter without an address, up to 10000 ms (default 1000); 0 treats it like any other |
| `BLUESCSI_WIFI_QUIET_MS=N` | Longest idle interval while a Mac is the active window (desk's quiet hint, below), up to 5000 ms (default 1000); 0 ignores the hint |
| `BLUESCSI_WIFI_QUIET_STANDBY_MS=N` | Interval for a spare on standby under the quiet hint, 1000 to 60000 ms (default 10000); above 5000 its status is read as seldom; 5000 gives the first version of the hint (status every 3 s) |
| `BLUESCSI_WIFI_QUIET_RAMP=N` | Under the quiet hint while its Mac is busy, each read without news multiplies the idle interval by N percent, 101 to 400; 0, the default until it is measured on the Quadra, keeps the 10 and 25 ms steps; 150 is the factor to try (the quiet ramp, below) |
| `BLUESCSI_WIFI_QUIET_RAMP_ANY=1` | The quiet ramp under the hint alone, whether the Mac is busy or not |
| `BLUESCSI_WIFI_FAST_POLL=1` | The earlier polling: 100 ms at most, every received frame restarts 20 ms reading and is followed by a second read, no standby |

On a IIcx (`COPLAND_CLASS=iicx` in `/run/copland/macbox.env`, written by
`S05machine`) `S15bluescsi` sets `BLUESCSI_WIFI_IDLE_MS=1000` unless the
variable is already set. The 16 MHz 68030 drives every byte of a SCSI
command on the NCR 5380 itself, so each idle read costs it more than it
costs a Quadra. At 1000 ms an idle adapter is read about once a second
instead of four times, and the first packet after a silence waits up to
one second. Traffic for the adapter still brings the 20 ms reading back
at once, and the 8-frame rule above still shortens the wait under
broadcast traffic. The driver accepts 20 to 2000; any other value, or
one that is not a number, means the default of 250.

While a Mac is the active window, or runs with only the desktop in
front, desk keeps the file `/run/desk/quiet` (docs/quadra-speed.md,
"Quiet host"). The driver looks for it every 3 seconds. While it is
there an idle adapter is read at most once a second, and a spare on
standby (no address while another interface has one) is all but
parked: one read and one status command every 10 seconds instead of a
read a second and a status every 3 seconds. Nothing reads a spare's
frames, and with two adapters on the Quadra 610 the spare was about
half of the polling. A spare notices that the hint went, or that it is
needed (bswifi0 lost its address), at its next status read, up to 10
seconds later. A frame for this
adapter, a frame sent and a backlog still make it fast at once, so a
ping or the first keystroke of an SSH session waits up to one second.
Broadcast traffic of about 60 frames a second or more that starts in a
quiet second can lose up to 500 broadcast frames, once, before the rate
rule catches up (100 without the hint). When the Mac is no longer in
front the normal ceiling applies at the next check.

The quiet ramp. Every frame for this adapter or sent starts idle
reading again at 20 ms, and without the ramp the interval climbs 10 ms a
read to 100 ms and 25 ms a read after that: 44 reads and about 20 s
before it reaches the quiet ceiling of 1 s. On the Quadra 610 the RFB
connection that presses Return to start a Speedometer test is such a
frame, and about 15 of those reads, each a SCSI command, fell inside the
5 s test. desk keeps a second file, `/run/desk/busy`, while the quiet
hint is shown and a Mac says it computes (DESK_BUSY: no idle point for
500 ms). With the ramp turned on (it is off by default until an A/B on
the Quadra shows it pays) and both files there, the interval grows by
half a read instead: 30, 45, 67, 100, 150 ... 757 ms, 1 s after 10 reads and about
2.3 s (in a simulated 5 s after a frame, 12 reads against 23). In a
real CPU test the busy file comes only 0.5 s after the Return and goes
at each of Speedometer's idle points (every 1 to 2 s), so the host test
counts 16 or 17 reads, not 12. The driver
looks for `/run/desk/busy` before each read, as for the input hint. A
frame for this adapter, one sent, a backlog and the rate rule shorten
the interval as before, and no window is longer than the ceiling. The
cost is that a frame arriving 2 to 20 s after the last one can wait up
to 1 s where it would have waited less, and broadcast chatter that
starts then can lose a little more before the rate rule sees it (the
host test's worst case over 3838 starts and rates: 460 frames once,
against 400 with the linear climb and the 500 already allowed from the
ceiling). For an A/B without a restart, `/etc/bluescsi-wifi-quiet-ramp`
overrides both settings, looked at with the status (every 3 s): a
percent, `0` for the linear climb or 101 to 400, optionally followed by
`any` (the hint alone, busy or not); removing it goes back to the
settings. Each time the file changes the log has a line such as
`bswifi0 quiet ramp x1.50 while busy (/etc/bluescsi-wifi-quiet-ramp);
reads 5120, under the hint 3011, ramped 402, busy changes 96`, counts
since the worker started, so the difference between two such lines says
how many reads a run made and how many were ramped. The first 40
busy changes are also logged one by one (`quiet ramp on (the Mac is
busy)`, `paused`).

desk's input hint, `/run/desk/input`, has the same effect on idle reads
while someone types or moves the mouse, and for 2 s after
([desktop](desktop.md#input-hint)). The driver looks for it before each
read, since a burst of input is shorter than the 3 s between status
reads. A spare on standby is read every 10 s meanwhile; its status is
still read every 3 s. On an NCR 5380 Mac (IIcx, Duo) each
read is a SCSI command driven by the CPU, and fewer reads leave the
processor and the bus to the desktop while it follows the pointer.
`BLUESCSI_WIFI_QUIET_MS=0` ignores both hints.

`tools/speed/wifi-poll-test.c` checks the policy on the build host, and
`tools/nettest/bluescsi-test.py` passes with it in QEMU against the mock
adapter (29 checks, among them the ARP round trip and DHCP after
Ethernet loses its address). The new polling has not yet run against a
board.

### Testing and diagnostics

If Scan fails, try typing the SSID and clicking Join directly. The driver
can follow a scan already running on the adapter. It retries transient
status and result errors and allows 30 seconds for completion. If it
still fails, record the exact panel message and the corresponding
BlueSCSI line from `/var/log/bluescsi-wifi.log`. A declined scan means
the board returned a rejection. A timeout means completion was never
confirmed. Invalid results indicate a malformed or incomplete list.
Leave passwords and network names out of reports.

Check `/var/log/bluescsi-wifi.log`, `/sys/class/scsi_generic/sg*/device/type`
and `/dev/net/tun` if the button is missing. For a foreground probe when
the service is stopped, run `doas bluescsi-wifi run --no-dhcp`.

After building the guest, run `python3 tools/nettest/bluescsi-test.py`
from the repository root. The disposable QEMU guest runs the production
driver with simulated device discovery and SG_IO responses. TAP, the
desktop, CLI and Linux network stack run in the guest. The test target
is never included in the shipped filesystem. Physical SCSI timing,
radio association and DHCP on a real access point require a hardware test.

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
only routes IP and ARP; AppleTalk frames would be dropped), the TCP/IP
control-panel GUI, `redir`, real hardware, and the start-up path where
Linux has no `/etc/resolv.conf` yet (the code retries every 5 s, but in
every run DHCP had finished before macbox opened the network).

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
  wakeups in 31 s on an idle desktop. With TCP connections open, slirp's
  own 5 ms timer (Basilisk's tuning) still applies.
- **No DNS at start.** `slirp_init` failed (and Ethernet stayed off) when
  `/etc/resolv.conf` did not exist yet. rcS runs DHCP in the background, so
  that is a real race at boot. Now slirp starts anyway and
  `slirp_update_dns()` retries every 5 s.
- **Minimum rx turnaround (fixes MacTCP ping).** slirp answers the instant
  the Mac sends: the Mac thread's `send()` wakes the slirp thread, which
  wakes the receive thread, which raises the interrupt, all before the Mac
  thread runs again. The reply was delivered when the .ENET write call
  returned, before MacTCP had queued its request, and MacTCP dropped it:
  every `ipctlEchoICMP` timed out after 5 s although a correct reply (same
  id/seq, valid checksums) reached MacTCP's IP handler. A 30 ms delay made it
  work (that confirmed the race). The fix: the receive thread does not raise
  the interrupt sooner than 2 ms after the Mac's last transmit
  (`MACBOX_NET_TURNAROUND_US` overrides). Real Ethernet is never that fast
  anyway. It costs at most 2 ms per round trip.
- **Diagnostics.** Frame counters (`ether: tx/rx frames, bytes, dropped,
  no handler, irqs`) in the SIGUSR2 sampler. A log line for each protocol
  handler the Mac attaches. `MACBOX_NET_TRACE=1` in macbox's environment
  (put it on the kernel command line; init passes it on) logs one line per
  frame: ARP, IP addresses, TCP/UDP ports, ICMP type/id/seq and checksum
  check.

macbox side: `macbox/basilisk/net_macbox.cpp` (`Set_pthread_attr`, the
sampler line), three lines in the sampler in `main_macbox.cpp`, five
`HAVE_*` defines in `config.h` (`HAVE_SLIRP`, `HAVE_POLL`,
`HAVE_SYS_POLL_H`, `HAVE_PTHREAD_CANCEL`, `HAVE_PTHREAD_TESTCANCEL`) and
the Makefile. slirp's own settings (`HAVE_STRING_H` ... ) are only in the
Makefile's `SLIRP_DEFS` and do not reach the C++ code. Endianness: slirp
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

## How to test

```
export BUILD_VOLUME=<your volume> JOBS=4
SKIP_KERNEL=1 scripts/build.sh       # macbox with slirp, initramfs
tools/nettest/run.sh out/nettest-run # builds NetTest (Retro68), makes
                                     # out/net/sys-net.dsk, boots, prints results
TRACE=0 tools/nettest/run.sh ...     # without the per-frame trace
```

`tools/nettest/make-disk.sh` copies `images/system753.dsk` to
`out/net/sys-net.dsk` (the original is never written), adds NetTest to
Startup Items, and here also deletes the root-level `Shutdown Check` file
(see below). On a running system: `kill -USR2 $(pidof macbox)` puts the
frame counters into `/var/log/macbox.log`.

`scripts/qemu-test.py` gained `--at SECS:CMD` (type a shell command on the
serial console at a given time) and `--wait-for TEXT` (keep running until
TEXT appears), because boot times vary between 60 s and over 290 s on the
loaded host. Fixed timings were unreliable.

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

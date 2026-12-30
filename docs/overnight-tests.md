# Overnight tests on real Macs

`copland-overnight` runs a fixed list of tests on a Mac without anyone
watching. Each Mac keeps its results on its own disk and can also send
them to a listener on another computer. It is built for the
[universal image](universal-image.md) on the Quadra 610, the IIcx and the
PowerBook Duo 230. It works on any Copland disk that has the files.

Status 2026-12-21: checked in QEMU q800 and in Snow as a 16 MB SE/30
(results below). It has not run on a real Mac yet. Emulator timings say
nothing about a real 68k Mac.

## Owner's runbook

1. On the computer that collects results (optional):
   ```sh
   python3 tools/overnight/listen.py --bind <its LAN address>
   ```
   Files arrive in `out/overnight/<card>/<run>/`. Every minute the listener
   prints how long ago each card last sent a heartbeat. Anything over
   5 minutes is marked `STALE`.
2. Write a configuration, for example `overnight.conf`:
   ```
   hours=9                 # stop this many hours after boot
   stop_at=07:00           # or at this time, if the Mac's clock is set (year >= 2026)
   push=192.168.1.20:8765  # the listener; leave it out to keep results on the disk only
   soak_period=300         # seconds per soak cycle
   reboot_cycles=0         # restart after the first tests, this many times (Quadra, IIcx)
   tests=identity,boot,desk,ssh,apps,pair,idle,sound,wifi,soak
   ```
   Other keys:
   - `soak_cycles=N` ends the soak after N cycles.
   - `app=NAME` sets the app Mac profile to use (default `SimpleText`).
   - `reboot_duo=yes` allows reboot cycles on a Duo. Do not set it on the
     first night: restart on a Duo goes through the PMU and has no
     fallback.
   - `fpu_less_apps=auto|yes|no` decides whether Macs start on a Mac
     without an FPU (the Duo 230, docked in its MiniDock or not). `auto`,
     the default, starts them only if the macbox binary has the
     `MACBOX_FPU` setting of branch macbox/no-fpu-host, which tells Mac
     OS there is no FPU. Otherwise the app tests and soak launches report
     SKIP "no FPU, and this MacBox cannot hide the FPU from Mac OS".
     `yes` starts them anyway (a Mac may then loop at 100% CPU on F-line
     traps, [duo-230.md](duo-230.md), "FPU"); `no` never does.
3. Build the cards:
   ```sh
   scripts/make-universal.sh --stamp 3 --overnight overnight.conf \
       --remote-key ~/.ssh/copland_quadra_test.pub
   ```
   The image's `mac` has no password, and the desktop asks for one at the
   first boot before anything runs as `mac` (docs/accounts.md, "First
   password"); the tests would wait for the desktop until then. Give the
   cards one when they are made, as an SHA-256 crypt hash:
   `MAC_PASSWORD_HASH="$(docker run --rm -it apple-linux-build openssl passwd -5 | tr -d '\r')" scripts/make-universal.sh ...`
   (OpenSSL's `passwd -5`; macOS's LibreSSL lacks it; make-universal.sh
   passes the variable on to make-hda.sh), or set it at each Mac's screen
   on the first boot.
   For the first Duo night, also see [duo-230.md](duo-230.md). Keep a
   second Duo card built from a kernel without `CONFIG_ADB_PMU`. Then a
   hang in the PMU can be told apart from other failures.
4. Copy each card's image to its SD card ([universal-image.md](universal-image.md)),
   boot the Macs and leave them. The tests start about a minute after
   the desktop appears. The serial port shows one line per test.
5. To stop early, run `doas copland-overnight --stop` on the Mac (SSH or
   Terminal), or `doas touch /var/lib/copland-test/stop`. The current test
   finishes first.
6. In the morning:
   - With a listener, everything is in `out/overnight/` already.
   - Over SSH, results are readable by `mac` without doas:
     `ssh mac@<host> tar -C /var/lib/copland-test -cf - . > card-a.tar`
     (Dropbear here has no scp).
   - With no network, take the SD card out and run
     `tools/overnight/extract.sh HD00_512.hda`.

The harness starts only if all of these hold:
- `/etc/copland/overnight.conf` exists;
- the file belongs to root and has mode 0600 or 0644;
- the kernel command line is the one recorded for the disk.

`make-universal.sh --overnight` installs the file. Default images do not
have it.

## Results

Results go in `/var/lib/copland-test/<card>/<NNN>-<class>/`. `NNN` is a
boot counter kept in `/var/lib/copland-test/bootseq`, because the Duo's
clock may read 1970. The folders belong to `root:admin` and have mode
2750.

| File | Contents |
|---|---|
| `summary.txt` | totals, every FAIL, the soak count, the stop line. Rewritten (and pushed) after every test, so a hang still leaves one. |
| `steps.tsv` | `uptime  test  PASS/FAIL/SKIP  detail`, one line per test |
| `machine.txt` | S05machine's record, command line, `uname`, build id, checksums of desk and macbox, `/proc/hardware`, `/proc/cpuinfo`, SCSI devices, interfaces, memory |
| `boot.tsv` | seconds after boot: `/init` started, S05 done, desk socket, harness start, SSH listening |
| `soak.tsv` | one line per soak cycle (see T8) |
| `idle.txt`, `sound.txt`, `wifi.txt` | raw output of T5 to T7 |
| `app-cold.log`, `app-warm.log` | macbox-app's logs from T4 |
| `dmesg-boot.txt`, `dmesg-new-h<N>.txt`, `dmesg-final.txt` | the kernel log at the start, new lines each hour, and at the end |
| `heartbeat` | uptime and last step, memory, load; rewritten every 60 s |
| `previous.txt` | written if the previous run of this card has no `STOPPED` line, meaning a hang or a power cut |
| `STOPPED` | why the run ended: deadline, stop file, all tests done, signal, or reboot cycle |

After every file write the harness runs `sync`. If less than 20 MB is free
on the root, it stops writing results but keeps the heartbeat going.

The root is ext2, which has no journal, and the harness writes to it all
night. After a power cut, `/init` runs `e2fsck -p`. If that cannot repair
the root, the root stays read-only (see `rootfs/init`). The harness then
writes to `/run/copland-test` in RAM, records a `rootfs` FAIL, and goes on.
Results then arrive only by push or SSH. Someone must run
`e2fsck /dev/sda5` on the console before the card can record to disk
again.

## Tests

The tests run in this order. Each has its own time limit. A failure is
recorded and the next test runs.

| | Test | PASS when | Notes |
|---|---|---|---|
| T0 | `identity` | always | writes `machine.txt`. Its line names the model, MemTotal, FPU and screen (`640x480x16 Generic_NuBus`); `summary.txt` repeats them. |
| T1 | `boot` | always | Linux time only. Mac OS and Penguin are not visible from Linux. |
| T2 | `desk` | the desk socket exists within 180 s and desk's pid is the same 30 s later | saves `deskstat`, or desk.log on a failure |
| T3 | `ssh` | something listens on port 22 within 15 min and answers with an `SSH-2.0` banner | SKIP without dropbear. It sets `oom_score_adj=-1000` for dropbear and for itself. |
| T4 | `app_cold`, `app_warm` | SimpleText in a desktop window reaches a snapshot or idle point (cold, 20 min), then, after a stop, `restore: first idle` (10 min). A Mac that ends first is a FAIL. | On a 68030 the first run makes that CPU's own snapshot. SKIP without the desktop, the ROM, the profile, enough memory (the launchers' own rule, [low-ram.md](low-ram.md): MemAvailable plus half the free swap must cover the Mac and the tier's reserve), or an FPU (see `fpu_less_apps`). Open dialog: SKIP for now. |
| T4b | `app_pair` | with the warm SimpleText still running, a second one reaches `restore: first idle` (15 min), both still run 60 s later, no OOM kill, and desk and dropbear keep their pids | SKIP where only one Mac may run (`COPLAND_MACS_MAX=1`), without memory for a clone, or when macbox-app refuses it. The detail has MemAvailable and the swap in use. Test name `pair`. |
| | `speedometer` | never; SKIP | only if root owns `/etc/macbox/apps/Speedometer` and the owner's own copy is on the card. It launches it for 5 min and saves the log. A person reads the score. |
| T5 | `idle` | always | `/proc/stat` shares over 20 s with nothing running, then with SimpleText in the background. The IIcx's timer cost shows as system and irq time. It runs `steal-probe.sh -n` if installed (measure only). |
| T6 | `sound` | the starved and late tick counters do not rise | Quadra only (`/dev/quadra-pcm`). It plays a 10 s tone from `tonegen`, then another during a SimpleText launch. Without #67's counters: SKIP, "no counters". This is no substitute for listening. |
| T7 | `wifi` | an interface has an address | ping to the gateway; DaynaPORT lines from dmesg and the daemon log. With a listener, receive (2 MB) and send (1 MB) in KB/s. On the IIcx and the Duo this tests patch 0110. |
| T8 | `soak` | the loop ends without 5 failures in a row | see below |
| T9 | `stop` | always | final dmesg, the `STOPPED` line, a last push. The Mac stays on, idle and reachable. |

T8 repeats this cycle every `soak_period` seconds:
- Start SimpleText from its snapshot, wait for the idle point, leave it
  for 30 s, then stop it.
- Every sixth cycle, if memory allows and the machine has a Bluebox
  (`COPLAND_CONSOLE_RAM` is not 0), run the Bluebox for 60 s.
- On a machine that can start no Mac (too little memory, as on the 12 MB
  Duo, or no FPU), the cycle soaks the idle desktop instead. It passes
  while desk runs and no new kernel line matches the list below, and
  fails otherwise. The step then reads "N cycles, desktop only (no Mac:
  reason)". Before this, such cycles were SKIP and the step still said
  PASS without checking anything (found in Snow at 12 MB).
- On a machine that did start a Mac in this run (T4 or an earlier
  cycle), a cycle that can no longer start one fails with "no Mac
  possible any more (reason)": of the checks, only free memory changes
  during a run, so that is memory being lost. Before, such a cycle
  counted as a desktop-only PASS on the IIcx too.

Each cycle writes one line to `soak.tsv`:
- launch time;
- MemAvailable and Slab;
- desk's resident size and pid (a changed pid means desk restarted);
- dropbear's pid;
- the count of OOM kills;
- the load average;
- the number of new kernel lines that match
  `Oops|BUG|WARNING|bad page|segfault|SCSI error/timeout/reset|Dayna|I/O error|oom`.

After five failed cycles in a row the harness stops starting Macs. It
keeps the heartbeat going until the stop time.

### Waiting costs no forks

On the IIcx a fork and exec costs about 100-120 ms of CPU, so the harness
must not fork while it only waits. Its loops use the shell's builtins:
`read` for `/proc/uptime`, `/proc/net/tcp` and `/proc/meminfo`, a glob for
the pid files, and a `read -t` on a FIFO that nobody writes for a pause
(BusyBox's `sleep` is no builtin). A launch's log is followed on a file
descriptor, a line at a time as it grows, instead of a `grep` of the
whole file every second. Time limits count elapsed time, not passes, so
"within 1200 s" is 1200 s on a slow Mac too. The logs are polled every
second, every 2 s on a 68030 or a small memory tier; the soak looks at
the stop file every 10 s while it waits out its period, every 30 s there.
The heartbeat forks only `mv` and `sync` once a minute. Macbox-app's
indexer pause (`index_resume_after` in `macbox-mem.sh`) waits the same
way. `tools/overnight/test-polling.sh` checks all of this under BusyBox.

With `reboot_cycles=N` the harness restarts the Mac after T7, if no test
has failed, up to N times. The boot counter keeps the runs apart. The soak
runs on the last boot only.

## What it never does

- It never changes network settings, Remote Access, `authorized_keys` or
  the firewall.
- It never kills dropbear or the session's desk. It never starts an SSH
  server itself. Since main's #70 (merged into this branch at d6ddb79),
  `remote-ssh-watch` starts dropbear when desk does not; the owner cards
  of 2026-12-21 (d42b93a) predate it, so on them no desk means no SSH.
- It never pauses Wi-Fi, never runs two benchmarks at once, and never
  powers the Mac off.
- It never restarts a Duo unless `reboot_duo=yes`.
- It writes only to `/var/lib/copland-test`, `/tmp`, and the logs and
  snapshot caches of the tools it runs.

No watchdog is built into the kernel, so software cannot catch a kernel
hang. Two things show one: the heartbeat's age on the listener, and the
`previous.txt` line on the next boot.

## Checking it in QEMU

```sh
scripts/make-universal.sh --cards q --overnight CONF --remote-key KEY.pub --out out/universal-image/qemu
python3 tools/overnight/qemu-check.py out/universal-image/qemu/card-q/HD00_512.hda --key KEY
```

The QEMU check does the following:
- boots the card on QEMU q800 with its own command line;
- runs the listener;
- waits for the `STOPPED` line;
- lists every failed step;
- logs in over SSH and reads the results as `mac`.

`--kill-first SECS` cuts the power on the first boot and checks that the
second boot reports it. QEMU's "Quadra 800" is class `other`.
`tools/overnight/test-s05.sh` covers the three real classes.

QEMU q800 results of 2026-12-21, at 128 MB:
- **Clean run.** All tests reached a result: 10 PASS and 2 SKIP. The SKIPs
  were the Open dialog check, and sound, because desk holds
  `/dev/quadra-pcm`. The two soak cycles passed, and the run stopped
  cleanly 235 s after boot. The pushes arrived, and SSH as `mac` read the
  results without doas.
- **Power cut 60 s into a run.** The next boot's `e2fsck -p` repaired the
  root and restarted. The run after that reported the unclean end in
  `previous.txt` and passed again.
- **First version's bugs.** Earlier runs found two problems, both fixed:
  - Opening `/dev/ttyS0` blocked the harness. It waits for a carrier, so
    the harness now writes its progress lines to the kernel log.
  - desk holds `/dev/quadra-pcm`, so the sound test now reports SKIP
    instead of a false result.

Later runs on the same day (builds 7e52644 and 747e462, the same results on each): two boots of one card, 10 of
10 checks, including "provisioned once, same host key" and summary.txt
pushed after every test; and a `--no-net` run whose results were read
off the disk with `extract.sh` (5 of 5). See
[universal-image.md](universal-image.md), "Checked in emulators", for
these and for the Snow SE/30 runs, which found the two harness bugs fixed
on this branch: `summary.txt` was written only at the stop, and a Mac that
quit counted as an `app_cold` PASS.

QEMU only checks the scripts. It shows nothing about timings, Wi-Fi, or a
68030.

`--ram MB` and `--depth 1|2|4|8|24` match a Mac's RAM and screen depth
(q800's DAFB has no 16-bit mode), and `--shots SECS` saves a PNG
screenshot every SECS seconds. Runs of 2026-12-21 at the owner's sizes
(12 MB, and 20 MB at 24 bits) and the Snow SE/30 run with macbox's quit
fix (9 PASS, 0 FAIL, SimpleText snapshot and restore on a 68030) are in
[universal-image.md](universal-image.md), "Checked in emulators".

**Without Wi-Fi** the harness runs to its stop and keeps everything on
the card: `wifi` reports SKIP "no network interface" on a Mac with no
network device (Snow's SE/30, and the IIcx or Duo with a plain Pico
BlueSCSI) or FAIL "no DHCP lease" on a Mac whose own Ethernet has no
network (QEMU, the Quadra). Each failed push is one line in `push.log`
and costs at most 20 s.

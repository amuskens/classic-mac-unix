# Background wakes while a Mac computes

On a 16 MHz 68030 (Snow's SE/30 model) every periodic wake of a helper
thread costs the Mac in front about 0.25-0.4% of its time: the thread's own
`poll` or `select`, its clock reads, and two context switches in and out of
the Mac thread. That is about +0.001 on Speedometer's CPU score for each
wake a second. This page lists the wakes left while a busy Mac runs in
front, what removes them and how to turn each change off. The figures for
the scheduler tick itself are in [performance-030.md](performance-030.md)
and [sched-overhead.md](sched-overhead.md).

## The wake audit

From Snow profiles (20,000-cycle sampling) and snowdrive's event counts of
a Mac running Speedometer's CPU test, visible, in round 5 (December 2026):

| thread | before | cause | change |
|---|---|---|---|
| macbox input thread (`desk_input_func`, video_desk.cpp) | 2 wakes/s (the quiet scan, 500 ms) | the tick watchdog, `CrashPoll()` (restart keys, error box, hang box) and the Mac's clipboard | after 5 s with nothing from desk, 2 s, bounded by `CrashQuietMs()` |
| slirp (`slirp_receive_func`, ether_unix.cpp) | 1/s (`pselect6`) | "nothing pending: wake once a second" for the DNS retry | no timeout when slirp has no timer and the DNS server is known; without one, a retry every 30 s or when the Mac sends a frame |
| Remote Toolbox server (`server_func`, rtb_macbox.cpp) | 1/s (`poll(..., 1000)`) | request and client time-outs | no timeout when there is no client and no request |
| deskfinder (finder.c) | idle checks every 6 s under desk's quiet hint, about 11 ms each | new files, volumes and applications | every 30 s, and at once when the hint goes |
| macbox-tick | 1/s | the Mac's 1 Hz interrupt | not changed here (main_macbox.cpp) |
| desk, deskfinder | 7-20 `get_thread_area` a second each | glibc's TLS reads on m68k are a system call | not changed here: needs macbox's fast_tp in desk (a later change) |
| kworker, ksoftirqd | 0.1-0.2/s | `vmstat_update`, writeback, slab freeing | none needed |

## The changes

**Input thread.** The quiet scan (since #134) runs the passive checks every
500 ms once nothing has come from desk for 60 ticks. After 300 ticks (5 s)
it now sleeps up to 2 s. `CrashQuietMs()` in crash_macbox.cpp shortens the
sleep so that nothing in `CrashPoll()` waits for it:

- restart keys held: until `RESTART_HOLD_MS` after they went down;
- a system error box or the "not responding" box up: 100 ms;
- the Mac made no progress since the last check: until the hang watchdog's
  deadline (`MACBOX_HANG_SECS`).

Any message from desk (a key, the mouse, a focus change, the clipboard)
wakes the poll at once and restores 100 ms, as before. What does get later:

- the tick watchdog's first look at a tick thread that stalls in such a
  quiet spell: up to 2 s after the stall instead of 0.5 s (the kick follows
  500 ms after that look, as before);
- a hang box for a Mac that stops making progress just after a check: up to
  2 s later than `MACBOX_HANG_SECS` (0.5 s before);
- the Mac's clipboard reaching Linux without any input from desk (a Mac
  program copying by itself): up to 2 s instead of 0.5 s. A copy made with
  the keyboard or the mouse, and every focus change, still goes at once.

**Shape scan of an app Mac that computes.** An app Mac with windows in
front scans its window shapes every 35 ms. Once desk has been told it is
busy (`DESK_BUSY`) and nothing has come from desk for 0.7 s, the scan
used to slow to 100 ms; it now waits 500 ms (`MACBOX_SCAN_COMPUTING_MS`),
under the quiet scan's rules: only while the Mac's ticks run (a stalled
tick count gets its 100 ms checks for the tick watchdog), and never
longer than `CrashQuietMs()` allows. The Window Manager calls the Mac
makes still publish their shapes from the Mac thread (`DeskWmEnd`), at
once. A wake pipe ends the wait early when the Mac reaches an idle point
again (`DeskIdleAgain`: back to 35 ms at once) and when macbox stops
(`DeskVideoExit`), so quitting is not delayed. What gets later while the
Mac computes: a window that changes without a Window Manager call shows
up to 500 ms late, the Mac's clipboard reaches desk up to 500 ms late,
and the tick watchdog's first look at a stall up to 0.5 s later. The
input thread logs the interval at start and, at the end, how many long
waits it made and how many early wakes it had. A Mac stopped with a
signal never logs that end line, so each busy stretch (`DESK_BUSY`) of a
second or more also gets a line when it ends (`window shape scan: busy
5.2 s, 12 scans, 9 computing, 9 long`): with 100 ms the long count is 0.
`tools/desktop/scan-computing-test.py` checks in QEMU that the Bluebox and
an app Mac's document window follow a drag and that the app Mac quits
cleanly, with `--scan-ms` or `--switch-file` for the other settings.

**slirp.** `slirp_select_fill()` returns -1 only when slirp has no timer to
run: no TCP socket, no IP fragment and no UDP socket that expires. Every
event then arrives through a descriptor (a frame from the Mac, the
AppleTalk tap, a socket), so the select needs no timeout. Until the host's
DNS server is known (and a Mac with no network never has one: Snow's SE/30
has none) the thread looks for one every 30 s instead of every 5 s, and at
once, at most every 2 s, when the Mac sends a frame, which is when the Mac
wants a name looked up; it sleeps in between instead of waking every
second.

**Remote Toolbox.** With no client connected and no request queued or on
the Mac, nothing in the server loop has a time-out to check. It now polls
without a timeout then. Every new client (the listening socket) and every
request (the wake pipe, which `RtbQueueOpenDocs` and the clipboard sync now
write too) wakes it at once.

**Finder.** Under desk's quiet hint (`/run/desk/quiet`, a Mac active) the
idle checks ran every 6 s. The Finder now also watches `/run/desk` with
inotify (on the descriptor of its search-index watch), so it learns when the
hint is removed and runs the checks at once, instead of at its next event.
With that the interval is 30 s. Without the watch (no inotify) it stays 6 s.

## Switches

| switch | default | effect |
|---|---|---|
| `MACBOX_QUIET_SCAN_MS=500` | 2000 | the input thread's longest quiet sleep (500-5000) |
| `MACBOX_SLIRP_IDLE_WAKE=1` | off | slirp wakes once a second with nothing pending and retries DNS every 5 s |
| `MACBOX_RTB_IDLE_WAKE=1` | off | the Remote Toolbox server wakes once a second |
| `/etc/macbox/no-quiet-wakes` | absent | all three above, as before December 2026 |
| `DESK_FINDER_QUIET_MS=6000` | 30000 | the Finder's idle checks under the quiet hint (1500-60000) |
| `/etc/desk/no-quiet-wakes` | absent | the Finder's 6 s |
| `MACBOX_QUIET_SCAN=0`, `/etc/macbox/no-quiet-scan` | on | the input thread scans every 100 ms (#134) |
| `MACBOX_SCAN_COMPUTING_MS=100` | 500 | an app Mac's shape scan while it computes (100-5000; 100 is the earlier behaviour) |
| `/etc/macbox/no-computing-scan` | absent | the same as `MACBOX_SCAN_COMPUTING_MS=100`, read when the Mac starts |

## Measurements

MEASUREMENTS

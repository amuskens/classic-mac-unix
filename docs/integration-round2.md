# Round 2 integration: merges, fixes, test matrix

Branch `worktree-wf_1288fd86-654-1`, from main `f835df5`. Evidence paths are
under the worktree's `out/` (gitignored); numbers are copied here.

## Merges (in this order)

| commit | branch | conflicts resolved |
|---|---|---|
| 20f7567 | networking hardening (2b5-3) | none |
| 7230a22 | macbox robustness (2b5-4) | main_macbox.cpp sigill_handler: `stat_ipl0++` kept ahead of the trace/USR2 block; known-issues.md |
| e0851c7 | kernel Mac personality (2b5-1) | qemu-test.py keeps `--wait-for/--wait-secs/--qemu-arg` and `--icount`; S50macbox keeps was_dirty/hfsclean -d and adds the nomacpers line; known-issues.md |
| db26567 | ext2 root + BlueSCSI .hda (2b5-2) | S50macbox also keeps `ulimit -s 512` and the ramsize block; kernel.fragment keeps both sections; known-issues.md |

## Fixes

| commit | what |
|---|---|
| 823df0c | A: patches/kernel/0002 makes the VIA1 clocksource monotonic (the cause of the Ticks stall and of the real-ROM freezes); tick thread caps sleeps at 20 ms, drops implausible deadlines, watchdog kick (SIGURG) from the input thread, 128 KB thread stacks |
| eab8de9 | A follow-up: absolute tick deadlines (m68k is CONFIG_TIME_LOW_RES: relative sleeps get +1 jiffy, which cost the Mac a fifth of its Ticks) |
| 872f0e4 | B: receive gate counts the kernel's `n_ipl0`/`n_irq`; strict gate needs mainline progress after the first IRQ; TCP passes on progress; run.sh fails on <10/10 pings or short bulk; make-disk.sh HOME |
| 37190a9 | B follow-up: run.sh accepts the download's overshoot (>= 262144) |
| 4ef4bd8 | C: any Mac reset after the first ends macbox with exit 0 |
| 724a3d0 | D: si_code before the F-line test, all CINV/CPUSH, PFLUSH/PTEST no-ops, undeliverable guest TRAP, kernel MOVEC CACR,Rn read, patch 0001 regenerated with git format-patch |
| 2c3fde0 | E: e2fsck -p on the read-only root from /init (+ BLK_DEV_WRITE_MOUNTED), clean shutdown script, colour default in make-hda, PERTURB_ORDER 10, --pram32, dd bs, host deps |
| (F) | docs/known-issues.md "Open minor items", this file |

## Test matrix

### Build

- Docker volume `apple-linux-work-int` (dl/ seeded from apple-linux-work,
  kernel tree seeded from apple-linux-work-kpers as allowed; the patch
  machinery reverted and re-applied 0001 and applied 0002, `allnoconfig`
  regenerated the config). Final build `out/build-7.log`: rc 0, kernel
  6.18.68 with `M68K_MACOS_PERSONALITY=y`, `BLK_DEV_WRITE_MOUNTED=y`,
  `INET_TABLE_PERTURB_ORDER=10`; no kconfig "did not stick" lines.
- Warnings: none from the kernel. Userland warnings in `out/build-full.log`
  are all in files this branch does not touch (`git diff f835df5` empty for
  them): busybox hush.c:7188 (`exp_word` uninitialised), basilisk
  audio_dummy.cpp:103/107/111 (no return), cpu_emulation.h:44 via adb.cpp
  (stringop-overflow), ether.cpp gethostbyname static-link note. No new
  warnings.
- e2fsck: e2fsprogs 1.47.2, sha256 checked, static, 1198836 bytes.

### Kernel personality

- `personality_test` (`out/t/pt7`): PASS, 0 failures; kernel counters
  aline=4 priv=39 irq=2 trap=2 slow=5 (deliberate 5) ipl0=24; includes the
  new MOVEC CACR,D1 read (0x3111) and `n_ipl0` checks.
- Desktop (`out/t/desk1`): personality on, flags f; aline 153809, priv
  191338, declined 6; heartbeat ~59/s, glitches 0, kicks 0.
- `nomacpers` boot (`out/soak2/nomacpers`): see Soak below.
- TrapLoad, `ICOUNT=6 tools/trapload/series.sh 1 out/ic6` (host load ~40):
  fast path: launch 20.1 s, rounds 39.9 s wall, macbox sys 11.29 s (28%),
  14,173 A-line/s, 0 declined; SIGILL path (`nomacpers`): launch 80.5 s,
  rounds 348.2 s, sys 279.47 s (80%). Speed-up 8.7x on the rounds (5.5x in
  docs/kernel-personality.md, measured on a quieter host); fast-path rounds
  match the documented 38-40 s.

### Clock / Ticks

- Mac Ticks rate A/B, same kernel, run in parallel (`out/tk`): old tick
  thread (absolute sleeps, before A) 51-53/s; A's relative 20 ms sleeps
  41-43/s; final (absolute, capped) 50-53/s (`out/tk/old2` 53.2/52.3/53.6,
  `out/tk/new2` 49.6/52.1/52.9/51.5). Mac Ticks / tick-thread heartbeat:
  old 87.9%, final 86.6%, relative-sleep build 68%.
- Soak, 3 parallel desktops, no icount, host load 20-35 (`out/soak/s1-3`,
  build of 823df0c): all ran to guest uptime 611-612 s, Ticks 24336 /
  24542 / 24399, no stall.
- Soak with the final build, 3 parallel desktops for 600 s plus a 300 s
  `nomacpers` desktop alongside, no icount (`out/soak2/`): s1/s2/s3 Mac
  Ticks 30069 / 29912 / 30728 at the end (48-55 per second in every
  60 s mbwatch interval), tick heartbeat ~35470 (58/s), glitches 0, kicks
  0, kernel declined 6; `nomacpers`: personality off, SIGILL path, Ticks
  15062 (48-53/s), glitches 0, Finder (`out/soak2/nomacpers/shot-300s.png`).

### QEMU -kernel/initramfs desktop

| test | evidence | result |
|---|---|---|
| desktop, no alert | `out/f/func1/m0.png`, `out/dirty/run1/shot-300s.png` | Finder, no alert |
| Unix volume = /home/mac | `out/f/func1/k1.png` | "Unix" window lists `From Linux.txt` (written from the serial shell after boot) and `Read Me.txt` |
| mouse, single moves | `out/f/func1/m0-m3.png` | pointer (14,15) -> `mouse_move 200 0` -> (156,15) -> `0 200` -> (157,157) -> `-100 -100` -> (88,89): right direction, proportional with Mac acceleration |
| mouse, large fast moves | `out/f/func1/m4-m6.png` | 4 x `mouse_move 300 0` + 3 x `0 300` in a burst: pointer pinned at the bottom-right corner; 2 x `-1000 -1000`: back at (0,0); no wrap or jump |
| Special > Restart (monitor mouse) | `out/f/func1/r9.png`, serial | "macbox: Mac reset #2", "macbox: Mac restart requested; exiting", "macbox exited with status 0" |
| forced exception (MACBOX_USR2_OPCODE=4afc) | `out/f/func2`, `out/f/exc-cur`, `out/f/exc-pre`, `out/f/exc-early` | delivered to Mac vector 0x10; Mac OS's handler (0x21aaa, in RAM: the Process Manager's) calls SysError then ExitToShell, which dereferences a bad handle (`a0 22152a78`): SIGSEGV, exit 3. Identical with the pre-fix merge build (`exc-pre`), so not caused by D. Injected during boot (`exc-e2`, `exc-e3`, at 14 s): ROM handler 020026f4, "Sorry, a system error occurred ... illegal instruction" with Restart; clicking Restart (button highlights, `b2.png`) leaves the Mac idle at IPL 0 taking only 60 Hz interrupts, no reset requested: macbox stays alive with the box on screen. Not fixed (known-issues.md). |
| dirty Mac disk (drAtrb bit 8 cleared on a copy) | `out/dirty/run1` | "removed Shutdown Check", "/dev/sda was not unmounted cleanly; Mac OS will check it", Finder with no alert, macbox alive at 300 s |

### Networking (tools/nettest/run.sh, TRACE=0, A/B in parallel)

"before" = the merge state `db26567` (fast path on, old gate, which the
fast path starved of counters), built in a separate volume
(`out/binpre`); "after" = this branch. Same kernel (out/vmlinux).

| run | pings | download | upload (reached Linux) | DNS / HTTP | gate |
|---|---|---|---|---|---|
| shift=6, after (`out/net/a6`) | 10/10 | 262456 B, 194 KB/s | 262144 B, 75 KB/s | ok / (empty status line) | waited 137, gave up 0 (14 strict, 127 tcp) |
| shift=6, before (`out/net/b6`) | 10/10 | 262960 B, 107 KB/s | 262144 B, 40 KB/s | ok / (empty) | waited 123, gave up 0 |
| no icount, after (`out/net/a0`) | 10/10 | 262960 B, 208 KB/s | 262144 B, 66 KB/s | ok / HTTP/1.1 200 OK | waited 132, gave up 0 (14 strict, 125 tcp) |
| no icount, before (`out/net/b0`) | 10/10 | 262960 B, 107 KB/s | 262144 B, 50 KB/s | ok / HTTP/1.1 200 OK | waited 121, gave up 0 |

Download about 1.8-1.9x, upload 1.3-1.9x faster than the merge state. (The
a6/b6 runs printed FAIL only because run.sh then required exactly 262144
download bytes; fixed in 37190a9, a0/b0 PASS.) At shift=6 the HTTP HEAD
to example.com connected and sent but TCPRcv returned -23016
(commandTimeout) in both builds; without icount both got `HTTP/1.1 200 OK`.

### Real ROM: Mac OS -> Penguin -> Linux (ext2 root) -> macbox

`scripts/qemu-rom-boot.py --pram32`, `out/hda/HD00_512-v3.hda` (r1-r5:
earlier .hda builds), CHK at rcS + 420 s, then `poweroff`; `out/rom/`.
5-7 QEMUs in parallel on a 10-core host.

| runs | result |
|---|---|
| r1-r5 | 5/5 Finder, macbox alive, glitches 0, kicks 0, `shutdown: / is read-only (clean)`; e2fsck failed with EBUSY (fixed: `BLK_DEV_WRITE_MOUNTED`) |
| r6-r10 | 5/5 `aux68root: clean`, Finder in 256 colours (13 non-grey colours, 186010 px), alive, glitches 0, kicks 0 (r9: 1), Ticks 20789-21570 for ~24600 heartbeats, clean shutdown |
| s6-s10 (second boot of r6-r10's disk) | 5/5 `aux68root: clean`, no "mounting unchecked fs", Finder, alive, glitches 0 (s7: 1 kick), clean shutdown |
| d1 -> d2 | d1 killed without shutdown; d2: "was not cleanly unmounted, check forced", `***** REBOOT SYSTEM *****`, /init reboots, back through Mac OS and Penguin, `clean`, Finder, clean shutdown |

18 Linux boots, 0 freezes (before: 3 of 6 second boots froze), 0 SCSI
aborts. In all runs S50macbox printed neither "removed Shutdown Check" nor
"not unmounted cleanly" for sda3.

## Not fixed

See docs/known-issues.md "Open minor items (round 2 integration)" and the
forced-exception row above.

# Round 4 integration: crash handling, 68030 speed, snapshots

Branch `worktree-wf_b37aa45a-87b-1`, from main `5d985d4` (round 2 + Linux
Terminal + round 3: accounts, cards, Remote Toolbox, native desktop,
accounts fix A). Evidence paths are under the worktree's `out/`
(gitignored). The numbers below are copied from those files.

## Merges (in this order)

| commit | branch | conflicts and adaptations |
|---|---|---|
| 20b4e36 | crash handling (`worktree-wf_56c9251c-030-2`) | basilisk Makefile `LOCAL` keeps `rtb_macbox video_desk` and `user_macbox`, adds `crash_macbox` (no `clip_dummy`). main_macbox.cpp includes both `user_macbox.h` and `macbox_exit.h`. S50macbox stays deleted. **Supervisor**: `macbox-start` (root, through `doas` from the tty1 login) now ends with `exec macbox-supervise --prepare "macbox-prepare-disk $DISK" -- nice -n 5 macbox ... --user USER`. The supervisor stays root in the login's foreground. macbox drops to the user itself, so the crash reports, `/run/macbox/*.pid` and the console text stay root's. The inline Shutdown Check/hfsclean block moved to `macbox-prepare-disk`, which runs before every start. In desktop mode `MACBOX_ON_SHUTDOWN=exit` and `MACBOX_SUPERVISE_CONSOLE=0` are set: the supervisor writes nothing to the console and exits on give-up. `macbox-restart` without a supervisor runs `setsid macbox-start USER` for the owner of `/dev/tty1` and refuses root or nobody. The shutdown script stops the supervisor (TERM) before macbox; the desk stop is kept. video_desk feeds `CrashPoll()` and `CrashKey()` (keys, and mouse-down as BTN_*) |
| 742f261 | 68030 speed (`worktree-wf_56c9251c-030-1`) | `LOCAL` adds `pvsr_macbox` next to `rtb_macbox video_desk crash_macbox` and `user_macbox`. `PvsrInstall()` runs after the ROM patching, with `MacboxQuit(MACBOX_EXIT_STARTUP)` on the failure paths. **F_FASTASM/F_EMULOP vs the EPERM retry**: patch 0001 checks unknown flags (EINVAL) before it checks F_CACHE's CAP_SYS_ADMIN (EPERM). The retry without F_CACHE therefore keeps 0x10/0x20 and is correct as merged: macbox started by root and dropping to mac gets flags `3f`, see TrapLoad below. `prof_dump` falls back to `./macbox.prof.N` (O_NOFOLLOW, 0600) when /var/log is not writable after the drop. `tools/speed/trapload.sh` also collects `/home/*/macbox.prof.*` |
| 128e287 | snapshots (`worktree-wf_868c6789-fbe-2`) | `LOCAL` adds `snapshot_macbox snapshot_format disk_overlay`. `macbox_emulop` counts depth across `PtyEmulOp`/`RtbEmulOp` (they return early). Snapshot exits go through `MacboxQuit()`: ctl `quit` and `snapshot-exit` give 0, a failed switch to the delta gives `MACBOX_EXIT_FATAL`. `ScreenSnapshotSave` refuses in desk mode. `VideoQuitFullScreen` leaves the console alone in desk/headless mode. known-issues.md keeps both sections. The fixes below are part of this commit |

## Fixes

| fix | where |
|---|---|
| **Trusted-directory race.** `walk_dir()` walks the path from `/` with `openat(O_RDONLY\|O_DIRECTORY\|O_NOFOLLOW\|O_CLOEXEC)` and `fstat`s every fd. Each component must be owned by the user or root. Directories on the way may not be writable by others unless sticky, and the last one may not be writable by others at all. `..` pops a checked fd. Symlinks are resolved with `readlinkat` (at most 40; an absolute target restarts at `/`). `snapshot_trusted_dir()` and every `open_dir()` use the resulting fd, so a component swapped between the check and the use is never followed | snapshot_macbox.cpp |
| **Accounts order.** `snapshot_early_init` runs after `MacboxUserInit` (paths and owner known) and reads the ROM identity while still root. On restore: "resuming from the snapshot", then `MacboxDropPrivileges()`, `FlushCodeCache`, `snapshot_resume` | main_macbox.cpp |
| **XPRAM of a clone.** `load_user_xpram` returns early when `snapshot_restoring()`, so `~/.macbox` XPRAM never overwrites the snapshot's. The clone keeps its own in `DELTA.xpram` | user_macbox.cpp |
| **PTY and Remote Toolbox state.** A snapshot is refused while a Terminal session is open (`PtySnapshotSave`, under `sess_lock`) or while a Toolbox request, cancel or busy client is pending (`RtbSnapshotSave`): the snapshot is postponed to a later idle point. New chunks: `PTY ` (u32 unit), `RTB ` (u32 unit, u32 next_iid, u8 agent_registered). The validator checks exact sizes, unit ranges (-1..4095) and iid != 0. Restore requires both chunks, resets every session, and drops the clipboard cache | pty_macbox.cpp, rtb_macbox.cpp, snapshot_format.cpp |
| **pvsr vs snapshots.** The trampolines live at ROMBase+1 MB (= RAMSize + 1 MB = `h.ram_len`), outside the saved RAM+ROM image. The ROM sites they patch are inside it. New chunk `PVSR` (u32 active, base, used, crc32 of the trampoline area). The validator accepts `active <= 1`; if active, `base == h.ram_len` and `0 < used <= 64 KB`, else both 0. `restore_prepare` refuses a snapshot taken with pvsr if this instance's area differs or pvsr is off (`MACBOX_PVSR=0`): the patched ROM would jump into missing code. Fuzz corpus (`synth.py`) updated | snapshot_macbox.cpp, pvsr_macbox.cpp |
| Validator hardening: SCRN/SCRA base `<= 0xf0000000`, TIME bounded to +-1e18 | snapshot_format.cpp |
| Crash-review minors. **wake= race**: `wait_keys` returns at once if a wake is pending; wake is cleared after `pid=$!`; the fallback sleep is `(sleep N; exit 1) &`. **Stopped message**: "stopped (...)" in the log and "The Mac has been stopped." on the screen, on both the give-up and the back-off paths. **EVIOCGKEY seeding** of ctrl/opt/cmd/esc/power in macbox-console, so keys already held count. **POLLHUP spin**: devices with POLLERR/HUP/NVAL and no POLLIN are closed and dropped. **volatile** `errbox_button_presses` / `errbox_state` | macbox-supervise, macbox-console.c, crash_macbox.cpp |
| Test drivers: `snaptest.py --user USER` (every macbox runs with `--user`, files in `/home/USER/s`, owners printed). `trapload.sh` and `tools/trapload/run.sh` boot with `rootshell`: `mbload` reads `/proc/PID/mem` of macbox, which is not dumpable after the privilege drop, so as `mac` it timed out with an empty mailbox | tools/ |

## Build

| build | result | evidence |
|---|---|---|
| 1, from scratch (docker volume `apple-linux-work-r4`, `dl/` seeded from `apple-linux-work-r3`, mounted read-only), JOBS=4, tree = 128e287 | rc=0. Kernel patches 0001, 0002, 0040, 0041, 0070 and 0071 applied. 53 compiler warnings, all pre-existing | `out/build-1.log`, copies `out/r4/vmlinux-build1`, `out/r4/initramfs-build1.cpio.gz` |

All tests below ran on build 1. The later commit changes only test drivers
and this document.

## Test matrix

QEMU q800, 128 MB, `images/system753.dsk` through a qcow2 overlay, unless
noted.

| test | result | evidence |
|---|---|---|
| Default boot as mac to the Finder | PASS: Finder in 5.3 s. macbox `Uid 501` (all four), every Cap* 0, `NoNewPrivs 1`. The supervisor is root (pid 101) under mac's `-sh`: `macbox-supervise --prepare macbox-prepare-disk /dev/sda -- nice -n 5 macbox --config /etc/macbox/prefs --user mac`. "6 threads checked". pvsr: "14 ROM sites (0 skipped), 780 bytes of trampolines at 02100000". `/run/macbox/501` mac:staff 0700 | `out/r4/c1/results.txt`, `out/r4/c1/boot.png` |
| Linux Terminal | PASS 15/15. Idle with the terminal open: 8.0% CPU (Finder alone 4.7%) | `out/r4/term.log`, `out/r4/term/` |
| nettest | PASS: 10/10 pings, DNS (example.com), HTTP/1.1 200 OK, 262260 B down at 229 KB/s, 262144 B up at 77 KB/s. Rx gate waited 135, gave up 0. 0 dropped | `out/r4/logs/net.log`, `out/r4/net/` |
| Remote Toolbox (`tools/toolbox/qemu-test.py`) | PASS (19 PASS lines, rc 0): tools run as uid 501, socket 501:20 700/600, root's socket gives 69 | `out/r4/rtb.log`, `out/r4/rtb/` |
| `desktop macbox` boot | PASS: "desk: desktop started for mac". desk is root with `-u mac`; deskclock and desktext run as mac. The supervisor is root, macbox runs as mac (`Uid 501`, `CapEff 0`, `NNP 1`) in "desktop window 3, 512x384". pvsr is active. Socket mac:staff 0600. **Special > Shut Down in the window**: "macbox-supervise: the Mac was shut down", "Mac shut down; exiting", desk "client Mac OS (pid 141) gone" and the window closed. desk, the clock and Read Me keep running, with no poweroff | `out/r4/desk/serial.log`, `out/r4/desk/desk1.png`, `desk-special.png`, `desk-after-shutdown.png` |
| `personality_test 2000 --asm` (`--icount 6`, M1) | PASS both paths ("PASS: both paths", 162 `ok` lines, 0 failures; it ran as mac). A-line traps: SIGILL 344.0 us, C fast path 14.8 us, assembly path 4.3 us | `out/r4/pt/serial.log`, `out/r4/logs/pt.log` |
| TrapLoad, speed-ups **on** (default, icount 6) | launch 12.5 s, rounds 30.3 s (1591 ticks), macbox user 22.49 s / sys 3.39 s. flags `3f`, pvsr 14 sites; whole run priv 67,349, emulop (kernel) 18,408; `glitches 0`. Matches docs/performance-030.md (12.4 / 30.3 / 3.30) | `out/r4/tl-on/serial.log`, `out/r4/logs/tl-on.log` |
| TrapLoad, speed-ups **off** (`MACBOX_KASM=0 MACBOX_KEMULOP=0 MACBOX_PVSR=0`) | launch 19.1 s, rounds 41.1 s (2165 ticks), user 22.87 s / sys 12.27 s. flags `f`, "paravirtual SR patches off"; priv 173,913, emulop 19,460 on SIGILL; `glitches 0`. On vs off: launch -35%, rounds -26%, sys -72% | `out/r4/tl-off/serial.log`, `out/r4/logs/tl-off.log` |
| Crash: forced exception -> bomb -> Restart -> fresh Mac | PASS. `MACBOX_USR2_OPCODE=4afc` (personality off for it), SIGUSR2 at Ticks 152: the System bomb box "illegal instruction". Clicking Restart (571,211) logged "on its buttons", then "Mac reset #2", "Mac restart requested; exiting". The supervisor logged "the Mac restarted; starting it again", and a fresh Finder came up in 5.4 s. (An injection at Ticks 601, after the Finder, takes the Process Manager path instead: bus-error loop, exit 3, restart with a report) | `out/r4/c1/bomb.png`, `bomb-clicked.png`, `bomb-fresh.png`, `serial.log` |
| Crash: `kill -SEGV` | PASS: exit 3, "the Mac crashed (macbox exited with status 3 after 23 s, 1 in the last 600 s); starting it again in 2 s", report `crash-20261217-082134.txt` (exit status, run time, memory), new pid 245 | `out/r4/c1/results.txt`, `segv-after.png` |
| Crash: `kill -KILL`, console message | PASS: the console shows "The Mac quit unexpectedly: it was ended by signal KILL. A fresh Mac starts in 4 seconds..." Back-offs were 4, 8 and 16 s | `out/r4/c1/kill1.png`..`kill4.png` |
| Crash: 5 crashes -> give up | PASS: "5 crashes in 600 s; giving up", readable give-up screen, no macbox, `macbox-console waitkey` waiting | `out/r4/c1/giveup.png` |
| Restart key (Ctrl-Opt-Cmd-Esc held 1.5 s) | PASS: "restart keys held: restarting the Mac (exit 81)", supervisor "restart forced by the user", new pid, Finder. A 300 ms press does not restart (pid unchanged). After the give-up: "starting the Mac again (restart keys or macbox-restart)", Finder | `out/r4/c1/keys-after.png`, `giveup-restarted.png`, `results.txt` |
| Special > Shut Down -> poweroff | PASS: "macbox-supervise: the Mac was shut down", "umount: dev busy - remounted read-only", "reboot: Power down", QEMU exited | `out/r4/c1/special-menu.png`, `shutdown-hl.png`, `serial.log` |
| Snapshot save as mac + two clones (`snaptest.py --user mac --append rootshell --skip-cold`) | PASS. **Origin** as mac: "snapshot directory /home/mac/s", Finder idle 3.25 s, snapshot `955b42bec0363e67` written in 0.08 s (RAM+ROM 33792 KB, 2896 KB non-zero, state 568164 B), origin exit 0. **Clone A** (frame buffer): restore init 0.088 s, resumed 0.100 s, first idle 0.123 s. "XPRAM from the snapshot (kept in its clone's .xpram file)". Apple menu, About, Cmd-W, Unix window and Cmd-N new folder all worked; Shut Down exited in 1 s. **Clone B** headless: screenshot over the ctl FIFO. **Files** all 0600 501:20: finder.msnap, a.delta, a.delta.xpram, b.delta, b.ppm, a.ctl. **Base** whole-disk MD5 unchanged (0a102fec..., 23.0 s), with "untitled folder" in a.delta. **Trust** (as mac): /etc and `..` and /tmp targets refused. A symlink `evil.ppm -> /etc/passwd` was replaced by a file and passwd is unchanged. 4 bad FIFOs refused. A world-writable dir (`/tmp/w` 0777) refused for ctl and save. Restores refused for mode 0666, another owner, a second hard link, dir 0777, a symlink, a truncated file, and a delta in use. A writable floppy: "snapshot postponed". The snapshot's chunks include `PTY :4 RTB :9 PVSR:16`, and the restore accepted pvsr (same area 02100000) | `out/r4/snap/serial.log`, `out/r4/logs/snap.log`, `out/r4/snap/*.png`, `out/r4/snap/finder.msnap` |
| Snapshot validator fuzz (ASan/UBSan, host) | PASS. 300k mutations of the synthetic seed (22 chunks, incl. PTY/RTB/PVSR): no sanitizer report. 100k mutations of the **real** mac-made snapshot: no report, 45,984 accepted (unchecked bytes such as pixels). PTY/RTB/PVSR rejections exercised (PVSR "trampoline area" 1702, "flag" 883; RTB unit 868, request id 249; PTY unit 1330) | `/private/tmp/claude-501/s/737010082191/scratchpad/r4fuzz/synth-300k.log`, `real-100k.log` |
| 10-min soak (default boot, no icount, M1) | PASS. `mbwatch 600 60`: Ticks 1979 -> 30887 over 540.9 s (53.4/s; 52.6-54.0 in every 60 s interval), no stall. At 650 s: tick thread heartbeat 39002, **glitches 0**, kicks 0; emulop 0 and priv 6 in user space (the kernel took them) | `out/r4/soak/serial.log`, `out/r4/logs/soak.log`, `out/r4/soak/shot-*.png` |

## Not tested / remaining

- Real hardware: everything ran on QEMU. Not tested there: the 68030's
  format $A/$B bus-error frames on the crash path, Ctrl-Cmd-Power, and pvsr
  on a real 68030.
- Opening a PTY session or a pending Toolbox request during a snapshot was
  not driven end to end. The refusal code and the chunk validation are
  covered only by review and the fuzzer.
- `/proc/PID/smaps` is not in this kernel, so `snaptest.py` printed no page
  sharing numbers (only VmRSS/RssShmem).
- Two clones of the same user share `/run/macbox/UID/toolbox`. The second
  clone logs "in use by another macbox; Remote Toolbox off". This is
  documented in snapshots.md.
- The floppy identity read after the privilege drop may differ from root's
  if the image is not readable by the user (not seen in the tests).
- A snapshot taken with pvsr cannot be restored with `MACBOX_PVSR=0`, and
  the reverse also holds. This is by design: it is refused with a message.
- Snapshot ctl `quit` exits with status 0, which the supervisor treats as a
  restart. Snapshot runs are normally started by hand, not under the
  supervisor.
- In desktop mode the restart keys arrive only through desk events, and the
  supervisor exits on give-up (no console text there).
- `MACBOX_PROFILE` dumps: written to the cwd when `/var/log` is not
  writable after the drop. Not exercised as user mac in this round.
- Cosmetic: "refusing control FIFO ... (Success)" for a symlinked FIFO.
  `close(dfd)` clobbers errno before the message
  (`snapshot_macbox.cpp:677-683`). Not fixed, to keep the tested build.

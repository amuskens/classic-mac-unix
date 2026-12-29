# Round 3 integration: merges, fixes, test matrix

Branch `worktree-wf_dabe250a-8e6-1`, from main `c97de7b`. Evidence paths
are under the worktree's `out/` (gitignored); the numbers are copied here.

## Merges (in this order)

| commit | branch | conflicts resolved |
|---|---|---|
| 1aae579 | user accounts (fbe-1) | none |
| dea4c91 | NuBus cards (fbe-3) | none |
| 2f621fe | Remote Toolbox (fbe-6) | none |
| a2a591e | native desktop (fbe-4) | basilisk Makefile `LOCAL` (both `rtb_macbox` and `video_desk`); build-in-container keeps the accounts and desktop steps; S50macbox stays deleted (accounts replaced it with S50login/macbox-start) |

## Fixes

| commit | what |
|---|---|
| e44dd16 | **A**: on the .hda, macbox no longer gets the Mac's boot volume. make-hda.sh: sda3 "MacOS" (Apple_HFS) holds Penguin and its prefs, and macbox gets its own volume sda6 (type `Linux_macbox`, which Mac OS never mounts). It writes `/etc/boot-cmdline` and `/etc/macbox/bootvol`, and drops `/etc/rootshell` unless ROOTSHELL=1. rcS compares the command line and, when it differs, creates `/run/cmdline-untrusted` and shows a banner: autologin then runs `login`, and macbox-start refuses to run. macbox-start also refuses the boot volume. rootshell needs `/etc/rootshell`. New `boot-cmdline show/accept` |
| 9f5085e | **B**: S10cards removes the old file and creates the user's copy with `set -C` (O_EXCL), umask 077, then chowns it to the home's owner. A symlink planted by the user is removed, not followed. The NuBus dmesg is saved to `/var/log/nubus-boot.dmesg` for `nubus-report` (the dmesg ring had overwritten it). video_fbdev: there is no CLUT ioctl when fb_fd < 0, and the no-CLUT warning is given only on EINVAL; other errors are logged once and retried |
| 9dc9b9f | run-mame.sh says "MAME refused" only on a non-zero exit (cards review minor) |
| 174ce38 | **C**: the Toolbox socket directory and socket are lchowned to the uid/gid macbox drops to (`MacboxTargetIds`), with modes 0700/0600. A directory owned by anybody else is refused. Only a socket is unlinked, never another file. SO_PEERCRED allows that uid or 0. No POLLIN while output is pending; bad_alloc in a client is caught. ReplyFile handling in the agent; `macask -p` prints the button only for a valid reply; the `macdialog` NAME must be a shell identifier. qemu-test.py tests as mac, checks ownership and modes, and in a root shell exports the box's socket |
| 71cd120 | **D1**: wm.c `poll_row` reads every VRAM byte once (volatile) and copies what it read, so a client rewriting the row cannot make the scan run past it. New test_race.c (`make test`) |
| 8ce93e7 | **D2**: desk -u USER: the socket is 0600 and owned by the session user, and spawned programs drop to the user (setgroups/setresgid/setresuid, HOME, cwd, stdio on /dev/null). On a fatal signal desk puts the console back in text mode; `desk -R` resets it after desk exits. S49desktop logs to `/run/desk/desk.log` and needs the autologin user and a trusted command line. desk-macos runs `doas -n macbox-start`. The shutdown script stops the desk programs before the remount. video_desk keeps feeding the watchdog. Removed unused gfx XOR helpers |
| d0b88bb | make-hda.sh installs Linux Terminal and the Linux Toolbox agent into macbox's volume (MAC_APPS=1) |
| 9a713bf | agent: no path for a file more than 32 folders deep (was an overflow) |
| a790c9f | **E**: docs/known-issues.md "Round 3 integration: open items" |
| 0a2252f | make-hda.sh RECORDED_CMDLINE (test: a disk whose Penguin prefs look changed) |
| ee0f8ff | macbox-start: the desktop's "Mac OS" menu item works without `macbox` on the command line (desk session user, root-owned /run/desk) |
| 48e7393, 7e61152, 95e64cf | toolbox qemu-test: root-shell mode uses the box's socket; the agent check needs a count > 0 |
| ff3e58a | desk: files opened close-on-exec (clients inherited `/etc/desk/session` as fd 6) |

## Build

- From scratch in Docker volume `apple-linux-work-r3`, JOBS=4. dl/ was seeded
  read-only from `apple-linux-work-int` and `-acct`. `out/build-1.log`: rc 0,
  with patches 0001, 0002, 0040 and 0041 applied and no kconfig drift
  lines. Warnings come only from third-party code this branch does not
  touch: busybox, basilisk audio_dummy/cpu_emulation/ether
  (gethostbyname), and e2fsprogs getpwuid_r.
- `out/build-2.log` (SKIP_KERNEL=1, after ee0f8ff): rc 0. The build-1
  initramfs is kept as `out/r3/initramfs-build1.cpio.gz`.
- `out/build-3.log` (SKIP_KERNEL=1, after ff3e58a): rc 0, no "error" lines.
  The build-2 initramfs is kept as `out/r3/initramfs-build2.cpio.gz`.

Runs offloaded to the M1 used a copy of heavy.py, `heavy-r3.py`
(scratchpad). It rsyncs in two passes and does not use
`--copy-unsafe-links`, because openrsync failed on the dangling
`rootfs/usr/bin/mac*` -> mactool links. The md5 of the M1 mirror's
initramfs matched the local one.

## Test matrix

| test | build | result | evidence |
|---|---|---|---|
| Default boot: Finder, macbox uid 501, no caps | 2 | PASS: Finder up with the Unix volume; macbox `Uid 501`, every Cap* 0, `NoNewPrivs 1`, "6 threads checked"; `/run/macbox/501` 501:20 0700 and the socket 501:20 0600; no untrusted marker | `out/r3/default.log`, `out/r3/default/shot-140s.png` |
| Linux Terminal as mac | 1 | PASS 15/15, 0 FAIL | `out/r3/term.log` |
| nettest | 2 | PASS: 10/10 pings, HTTP/1.1 200 OK, DNS ok, 262592 B down at 226 KB/s, 262144 B up at 75 KB/s, rx gate waited 136 / gave up 0 | `out/r3/net.log` |
| macalert/macask/maccopy/macpaste/macfile as mac | 1 | PASS 19/19: UTF-8 round trip (`436166c3a920e2809c4d6163e2809d0a`), macfile paths, clipboard both ways, socket 501:20 700/600, root's path gives 69, `macask -p -t 3` gives 124 | `out/r3/rtb.log`, `out/r3/rtb/*.png` |
| Toolbox from a root shell, other users | 2 | PASS 9/9: another uid gets 77; with the socket opened up, SO_PEERCRED refuses (69, one log line); the box's user gets 0 | `out/r3/rtbroot.log` |
| Accounts suite | 2 | PASS: uid 501; lowmap EPERM at 4096; doas refused before a password and from serial for macbox-start; passwd, wrong password refused, right password gives uid 0; mkuser bob gives uid 502; root login refused ("bad salt"); 7 tasks Uid 501 CapEff 0 NNP 1; from-mac.txt round trip; HTTP 200 | `out/r3/acct/session.txt` |
| Cards: symlink attack on S10cards | 2 | PASS: `~/nubus-report.txt -> /etc/victim`, rerun S10cards: the victim is unchanged (0:0 0600, "victim file, must stay"); the home copy is a new regular file 501:20 0600, 9006 B | `out/r3/cards.log` |
| nubus-report | 2 | PASS: `--boot` rc 0 and live rc 0 ("No NuBus or PDS cards found", DAFB onboard, eth0 macsonic); `/var/log/nubus-boot.dmesg` 181 B | `out/r3/default.log` |
| `desktop` boot | 2 | PASS: desk root with `-u mac`; deskclock/desktext run as mac with fds 0-2 on /dev/null; /run/desk 0:0 0755, socket 501:20 0600; desk-macos run as mac starts macbox as mac (uid 501, CapEff 0, NNP 1) in "desktop window 3 512x384". (fd 6 = /etc/desk/session was still inherited: fixed in ff3e58a, see build 3) | `out/r3/deska.log`, `out/r3/desk-a/shot-160s.png` |
| `desktop macbox` boot | 2 | PASS: the same, with the windowed Mac started by tty1's login | `out/r3/deskb.log` |
| desk crash restores the console | 2 | PASS: `kill -SEGV` on desk gives "desk exited with status 139", the console is back in text mode at mac's prompt (the runner returned 1 only because it missed its end marker) | `out/r3/deskc.log`, `out/r3/desk-c/shot-12s.png` |
| desk clients' fds after ff3e58a | 3 | PASS: deskclock and desktext have only fds 0-2 (/dev/null) and 3 (socket); no /etc/desk/session. (The runner returned 1: it missed its marker, which is in the log) | `out/r3/deskfd.log` |
| Default boot unchanged by desktop | 2 | PASS: without `desktop` S49desktop does nothing and the Mac is full screen (default boot row) | `out/r3/default.log` |
| Real-ROM .hda boot, fix A (H1) | 2 | PASS: Penguin's cmdline matches `/etc/boot-cmdline`; macbox disk `/dev/sda6`, bootvol `/dev/sda3`; sda3/sda6 0600 root, `head /dev/sda3` as mac: Permission denied; no `/etc/rootshell`; macbox Uid 501, CapEff/CapBnd 0, NNP 1; macbox's fds are only sda6, fb0, tty0, tty1 and event0/1; `mactool ping` rc 0; colour Finder 640x480; `volumes.txt`: sda3 holds Boot Linux and Penguin Prefs, sda6 only Linux Toolbox | `out/r3/h1/run.log`, `out/r3/h1/serial.log`, `out/r3/h1/shot-0360s.png`, `out/r3/h1/volumes.txt` |
| Clean shutdown (H1) | 2 | PASS: `doas poweroff`: "shutdown: stopping macbox", "shutdown: / is read-only (clean)", Power down | `out/r3/h1/serial.log` |
| Changed Penguin cmdline (H2) | 2 | PASS: the disk records the cmdline without `rootshell`, and the prefs add it. rcS prints the banner ("The kernel command line is not the one this system was set up with", expected/got). tty1 and ttyS0 say "autologin: the kernel command line was changed; log in by name" and show `login:`; `rootshell` is ignored (no root shell, tty1 in `final.png`). `boot-cmdline` says "differs"; `/run/cmdline-untrusted` exists; no macbox. `doas -n macbox-start` from serial: rc 1. Note: it was refused by the tty check ("only from a login on the console"), which comes before the untrusted check, so macbox-start's own untrusted-cmdline refusal was not exercised here (the test drives only the serial console) | `out/r3/h2/run.log`, `out/r3/h2/serial.log`, `out/r3/h2/final.png` |
| `desktop` on the .hda (H3) | 2 | PASS: "desk: desktop started for mac"; desk root `-u mac`, deskclock/desktext as mac; /run/desk 0:0 0755, socket 501:20 0600; macbox as mac (Uid 501, CapEff 0, NNP 1) in "desktop window 3, 512x384"; screenshot shows the Bluebox window with the Finder beside Clock and Read Me. `doas poweroff`: stopping macbox, deskclock, desktext, desk ("desk exited with status 0"), "/ is read-only (clean)", Power down | `out/r3/h3/run.log`, `out/r3/h3/serial.log`, `out/r3/h3/shot-0300s.png` |

Build 1 is the from-scratch build. Build 2 adds ee0f8ff (macbox-start for
the desktop menu); the H runs' .hda images were made from it. Build 3 adds
ff3e58a (desk close-on-exec). The scripts that only test (48e7393, 7e61152, 95e64cf)
run on the host.

## Not fixed

See docs/known-issues.md, "Accounts" and "Round 3 integration: open items".
In short: physical access or an `init=` boot can still change the boot
volume; root mounts the Mac's HFS volume; serial autologin with an empty
password; macbox keeps `/dev/tty0`; sha256-crypt cost unmeasured on a
68030; 0041 matches the frame buffer by address (slot 9); Toolbox memory
peaks, lazy scrap, the agent's alert outside macbox, macask Cancel output,
MacRoman names and test gaps; desk still root, send_msg drops, no buffer
cap, a 666 KB static binary, an untested 1-bit path; the video_fbdev
headless change (fb_fd < 0) can only be tested once the headless branch
(fbe-2) lands.

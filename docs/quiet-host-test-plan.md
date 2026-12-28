# Quadra test plan: quiet host services

One session on the Quadra 610 for the changes in
[Quadra performance builds](quadra-speed.md#quiet-host): the SSH watch
that parks, `macprintd` that sleeps, desk's quiet hint, and the Finder
and BlueSCSI Wi-Fi polling less while a Mac is the active window. None
of it has run on the Quadra yet. The kernel does not change, and every
change has an off switch, so one install covers both cases.

Expected (arithmetic from the Snow SE/30 figures, not a measurement):
MacBox Speedometer CPU about 6 to 9% higher with a Mac in front, most of
it from Wi-Fi, so 0.54 becomes about 0.57 to 0.59. With the Mac
minimised, less: there is no hint then.

## Install (about 15 minutes)

Build the userland for the 68040 on the build machine and copy these
files over SSH, keeping the old ones as `.orig`:

```sh
M68K_PROFILE=quadra SKIP_KERNEL=1 scripts/build.sh
```

| File on the Quadra | From |
|---|---|
| `/usr/bin/desk` (also `deskfinder`, a link to it) | `out/rootfs-extra` or the new initramfs |
| `/usr/bin/macprintd` | the same |
| `/usr/bin/bluescsi-wifi` | the same |
| `/usr/sbin/remote-ssh-watch` | `rootfs/usr/sbin/remote-ssh-watch` |
| `/etc/init.d/S49desktop`, `/etc/init.d/S47macprint` | `rootfs/etc/init.d/` |

Roll back by moving the `.orig` files back and rebooting. Before the
first reboot, make sure the boot line still matches `/etc/boot-cmdline`
(no kernel change, so it should).

## The two states

| State | How |
|---|---|
| OFF (as main) | `doas touch /etc/desk/no-quiet-hint /etc/macprint/tick /etc/remote/no-park`, and in `/etc/init.d/S15bluescsi` set `BLUESCSI_WIFI_QUIET_MS=0` in front of `/usr/bin/bluescsi-wifi`; reboot |
| ON (new defaults) | remove those three files and the variable; reboot |

desk reads its switch when it starts, `macprintd` and the watch when
they start, `bluescsi-wifi` reads its variable when it starts: a reboot
is the simple way to change all of them. Start with OFF.

## In each state (about 25 minutes each)

Keep the network and the Macs the same in both: Wi-Fi up on both
boards, the console Mac plus Speedometer 4.02, no SSH session open
during a measurement (start each command, then disconnect, or use
`nohup ... &` and read the result afterwards).

1. Let the boot settle for 3 minutes after the desktop appears.
2. Check the state over SSH, then log out:
   ```sh
   ls -l /run/desk/quiet          # ON with a Mac in front: there; OFF: never
   grep "quiet hint" /run/desk/desk.log | tail -5   # when desk set and cleared it, and why
   tail -3 /run/remote-ssh.log    # ON: "parked until desk wakes the watch"
   grep -i "in front\|idle reads" /var/log/bluescsi-wifi.log | tail -2
   ```
   After each Speedometer run, keep `grep -c "quiet hint off" /run/desk/desk.log`
   beside the score: a hint that went during the run shows here.
3. Wakeups over 60 s with Speedometer in front and idle (one line each;
   `voluntary_ctxt_switches` summed over threads):
   ```sh
   s() { for p in $(pgrep -f "$1"); do cat /proc/$p/task/*/status; done |
         awk '/^voluntary/ {t+=$2} END {print t+0}'; }
   for n in remote-ssh-watch macprintd deskfinder bluescsi-wifi; do
     a=$(s $n); sleep 60; echo "$n $(( $(s $n) - a ))"; done
   ```
   Expected ON: watch 0, macprintd 0, deskfinder about 10, Wi-Fi
   workers well under OFF. Also record the ESP interrupt rate:
   `grep -i esp /proc/interrupts` twice, 60 s apart.
4. Speedometer CPU, three times with its window in front and twice
   minimised, as in [Speedometer 4.02](quadra-speed.md#speedometer-402).
   Record each score.
5. Latency with the Mac in front, from the build machine:
   `ping -c 20 QUADRA` (ON: up to 1 s on the first reply after a quiet
   spell, then normal) and `time ssh mac@QUADRA true` three times. Then
   bring the Finder to the front and repeat once: normal latency.
6. ON only, once: kill desk's SSH server
   (`doas kill $(cat /run/desk/ssh.pid)`) from a second session that
   uses the fallback-safe path (`ssh -o ServerAliveInterval=5`). The log
   should say "polling every 10s" at once and "started the fallback
   server" after two checks. Reconnect through the fallback, then
   reboot to get desk's own server back.

## Optional, if time is left

`DisableStatusLED=1` under `[SCSI]` in each board's `bluescsi.ini`
(not tried before) may remove the selection wait of about 9 ms per
command. Measure step 4 again in the ON state with it.

## What to report

For each state: the three visible and two minimised CPU scores, the
wakeup counts, the ESP interrupt rate, the ping and SSH times. Put the
raw files under `out/` on the build machine and the figures in
[Quadra performance builds](quadra-speed.md#quiet-host).

# Quadra test plan: quiet front Mac

This plan checks the quiet front Mac ([desktop.md](desktop.md), "Quiet front Mac")
on the Quadra 610 in one session of about 90 minutes. One image holds the
change. Its switch, `/etc/desk/no-quiet-front`, gives the comparison in
the same boot. Nothing in it has run on a real Mac yet. The figures
below come from the Snow SE/30 model and from arithmetic.

## What to expect

On the Snow SE/30 model (16 MB, CPU-only Speedometer 4.02, three tests
of each kind; emulated time, `out/snow-bench/quiet-front-impl/`):

| Build | CPU visible | CPU minimised | desk, visible |
|---|---|---|---|
| main f97e6df | 0.027, 0.026, 0.026 | 0.046, 0.047, 0.047 | 20.6% |
| branch, switch off | 0.026, 0.025, 0.025 | 0.045, 0.046, 0.047 | 20.7% |
| branch | 0.038, 0.039, 0.039 | 0.046, 0.047, 0.046 | 6.1% |

The bench image needs one change on main since #72: S05machine gives a
machine with 12 MB of MemTotal no console Mac, and the 16 MB SE/30 has
12.1 MB. Every image above had that cap moved to 11 MB.

From the earlier Quadra runs, desk took 126 to 134 jiffies of a CPU test
of about 9 s with the window visible, about 15 polls a second, against
52 minimised. If quiet polling removes most of that, CPU should go from
0.52-0.55 to about 0.58-0.59 (73-74% of the Centris 610's 0.80), with the
window visible. That figure is arithmetic, not a measurement. Minimised
scores should not change.

## Before the session

1. Build the Quadra image from the branch (`M68K_PROFILE=quadra
   scripts/build.sh`, then the SD card as usual). Keep the previous card
   image to roll back to.
2. Have Speedometer 4.02 on the Mac volume. Have SSH to the Quadra, and
   `deskstat` on it.
3. Leave Wi-Fi as it was for the earlier runs, so the figures stay
   comparable. Note its state in the results.

## Session

Run one Speedometer at a time, and nothing else on the Quadra. Keep the
mouse still during each CPU test, and send nothing over SSH during a
test: a line sent over SSH restarts fast Wi-Fi polling. Take every figure
three times.

1. **Boot and check** (5 min).
   - `grep -c 'busy\|idle again' /run/desk/desk.log` works. desk logs
     these with `-v`, which S49desktop passes.
   - Open Speedometer in a MacBox from the Dock. It should start as
     before.
2. **The switch on, the default** (20 min). In Speedometer, choose
   Performance Rating (Cmd-R) with only CPU checked, three times with the
   window visible and three times minimised (Cmd-M right after Return,
   restore from the Dock when the test is done).
   - Write down the CPU score of each run.
   - After the runs, `grep 'busy\|idle again' /run/desk/desk.log | tail`
     should show one `busy` near the start of each test and one
     `idle again` at its end. If there is no `busy`,
     Speedometer reached an idle point during the test, and quiet polls
     never started: stop and report that.
3. **Look at it** (10 min). Start one more visible CPU test and watch it.
   - The indicator in Speedometer's window should move about once a
     second. It moves several times a second with the switch off.
   - The final scores should appear at once when the test ends, not up
     to 2 s later.
   - Move the mouse over the window during the test. The pointer should
     follow at once, and the window should go back to its usual updates
     while you move it.
4. **The switch off** (20 min). Over SSH, between tests:
   `doas touch /etc/desk/no-quiet-front`. desk reads it at the next busy
   report: no restart needed. Repeat step 2. With `-v`, desk still logs
   the reports, but the poll rate stays as before. Then `doas rm
   /etc/desk/no-quiet-front`.
5. **desk's share** (15 min, optional, not scored). With the switch on,
   start a visible CPU test, and 2 s after Return take `deskstat -s 5`
   over SSH. This run's score does not count: SSH traffic restarts fast
   Wi-Fi polling. desk should take about 1% of the CPU, not the 8% or so
   of the earlier runs. Repeat with the switch off.
6. **Ordinary use** (15 min).
   - Type in SimpleText. The text should appear as you type (the Mac is
     idle between keys, so nothing changes).
   - Play a sound (Sound control panel, Alert sound). It should sound
     as clean as before (#67's pacing).
   - Start a game or animation that never idles, if there is one at
     hand. It should still move smoothly: two large changes in a row
     end quiet polls.
   - Copy a large folder in the Mac Finder. The progress bar should move
     about once a second, and the window should catch up as soon as the
     copy ends.
   - Check that SSH still works and that the clock in the menu bar
     keeps time.

## Results to record

| | CPU visible | CPU minimised |
|---|---|---|
| quiet front on | 3 runs | 3 runs |
| quiet front off | 3 runs | 3 runs |

Also record the Wi-Fi state, how the progress bar and the end of a test
looked, and any input lag. Put the figures in
[quadra-speed.md](quadra-speed.md) and in the pull request.

## Rolling back

`doas touch /etc/desk/no-quiet-front` turns the change off. To remove it,
write back the previous card image.

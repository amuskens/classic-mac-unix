# Test plan: Graphics in a visible Mac window

This plan checks two desk changes ([desktop.md](desktop.md),
"Unattended display share" and "Write-only copies"). Both aim to raise
Speedometer's Graphics score for a MacBox Mac whose window stays visible.
Nothing in them has run in an emulator or on a real Mac yet. The
expected figures in desktop.md come from arithmetic and a bus model.

Each change has its own switch, so one image gives all four
combinations in the same boot:

| Condition | Switches |
|---|---|
| A: both on (default) | none |
| B: share off | `/etc/desk/no-display-share` |
| C: write-only off | `/etc/desk/no-write-only` |
| D: both off (as main) | both files |

desk reads the files at start and again, at most once a second, when a
Mac reports that it is busy, so a switch applies from the next test
without a restart. desk logs each change as `display: unattended share
N%, write-only copies on|off` in `/run/desk/desk.log`: check for that line
after changing a switch.

## Snow (SE/30 model)

Snow models only the SE/30. Its screen is 1 bit deep, so desk keeps an
indexed shadow and `wm_direct_fb` is 0. Write-only copies never run
there, and Snow can check only the display share, and that C equals A.

1. Build the branch as a variant (`tools/speed/snow-bench.py build
   visgfx --tree <worktree>`), and main as `main` if there is no recent
   main run.
2. Run three visible and three minimised CPU tests for each variant.
   Then add `/etc/desk/no-display-share` to the image (variant
   `visgfx-noshare`) and run three visible tests again.
3. Expect desk's visible share (`by_process_pct.desk`) to be at most
   about 20% plus its non-poll work. It was 19 to 24% on main. Expect
   minimised scores to stay the same.
4. If the bench can run the Graphics test, run three visible Graphics
   tests per variant as well. Snow's Graphics timing is 0.7 times the
   record, so compare variants only with each other.

## Quadra 610

One session of about two hours, at one machine, one test at a time. Use
the same conditions as `out/quadra-overnight-2026-12-22/gap.md`. Close all
Mac windows except Performance Test, and leave Wi-Fi as it was then, or
stop the BlueSCSI Wi-Fi workers for every run and say so. Keep the mouse
off the Mac window and still during each test, and send nothing over SSH
during a test.

1. **Boot and check** (5 min). `grep 'display:' /run/desk/desk.log` shows
   `unattended share 20%, write-only copies on`.
2. **Depths.** For each depth, set it in the Monitors control panel of
   Speedometer's Mac: 8-bit (256), 4-bit (16), 2-bit (4), then 1-bit
   (Black & White). At 1, 2 and 4 bits the Mac draws into macbox's shadow
   screen, and macbox's shadow thread copies the changes into the window
   at no more than 30 passes a second. desk then copies them to the
   screen.
3. **Per depth and condition**, run Performance Rating (Cmd-R) with only
   Graphics checked, three times with the window visible. Interleave the
   conditions (A B C D, D C B A, A B C D) so that drift spreads evenly.
   Record each Graphics score.
4. **Once per depth**, run condition A minimised. This is the ceiling
   that a visible window can approach.
5. **desk's share** (optional, not scored). In condition A at 8 bits,
   start a visible Graphics test, and 2 s after Return take `deskstat -s 5`
   over SSH. Repeat in condition D. Expect at most about 20% in A, and
   33 to 50% in D.
6. **Look at it** (10 min, condition A, 8-bit).
   - During a Graphics test, the window should update at least a few
     times a second, about half as often as in condition D.
   - Move the mouse over the window during a test. It should go back to
     the fast rate at once.
   - Type in SimpleText and scroll a long document. Typing and scrolling
     should look as before, since input keeps the interactive rate.
   - Move the pointer along the left edge of the Mac window while a test
     draws there. The arrow should leave no trail, and no stale pixels
     should be left beside it.
   - Open a desk menu over the Mac window while it draws. The menu must
     stay intact.

## 68040 cache mode of the frame buffer

This part checks the kernel parameter `m68k_fbcache=` ([desktop.md](desktop.md),
"Cache mode of the frame buffer"). It asks whether the 68040's serialized,
cache-inhibited mapping of video memory, rather than the copying itself,
makes the visible window and a directly drawing Mac slow. QEMU ignores the
68040 cache modes, so only the Quadra can answer it. One session of about
three hours, one test at a time. Use the same conditions as above (the Wi-Fi
state, the mouse kept still, no SSH during a test).

Keep Penguin's current line as the way back. Make three boots that add one
word each to the line: `m68k_fbcache=ser`, `m68k_fbcache=nonser` and
`m68k_fbcache=wt`. In each boot:

1. **Check** (2 min): `dmesg | grep 'macfb: frame buffer mapped'` names the
   mode (`serialized`, `non-serialized`, `write-through`).
2. **fbprobe once** (2 min). Over SSH as an administrator, freeze desk and
   every Mac, run the probe twice, and let them go on:
   `doas sh -c 'kill -STOP $(pidof desk macbox); fbprobe; fbprobe -M; kill -CONT $(pidof desk macbox)'`.
   The second run also tries MOVE16. If the screen or the machine stops,
   note it and reboot. Keep the output. The `video ns/lw`
   column is the figure that matters. Compare the `read`, `read-hot` and
   `sync-same` rows across the three boots. `read-hot` should fall well below
   `read` only with `wt`.
3. **Graphics, visible** (25 min). Speedometer 4.02 at 8 bits, its window
   visible, Performance Rating with only Graphics checked, 5 runs. Record each
   score and the median. During the second run, 2 s after Return, take
   `deskstat -s 60` over SSH (or read steal-probe's lines). That gives desk's
   share of the CPU.
4. **CPU, visible** (15 min): 5 runs with only CPU checked, and the median.
5. **Direct drawing** (15 min). Touch `/etc/desk/direct-fb`, restart desk,
   and put Speedometer's Mac in its own Space (Control-Command-F). Check that
   `direct drawing on` is in the Mac's log. Then run Graphics 3 times and
   record the median.
6. **Look at it** (5 min, with `wt` above all). Drag windows over the Mac and
   over each other. Open desk's menus over a drawing Mac. Use the Finder
   (open folders, drag a selection rectangle, rename an icon). Watch for
   pixels that stay wrong after the Mac or desk redraws them. (A VT switch
   is no test here: desk grabs the keyboard, and the kernel console does
   not draw while desk holds it in graphics mode.)

| Mode | fbprobe read / read-hot / sync-same / blind (ns/lw) | Graphics visible (median of 5) | desk share | CPU visible (median of 5) | Graphics in a Space (median of 3) | Visual faults |
|---|---|---|---|---|---|---|
| ser | | | | | | |
| nonser | | | | | | |
| wt | | | | | | |

**Decision.** Adopt the mode whose Graphics median beats `ser` by 5% or more
with no visual fault and a CPU median that is not lower. Make it the default
in Penguin's line (or in the kernel's built-in line) and say so in
[quadra-speed.md](quadra-speed.md). If fbprobe gives the same ns per
longword in all three modes, the bus mode is not the cost: record that and
close the idea. If `wt` is faster but shows stale pixels, record where they
appeared. They point at a writer that bypasses the cache (the kernel's
console, or something not yet found).

## Results to record

| Depth | A visible | B | C | D | A minimised |
|---|---|---|---|---|---|
| 8-bit | 3 runs | 3 | 3 | 3 | 1 |
| 4-bit | | | | | |
| 2-bit | | | | | |
| 1-bit | | | | | |

The reference figures are 0.49 visible on main (8-bit), 0.66 for the
Centris 610 record and 0.75 for the Quadra 700/900. Put the figures in
[quadra-speed.md](quadra-speed.md) and in the pull request.

## Rolling back

`doas touch /etc/desk/no-display-share /etc/desk/no-write-only` gives
main's behaviour from the next busy report (or the next start of desk).
For the cache mode, boot with `m68k_fbcache=ser` or with no such word.

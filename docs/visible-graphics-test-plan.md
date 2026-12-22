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

# Phase 2 test guide

Use the **Quadra 610** first to compare against the earlier 48 MB run.
The **IIcx** is a separate 68030 trial. Both disks use the BlueSCSI
filename `HD30_512.hda` for SCSI ID 3, LUN 0. Use only one at a time
and check that ID 3 is free on the bus. Keep the previous image off
the card as a fallback. Each output directory has a checksum file.
Run `shasum -c HD30_512.hda.sha256` in that directory before copying.

For the [native File and Edit menus](desktop.md#native-file-and-edit-menus)
use the refreshed disks under `out/phase2-menus/`. The original comparison
images remain in `out/phase2/` alongside the benchmark logs.

| Local image | Setup |
|---|---|
| `out/phase2-menus/quadra/HD30_512.hda` | 48 MB test configuration. Use 640 × 480 at 256 colours to match the prepared SimpleText, OpenTransport and Photoshop snapshots. The dedicated Quadra public key is installed. Wi-Fi credentials stay on BlueSCSI. |
| `out/phase2-menus/iicx/HD30_512.hda` | Start with 32 MB or more, a 68882 and a NuBus video card. A stock IIcx needs MODE32 7.5 on **Copland System** with 32-bit addressing enabled. MODE32 is not bundled. Follow the [IIcx setup steps](iicx-test.md). |

The IIcx starts with a minimal SimpleText profile and no remote key.
Allow its first launch to prepare a snapshot on the 68030. The 68040
snapshots cannot be reused. Both disks start the native desktop and wait
for a request before launching the standalone Mac.

## A quick comparison on each Mac

1. After startup settles, try the pointer, menus and a Finder window drag.
   Open Terminal and run `deskperf 12 > ~/pages.txt`. Leave Bench in
   front for about 40 seconds. This records the CPU, RAM, display and
   three window update tests. A nonzero count of `page polls` confirms
   that the kernel supplied page information.
2. Open **Control Panels → Displays**, clear **Use page tracking when
   available**, close the panel and run `deskperf 12 > ~/rows.txt`.
   Confirm zero page polls. Re-enable the checkbox after the comparison.
   This switch is for the current desktop session and requires an admin.
   If a card shows stale pixels, try clearing it and record the screen
   depth and the output of `nubus-report`.
3. Open SimpleText. Type, select and drag. Press **Control–Command–F**
   to show its entire Mac screen, then press it again to return. Check
   text, menu highlights and the caret. Switch to a native panel for
   several seconds, then return to SimpleText and type again.
4. Quit and reopen SimpleText. Compare time to the first usable window.
   Check `/var/log/macbox-app-mac-SimpleText-1.log` for
   `restore: first idle point` and `sent first active window layout`.
   On the Quadra, repeat with OpenTransport and Photoshop one at a time.
   Keep the same screen mode and memory settings between launches.
5. For a live sample, `deskstat` shows RAM and process CPU ticks.
   Run `deskstat -s 18` three times with Photoshop in front, with
   Clock in front, then with Photoshop in front again. Let the desktop
   settle and keep the pointer still during each interval. If focus
   changes during a sample, repeat it. Count the MacBox process row
   once, since that row already includes its helpers.
   As root, `deskstat -u` also prints per-window counters from
   `/run/desk/desk.log`. Save these before shutting down since
   `/run` is temporary.

## MacBox color

Use `out/desktop-color/quadra/HD30_512.hda` for color testing and the
Force Quit and Finder tests below. Boot at 640 × 480 with 256 colors.
The image builder checks the SimpleText, OpenTransport and Photoshop
snapshots for color palette entries and rejects grayscale mapping.
Open each app and check its menu or color controls. In **Control Panels >
Displays**, try an explicit depth, then select **Match desktop**. Quit
and relaunch to see a change. A different depth needs its own snapshot.

## Force Quit

Use `out/force-quit-build/quadra/HD30_512.hda` for this test and the
Finder tests below. Open Clock and Viewer. Bring Clock forward and
press **Option–Command–Escape**. Check that Clock is selected. Press
Return to review, then Escape twice to leave both apps running. Repeat
and confirm with a second Return. Check that Viewer still accepts input.
Repeat with a disposable SimpleText session. Confirm that you can
launch SimpleText again. Unsaved work in the selected MacBox is lost.

Run `python3 tools/desktop/force-quit-test.py` from the repository root
with the desktop initramfs, console and app base disks available. This
uses a disposable 48 MB QEMU guest, deliberately stops Clock, and checks
cancellation, termination, MacBox launcher cleanup and Viewer input.

## Finder associations and application folders

The local Quadra image in `out/app-folders/quadra/` includes the pointer
and scheduling changes below. Use Finder to open an application in a
dedicated folder on an HFS disk or CD. Check an operation that needs a
companion file, quit the application, then reopen it through the alias
in Applications. Keep the disk mounted for both launches.

For movies, put a MoviePlayer or QuickTime Player alias in Applications.
Use **Command-I > Open with** on a movie to check or change its default.
Test a second movie with the player running. The QuickTime extension is
present in the network app base. The standalone player must be supplied
separately. Verify video and audio on the actual machine.

For a disposable QEMU check, build the initramfs and System 7.5.3 console
and Finder disks, then run these tests with Retro68 and hfsutils installed.
The receiver fixture reports file contents and file types. It does not
decode movies. The CD test starts with a manually mounted HFS volume.

```sh
python3 tools/desktop/finder-associations-test.py
python3 tools/desktop/finder-relative-files-test.py
python3 tools/desktop/finder-relative-files-test.py --hfs
python3 tools/desktop/finder-relative-files-test.py --cdrom
```

## Apple Extended Keyboard keypad

Run the keypad check on a temporary overlay of the prepared 48 MB image.

```sh
python3 tools/desktop/keypad-test.py out/extended-keyboard/quadra --out out/keypad-tests/current
```

The test uses the emulated ADB keyboard to rename a folder to `610.2`
and open `610` through Go to Folder. It checks all ten digits, arithmetic
operators, decimal point, equals and Enter as bytes read by the native
Terminal. After Clear it checks for Control-L followed by `42` and a
newline. In SimpleText it checks the copied text for the same printable
keys and the classic Mac Enter character (`0x03`). QEMU 11.1.2 on q800
does not deliver the separate localized keypad comma through ADB.

## Pointer and CPU scheduling

The Quadra image under `out/input-response/quadra/` has the same 48 MB
configuration, three prepared app snapshots and test public key as
`out/phase2-menus/quadra/`. Use the earlier image for comparison.

On the 610 move the physical mouse across a blank SimpleText document
and back over the exposed desktop. Drag a selection, switch to Clock,
then switch back and type. Quit the blank test document. A verbose
desktop records a cumulative `mouse queue` line in `/run/desk/desk.log`
when a polled window closes. Compare the counts before and after the
test. [Input timing](desktop.md#5-a-mac-in-a-window) covers the time from the
device event to the server read. The guest still has to draw the cursor.

For repeatable emulator checks use a disposable overlay and the kernel
that built each image. The default test checks the pointer against two
document regions, samples CPU counters with SimpleText in front, brings
Clock forward, then returns to SimpleText. The two-Mac test checks the
menu bar and the main thread of each process after switching between
SimpleText and OpenTransport. The motion test requires a desktop built
with the queue counters.

```sh
python3 tools/desktop/input-response.py out/phase2-menus/quadra --baseline
python3 tools/desktop/input-response.py out/input-response/quadra --balanced
python3 tools/desktop/input-response.py out/cpu-priority/quadra --two-macs
python3 tools/desktop/input-response.py out/cpu-priority/quadra --motion
python3 tools/desktop/macbox-priority-test.py out/cpu-priority/quadra
python3 tools/desktop/photoshop-idle-test.py out/sched-quadra/quadra --out out/sched-quadra/photoshop-idle
python3 tools/appmacs/background-test.py
```

In a 48 MB q800 with `-icount shift=8,sleep=off`, the following samples
use a 60-second guest sleep between reads. No user input occurs during
each sample. Values compare commit `4381bf4` with the scheduling build.

| Focus | MacBox CPU | Desktop server CPU | System idle |
|---|---:|---:|---:|
| SimpleText | 40.2% → 26.9% | 40.0% → 17.7% | 15.9% → 51.0% |
| Clock | 10.7% → 8.0% | 8.6% → 8.7% | 77.0% → 79.9% |
| SimpleText again | 41.1% → 27.8% | 39.0% → 17.6% | 16.0% → 50.2% |

These are idle costs for the earlier Balanced scheduler. The Photoshop
test holds its File menu open while one normal-priority shell loop
competes for the same virtual CPU. In a separate 48 MB run, the same
Photoshop emulation thread received 49.0% of guest ticks on Automatic,
28.9% on Balanced and 49.7% on Favor foreground. Saving each choice
changed the running process's priority. The shell continued to run in
all three samples. Filter throughput and physical mouse latency require
separate measurements on hardware.

### Measuring an idle Photoshop MacBox

The generated Photoshop profile used to contain `#@nap SimpleText`.
The launcher checks the name against `startupapp`, so Photoshop ran
without cooperative background pauses. Lowering its Linux priority to
+15 still let it use spare CPU. The generated profile now names Photoshop
explicitly. The foreground and background nice values stay the same.

On the physical 48 MB Quadra 610, Linux reported a 24.2 MHz 68040.
The live test changed the Photoshop profile alone and reused the same
18 MB snapshot. Each row uses separate `deskstat -s 18` samples of
the whole MacBox process at 640 × 480 with 256 colors.

| Settled state | Before | With Photoshop pauses |
|---|---:|---:|
| Photoshop in front, nice −2 | 55.0% | 55.1% |
| Clock in front, Photoshop at nice +15 | 57.6% | 19.9% |
| System idle while Clock was in front | 31.5% | 63.7% |

During the settled background sample, the pause counter rose from
65 to 156, then the main thread returned to nice −2 when Clock closed.
One earlier background interval still included redraw work and used
51.5% CPU. A separate sample crossed a focus change and was excluded.
The before and after runs had different window layouts. These single
samples show the benefit of letting an idle guest sleep. They do not
measure foreground filter speed or the desktop polling changes.

The paired 48 MB QEMU tests used a restored 18 MB Photoshop guest
at 640 × 480 with 256 colors and a 60-second sleep per sample.
The original MacBox used 62.6%, 66.8% and 62.5% of CPU ticks with
Photoshop, Clock and Photoshop in front respectively. With background
pauses enabled, the corresponding values were 62.4%, 23.1% and 62.6%.
The second run recorded 295 background pauses during the Clock test
and zero during both foreground tests. The File menu opened after
the switch back and Photoshop quit with zero dropped events.

These are shares of simulated CPU time. The test uses
`-icount shift=8,sleep=off`, assigning 256 ns of virtual time per
instruction. [QEMU's timing documentation](https://www.qemu.org/docs/master/system/invocation.html)
explains why this cannot predict physical CPU cycles. Use the same
hardware for comparisons of response time.

### Mouse queue timing

For the mouse test, the earlier image used a copy of the old desktop
with only the timing counters added. The test swept the pointer back
and forth over a blank document 60 times with a host delay of 2 ms
between commands. The totals include positioning movements. QEMU can
combine reports, and simulated time between commands varies with host
load. Each build ran twice.

| Build | Reports delayed at least 50 ms | Longest queue delay |
|---|---:|---:|
| Earlier, first run | 1,243 of 2,418 (51.4%) | 319 ms |
| Updated, first run | 708 of 2,423 (29.2%) | 286 ms |
| Earlier, repeat | 1,180 of 2,422 (48.7%) | 335 ms |
| Updated, repeat | 636 of 2,423 (26.2%) | 241 ms |

During both updated runs the server used page tracking on every
SimpleText poll. The older build switched to row scanning partway
through both runs. The comparison measures the combined changes.

### Cursor handoff and visible delay

The Quadra 610 routes the shared ADB interrupt through level 6. The
desktop changes affect work after Linux receives the event. To repeat
the 48 MB, 640 × 480 checks with a prepared image, run

```sh
image=out/pointer-handoff/quadra
python3 tools/desktop/input-response.py "$image" --two-macs --normal-helpers
python3 tools/desktop/pointer-load-test.py "$image" --out out/pointer-load/current
python3 tools/desktop/photoshop-pointer-test.py "$image" --out out/photoshop-pointer/palette --aligned
python3 tools/desktop/photoshop-pointer-test.py "$image" --out out/photoshop-pointer/finder --wallpaper --document
```

The load test sends 60 relative motion commands per second while a
normal-priority shell loop competes for the virtual CPU. QEMU can merge
commands. The desktop counts the time from the Linux input timestamp
to reading the event. Separately, the test samples the framebuffer
after the last command and reports the interval between the last
mismatching sample and the first sustained match. These are host-clock
intervals in paced QEMU. The measurements below are from individual
development runs over a blank SimpleText document.

| Scheduling change | Reports queued ≥50 ms | Cursor settled, forward | Cursor settled, return |
|---|---:|---:|---:|
| Before mouse priority | 289/848 (34.1%) | 305–409 ms | 404–510 ms |
| Desktop boost with helpers at +5 | 12/834 (1.4%) | >2,505 ms | >2,505 ms |
| Desktop boost with helpers at 0 | 79/836 (9.4%) | 202–307 ms | 200–306 ms |

The middle run shows why a shorter input queue alone can be misleading.
Check the cursor itself when tuning scheduling. For Photoshop, start
with the pointer over the toolbox, then repeat over Finder. Previously,
the restored guest arrow stayed at (15, 15) until the first motion
even with the mouse at (18, 132). Check for a single arrow on restore,
cross the Layers palette border by one pixel, inspect the vacated edge
and check the crosshair on a blank document. Test rapid movements on
the physical Mac separately. Screen sharing bypasses local ADB input.

On the Quadra 610 the updated desktop showed one guest arrow at
(18, 132) after restore and one native arrow at (276, 155) after leaving
the palettes. The Layers edge matched the original pixels. These were
settled frames retrieved over screen sharing. In a separate paced QEMU
run the Photoshop pointer was still behind at the 107 ms sample and had
caught up at 210 ms after rapid motion. The preceding build with the same
thread priorities also took about 200 ms to catch up in that test.

## What changed

* **Screen tracking.** The 68030 and 68040 kernel reports shared screen
  pages the guest accessed or modified. A read can precede a write without
  a reliable new modified bit in emulation. Counting both costs extra
  checks but avoids missing those writes. The [desktop](desktop.md)
  samples pixels as a cross-check and retains the old row scanner.
* **Refresh timing.** The server reacts to input, slows down on quiet
  screens and accounts for time already spent painting on slow video buses.
* **Full screen.** The server hides desktop overlays and centres the
  original Mac screen without scaling. When palettes match on 8-bit
  colour hardware, it can copy affected spans to the framebuffer without
  reading them back. The desktop retains control of video memory.
* **Background work.** A restored, idle [SimpleText or Photoshop](app-macs.md#cooperative-background-suspension)
  can pause for up to 120 ms at a time when it loses focus. Input wakes
  it. Networked Macs keep their normal timing.
* **Memory.** Cold starts can share unchanged pages of the installed
  read-only ROM. Patches use private copies. Restores keep their existing
  file-backed snapshot mappings. [Screen compression](snapshots.md)
  stores repeated rows once and saves disk space only for that payload.
* **Traps.** The kernel handles common exception returns and cache
  operations in assembly with the existing C fallback. See the
  [68030 and 68040 tests](performance-030.md) for instruction timings.

## Emulator results

The comparison uses the previous `a674a36` build and Phase 2. QEMU q800
ran at a synthetic instruction rate with 48 MB, 640 × 480 × 8, SCSI ID 3
and `-icount shift=8,sleep=off`. Each 512 × 384 workload ran five times
for 12 guest seconds per run. Each column gives a median. Total time is
the per-run poll count times the logged average, rounded to milliseconds.
A poll is a check for updates. It need not produce a new frame.

| Workload | Polls before → after | µs per poll before → after | Total ms before → after | Less time polling |
|---|---:|---:|---:|---:|
| Idle | 56 → 43 | 8,985 → 5,426 | 509 → 233 | 54% |
| 16 rows every 100 ms | 104 → 162 | 12,849 → 5,832 | 1,336 → 945 | 29% |
| Whole window every 100 ms | 98 → 154 | 63,792 → 24,147 | 6,286 → 3,727 | 41% |

The active cases checked for updates more often while spending less
time inside the poll routine. These measurements exclude time spent
in the application. Physical video memory, storage and input latency
can change the result substantially.

The standalone TrapLoad application used a separate 128 MB q800 with
`-icount 6`. Across five runs of each build the median workload went
from **31.7 to 30.6 seconds** (3.5% shorter). Median launch time was
18.5 and 18.4 seconds respectively. There is little evidence for a
startup improvement in this workload. The large gains on individual
trap instructions do not predict the speedup of an entire application.

### Boot coverage

The Quadra image booted through the Quadra ROM, Mac OS and Penguin
in QEMU with 32 MB and 64 MB. With three blank targets at IDs 0, 2
and 5, Linux found the ID 3 root on `/dev/sdc5` and started the desktop.
The IIcx image also reached the desktop using this ROM with 32 MB.

With **48 MB** the QEMU q800 ROM stayed on a white screen. The boot
disk still had zero reads when sampled, with or without the extra drives.
The previous Quadra disk reproduced the same behaviour. The 48 MB tests
therefore booted the kernel directly. They verified the Linux desktop,
the three prepared snapshots and duplicate-launch prevention. They
cannot establish whether this build boots on the physical 48 MB 610.

## Reproducing the tests

Build with `scripts/build.sh`, then follow the [Quadra build
instructions](app-macs.md#preparing-the-48-mb-quadra-test-image)
or the [IIcx build instructions](iicx-test.md). Save the build log
beside each HDA with its original `cmdline` line. The QEMU tests use
temporary overlays. Use a matching kernel for each disk.

```sh
make -C desktop test
python3 tools/desktop/dirty-test.py
python3 tools/desktop/phase2-test.py out/phase2/quadra --out out/phase2/quadra-guest
python3 tools/desktop/dock-autohide-test.py out/phase2/quadra --out out/dock-tests/current
python3 tools/desktop/phase2-test.py out/phase2/iicx --ram 32 --out out/phase2/iicx-guest
python3 tools/speed/display-polls.py out/phase2/quadra --kernel out/vmlinux
tools/trapload/make-disk.sh
tools/speed/trapload.sh out/phase2/traps
tools/speed/snow-traps.sh
```

QEMU uses a 68040 even for the IIcx disk. Snow verifies 68030 trap
handling and shared-page tracking on an emulated 8 MB SE/30. A separate
32 MB SE/30 boot checked the 24-bit warning and return to Finder.
Physical IIcx boot, NuBus video and both Macs' responsiveness remain
hardware tests.

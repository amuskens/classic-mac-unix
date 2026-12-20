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
   As root, `deskstat -u` also prints per-window counters from
   `/run/desk/desk.log`. Save these before shutting down since
   `/run` is temporary.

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
* **Background work.** A restored, idle [SimpleText](app-macs.md) can
  pause for up to 120 ms at a time when it loses focus. Input wakes it.
  Networked Macs and Photoshop keep their normal timing.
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

# Photoshop 3 on the Quadra 610

The test system is a 24 MHz 68040 Quadra 610 with 48 MB, Linux 6.18.68,
a 640×480 indexed 8-bit display and an 18 MB Photoshop guest. The app
runs from a prepared snapshot. Photoshop's blank RGB document is 504×360
pixels. The desktop continues to own the hardware.

## Measurements on the 610

The medians below are from one settled run of eight File menu cycles per
condition on the same machine. The original build was `09f7782`. Toolbox
counters were off. Only complete cycles contribute to both medians.

| Photoshop state | Build | Complete cycles | Open (ms) | Close (ms) |
|---|---|---:|---:|---:|
| Four palettes | Original | 8/8 | 714 | 497.5 |
| Four palettes | Updated | 8/8 | 231 | 140 |
| Four palettes and blank RGB document | Original | 6/8 | 833 | 877.5 |
| Four palettes and blank RGB document | Updated | 8/8 | 370.5 | 219 |

Two original document cycles could not be paired within the input
interval. On the updated build the slowest observed open took 394 ms
without a document and 452 ms with a document. The updated guest reached
its first idle point 25.6 seconds after launch from a prepared snapshot.
Startup and concurrent snapshot checks can still delay interaction.

All 16 canvas moves produced the expected crosshair on the final
windowed build. Median observation time was 122 ms (77–178 ms). In an
earlier comparison before the native arrow fix, the same test took
119 ms windowed and 110.5 ms fullscreen, with 16/16 matches in each.
These small samples compare Copland builds and display modes. No native
System 7 reference measurement was available.

On the updated build, four successive Invert commands on a solid RGB
image took a median 4.98 s windowed (4.40–5.22 s) and 5.01 s fullscreen
(4.65–5.26 s) to reach the two screen patches described below. Each run
started with black pixels. The difference is smaller than the sampling
interval. Neither run showed additional major faults for MacBox. There
is no original-build comparison for this edit. Both modes use the Linux
display driver and these results do not test direct hardware access.

## MacBox Spaces on the 610

The earlier fullscreen measurements above used the desktop at
`1a1e50a`. With dedicated [MacBox Spaces](desktop.md#macbox-spaces),
the same 18 MB Photoshop guest stayed alive through expansion, F9,
switching to Space 1, returning to Photoshop and restoring integration.
On that build the main thread changed from nice −2 to −10, then +15 offscreen,
−10 on return and −2 in integrated mode. The CPU counters continued
to advance in the background. The active guest still opened the File
menu and the Linux SSH connection remained usable. Starting a fresh
SSH connection with the Mac in front took 135 seconds from connection
to public-key authentication in one test. Reuse an existing connection
when timing guest work. The foreground priority is a scheduling weight,
so no particular share or login latency is guaranteed. The current
[Space policy](control-panels.md#cpu-priority) uses −2 in front to give
the guest's input and timer threads more opportunity to run. The login
time above describes the earlier policy.

After returning to integrated mode, eight of eight File menu cycles
completed. Median layout times were 205.5 ms to open and 143.5 ms to
close, with only the four palettes open. This is one run. The earlier
231 ms and 140 ms medians are close enough that further sampling would
be needed to attribute a change to this build. Menu layout timestamps
cannot time a direct comparison between these two presentation modes.

### Space cursor comparison on the Quadra 610

The test ran one Photoshop MacBox with a blank RGB document, using the
same guest binary and snapshot for both desktop builds. Each row gives
16 local RFB crosshair readbacks. Integrated mode ran first, followed by
the Space shortcut in the same guest. All 64 crosshairs appeared within
the two-second timeout.

| Desktop | Mode | Median (ms) | Range (ms) |
|---|---|---:|---:|
| `200af4e` | Integrated | 131 | 73–237 |
| `200af4e` | Space | 111.5 | 88–248 |
| Updated desktop | Integrated | 118.5 | 78–153 |
| Updated desktop | Space | 121.5 | 85–188 |

The two updated medians are close. The largest observed delays fell in
both modes, while the fullscreen median rose by 10 ms. One run per mode
cannot establish a repeatable gain. The changes to scheduling, sparse
display updates and menu repaint timing were tested together. These
measurements do not cover a busy second MacBox, filter speed, physical
mouse latency or a guest with exclusive access to hardware.
In a dedicated Space, layout messages update the saved window bounds
and display polling handles the visible changes separately.

For integrated MacBoxes, palette updates and reactivation now repaint
the app regions and menu instead of the full backing buffer. The host
test's two-window palette change submitted 100,860 pixels on an
800×600 indexed screen, down from 480,000. This measures repaint work,
not elapsed time. Hidden MacBoxes keep their new palette and geometry
without repainting the active desktop.

## What changed

* Opening a menu or moving a palette repaints the changed window bounds.
  The desktop removes overlapping areas before polling the shared guest
  screen. For large changes it can translate groups of four palette indices
  into framebuffer pixels without reading back video RAM. The PMMU and
  rotating audit still catch direct pixel writes.
* At an indexed palette edge, desktop polling updates the background saved
  under the native pointer. The arrow remains in video memory during the
  poll. Direct-colour guests retain the normal erase and restore path.
* MacBox combines desktop click coordinates and the button into one ADB
  notification. A single interrupt carries coincident 1 Hz and 60 Hz
  work. On this single-CPU system the emulation thread is the process
  leader. Helpers can signal it directly and sleep on a private futex
  only when a lock is contended.
* The 68040 flushes both caches by line for nonempty BlockMove ranges up
  to 128 bytes within a page. Linux rounds to 16-byte boundaries. Larger
  moves, page crossings and other CPUs retain page scope. This preserves
  coherency for generated code. The underlying QuickDraw routines and
  the ROM's general cache flush remain in use.

## Repeating the measurements

Build the utilities with the project's cross compiler. Run them on a
disposable test session with Photoshop in front and remote input enabled.
They use the local Unix socket. Disconnect any other screen viewer first.
The desktop needs verbose logging for the menu test.

```sh
m68k-linux-gnu-gcc -m68030 -Os -nostdlib -static -s -o menu tools/speed/quadra-menu.c
m68k-linux-gnu-gcc -m68030 -Os -nostdlib -static -s -DCANVAS -o canvas tools/speed/quadra-menu.c
m68k-linux-gnu-gcc -m68030 -Os -nostdlib -static -s -DINVERT -o invert tools/speed/quadra-menu.c
```

With File at (48,10), run the following on the Quadra. Use an individual
log for each run. Allow snapshot preparation to finish first.

```sh
./menu >events
tr -d '\000' </run/desk/desk.log | grep 'app Photoshop:' >>events
```

Run `python3 tools/speed/quadra-menu.py events` on the host. Four
surfaces are visible with the default palettes. Add `--base 5` when
there is also a blank document. Each timestamp precedes one local RFB
event. The endpoint is the desktop log after processing the corresponding
layout. This includes input handling, guest work and repainting but does
not measure scanout. The tool reports cycles that failed to complete
before the next event. Inspect those separately.

For `./canvas`, select the rectangular marquee tool and leave a blank
white RGB document at its initial position. The test alternates the
pointer between (180,130) and (240,160). Each of the 16 measurements
includes a local 15×15 pixel readback, repeated until the exact crosshair
appears or two seconds elapse. A line starting with M gives elapsed
milliseconds. An exclamation mark indicates a timeout. Control-Command-F
toggles desktop-managed fullscreen. To automate this from an integrated
window, build the same helper with both `-DCANVAS` and `-DSPACE`. It
presses Control–Command–F, waits three seconds before the first sample
and toggles back when finished. Both modes use shared RAM. Neither
measurement includes physical ADB input or SSH transport.

Run `./invert` **only on a disposable flat black or white RGB document**.
It sends Command-I four times, changing the image and undo history.
Leave the default document position and clear any selection. The timer
starts before Command goes down. Each I line gives milliseconds until two
15×15 patches at (157,154) and (380,286) both show the new colour. It
samples at 180 ms intervals plus readback time and aborts on a 30 second
timeout (!). This is an observation of two regions during an edit. It
doesn't establish the time spent in the filter or the end of repainting.
Close the test document without saving.

## Toolbox diagnostics

Enable `MACBOX_QD_PROBE=1` in a controlled test launch environment.
Use `SIGUSR2` on that instance's MacBox PID and compare the two
`qdprobe` lines bracketing the workload in the application log. Leave
the option unset for performance comparisons. The hooks run in the
restored guest only. Each saves the condition codes, increments a counter
and jumps to the previous handler. No Linux call is required per hit.
Preexisting patches remain part of the call chain. A new MacBox build
requires new snapshots.

Counts reflect the patched vectors. Custom drawing, cached addresses and
direct writes can bypass them, and a single operation can reach several
vectors. Counts cannot establish elapsed time in a routine. In a separate
physical-machine sample covering Cmd-N and Return, the counters increased
by 61 CopyBits, 63 StdBits and 6 CopyMask calls. A separate QEMU trace of
document creation found 7,809 of 10,336 BlockMove flushes eligible for
the 68040 line path. These are counts from different experiments.

For isolated correctness tests use `tools/appmacs/qdprobe-test.py`
with a matching initramfs. Supply `--photoshop --disk PATH` for the
Photoshop app disk. Use `tools/desktop/photoshop-pointer-test.py` with
a prepared image directory and `--document` for the cursor tests.
`tools/speed/irq-mutex-test.cpp` exercises contended private locks on a
Linux host. QEMU instruction pacing does not establish hardware speed.

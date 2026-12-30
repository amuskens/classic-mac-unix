# MacBoxes on machines with little RAM

The IIcx (20 MB, about 16 MB of MemTotal), the 16 MB SE/30 (about 12 MB)
and the 12 MB Duo 230 (about 8 MB) have far less memory than the Quadra.
This page describes how the universal image sizes MacBoxes on them, what
one and two Macs cost, and why. The steps by MemTotal are in
[universal-image.md](universal-image.md#first-boot-s05machine).

## Tiers

`S05machine` picks a tier from MemTotal at every boot and writes it to
`/run/copland/macbox.env`:

| Tier | MemTotal | For example | App Macs at once | Console Mac | Finder indexer | Reserve | Swap file |
|---|---|---|---|---|---|---|---|
| `tiny` | up to 12 MB | 12 MB Duo (8 MB), 16 MB SE/30 (12 MB) | 1, 2 MB each | none | off | 768 KB | 16 MB |
| `small` | 13 to 24 MB | 20 MB IIcx (16 MB) | 2, 2 MB each | 4 MB, alone | paused while a Mac starts | 1024 KB | 16 MB |
| `normal` | more | the Quadra | no limit | as before | on | none | none |

The new keys are `COPLAND_MEM_TIER`, `COPLAND_MEM_RESERVE` (KB),
`COPLAND_INDEX_PAUSE` and `COPLAND_SWAP_MB`. `COPLAND_MACS_MAX` is now 2
on the small tier, where it used to be 1. A 2 MB SimpleText Mac (System
7.5.3, minimal set) is the size the IIcx image already used. `COPLAND_MEM_MB` is the MemTotal the tier was chosen from, in MB, and
empty when it could not be read (the tier is then `normal`); MacBox
Settings' Bluebox default on a 68030 needs it over 24
([Sharing the Bluebox](control-panels.md#sharing-the-bluebox)).

## Admission

`macbox-app`, `macbox-local` and `macbox-start` use the same rule,
`/usr/share/copland/macbox-mem.sh`, and so does the overnight harness. A
Mac starts only if:

1. fewer than `COPLAND_MACS_MAX` Macs run (every process that runs
   `/usr/bin/macbox`, counted without a fork per process), and
2. MemAvailable plus half of the free swap covers what the new Mac needs
   and the tier's reserve stays free for the desktop. The swap credit is
   at most half of MemAvailable, so swap never carries most of a Mac: a
   Duo with 2.2 MB free is refused, swap file or not.

`macbox-run` (the named instances of [sandbox.md](sandbox.md)) has no
such check yet; it is meant for machines with more RAM.

What a Mac needs, in KB:

| Start | Need | 2 MB Mac |
|---|---|---|
| cold boot (no snapshot yet, a private Mac, the Bluebox) | RAM + 1536 | 3584 |
| clone of a snapshot | RAM / 2 + 1536 | 2560 |

A clone maps the snapshot's RAM `MAP_PRIVATE` over address 0. Pages it
only reads stay page cache, shared with every other clone of the same
snapshot, and the kernel can drop them and read them again. Only the
pages it writes become its own. The 1536 KB is macbox itself (threads,
heap, page tables, the sandbox helpers) and its 640x480 window in desk.
A larger or deeper screen adds what it costs beyond that. The console
Mac, a full System with the Finder, runs alone on the small tier, and is
refused while app Macs run.

Refusals name the reason, as before: "this Mac has RAM for two Macs at a
time; quit SimpleText first", or "not enough free memory for a 2 MB Mac
(3000 KB available, 2560 KB needed and 1024 KB kept for the desktop)".
Private Macs (`macbox-local`, a Finder-launched application) had no
check at all before this change. On the IIcx one started with 5 MB.

## Out of memory

If memory still runs out, the kernel's OOM killer now ends a Mac first:

- every macbox that `macbox-app` and `macbox-local` start has
  `oom_score_adj` 1000, the Bluebox 800;
- desk has -800 (`S49desktop`), and its programs inherit it: the Finder,
  the indexer, desk's SSH server, Terminal;
- the SSH watch of `S50remote` and its server have -800.

A Mac that is ended this way shows "unexpectedly quit" with SIGKILL and can
be started again; the desktop and SSH stay up. -800 is not -1000: if one
of desk's programs alone holds most of the RAM, it can still be chosen.

This also fixes the overnight harness on every machine: it runs at
-1000, and the Macs it started inherited that, so the OOM killer could
pick anything but them.

## Swap

`S07swap` makes `/var/lib/copland/swapfile` (16 MB, root's, 0600) on the
tiny and small tiers, once; later boots only run `swapon`. The file is
built as `swapfile.new`, checked (root's, the right size, no holes),
`mkswap`'d and renamed into place. `/etc/copland/no-swap` turns it off
and removes both files; `/etc/copland/swap-mb` holds another size (4 to
64), and a file of another size is cut or grown to it.

- **Written with the image.** `scripts/make-iicx.sh` and
  `scripts/make-universal.sh` set `SWAP_MB=16` for `scripts/make-hda.sh`,
  which puts a written `swapfile.new` on the root. The first boot of a
  IIcx or a Duo then only runs `mkswap`. On the IIcx (tier "small") the
  swap goes on right after the desktop has started (rcS runs `S07swap`
  after `S49desktop`, docs/cards-runbook.md, "Boot steps"), so an app Mac
  launched in the first minute may be refused for memory; on the Duo
  (tier "tiny") it is on before the desktop starts. The file is filled with 0xFF, not zeros: `mke2fs -d`
  leaves all-zero blocks out, and `swapon` refuses a file with holes (a
  zero-filled 16 MB file came out with no blocks at all). The Quadra 610,
  on the normal tier, removes it at its first boot. It takes 16 MB of the
  card's root partition (384 MB on the universal image, 320 on the IIcx).
- **Written on the Mac**, for other images or after a size change:
  `S07swap` writes it in 1 MB pieces at normal priority for at most 15 s
  (after the desktop has started, except on tier "tiny"), then the rest with one `dd` in the
  background, also at normal priority. It writes with `O_DIRECT`
  (`oflag=direct`, falling back to the page cache), so 16 MB do not push
  out the page cache a 16 MB machine runs from. The root needs the rest of
  the file plus 48 MB free.
- **A boot that stops part-way keeps what was written.** The next boot
  goes on from the last whole 64 KB block of `swapfile.new` (`dd seek=`
  cuts off a part block). The new file's name is synced before its
  blocks, and each 1 MB piece in the foreground ends with `fsync`, so a
  power cut keeps that progress (without the first, e2fsck found only a
  nameless inode in QEMU and the next boot began from zero). The
  background `dd` reaches the disk with the kernel's writeback; after a
  cut, e2fsck sets the file's size to the blocks it has, and the next
  boot goes on from there. The shutdown script stops a writer that is
  still running (its `dd` first, so no `mkswap` runs on a short file),
  then runs `swapoff` before it remounts the root read-only. A file that
  fails the check, `mkswap` or `swapon` is removed and made again at the
  next boot.

Before, the file was written once in the background at nice 19, and a
boot without a finished file deleted the part one. On the IIcx under load
(the overnight harness) such a `dd` gets a fraction of a percent of the
CPU (CFS weight 15 against 1024 for each nice-0 task): `/proc/swaps` was
still empty after 45 minutes (`out/iicx/2026-12-29/snow-load/`), and a
reboot before it finished started the 16 MB again from zero.

The trade-off of writing on the Mac: up to 15 s more on the first boot
without a written file, and the background `dd` then takes its share at
nice 0. With `O_DIRECT` it mostly waits for the disk, but the polled
5380's transfers cost CPU whoever asks for them. Write speed and the boot
time on a real IIcx were not measured; a 16 MB file in the image avoids
both.

Tests: `tools/overnight/test-s07swap.sh` (host, BusyBox ash, stand-ins
for `mkswap` and `swapon`) and `tools/appmacs/swap-file-test.py` (QEMU
q800 at `-m 20`, three boots of one disk: a power cut in the foreground
part or in the background `dd`, or a clean poweroff while it runs, then
going on, then reuse; `--staged` for a file from the image).

Without swap, every anonymous page stays in RAM: the idle parts of desk,
the Finder, the indexer and both Macs. With it, the kernel moves those
out and keeps the page cache that the desktop and the Macs run from. The
kernel already had `CONFIG_SWAP=y`; nothing in the kernel changed.

The kernel's Mac paths are safe with swapped-out Mac pages: the virq
delivery of patch 0150 writes the interrupt flags with page faults
disabled and falls back to the signal path if the page is not present;
every other access to Mac memory may fault and sleep.

### Why not zram

zram needs `CONFIG_ZRAM`, zsmalloc and the crypto API with a compressor in
every kernel, the Quadra's too, and the kernel is already about 4 MB of a
20 MB IIcx. A 16 MHz 68030 compresses slowly, and the pages that matter
most here (idle anonymous memory of desk and the Finder) are the ones a
swap file on the BlueSCSI holds just as well. Not done.

## The Finder indexer

On the small tier, `macbox-app` stops the user's `deskindex` (SIGSTOP)
while a Mac starts and continues it once the Mac reaches its idle point or
ends, at the latest after 900 s. The indexer's walk then does not compete
with the Mac's start for the CPU and the disk, or push the Mac's pages out
of the page cache. A stopped indexer keeps its memory, unless swap takes
it. On the tiny tier the indexer is off, as before.

## Memory budgets

Measured in QEMU q800 with `tools/appmacs/run-low-ram-tier-test.sh`
(2 MB SimpleText Macs, System 7.5.3 minimal set, 640x480x8, the desktop
in low-overhead mode). `-m 20` gives a MemTotal of 16252 KB, nearly the
IIcx's 16352 KB. The figures are KB; "Mac" is one macbox with its two
sandbox helpers.

| Stage, `-m 20` | MemAvailable, swap file | MemAvailable, no swap | AnonPages, no swap | Swap used |
|---|---|---|---|---|
| idle desktop | 9712 | 9684 | 1008 | 0 |
| one Mac | 8524 | 8260 | 2084 | 596 |
| two Macs | 7932 | 6740 | 3112 | 1504 |
| two Macs, 60 s later | 7900 | 6668 | 3128 | 1620 |
| both Macs quit | 9816 | 9400 | 1048 | 700 |

One Mac costs about 1.2 to 1.5 MB of MemAvailable: macbox's own
anonymous memory is about 550 KB, each sandbox helper (`macbox-ns`,
`macbox-init`) about 300 KB, and its window adds about 300 KB of shared
memory in desk. The 2 MB of Mac RAM is mostly page cache of the
snapshot, counted in MemAvailable as memory the kernel can take back.
With the swap file, the idle helpers of the first Mac and the idle parts
of desk and the Finder move out (1.6 MB), and the second Mac costs only
0.6 MB more.

`-m 16` (MemTotal 12196, a 16 MB SE/30): 6488 idle, 6068 with one Mac;
a second is refused ("one Mac at a time"). `-m 12` (MemTotal 8144, the
Duo): 2768 idle, and the first Mac is refused with its reason: 4218
counted with the swap credit, 3584 needed and 768 kept free.

QEMU's desk, Finder and indexer are lighter than on the real IIcx (the
Finder's RSS was 856 to 1728 KB in QEMU and 2072 KB on the IIcx), and
the IIcx showed 5416 to 7188 KB available at the idle desktop. The
estimate for the IIcx is therefore:

| IIcx, estimate | MemAvailable left |
|---|---|
| idle desktop | 5400 to 7200 |
| one Mac (needs 3584 cold, 2560 as a clone, plus 1024 kept) | about 4000 to 5800 |
| two Macs, no swap | about 2500 to 4300 |
| two Macs, swap file | about 3200 to 5000 |

At the low end a second Mac starts only with the swap file's credit
(for example 4000 KB + 2000 KB of swap ≥ 2560 + 1024), and with 2.5 MB
left the desktop is tight but not starved. If the IIcx has less free, the
second Mac is refused with the numbers instead of an OOM kill. None of
the times measured in QEMU say anything about the IIcx's 16 MHz 68030.

# NuBus card passthrough to macbox

Status: design plus a working feasibility prototype on QEMU q800 (68040)
(route P in [cards.md](cards.md)). A NuBus video card in slot C, with its
own declaration ROM and Mac driver, is passed through to macbox: Mac OS
inside macbox finds it, opens the card's driver, makes it a second screen,
and services all of its slot interrupts. Not tested on real hardware or on
the 68030. Section 10 has the evidence, section 11 the plan for the rest.

Goal: one macbox owns one real NuBus card. Mac OS inside macbox finds the
card through the card's own declaration ROM, loads the card's own driver
from that ROM (or from an extension) and drives the real hardware, as on a
real Mac. Linux keeps every other card, the CPU and RAM.

Labels used below: **[src]** cites a source, **[code]** is something read in
code (ours, Linux, QEMU or the F1ACAD13 Quadra ROM), **[test]** is something
we ran, and **[guess]** is an inference nobody has checked.

## 1. How Mac OS finds a card

Sources: *Designing Cards and Drivers for the Macintosh Family*, 3rd ed.
(Apple, 1992), chapters 8-10 (declaration ROM, Slot Manager, card
drivers); *Inside Macintosh: Devices* (1994), chapter 2 "Slot Manager"; the
Linux parser in `drivers/nubus/nubus.c`, which reads the same structures.

- **Slot space** [src]. Slots 9-E on the Mac II family (fewer on most
  models). Each slot has 16 MB of *standard slot space* at `0xFs000000` and
  256 MB of *super slot space* at `0xs0000000`. In 24-bit mode the standard
  space is seen through `0x00s00000` (1 MB). The Quadra 610/650/800 and
  QEMU's q800 offer slots C-E; the q800 built-in DAFB video sits on slot 9.
- **Declaration ROM** [src]. It sits at the top of the slot's standard
  space and is read top-down. The last bytes are the *format block*: offset
  to the sResource directory (a 24-bit self-relative offset), length, CRC,
  revision, format, test pattern `0x5A932BC7`, a reserved byte and the
  byte-lanes byte, which says which of the four NuBus byte lanes carry ROM
  bytes. A card with one lane (many cards, including Digidesign's) shows its
  ROM in every fourth byte.
- **sResources** [src]. The directory lists sResources by ID. ID 1 is the
  board sResource (category 1, board ID, vendor info, PrimaryInit). Other
  IDs (128 and up by convention) are functional sResources, each with an
  sRsrcType (category, cType, DrSW, DrHW), a name, a driver directory
  (`sMacOS68000` = 1, `sMacOS68020` = 2), sRsrcFlags (ID 7), MinorBase,
  MinorLength, and for video one or more mode lists.
- **Start Manager** [src]. At boot the ROM probes every slot by reading the
  format block. An empty slot answers the read with a bus error, which the
  Slot Manager's probe code catches. It then checks lanes, test pattern and
  CRC, builds the slot resource table (SRT), runs each board's PrimaryInit,
  and opens the drivers of sResources that have `fOpenAtStart` (sRsrcFlags
  bit 1, also the default when there is no sRsrcFlags). The boot screen's
  video driver is opened here too.
- **System file** [src, guess for 7.5.3's exact order]. The System runs
  SecondaryInit, loads 'INIT's (which may install drivers from disk for the
  card instead of the ROM driver) and InitGraf builds one GDevice per video
  sResource whose driver is open. The Monitors control panel lists those
  GDevices.
- **Address the driver uses** [code]. The ROM computes the card's base
  (dCtlDevBase) in `GetDevBase` (F1ACAD13 ROM+$5B3E). Without the
  `f32BitMode` flag (sRsrcFlags bit 2) it returns the 24-bit form
  `0xFss00000 + MinorBase`. With it, it returns `0xFs000000 + MinorBase`.
  The test card in this prototype first hung Mac OS because its ROM lacked
  `f32BitMode` (section 10).
- **Slot interrupts** [code, F1ACAD13]. Drivers register with
  `SIntInstall` (_A075) a SlotIntQElement (qLink, qType = 6, sqPrio, sqAddr,
  sqParm). The ROM keeps a queue head per slot at `[SlotQDT ($D04)] + $40 +
  4 * slot`, sorted by priority (ROM+$6E56). The VIA2 handler
  (ROM+$6E98/$6EAA/$6EC0) finds the interrupting slot and the dispatcher
  (ROM+$6EEC) calls each sqAddr with A1 = sqParm until one returns D0.W != 0.
- **Slot PRAM** [src]. Each slot has 8 bytes of parameter RAM (board ID
  plus 6 vendor bytes), initialised from the board sResource's sPRAMInit
  record. Drivers keep settings there (for video: depth and mode).

## 2. How Basilisk II fakes slots today

[code: `third_party/basilisk/src/slot_rom.cpp`, `rom_patches.cpp`]

- Basilisk builds a fake declaration ROM for **slot 0** at the end of the
  Mac ROM image (`InstallSlotROM`). It describes the Basilisk video driver
  (its DRVR is EMUL_OP glue into `video.cpp`), the Ethernet driver and
  others. Slot 0 is "the motherboard" to the Slot Manager.
- It **disables every real slot**: in `UniversalInfo`'s NuBus info table
  (F1ACAD13: table at ROM+$3C8C, original bytes `03 00 00 00 00 00 00 00
  00 01 01 08 07 07 07 00`) it writes `0x03` for slot 0 and `0x08`
  ("disabled") for all others, so the Start Manager never probes them.
- It **patches GetDevBase** (ROM+$5B78: `4e71 4e71 2401 605e`) so that
  every slot's base is just MinorBase, because Basilisk's slot-0 devices live
  in host memory, not at `0xF0000000`. It also patches ROM+$8C2E6.
- Interrupts reach Mac OS as level-1 interrupts through `EMUL_OP_IRQ` and
  `InterruptFlags` (60 Hz tick, Ethernet, audio). There is no VIA2 and no
  slot interrupt path.

Passthrough therefore has to undo two of these for one slot (section 5)
and add a slot interrupt path (section 7).

## 3. Address space: 32-bit slot space and TASK_SIZE

[code: Linux 6.18 `arch/m68k/include/asm/processor.h`, `head.S`, `mm/mmap.c`]

- macbox runs the Mac with **guest address = host address**: Mac RAM at 0,
  ROM after it, the ELF at `0x80000000`, ordinary mmaps from `0xC0000000`,
  the stack below `0xF0000000`. The card's standard slot space must
  therefore appear in the process at its real address `0xFs000000`, because
  the card's own driver computes it from the slot number.
- m68k Linux has `TASK_SIZE = 0xF0000000`, so no user mapping can reach
  slot space. The kernel uses **separate user and supervisor roots** (030
  TC with SRE, 040 URP/SRP) and maps NuBus `0xF8000000-0xFFFFFFFF` for
  itself with a supervisor-only transparent translation register (head.S:
  030 FCB2/FCM mask, 040 TTR_KERNELMODE). The top of the user space is
  therefore free; only the TASK_SIZE constant forbids it.
- **Patch 0050** (`CONFIG_M68K_USER_SLOT_SPACE`) raises TASK_SIZE to
  `0xFF000000` and pins `STACK_TOP` and the mmap search ceiling
  (`arch_get_mmap_end`) at `0xF0000000`. Ordinary mmaps and the stack stay
  where they were; only `MAP_FIXED` requests can go above `0xF0000000`.
  This answers the review note in cards.md (mmap landing in slot space).
  Slot F (`0xFF000000`) stays out: nothing uses it on these Macs.
  [test: QEMU q800 040 only; the 030 needs its own regression run.]
- **Super slot space** (`0x90000000-0xEFFFFFFF` for slots 9-E) is *not*
  mapped by default. Slots 9-B would land in a free part of macbox's layout,
  but C-E collide with macbox's mmap area and stack [code: macbox layout].
  The kernel driver offers it (`nubus_pt.super=1`, mmap offset 16 MB) for
  cards that need it; macbox does not use it yet.

## 4. The kernel driver (patch 0051, `drivers/nubus/nubus-pt.c`)

Not `/dev/mem`: that would expose the whole bus and RAM, needs
`CONFIG_STRICT_DEVMEM` off, and has no interrupt or ownership story.

- `nubus_pt=c` (or `nubus_pt=9,c`) on the kernel command line reserves
  slots. `drivers/nubus/bus.c` refuses every other driver on a reserved slot
  (macfb, mac8390, macsonic, ...), so Linux never touches the card.
- For each reserved slot with a card: misc device `/dev/nubus-pt-<slot>`,
  mode 0600. `open` needs `CAP_SYS_RAWIO` and allows **one opener**
  (`-EBUSY` otherwise).
- `mmap` offset 0: the 16 MB standard slot space, `remap_pfn_range` with
  `pgprot_noncached`, `VM_IO | VM_PFNMAP | VM_DONTEXPAND | VM_DONTDUMP`.
  The process asks for `MAP_FIXED_NOREPLACE` at `0xFs000000`.
- Interrupt forwarding, UIO-style: the kernel's handler for
  `IRQ_NUBUS_9 + slot - 9` does `disable_irq_nosync`, counts, wakes readers
  and sends SIGIO (fasync). `read` returns the 32-bit count (blocking or
  non-blocking, `poll` works). `write` of 1 unmasks, 0 masks. The slot is
  masked from boot (`IRQF_NO_AUTOEN`) until an opener unmasks it, and
  `release` masks it again: a card that Mac OS left interrupting before
  Penguin booted Linux, or whose macbox died, never reaches the handler.
  It can still hold its /NMRQ line low; on VIA2 machines the other slots
  are then served by polling (below). Unmasking while the card still
  asserts gives an interrupt at once (level semantics).
- `probe` refuses the slot that holds Linux's boot console
  (`mac_bi_data.videoaddr`).
- `arch/m68k/mac/via.c`: the VIA2 slot dispatcher no longer spins on a
  slot line that stays low (section 10, E and G).

**VIA2: one slot is masked without masking the others, and a line that
stays low cannot silence the others** [code: `arch/m68k/mac/via.c`;
test: section 10, F and G]. On VIA2 machines (Mac II, IIx, IIcx, SE/30,
Quadra 610/650/700/800/900/950, QEMU q800) all slot /NMRQ lines are ORed into one
edge-triggered input, CA1, and the VIA cannot mask one slot. CA1 sees a
falling edge only when a line goes low while **all** lines are high: as
long as any line stays low, no slot gets another interrupt. Upstream
Linux handles this by masking CA1 (every slot) while any slot IRQ is
disabled, and its dispatcher loops until every line is high, i.e. it
assumes every handler quiets its card at once. Neither holds for a
passthrough slot, which stays masked until the Mac driver has run: that
can be forever (Mac OS has interrupts off, the card's driver is not open,
macbox is stopped or died, or the card was left interrupting by Mac OS
before Linux booted and nobody has opened it). On a IIcx or Quadra that
would stall a NuBus Ethernet card (mac8390) or any other slot card.

Patch 0051 therefore:

- masks a passthrough slot **in software only**
  (`via_nubus_set_soft_mask()`): `disable_irq()` sets a bit, the
  dispatcher skips that slot, CA1 stays enabled;
- keeps one invariant: **whenever a slot line is left low, a poll runs
  until all lines are high again.** The CA1 dispatcher handles each slot
  at most 8 times per interrupt and never a disabled or software-masked
  one; if it returns with any line low (a masked slot, a slot with no
  handler, a disabled slot, a handler that did not quiet its card), and
  whenever a slot is masked or unmasked, at boot, and when the
  passthrough mask is set, it starts a timer. The timer reads the slot
  lines once per jiffy (10 ms at HZ=100 in the quadra profile, 16.7 ms at
  HZ=60 in the portable kernel), dispatches the slots that can
  be served, and re-arms itself while any line is low or any slot is
  disabled. Once all lines are high, the next assertion is a CA1 edge
  again, so stopping is safe;
- tracks each line: one held low for 5 s is logged once with the reason
  (`via: NuBus slot C has held its interrupt line for 5 s (masked for its
  user (nubus-pt)); polling the other slots every 10 ms`; other reasons:
  `no handler`, `disabled`, `its handler does not quiet the card`), and
  its release is logged too.

Side effects for ordinary Linux drivers: a card with no driver that
asserts (Mac OS left it on) no longer hangs the boot in the dispatcher;
while any slot is disabled with `disable_irq()`, the other slots are
polled instead of waiting for CA1 to be unmasked.

Cost: while a line is held, the other slots' interrupts are taken by the
poll, i.e. **up to 10 ms latency** at HZ=100 (the quadra profile) and
16.7 ms at HZ=60 (the portable kernel), and a handler whose card keeps
re-asserting is called at most HZ times a second. For a NuBus
Ethernet card (mac8390) that means much lower throughput and more
receive-ring overruns for as long as the passthrough card holds its line:
while macbox is stopped (SIGSTOP, Ctrl-Z), while Mac OS runs with
interrupts off, or while a card's VBL is left on with no macbox. In normal
operation macbox serves the card within about a millisecond and the
others get their CA1 edges as usual. A 100 Hz timer runs while a line is
stuck. Normal Linux drivers keep upstream behaviour otherwise. RBV
machines (IIci, IIsi) and the LC family's V8 mask per slot in hardware
and do not use this; the IIfx (OSS) masks per slot in
the OSS.

## 5. The macbox side (`macbox/basilisk/nubus_pt.cpp`)

Turned on by the prefs item `nubus c` or `MACBOX_NUBUS=c`. Hooks: init
after `InitAll` in `main_macbox.cpp`, a counter report on SIGUSR2, and one
call in `EMUL_OP_IRQ` (`emul_op.cpp`).

1. Open `/dev/nubus-pt-<slot>` and map 16 MB at `0xFs000000`
   (`MAP_SHARED | MAP_FIXED_NOREPLACE`).
2. Log the format block (lanes, test pattern) so a bad mapping is visible.
   Before any of this macbox checks that the ROM file is the F1ACAD13
   (Quadra) ROM, that its NuBus info byte for the slot can be read and
   does not disable the slot, and that ROM+$5B78 holds exactly Basilisk's
   GetDevBase patch. Otherwise it refuses passthrough and says why (no
   guessed flag byte, no half-patched GetDevBase). In the accounts world
   (macbox started as root, then running as the user) all of this, and
   the `open` that needs CAP_SYS_RAWIO, happens before the privilege
   drop; the fd and mapping stay valid afterwards.
3. Re-enable the slot in the ROM's NuBus info table: write back the byte
   the original ROM file has for that slot (read from the ROM file at
   UniversalInfo+12).
4. Make GetDevBase slot-aware (ROM+$5B78, Basilisk's patch
   `4e71 4e71 2401 605e`): it becomes `tst.b
   spSlot(a0); bne` to the ROM's own path at +$5BA6 (`0xFs000000 +
   MinorBase`, or the 24-bit form without `f32BitMode`), while slot 0
   (Basilisk's devices) keeps devBase = MinorBase. Then flush the code
   cache.
5. The Start Manager now probes the slot through the mapping, reads the
   real declaration ROM, and opens the card's driver itself. Nothing in
   macbox knows the card.
6. Interrupts: a helper thread polls the fd; when the card interrupts it
   sets `INTFLAG_NUBUS` and triggers a macbox interrupt. In `EMUL_OP_IRQ`
   macbox walks the slot's queue (`[$D04]+$40+4*slot`) and calls each
   `sqAddr` with A1 = `sqParm` (`Execute68k`) until one returns D0.W != 0,
   exactly as the ROM's dispatcher does, then unmasks the kernel line. If no
   handler claims it (driver not open yet, or no handler for that source),
   macbox unmasks anyway, at most every 100 ms: the card may have stopped
   asserting meanwhile (drivers quiet the card when they open), and if it
   has not, the kernel hands the interrupt straight back. An interrupt not
   serviced for 2 s (also: Mac OS has interrupts off) is logged once by the
   helper thread, and again when it settles. The interrupt path runs in a
   signal handler, so it does no stdio; neither does the SIGUSR2 report.
7. Debug only (`MACBOX_NUBUS_DEBUG=1`): the helper thread logs the GDevice
   list (`$8A8`) when it changes, with the slot of each GDevice's driver,
   so a test can see whether Mac OS made the card a screen. Every pointer
   it follows is checked to lie inside Mac RAM first (mapped at host
   address 0..RAMSize), so a stale or wild pointer while the Mac changes
   the list gives a wrong line, never a fault.

## 6. Bus errors

- A card that does not decode an address answers with a NuBus timeout, the
  CPU takes a bus error. In Linux user space that is a **SIGBUS** with the
  fault address on the 040 [code: `access_error040`, no ATC fault; test:
  `nubuspt-probe c berr` in section 10].
- On the **030**, `bus_error030` takes the "probably a 020 cas fault"
  branch for a user bus error on a valid page and sends `send_fault_sig`
  with a stale `thread.signo`. **Patch 0052** sets SIGBUS/BUS_ADRERR and the
  address there. Untested: QEMU has no 030 Mac, MAME or Snow (IIcx) is
  needed.
- **What Mac OS needs**: the Start Manager's probe and some drivers expect
  a 68k bus error exception (vector 2) that they catch with their own
  handler. macbox today treats SIGBUS as fatal. The plan (section 11, P4):
  on SIGBUS whose address is inside the passed-through slot, build a Mac
  bus error frame and enter the Mac's vector 2 handler. In the merged
  personality branch this is the same path as `mac_deliver()` for traps.
  The probe of a *present* card does not fault, so the prototype works
  without it; other slots stay disabled in the info table, so they are
  never probed.
- The 030's format $B frame cannot be "rerun" from user space; the Mac
  handler must skip the access, which is what the Slot Manager probe does
  anyway [guess: true for probe code, not for arbitrary drivers].

## 7. Slot interrupts into macbox

- Path: card /NMRQ -> VIA2 CA1 (or RBV) -> Linux `via_nubus_irq` ->
  `IRQ_NUBUS_x` -> nubus-pt handler (masks) -> fd readable -> macbox helper
  thread -> `SetInterruptFlag(INTFLAG_NUBUS)` + `TriggerInterrupt` ->
  `EMUL_OP_IRQ` (Mac level 1) -> slot queue -> `write(1)` unmask.
- The Mac sees the slot interrupt at **level 1**, not level 2 as on real
  hardware. Drivers do not care which level calls their sqAddr [guess], but
  code that raises SR to level 1 to block the VIA1 tick will now also block
  slot interrupts, which on real hardware it would not. Code that raises to
  level 2 to block slot interrupts still works. The ordering also differs:
  a slot handler can be called while the Mac is inside its own level-1
  code that expected to be preempted only by level 2 and above [not seen
  with the test card].
- **Kernel personality TRAP routing** covers only Mac RAM and ROM
  (`PR_M68K_MACOS_TRAPS`, RAMBaseMac..ROM end). Card code that executes in
  place from slot space (`0xFs......`) and uses `TRAP #n` would make a
  Linux system call instead of entering the Mac vector. Declaration-ROM
  drivers are copied into the system heap before they run, so this is rare
  [guess]; when P3b is built, add the passed-through slot range to the
  TRAPS range.
- **Merged world (personality branch)**: `SetInterruptFlag` already mirrors
  `InterruptFlags != 0` into `macbox_vcpu.pending` bit 1, so
  `INTFLAG_NUBUS` is delivered by the kernel's vcpu path with no extra
  code. A true level-2 delivery (vbr[24+2]) would need a second pending bit
  and a level-2 handler in the ROM's vector table: the ROM's own VIA2
  dispatcher cannot be reused because there is no VIA2 to read. Our own
  level-2 stub that walks SlotQDT would do it (P3b, not done).
- **Acknowledge**: the card's own Mac handler clears the card's interrupt
  source; only then does macbox unmask the kernel line, so a level-triggered
  /NMRQ cannot storm.

## 8. DMA and bus masters

68k Macs have no IOMMU. A NuBus bus master can read and write all of RAM,
including the kernel. Such a card passed through is **root-equivalent** for
whoever controls its driver, and its driver also expects Mac physical
addresses, which in macbox are Linux virtual addresses of the macbox
process (Mac RAM at 0 in the process is not physical RAM at 0).

- **Slave-only cards** (most video cards, Digidesign Sound Accelerator,
  Audiomedia) are fine.
- **Bus-master cards** (Radius Rocket, some SCSI/DMA and accelerator
  cards, [guess] RasterOps/SuperMac accelerators that blit from host
  memory) must be refused. There is no reliable way to detect mastering
  from the declaration ROM; we need a deny list by board ID plus the
  administrator's explicit confirmation.
- Translating DMA addresses would need the driver's cooperation
  (`GetPhysical`/`LockMemory` in Mac OS) plus pinned, physically contiguous
  macbox RAM. Out of scope.

## 9. Ownership, PRAM, security, 24-bit mode

- **Exclusive ownership**: slot reserved at boot (kernel command line), so
  no Linux driver binds; one opener at a time; the mapping dies with the
  process; release masks the slot until the next opener. Two macboxes can
  each own a different slot.
- **PRAM**: the card's slot PRAM bytes live in macbox's XPRAM image, which
  is per macbox and persistent, so the card's settings survive restarts of
  that macbox. They are not shared with the real Mac's PRAM, so the card
  may start with defaults once [guess: Basilisk's XPRAM layout keeps the
  slot PRAM area, unverified].
- **Security**: the device is 0600 root and needs CAP_SYS_RAWIO, so only
  an administrator can grant a card. With accounts (macbox-start runs
  macbox as root, which drops to the user once it has its devices), the
  slot comes only from root-controlled input (`/etc/macbox/prefs`, or
  `MACBOX_NUBUS` from the kernel command line); the user's macbox keeps
  the open fd. For a bus-master card that makes the user root-equivalent:
  grant only slave cards to users. A user's macbox, once sandboxed
  (roadmap), should receive an already open fd from a privileged helper
  (SCM_RIGHTS), with the grant written in admin-only config: "user X's
  macbox may own slot C". The card's driver runs inside Mac OS, so a
  malicious Mac program can program the card; for slave cards that only
  hurts the card, for masters it is root. Boot-time reservation also means
  a passthrough slot is never the Linux console (the driver refuses it).
- **24-bit vs 32-bit**: macbox always runs Mac OS in 32-bit mode.
  - Drivers with `f32BitMode` get `0xFs000000` bases and work.
  - Drivers without it get `0xFss00000` (the 24-bit form) from GetDevBase
    and must call `SwapMMUMode`/`StripAddress` themselves, as a 32-bit
    clean driver does. The Digidesign developer notes say their 1990
    driver "goes into 32-bit mode to access any card" but still returns
    24-bit bases to applications [src: Digidesign Developer Documentation
    4.0, April 1990, p. 57]. Software that then touches `0x00s00000`
    directly would hit Mac RAM in macbox. Mapping a 1 MB 24-bit window at
    `0x00s00000` is impossible because Mac RAM is there. Such software is
    out of scope [guess on how common it is].
  - The prototype's test card first hung Mac OS natively because its ROM
    lacked `f32BitMode`; real cards from 1990 on generally set it [guess].

### Plausible cards

| Card | Interface | Fit for passthrough | Notes |
|---|---|---|---|
| Digidesign Sound Accelerator (Rev A/B) | Slave-only, DSP56000 host port at slot+$80003 (byte lane 3), HREQ -> /NMRQ | Good | [src: Digidesign Developer Docs 4.0 pp. 43-44]: "a slave-only NuBus card ... can interrupt the main processor ... via a slot interrupt". Driver in the card's config ROM |
| Digidesign Audiomedia (Rev A/B) | As above plus shared DSP RAM readable by the Mac ("DMA circuitry" = Mac-side access to DSP RAM, not bus mastering) | Good | [src: same, pp. 54-57]. Software: Sound Designer II / Sound Tools (user must own it) |
| Digidesign Audiomedia II, SampleCell, Pro Tools (I) Audio Card, Pro Tools III Disk I/O + DSP Farm | DSP56k-based, slot interrupts; Pro Tools III cards talk to each other over the TDM ribbon | Plausible | [guess] slave-only like their predecessors. Pro Tools III is NuBus and 16-bit; Pro Tools 4.3 dropped NuBus [src: Sound On Sound "Pro Tools explained"; Gearspace thread]. Multi-card TDM systems need several slots, all passed through to one macbox |
| Third-party video (RasterOps, SuperMac, Radius, E-Machines, Apple 4•8/8•24) | Frame buffer + CLUT registers, VBL slot interrupt | Good | The case the prototype models. Gives macbox a second screen with real depth switching. Accelerated ones (8•24 GC) may master [guess] |
| National Instruments NB-MIO-16 and similar DAQ | Slave, interrupts | Plausible | [guess] LabVIEW 2/3 era instruments |
| MIDI/serial cards, Hurdler, SCSI cards | Slave mostly | Plausible | SCSI cards with DMA: refuse |
| Radius Rocket, DayStar/other accelerators | Bus master, own CPU | **Refuse** | Root-equivalent; also need the real Mac's memory map |
| Apple IIe Card | LC PDS, not NuBus | Out of scope | Needs Mac hardware beyond the slot |

## 10. Prototype results

Testbed: QEMU 11.1.2 `-M q800`, Linux 6.18 with patches 0050-0052, the
card is QEMU's `nubus-macfb` in slot C with **our own** declaration ROM and
driver (no Apple code), built by `tools/nubus-testcard/`:

- `mkrom.py` builds the declaration ROM (board sResource, one video
  sResource "Display_Video_Apple_QEMUTest" with sRsrcFlags =
  fOpenAtStart|f32BitMode, one 640x480x8 mode, the driver as
  `sMacOS68020`, format block with CRC).
- `driver.c` + `glue.S` are a freestanding PC-relative Mac video driver
  (Open, Control: SetMode/SetEntries/GrayPage/SetGray/SetInterrupt/...,
  Status: GetMode/GetEntries/GetPages/GetBaseAddr/..., VBL through
  SIntInstall). It only knows the card's registers.
- `qemu-card.py` runs QEMU with the card, takes screenshots of both
  screens, and can run monitor commands for debugging.

Evidence is under `out/` of the worktree that ran it (not in git; the
paths below are relative to it).

**A. Mac OS drives the test card natively** (no Linux, no macbox: QEMU
boots the Quadra ROM and System 7.5.3 from a disk image). [test]

| Run | Card ROM | Result |
|---|---|---|
| `pt-native3` | no card | Finder (baseline) |
| `pt-native2`, `pt-native4` | driver with VBL, no `f32BitMode` | QEMU aborts (`translate.c:650: insn_opsize`) after the Mac jumps to garbage |
| `pt-native5`, `pt-native6` | without VBL, then with `f32BitMode` | hangs at "Welcome to Macintosh"; card screen white |
| `pt-native12` | driver brackets card accesses with `_SwapMMUMode` | **Finder; desktop extends onto the card** (`shot-100s-card.png`: grey desktop pattern with rounded corners) |
| `pt-native13` | final ROM (also: MMU32Bit check, INTR_CLEAR before enabling VBL) | Finder, desktop on the card; the driver (unit 49, refNum -50, slot C) has taken **9681, later 13965 VBL slot interrupts** through the ROM's own VIA2 dispatcher; `MMU32Bit` = 0 (24-bit mode) |

The hang took four debug runs (`pt-native7` to `pt-native11`):
`-d int` showed the last A-line before the crash was the driver's
`NewPtrSys` and the first fault was a level-1 interrupt landing in
`ff00ff10`, our grey dither pattern; a build of the driver that stops in
Open (`HALT_IN_OPEN`) showed the DCE was right (dCtlSlot `0C`, dCtlDevBase
`FC000000`) but QEMU's `x` (via the Mac's MMU) read the exception vectors
at `0xFC000000`: **QEMU's q800 starts with zeroed PRAM, so Mac OS runs in
24-bit mode**, `0xFC001000` is RAM address `0x1000`, and the driver's
grey-page fill overwrote low memory. The fix (in `driver.c`) is what a
32-bit-clean driver does on a real Mac: `_SwapMMUMode` to 32-bit around
every card access, and never around traps or caller pointers. With
`f32BitMode` set the ROM hands out the 32-bit base and QuickDraw draws to
it. Under macbox the Mac is always in 32-bit mode and the driver skips
the trap (it checks `MMU32Bit`, `$0CB2`).

**B. Linux side** (QEMU q800, Linux 6.18 + 0050-0052, `nubus_pt=c`,
`pt-linux2.log`, `pt-linux4.log`). [test]

- `dmesg`: `nubus-pt: slots reserved for passthrough: 0x1000` and
  `nubus-pt slot.C: slot C (QEMU NuBus Test Card (apple-linux passthrough))
  passed through: /dev/nubus-pt-c, IRQ 59`. `/dev/nubus-pt-c` is
  `crw------- root`.
- `nubuspt-probe c`: maps 16 MB at `0xfc000000`, byte lanes `0f`, format
  block length 1856, CRC matches the recomputed CRC, test pattern ok, board
  name and the video sResource (`0003/0001/0001/5154`) read correctly.
- `nubuspt-probe c berr 500000`: the read of `0xfc500000` (a hole in the
  card) gives the kernel's `68040 bus error (ssw=101, faddr=fc500000)` and
  **SIGBUS with si_addr `0xfc500000`**.
- `nubuspt-probe d` / `9`: no device for an empty or unreserved slot.
- Slot interrupts (`pt-linux4.log`, after the via.c fix in section E):
  `nubuspt-probe c vbl 120` took **120 slot interrupts in 1.98 s
  (60.7/s)**, QEMU's 60 Hz VBL, each one read, acknowledged at the card
  and unmasked with `write(1)`. While a second `vbl 240` held the device,
  another opener got **`Device or resource busy`**. `/proc/interrupts`:
  `59: 360 mac nubus-pt-c`.

**C. macbox drives the card through passthrough** (`pt-linux2`: macbox
started by hand with `MACBOX_NUBUS=c` on the System 7.5.3 disk image as
`/dev/sda`). [test]

```
macbox: nubus: slot C mapped at fc000000; byte lanes 0f, test pattern 5a932bc7 (ok)
macbox: nubus: NuBus info for slot C: 08 -> 07
macbox: nubus: GetDevBase made slot-aware
macbox: nubus: GDevice list (MainDevice 00002124):
  GDevice 000090f0: refNum -49 slot 0 flags a800 rect (0,0)-(800,600) base c1012e00 depth 8 [main]
  GDevice 0000b940: refNum -51 slot 12 flags 2100 rect (0,0)-(640,480) base fc001000 depth 8 <- passed-through card
macbox: nubus: GDevice list (MainDevice 00002124):
  GDevice 000090f0: refNum -49 slot 0 flags b820 rect (0,0)-(800,600) base c1012e00 depth 8 [main]
  GDevice 0000b940: refNum -51 slot 12 flags a520 rect (-640,0)-(0,480) base fc001000 depth 8 <- passed-through card
```

(The GDevice lines are now printed only with `MACBOX_NUBUS_DEBUG=1`.)
The Start Manager inside macbox probed slot C through the mapping, found
the declaration ROM, opened the card's own driver (unit -51, slot 12 =
`$C`), and Mac OS made it a second screen placed left of the main one
(`pt-linux2/shot-120s-card.png` shows the Mac desktop on the card;
`shot-120s-main.png` is macbox's main screen, which shows the "not shut
down properly" notice because the test started macbox by hand without the
init script's cleanup). macbox itself knows nothing about the card.

With interrupts (`pt-linux4`, same setup, kernel with the via.c fix):

```
macbox: nubus: slot C: kernel IRQs 10541, serviced 10180, unserviced tries 0, no queue 0, pending 1
macbox: nubus: slot C: kernel IRQs 15937, serviced 15577, unserviced tries 0, no queue 0, pending 0
 59:      16063      mac      nubus-pt-c
```

The kernel count includes the 360 interrupts of the probe runs before
macbox started, so **every one of the 15577 interrupts during macbox was
serviced by the card driver's own SIntInstall handler** inside Mac OS
(about 60 per second between the two reports), none had to be retried.
After `kill` of macbox the device was free again and `nubuspt-probe c vbl
30` took 30 interrupts at 62/s: release unmasked the line. (Since the
fixes in F, release masks the slot instead and the next opener unmasks
it; the same check passes, see F.)

**D. Found on the way: QEMU's slot interrupt needs one deassert first.**
QEMU's VIA2 (`hw/misc/mac_via.c` `via2_nubus_irq_request`, CA1
negative-edge in `hw/misc/mos6522.c`) starts the CA1 line at 0, so a card's
first assert is not an edge and no slot interrupt is ever latched
(`pt-linux2`: `macfb_ctrl_write addr 0x104 value 0x4` traced, VIA2 never
read, IRQ 59 count 0). Both the test card's driver and `nubuspt-probe`
now write INTR_CLEAR before enabling VBL. Real hardware idles /NMRQ high,
so this is a QEMU modelling quirk [code]; with several cards QEMU also
drives CA1 from whichever slot changed last instead of ORing them.

**E. Found on the way: Linux's VIA2 slot dispatcher hangs on a masked
level interrupt.** With the first fix in place, `pt-linux3` hung Linux at
the first VBL: QEMU's monitor showed the CPU at SR `2200` looping in
`via_nubus_irq` (`arch/m68k/mac/via.c`), which re-reads port A until no
slot asserts /NMRQ, and calls the handler of a *disabled* slot again and
again. A level interrupt masked by its handler (the whole point of the
UIO-style forwarding) therefore locks the machine. Patch 0051 now
dispatches each slot at most 8 times per CA1 interrupt and never a
disabled or software-masked one; a line still low after that is left to
the slot poll (section 4). This affects any Linux driver that masks a slot
IRQ while the card still asserts it, and any card with no driver that
asserts (G), not only passthrough [code + test].

**F. Other slots keep their interrupts while the passthrough slot is
masked** (review fixes: software masking in via.c, slot masked until
opened and after release, macbox retry/timeout). QEMU q800 with **two**
test cards, slot C and slot D, `nubus_pt=c,d`; `nubuspt-probe c hold 8`
takes one interrupt from C and then neither clears the card nor unmasks
it for 8 s, so C holds its line low with the slot masked, as with a Mac
that has interrupts off or a driver that never acknowledges. Meanwhile
`nubuspt-probe d vbl` counts slot D's interrupts through the kernel.
[test]

| Run | Kernel | Slot D while C is held |
|---|---|---|
| `pt-twoslot-before.log` | the branch before the fix (`out/vmlinux-before-fix`) | `no slot interrupt within 2 s (after 0)`, **0 interrupts**: masking C masked CA1 for every slot |
| `pt-twoslot-after.log` | patch 0051 as now | **240 interrupts in 3.98 s (60.2/s)**; C: `no interrupt delivered while masked (ok)`; dmesg `via: NuBus slot C has held its interrupt line for 5 s while masked; polling the other slots every 10 ms`, then `no longer held` |

The same run also repeats B (ROM and CRC check, SIGBUS at `fc500000`,
60/s on C and on D, both at once: 60.4/s each).

QEMU does not OR the slot lines (section D: CA1 follows whichever slot
changed last), so in QEMU slot D's interrupts mostly arrive as CA1 edges
even while C is held; on real hardware the poll carries them. The poll
path itself is tested by the case where no edge comes in QEMU either: a
slot unmasked while its line is already low. `nubuspt-probe c vblon`
turns C's VBL on with nobody to acknowledge it (the edge goes by while the
slot is masked from boot), then `nubuspt-probe c pending` unmasks without
touching the card: `pending: interrupt delivered after unmask (kernel
count 1)` (`ptmb5.log`). That interrupt can only have come from the poll.

macbox with both cards (`ptmb3.log`, card in C left interrupting with
`vblon` before macbox starts, `MACBOX_NUBUS_DEBUG=1`): slot D took **600
interrupts at 50.8/s while macbox was booting** Mac OS and **300 at
60.2/s while macbox drove C**; macbox: `kernel IRQs 10161, serviced
10148, unserviced tries 84` (the 84 are the early interrupts before the
card's driver installed its handler, retried and then claimed); the
debug GDevice list shows the card as the second screen (`refNum -51 slot
12 ... base fc001000 <- passed-through card`); after `kill`,
`nubuspt-probe c vbl 30` took 30 at 61.7/s.

A driver that never claims the interrupt (`ptmb5.log`: test card ROM
built with `DRVFLAGS=-DNO_VBL`, so no SIntInstall handler, card left
interrupting with `vblon`): macbox logs `slot C interrupt not serviced
for 2 s (...); still trying`, retries ten times a second (`kernel IRQs
1211, serviced 0` after about 125 s), and slot D meanwhile took **300
interrupts at 60.2/s**.

**G. A masked slot asserting with no mask change, against a real Linux
driver in the other slot** (second review: the poll used to start only
from `enable_irq`/`disable_irq`, so a passthrough card asserting from
boot, or after its user had gone, starved every other slot; fixed by the
"line left low" invariant in section 4). Test kernels with
`tools/nubus-testcard/kernel` (`KERNEL_EXTRA=tools/nubus-testcard/kernel
scripts/build.sh` builds `out/vmlinux-test`; never shipped): slot D is
driven by `nubus-testcard`, an ordinary Linux NuBus driver with a level
slot interrupt (the test card's VBL, which it acknowledges in its
handler), and `nubus_testcard.assert=c` / `assert_late=c` turns on slot
C's VBL and leaves it unacknowledged, before or after nubus-pt has masked
C. `old` is patch 0051 before this fix (commit 2fe8afe), `new` is 0051 as
now; both on the tree merged with main (personality, accounts). [test]

QEMU's VIA2 drives CA1 from whichever slot line changed *last*, not the
wired-OR, so any acknowledge of D's card raises CA1 again and D's next
interrupt is an edge even while C holds its line. Only D's *first*
interrupt behaves as on hardware: `run=2` enables D's VBL without an
acknowledge first, so that interrupt makes no edge while C is low. That is
exactly the situation of the review: on hardware every interrupt of D
would be in it. The later interrupts in QEMU mostly arrive as edges; on
hardware the poll carries them (10 ms latency, VBL at 60/s fits).

| Run (`out/`) | Kernel | Case | Slot D |
|---|---|---|---|
| `t1b-old.log` | old | C asserting after probe, masked, no opener; D `run=2` | **0 in 20 s** (starved; no poll running) |
| `t1b-new.log` | new | same | **603 in 10 s, 1205 in 20 s** (60.3/s); dmesg `via: NuBus slot C has held its interrupt line for 5 s (masked for its user (nubus-pt)); polling the other slots every 10 ms` 5.0 s after C asserted |
| `t1-new.log` | new | same, D `run=1` | 604 in 10 s |
| `t1-old-early.log` | old | C asserting from boot (`assert=c`, before any driver) | **boot hangs** right after `NuBus: Scanning NuBus slots` (no prompt in 300 s; the upstream dispatcher loop on a slot with no handler, not checked with the monitor) |
| `t1-new-early.log` | new | same | boots; D 603 in 10 s, 1207 in 20 s; `slot C has held ... 5 s` at 5.13 s |
| `t1*-new.log` | new | `nubuspt-probe c hold 10` (an opener that never acknowledges: a Mac with interrupts off) | D 482-483 in 8 s (60.3/s) |

With macbox (`t3.log`, `t5.log`; disk `images/system753.dsk`; card C
asserting from boot, D driven by nubus-testcard from the shell prompt on;
`MACBOX_NUBUS=c macbox --user mac`, i.e. the accounts world: macbox opens
`/dev/nubus-pt-c` and maps the slot as root, then drops to `mac`):

- macbox: `slot C mapped at fc000000; byte lanes 0f, test pattern
  5a932bc7 (ok)`, `NuBus info for slot C: 08 -> 07`, `GetDevBase made
  slot-aware`, then `running as mac (uid 501 gid 20, 7 threads checked):
  no capabilities, no new privileges`. The fd and the mapping stay valid
  after the drop: Mac OS drew its desktop on the card (`t3/shot-200s-card.png`).
- Slot D over the whole run, sampled every 10 s: 603-607 per 10 s while
  Linux booted Mac OS and while macbox drove C (60.4/s).
- `kill -STOP` of macbox for 15 s (the Mac cannot serve the card at all,
  like a Mac with interrupts off): **D 905 in 15 s** (60.3/s), C's count
  frozen, `slot C has held its interrupt line for 5 s`, then after
  `kill -CONT` `slot C released its interrupt line` and C at 60.3/s again;
  macbox `kernel IRQs 11317, serviced 11309, unserviced tries 38`.
- `kill -KILL` of macbox (`t5.log`): release masks C, the card keeps
  asserting, **D 1205 in 20 s** afterwards.

The shipped kernel (`out/vmlinux`, no test driver) repeats B and F
(`pt-twoslot-r3.log`): ROM CRC ok, D 240 in 4.01 s (59.9/s) while C is
held, `no interrupt delivered while masked (ok)`, `pending: interrupt
delivered after unmask`, SIGBUS at `fc500000`.

**How to repeat**

```
tools/nubus-testcard/build.sh                 # out/nubus-testcard.rom (docker cross compiler)
scripts/build.sh                              # kernel with 0050-0052, initramfs with macbox, nubuspt-probe
# native Mac OS with the card (needs a bootable System 7 hard disk image):
python3 tools/nubus-testcard/qemu-card.py --rom-boot --disk HD.hda --out out/pt-native --shots 100
# Linux + macbox with the card passed through:
python3 tools/nubus-testcard/qemu-card.py --append "rootshell nubus_pt=c" --disk images/system753.dsk --out out/pt-linux \
    -c "nubuspt-probe c" -c "nubuspt-probe c vbl 120" \
    -c "MACBOX_NUBUS=c MACBOX_NUBUS_DEBUG=1 macbox --config /etc/macbox/prefs > /tmp/mb.log 2>&1 &" \
    --shots 150 --at "180:kill -USR2 \$(pidof macbox); sleep 2; cat /tmp/mb.log"
# another slot keeps its interrupts while the passthrough slot is held (F):
python3 tools/nubus-testcard/qemu-card.py --card2 d --append "rootshell nubus_pt=c,d" --out out/pt-twoslot \
    -c "nubuspt-probe c hold 8 & sleep 2; nubuspt-probe d vbl 240; wait" \
    -c "nubuspt-probe c vblon; sleep 1; nubuspt-probe c pending"
# G: a Linux driver in slot D while C is masked and asserting
KERNEL_EXTRA=tools/nubus-testcard/kernel scripts/build.sh        # out/vmlinux-test
python3 tools/nubus-testcard/qemu-card.py --kernel out/vmlinux-test --card2 d --out out/t1b \
    --append "rootshell nubus_pt=c nubus_testcard.slot=0xd nubus_testcard.assert_late=0xc" \
    -c 'T=/sys/module/nubus_testcard/parameters; echo 2 > $T/run; sleep 10; cat $T/count'
# (assert=0xc instead: C asserting from boot; add --disk images/system753.dsk and
#  -c 'MACBOX_NUBUS=c macbox --user mac --config /etc/macbox/prefs > /tmp/mb.log 2>&1 &'
#  for macbox, then kill -STOP / -KILL it and watch $T/count)
```

The serial console needs `rootshell` since the accounts merge (it logs in
`mac` otherwise).

On a real Mac: boot with `nubus_pt=<slot>` and put `nubus <slot>` in
`/etc/macbox/prefs` (or `MACBOX_NUBUS=<slot>`).

**Not tested**

- The 68030 (patch 0052, IIcx/SE/30 bus errors): QEMU has no 030 Mac.
  Needs MAME `maciicx` or the real IIcx.
- Real hardware of any kind, and any real third-party card.
- A Mac bus error from a passed-through card inside macbox (SIGBUS is
  still fatal to macbox).
- Opening the device as a non-root user: macbox opens it as root before
  it drops to the user (G); a process without CAP_SYS_RAWIO gets EPERM
  by the code, not run.
- The Monitors control panel itself (the GDevice list is what it shows).
- The software slot mask and the slot poll on real VIA2 hardware: QEMU
  does not OR the slot lines (G), so only the first interrupt of the
  other slot is a faithful test there; a card left interrupting by Mac OS
  before Penguin boots Linux on a real IIcx or Quadra, with the built-in
  or a NuBus Ethernet card in use, is the test to do.
- A real Linux NuBus driver for real hardware (mac8390) in the other
  slot: QEMU has no NuBus Ethernet card; G uses a test-only driver for
  the test card, which takes its interrupt the same way.
- The cost of the poll on throughput (mac8390 or SONIC while a passthrough
  card holds its line) was not measured.
- The ROM refusal paths in macbox (non-F1ACAD13 ROM, unknown GetDevBase
  code): there is no other ROM to try them with.

## 11. Plan for the rest

Numbered after cards.md's P1-P5.

- **P1 kernel (done here, 040 only)**: 0050 + 0051. Left: regression run
  on the 030 (TASK_SIZE change) and the 030 bus error (0052) in MAME or on
  the IIcx; resetting a card that keeps asserting after its owner exits
  (it now stays masked, other slots are polled, and it is logged); an
  admin-only sysfs knob or command-line list of refused board IDs (bus
  masters).
- **P2 macbox mapping and ROM (done here)**: re-enable the slot, slot-aware
  GetDevBase. Left: the F1ACAD13 offsets are hard-coded and checked by byte
  pattern (macbox refuses passthrough with any other ROM); other ROMs (IIcx's 97221136, LC II) need their offsets found the
  same way (UniversalInfo, GetDevBase) before passthrough works there.
  Several slots at once (one fd each).
- **P3 interrupts (path done here, see B and C for what ran)**: level-1
  delivery through `EMUL_OP_IRQ`. Left: measure latency on hardware;
  optional true level-2 delivery in the personality world (P3b, section 7).
- **P4 bus errors into Mac OS**: on SIGBUS inside the passed-through slot,
  build a 68040 access-error frame (format $7) or a 68030 short bus-error
  frame, enter the Mac's vector 2 handler, and resume where it returns. In
  the merged branch reuse `mac_deliver()`. Needed for cards whose drivers
  probe for optional hardware, and for the Slot Manager's probe of
  sub-ranges. 1-2 weeks [guess].
- **P5 policy and packaging**: admin-only config (`/etc/macbox/cards`:
  user, slot, allow), a privileged helper that opens the device and passes
  the fd to the user's sandboxed macbox (SCM_RIGHTS), `nubus_pt=` from the
  boot config, docs for users. Refuse known bus masters (Rocket, DayStar,
  SCSI DMA cards) by board ID.
- **Real cards**: first a slave video card on the Q610 (a RasterOps or
  Apple 8•24), then a Digidesign Audiomedia (slave, slot interrupts, ROM
  driver) with Sound Designer II owned by the user. Dump each card's ROM
  with `nubuspt-probe` first and keep it out of git.

## Sources

- Apple, *Designing Cards and Drivers for the Macintosh Family*, 3rd ed.,
  Addison-Wesley 1992 (declaration ROM, Slot Manager, drivers).
- Apple, *Inside Macintosh: Devices*, 1994, ch. 1 (Device Manager) and 2
  (Slot Manager).
- Digidesign, *Developer Documentation* version 4.0, 24 April 1990
  (bitsavers: `pdf/digidesign/Digidesign_Developer_Documentation_4.0_Apr90.pdf`),
  pp. 43-44 (Sound Accelerator: slave-only, host port offsets, slot
  interrupt), pp. 54-57 (Audiomedia: DSP RAM access, ROM driver, 32-bit
  mode).
- Sound On Sound, "Pro Tools explained, part 1"
  (soundonsound.com/techniques/pro-tools-explained-part-1): Pro Tools 4.3
  dropped NuBus.
- Gearspace, "Pro Tools III" thread (gearspace.com/threads/pro-tools-iii.37501):
  NuBus Pro Tools III is 16-bit; DSP Farms reused in later systems.
- Linux 6.18: `drivers/nubus/nubus.c`, `arch/m68k/mac/via.c`,
  `arch/m68k/kernel/head.S`, `arch/m68k/mm/fault.c`,
  `arch/m68k/kernel/traps.c`.
- QEMU 11.1.2: `hw/display/macfb.c`, `hw/nubus/*`, `hw/m68k/q800.c`.
- F1ACAD13 (Quadra 800) ROM, disassembled locally from the user's own ROM
  image; offsets above are ROM-relative.

# macbox: classic Mac OS as a native Linux/m68k process

macbox is the user process that runs a Mac ROM and System 7 directly on the
host 68030/68040, under Linux. It is Basilisk II's *native CPU, real
addressing* mode (the NetBSD/m68k and AmigaOS back ends), moved to Linux.
Mac OS runs in user mode. Every supervisor-only instruction, A-line trap and
driver hook comes to macbox as a signal, and macbox emulates it against a
virtual status register.

Citations are `file:line`. Basilisk paths are relative to
`~/repo/macemu/BasiliskII/src/`. Kernel paths are relative to
`linux-6.18.68/` (docker volume `apple-linux-work`).

## 0. Status

`macbox/macbox.c` implements milestone 1 (section 5). It builds cleanly with
the project cross compiler (`-m68030 -Os -static -Wall`, and also with
`-Wextra`). It has not run on a real m68k kernel yet.

As a smoke test it was run under **qemu-user** (`qemu-m68k` 10.0 in a
throwaway container, `-B 0x200000000 -cpu m68040`) with the Quadra 650 ROM.
It reached the milestone:

```
macbox: host CPU 68030, FPU yes, RAM 8 MB
macbox: ROM checksum f1acad13, version 067c, 1024 KB
macbox: -Q: replaced 1148 MOVE to/from SR words in the ROM
macbox: jumping to ROM at 4080002a
macbox: ROM reset entry reached (EMUL_OP_RESET)
macbox: MILESTONE 1 -- ROM reached the driver-install hook (ROM+0x1142)
  MemTop($108)=00800000 BufPtr($10c)=007fe000 SysZone($2a6)=00002000 ApplZone($2aa)=00002000
  ROMBase($2ae)=40800000 Ticks($16a)=3 Time($20c)=e74859f5 CPUFlag($12f)=3
  vectors: Line-A($28)=408099b0 Line-F($2c)=40802702 Lvl1($64)=40809b60 BusErr($08)=408026f0
  trap tables: OS($400)=4080b766 Toolbox($e00)=40809ae6
macbox: A-traps 636, priv ops 427, EMUL_OPs 92, F-line 0, IRQs 3 (deferred 0), ticks 11
```

The ROM's own Start Manager ran natively. It set up its vectors, the trap
dispatcher and the trap tables, ran the Memory and Resource Managers (636
A-traps went through the ROM's dispatcher via macbox's A-line frames) and
took three virtual 60 Hz interrupts through the patched VIA handler (Ticks=3).
With `-c` (continue) it ran another ~3.5 s and 210 interrupts. It then
stopped with a decoded hardware access:
`SIGSEGV: ? of 50f14800 (ASC (sound))`. This is the fake ASC that Basilisk
sets up in INSTALL_DRIVERS (`emul_op.cpp:260-268`), which is milestone 2.

qemu-user does not stand in for the kernel: it does not decode MOVE to/from SR
in user mode (its translator aborts), it aborts on privilege violations
instead of raising SIGILL, and it does not fill the kernel's format/vector
word. The test-only `-Q` switch works around this by swapping those opcodes in
the ROM for a private trap word. On real Linux/m68k, macbox runs **without**
`-Q`. The real test is in section 5.

(Review note: the "host CPU 68030" line above is only `detect_cpu()`'s
default, because the container's `/proc/cpuinfo` is not an m68k one. The ROM
was told 68030 while qemu executed it as a 68040. The 030 code paths have not
yet run under 030 semantics. In this run the `-Q` table also rewrote about
1148 ROM words by pattern, data included. Treat the run as a plausibility
check only.)

## 1. Address space of a macbox process

| Mac address | size | contents | why |
|---|---|---|---|
| `0x00000000` | RAM size (default 8 MB, at most 1 GB) | Mac RAM, including the low-memory globals and the vector table at 0..0x2800 | Real addressing: Mac address = host address. This is Basilisk's `RAMBaseMac = 0` case (`Unix/main_unix.cpp:705-731`) |
| `0x40800000` | 1 MB | patched copy of the ROM, read/write | where a Quadra/IIci sees its ROM; Basilisk can put it anywhere because its patches are relocated (`rom_patches.cpp:1071-1074`) |
| `0x50000000-0x5FFFFFFF` | — | **left unmapped** | the real Mac I/O space. Every unpatched hardware access faults and is decoded (VIA1, SCC, ASC…) |
| `0x60000000` | VRAM | frame buffer (M2): an fbdev mmap or a memfd shared with the compositor | NuBus slot space `0xF9000000+` is above Linux/m68k `TASK_SIZE = 0xF0000000` (`arch/m68k/include/asm/processor.h:51`). Basilisk patches GetDevBase so any base works (`rom_patches.cpp:1454-1471`, `video.cpp:396-399, 426-443`) |
| `0x6F000000` | 64 KB | scratch "hardware" (Basilisk `ScratchMem`) | the ROM's hardware-base globals and the nil-handle page point here (`rom_patches.cpp:1038-1057, 1270-1282`) |
| `0x80000000-0xEFFFFFFF` | — | macbox itself: static ELF text at `0x80000000` (ld default; `readelf` shows `LOAD 0x80000000`), heap, mmaps from `0xC0000000` (`processor.h:71`), stack, sigaltstack | Any PC ≥ `0x80000000` is host code. The signal handlers use this test |

Notes:

* **Low memory at 0.** Mapping page 0 needs `CAP_SYS_RAWIO` at mmap time
  (or `vm.mmap_min_addr=0`, no longer set). Done: macbox starts as root, maps
  page 0, opens its devices, then drops every capability and becomes the
  logged-in user (`--user`, docs/accounts.md). The mapping stays, and
  `mmap_min_addr` is the kernel default (4096) for the rest of the system. AmigaOS Basilisk had the same need and used chip memory
  at 0 (`AmigaOS/main_amiga.cpp:227-231, 324`).
* **No protection inside the box.** Mac code can scribble over macbox's own
  data at `0x80000000+`. It shares one address space, as in every
  native-CPU Basilisk. The protection boundary is the Linux process. A box
  that crashes takes down only itself, and the supervisor restarts it. A later
  option is to move the host side into a second process and keep only a tiny
  trap stub in the box (section 5, M5).
* **24-bit vs 32-bit.** The SE/30 and IIcx ROMs are "dirty" (version `0x0178`,
  256 KB). The local `retro-writer/emulation/se30rom.rom` header reads
  `…0000002a 0178`. Basilisk's real or direct addressing accepts only
  `ROM_VERSION_32` (`0x067c`) (`rom_patches.cpp:831-842`; ROM versions at
  `include/rom_patches.h:25-31`; its 24-bit handling exists only for the
  emulated CPU, `main.cpp:82-89`). The *host's* ROM does not matter: Linux
  never calls it, and the box loads a ROM file. **Decision: a macbox always
  runs a 32-bit-clean ROM in 32-bit mode, whatever the host machine.** Software
  that is not 32-bit clean is unsupported, as in Basilisk II.
  (A 24-bit box could alias one 16 MB memfd at every 16 MB boundary. But high
  bytes `0x80-0xFF`, which include the master-pointer "locked" flag, collide
  with macbox at `0x80000000+` and with `TASK_SIZE`, so this is not planned.)
* **Which ROM.** Use the 1 MB universal ROM **`F1ACAD13` (Quadra 610/650/800,
  version 067C)**:
  `~/repo/retro-writer/1993-02 - F1ACAD13 - Quadra, Centris 610,650,800.ROM`.
  Basilisk's patch set hard-codes ROM offsets for this ROM family. I checked
  the patch sites (`0x8c 46fc2700`, `0x9bc4 707f…`, `0xa296 52b8016a`,
  `0x1142 a000`, `0x1b8f4 207807f0`). They are identical in F1ACAD13, in
  `macemu/ROM/Quadra.rom` (420DBFF3, Quadra 700/900), in F1A6F343 (Q610) and in
  `PERFORMA.ROM` (06684214). Only F1ACAD13 has actually been run. The ROM file
  must come from the user's own machine.
* **A 040 ROM on an 030.** The universal ROM supports both CPUs. macbox
  rewrites the CPU-type probe at ROM+0x7c0 to `moveq #cpu,d7`
  (`rom_patches.cpp:1099-1102`), taking the value from `/proc/cpuinfo`. The ROM
  then takes its 030 paths on an SE/30 or IIcx.
  * 040-only instructions (MOVE16, CINV/CPUSH, 040 MOVEC registers, PFLUSH040)
    are line-F or illegal on an 030. They only appear on 040 paths, but macbox
    emulates them anyway. Basilisk's own SANE patch inserts a `cpusha`
    (`rom_patches.cpp:1510`).
  * 030 PMMU instructions (PMOVE/PTEST/PFLUSH) are privileged. macbox emulates
    them as "MMU off" (TC, CRP, SRP and MMUSR read as 0). Basilisk patches
    InitMMU and the PTEST users away (`rom_patches.cpp:1114-1154, 1489-1515`;
    `rsrc_patches.cpp:222-232`).
  * FPU: the SE/30 and IIcx have a 68882. Its FSAVE idle frame is
    `0x1F38xxxx` plus 56 bytes, while the 040's is `0x41000000`. macbox writes
    Basilisk's 4-byte `0x41000000` frame on every CPU
    (`Unix/main_unix.cpp:1609-1620`) and pops it the same way. The real FP
    registers never leave the FPU (Linux saves them per process), and the
    Process Manager saves them itself with user-mode FMOVEM. Risk: code that
    parses an 882 frame. On a host without an FPU (PowerBook Duo, 68LC040;
    `/proc/cpuinfo` says `FPU: none`) the Mac is told it has none, as
    Basilisk does with `fpu false` (`macbox/basilisk/host_fpu.h`,
    `docs/duo-230.md` "FPU"); `MACBOX_FPU=on|off` overrides.
  * Model: `productKind` is set from `-M` (`rom_patches.cpp:1034-1036`).
    Default 5 (IIci), which suits an 030 host. A Quadra-class host could say
    14 (Quadra 900).

## 2. ROM patches: what Basilisk does and what macbox needs

### The EMUL_OP mechanism

Basilisk marks every place where Mac code must call host code with an opcode
`0x71xx` (`include/emul_op.h:36-95`). This is MOVEQ with bit 8 set, which is
an illegal encoding. The CPU takes an **illegal instruction exception**
(vector 4, offset `0x10`). Linux delivers it as `SIGILL/ILL_ILLOPC`
(`arch/m68k/kernel/traps.c:1029-1033`). The vector offset, `0x10`, is in the
ucontext's `uc_formatvec` (`arch/m68k/kernel/signal.c:249-251, 857`).

macbox keeps exactly this encoding. A-line can't be used because it is Mac
OS's own trap space, and line-F is the FPU's (and the 040 FPSP's). Keeping
`0x71xx` also means every Basilisk patch table, driver stub and slot-ROM
driver works byte for byte.

The handler does not run host code in signal context. It pushes a
`M68kRegisters` block (d0-d7, a0-a7, ccr, pc) onto the Mac stack. It then
returns from the signal into an assembly trampoline that calls the C
`EmulOp()` as an ordinary function, with virtual interrupts masked. This is
the same scheme as Basilisk's NetBSD native mode: handler
`Unix/main_unix.cpp:1491-1522`, trampoline `Unix/asm_support.s:153-180`. Host
code can call back into Mac code with `Execute68k` and `Execute68kTrap`
(`Unix/asm_support.s:90-146`). For example, `InstallDrivers` calls
`DrvrInstall`, and the IRQ handler calls `DoVBLTask` (`emul_op.cpp:470-474`).
The AmigaOS port does the same through its task trap handler
(`AmigaOS/asm_support.asm:453-501`, `AmigaOS/main_amiga.cpp:699-729`).

Two differences from Basilisk:

* The trampoline honours a changed A7. EMUL_OP_RESET moves the boot stack to
  RAM+0x10000 (`emul_op.cpp:116`), and Basilisk's native trampolines drop that
  change (`asm_support.s:179`).
* If an interrupt became pending while host code ran, the trampoline ends in
  a private trap word (`0x71FE`). The handler then delivers the interrupt
  immediately instead of waiting for the next tick.

### Patch list (`patch_rom_32`, `rom_patches.cpp:1016-1661`)

| patch | lines | macbox |
|---|---|---|
| find UniversalInfo; disable NuBus slots; productKind | 1022-1036 | **M1**. Slot 0 is disabled as well, until the slot ROM exists |
| hardware bases → ScratchMem | 1038-1057 | **M1** |
| FPU optional | 1063-1067 | M1 |
| reset: `EMUL_OP_RESET; jmp ROM+0xba` (replaces `move #$2700,sr`) | 1069-1074 | **M1**. Builds BootGlobs and boot registers (`emul_op.cpp:87-119`) |
| skip GetHardwareInfo, VIA init; fake CPU test; BootGlobs clear | 1076-1112 | M1 |
| InitMMU ×3 | 1114-1154 | M1 |
| XPRAM reads, ClkNoMem → EMUL_OPs | 1156-1194 | M1. XPRAM lives in a host file (`-x`) |
| PATCH_BOOT_GLOBS, no SCC/IWM/SCSI/ASC init, no ext cache, DisableIntSources, SetupTimeK | 1196-1259 | M1 |
| system zone at RAM start; fake handle at 0; Speedometer hack | 1261-1296 | M1 |
| InitTimeMgr VIA, model-ID register reads | 1298-1325 | M1 |
| **InstallSlotROM** (video/Ethernet declaration ROM, at the end of the ROM, `slot_rom.cpp:229-450`) | 1327-1329 | **M2**. Needed for video |
| no NuBus probe, EnableOneSecInts, Enable60HzInts, EnableSlotInts | 1331-1367, 1444-1452 | M1 |
| CompBootStack / FIX_MEMSIZE | 1369-1391 | M1 |
| INSTALL_DRIVERS hook at ROM+0x1142 | 1393-1404 | M1 checkpoint. **M2** ports `InstallDrivers()` (`rom_patches.cpp:710-763`) and the fake ASC (`emul_op.cpp:240-269`) |
| InitADB VIA writes | 1406-1442 | M1 |
| GetDevBase frame-buffer mangling | 1454-1471 | M1 (needed by M2) |
| VIA2 writes | 1473-1487 | M1 |
| PTEST in BlockMove/SANE | 1489-1515 | M1 |
| MemoryDispatch | 1517-1524 | M1 |
| .EDisk scan | 1526-1537 | M2 |
| **.Sony/.Disk/.AppleCD driver stubs**, icons | 317-459, 1539-1556 | **M2** (with no disk this gives the "?" floppy) and **M3** (boot disk) |
| SERD serial drivers | 461-675, 1558-1567 | M3 |
| ADBOp, Time Manager, Microseconds, DebugUtil, SCSIDispatch, PowerOff | 1569-1621 | M1 (SCSI: "no bus" stub for now) |
| vCheckLoad hook → resource patches (`rsrc_patches.cpp`) | 1605-1617 | **M3**. System 7 needs them: Time Manager (`rsrc_patches.cpp:240-255`), VIA in vSoundDead (257-265), SCSI Manager (267-277), BlockMove PTEST (222-232), **SynchIdleTime idle** (59-79) |
| Put/GetScrap clipboard | 1623-1639 | M5 |
| VIA level-1 handler → "always 60 Hz" → EMUL_OP_IRQ | 1646-1659 | **M1** |

Mapping Basilisk's drivers onto Linux (M2-M5): `.Disk` → `pread`/`pwrite`
on an image or block device. SCSI Manager → `SG_IO` passthrough, done for
scanners and other non-disk devices in `scsi_macbox.cpp`
([scsi-passthrough.md](scsi-passthrough.md)); disks stay on `.Disk`. Video → fbdev mmap or a shared memfd. Ethernet (slot-ROM driver) →
`/dev/net/tun` tap. Serial (SERD) → a tty. Sound (.AOut/ASC) → OSS/ALSA.
ExtFS → a Linux directory. ADB → evdev.

## 3. Privileged instructions and interrupts

### Inventory

Basilisk's two native back ends list what System 7 and the ROM actually
execute in user mode: the AmigaOS dispatcher `AmigaOS/asm_support.asm:508-607`
and the NetBSD handler `Unix/main_unix.cpp:1524-1703`. macbox handles all of
them, and decodes effective addresses in general instead of a fixed opcode
list. It implements the full 020+ EA set, including memory-indirect.

| instruction | where / how often | macbox emulation |
|---|---|---|
| `ORI/ANDI/EORI #,SR`, `MOVE <ea>,SR`, `MOVE SR,<ea>` (privileged on 010+) | Everywhere: every critical section (`move sr,-(sp); ori #$700,sr; … move (sp)+,sr`). Basilisk's own patches add more (Time Manager, ADBOp). Interrupt handlers end with `move #$2700,sr`. | `vsr` holds T/S/M/IPL; the CCR stays in the real SR. Reads return `vsr\|CCR`. Writes split the value, then deliver any interrupt that the new mask allows |
| `RTE` | end of every interrupt and of every exception handler. Measured: once per 60 Hz tick | pops SR, PC and the format word from the Mac stack, adds the frame's extra length (table from `Unix/main_unix.cpp:1622-1637` and `AmigaOS/asm_support.asm:893-909`), then re-checks pending IRQs. Basilisk does not re-check |
| `MOVEC` | CACR around every cache flush. Measured: a `movec cacr,d1` / `movec d1,cacr` pair at ROM+0x9a7c on most code-loading traps. VBR once at boot (ROM+0x25f4) | virtual VBR, CACR, SFC, DFC, USP, MSP and ISP. MMU registers read 0. A CACR write calls `cacheflush(2)` |
| `MOVE USP` | rare | virtual USP |
| `FSAVE`/`FRESTORE` | Process Manager context switches, SANE | 4-byte idle frame. FRESTORE of a null frame resets the FPU in the ucontext |
| `PMOVE/PTEST/PFLUSH` (030), `PFLUSH/PTEST` (040) | boot (patched away), VM, MacsBug | "MMU off" |
| `CINV/CPUSH` (040) | after code loads (BlockMove, Segment Loader) | `cacheflush(2)` |
| `MOVE16` | 040 BlockMove only | emulated if it occurs on an 030 |
| `STOP #` | idle loops (rare in System 7, used by Power Manager code) | sets SR, then `sigsuspend()` until a virtual IRQ is deliverable. This is real idling |
| `RESET` | restart | ends the box (exit 0) |
| `MOVES` | rare | plain move |

Measured cost: the qemu-user run reached the milestone with 427 privileged
instructions for 636 A-traps. After that, while idle, each 60 Hz tick costs
SIGALRM, then EMUL_OP_IRQ, `move #$2700,sr` and RTE: **four signal deliveries
per tick, 240 per second**. This was measured *before* the Mac had started
(`has_mac_started()` false, so no DoVBLTask or VBL tasks ran). It is the
interrupt floor only. A booted System 7 that is "idle" in the Finder's
WaitNextEvent loop adds the VBL tasks' SR operations and a steady stream of
A-traps, so expect several times this until the idle patches (M3) and the
fast path (M5) exist. With trapbench's per-signal cost on an SE/30 the floor
is the fixed overhead per box. Two cheap reductions:

* patch the tick tail (`move #,sr; rte`) into one EMUL_OP;
* patch the ROM's FlushCache (ROM+0x9a7c) into one EMUL_OP.

### Interrupts

Basilisk's model (`include/main.h:69-82`): device code sets bits in
`InterruptFlags` (60 Hz, 1 Hz, serial, Ethernet, audio, timer, ADB, NMI) and
calls `TriggerInterrupt()`. The CPU side takes a **level-1 autovector
interrupt** whenever the virtual mask is 0:

* NetBSD: a SIGUSR1 handler builds a format-0 frame with vector `0x64` on the
  Mac stack, sets `EmulatedSR |= 0x2100` and jumps through vector `0x64`
  (`Unix/main_unix.cpp:1425-1450`).
* AmigaOS: the same from the task exception handler
  (`AmigaOS/asm_support.asm:207-226`, `main_amiga.cpp:528-531`).

The ROM's level-1 VIA handler is patched to treat everything as 60 Hz and to
call `EMUL_OP_IRQ` (`rom_patches.cpp:1646-1659`). That EMUL_OP does all the
work (`emul_op.cpp:452-520`): Ticks++, Time Manager, DoVBLTask, the 1 Hz disk
polls, serial, Ethernet, audio, ADB and NMI. Masked interrupts are not lost.
The flag stays set, and every SR write that lowers the mask re-triggers
(`STORE_SR`, `Unix/main_unix.cpp:1468-1472`).

macbox on Linux:

* **60.15 Hz**: `setitimer(ITIMER_REAL, 16625 µs)` → SIGALRM, the same period
  as Basilisk (`Unix/main_unix.cpp:950-960`, `AmigaOS/main_amiga.cpp:559`).
  The handler sets the flags, writes `Time` (0x20c) once a second, and calls
  `deliver_pending()`.
* **Safe points.** An interrupt is taken only if the interrupted PC is Mac
  code (< `0x80000000`) and the kernel frame is format 0. A signal that arrives
  as a page fault returns (format A/B on an 030, 7 on an 040) must not be
  redirected, because the instruction has to be continued. Otherwise it is
  deferred: re-checked at the next SR write, RTE, trampoline exit
  (`0x71FE`) or tick. All handlers run on a sigaltstack and block SIGALRM, so
  the kernel never writes a signal frame onto the Mac stack.
* **Time Manager**: a port of `timer.cpp` (`InsTime` 338, `PrimeTime` 433,
  `TimerInterrupt` 609-636). Tasks are checked from the 60 Hz IRQ, giving
  16 ms resolution, as Basilisk without `PRECISE_TIMING`. M3: a second POSIX
  timer, armed to the earliest wakeup, raises `INTFLAG_TIMER`. This is
  Basilisk's `PRECISE_TIMING` without a thread, and sound and MIDI need it.
* **Device completion (M3+)**: keep the process single-threaded. On a
  one-CPU 030 a helper thread only adds context switches. File descriptors
  (tap, evdev, tty, audio) get `O_ASYNC` + `F_SETSIG`. The handler only sets
  `INTFLAG_ETHER/ADB/SERIAL/AUDIO`. Data moves in `EMUL_OP_IRQ`, in ordinary
  host context. Disk I/O stays synchronous inside the driver EMUL_OP, as in
  Basilisk (`DiskPrime`).
* **Idle**: STOP and the SynchIdleTime patch (`rsrc_patches.cpp:59-79`,
  `emul_op.cpp:575-580`) block in `sigsuspend()`. Without them a box spins at
  100% CPU and starves the rest of Linux on a 16 MHz machine, so this is
  required by M3.

## 4. Exception vectors and frames

Mac OS owns 0x000-0x3FF. The ROM sets VBR to 0 and fills the table itself (the
trace shows `movec d0,vbr` at ROM+0x25f4, then the table loop at
ROM+0x25f8-0x2626). On a real CPU the vectors are never used for host
exceptions, because the host CPU's VBR belongs to Linux. macbox keeps a
virtual VBR and reads Mac handlers from `vbr + offset` in the box's RAM.

What Linux does with each exception that user-mode Mac code raises
(`arch/m68k/kernel/traps.c:1024-1104`), and what macbox does with it:

| CPU exception (offset) | Linux | macbox |
|---|---|---|
| line A (`0x28`) | SIGILL ILL_ILLOPC | **Mac trap**. Push format-0 frame `[SR=vsr\|CCR][PC = the A-line word itself][0x0028]` on A7 and jump to `*(vbr+0x28)`, the ROM's dispatcher (`0x408099b0` in the run above). Same as `Unix/main_unix.cpp:1476-1489` and `AmigaOS/asm_support.asm:385-400` |
| illegal (`0x10`) | SIGILL ILL_ILLOPC | `0x71xx` → EMUL_OP. `0x71FE` → interrupt point. Otherwise → Mac's illegal-instruction handler (bomb) |
| privilege (`0x20`) | SIGILL ILL_PRVOPC | emulate (section 3). An unknown opcode is a macbox bug, so it is fatal with a dump |
| line F (`0x2C`) | SIGILL ILL_ILLOPC | emulate FSAVE/FRESTORE/PMMU/cache/MOVE16; otherwise → Mac's line-F vector |
| TRAP #1-14 (`0x84-0xB8`) | SIGILL ILL_ILLTRP | → Mac vector, PC already past the TRAP |
| **TRAP #0** | **the Linux system call**: no signal | never reaches macbox (see below) |
| TRAP #15 (`0xBC`) | SIGTRAP TRAP_BRKPT | → Mac vector |
| div by zero, CHK, TRAPV (`0x14/0x18/0x1C`) | SIGFPE, format-2 frame, `si_addr` = instruction | → Mac vector with a synthesized format-2 frame |
| FPU exceptions (`0xC0-0xD8`) | SIGFPE | → Mac vector, format 0. AmigaOS just masks them (`asm_support.asm:335-341`) |
| bus error (`0x08`) | SIGSEGV/SIGBUS. Frame format A/B (030) or 7 (040) saved in `uc_extra` (`signal.c:965-966`) | M1: decode the address, and read/write from the SSW, then stop. Later: forward to the Mac bus-error vector with a format-0 frame, which shows the "bus error" bomb |
| address error (`0x0C`) | SIGBUS BUS_ADRALN | same |

How the Mac's dispatcher gets called from a SIGILL handler: the kernel
saves the user registers in `uc_mcontext.gregs`, and on `rt_sigreturn`
restores them. That includes A7 (USP), PC, and from SR **only the CCR byte**
(`signal.c:711-756`, the SR line at 745). The handler therefore:

1. writes the 68020-style exception frame into Mac memory below `gregs[R_SP]`
   and lowers `R_SP`;
2. sets `mb_vsr |= S` (Mac OS always runs "supervisor"), clears trace, and
   raises the IPL for interrupts;
3. sets `gregs[R_PC]` to the Mac handler;
4. sets `uc_formatvec` to a plain format-0 word. The kernel then discards any
   long fault frame it saved (`mangle_kernel_stack`, `signal.c:644-676`) and
   resumes at the new PC.

When the Mac handler finishes, its RTE traps (privilege), and macbox pops the
frame (section 3). Mac OS has a single supervisor stack (A7 = ISP, M = 0),
and macbox's single user stack matches it exactly.
`Execute68kTrap` enters the dispatcher at `*(0x28)+10` with the trap word in
d2 and the return address in a2 (`Unix/asm_support.s:119-146`).

**TRAP #0 and the sandbox.** Native execution means Mac code can execute
`trap #0` and make any Linux system call. Mac OS does not use TRAP #0 (A/UX
did), but a hostile or buggy program could. The box has to be confined by
the kernel:

* seccomp-bpf can read the **instruction pointer** of a syscall
  (`seccomp_data.instruction_pointer`). Allow syscalls only from macbox text
  (`0x80000000`–end of text); anything issued from `< 0x80000000` is killed.
  This only stops *accidental* TRAP #0 from Mac code. Hostile Mac code shares
  the address space. It can load d0-d5 and jump to any `trap #0` inside
  macbox's own text, such as a glibc syscall stub. It can also overwrite
  macbox's writable data, such as function pointers. Either way it passes an
  IP check. The real boundary is what the process can do with *any* syscall:
  a tight seccomp allow-list for the whole process, plus the items below.
* add `no_new_privs`, a box user, a mount namespace with only the box's
  disk images and directories, and no capabilities after page 0 is mapped.

## 5. Phased plan

**M0 (done).** `trapbench`: the cost of SIGILL for A-traps and SR ops.

**M1: ROM to the driver-install hook (this skeleton, `macbox/macbox.c`).**
Maps RAM/ROM/scratch, applies the boot patch set, sets up the virtual SR and
privileged-instruction emulation, exception frames, A-line dispatch, the
EMUL_OP trampoline, Execute68k(Trap), the 60 Hz IRQ, Time Manager, ADBOp,
XPRAM/clock, SCSI stub, and a fault decoder. Proof: the checkpoint message
with plausible low-memory globals, as in section 0.

*Test plan on a real kernel (main session; needs `out/`):*

1. Add this `macbox` and the ROM to the initramfs, e.g.
   `rootfs/root/q650.rom`. Mind the licence: test images only. Note that
   `scripts/build-in-container.sh` now **skips** `macbox.c`, because
   `/usr/bin/macbox` is the Basilisk-based build from `macbox/basilisk/`.
   Build this skeleton by hand with the compile command in the file header
   and install it under another name, e.g. `/usr/bin/macbox-m1`.
2. On QEMU `q800`, which has a full 68040 and a real kernel:
   `macbox -r /root/q650.rom -m 8 -t 2>&1 | tail -40`. Use no `-Q`.
   Expect `EMUL_OP_RESET`, ~600 A-traps, `MILESTONE 1`, and `ROMBase=40800000`,
   `MemTop=00800000`, `SysZone=00002000`. Ticks should be roughly the elapsed
   time × 60 since interrupts were enabled. Exit code 0.
3. Repeat with `-c`. Expect the ASC fault at `0x50f14800`. This is the M2
   entry point.
4. Run `macbox -P` (unpatched ROM). Expect an immediate decoded hardware
   fault. This checks the SIGSEGV path and the SSW read/write decoding on the
   real kernel frame formats.
5. On Snow (SE/30, 68030+68882, `cpu_type` 3) and then on real hardware:
   repeat 2-3 and time them. Check that `/proc/cpuinfo` detection says 680**3**0
   and that PMMU and FSAVE emulation get exercised (`-t` lines with
   `f0xx`/`f3xx`).
6. Failure triage: `-n N` stops after N events with a register dump and the
   last 32 events. `-T` traces every A-trap.

**M2: picture.** Port InstallDrivers and InstallSERD (fake ASC,
DrvrInstall of `.Disk`/`.AppleCD`, Microseconds/DebugUtil via
SetOSTrapAddress), the `.Sony` stub (no drives), and `slot_rom.cpp` with one
fixed mode (640×480, 1 and 8 bpp). Add the video driver EMUL_OPs (`video.cpp`
driver Open/Control/Status) and a frame buffer memfd at `0x60000000`, dumped to
a PPM file on SIGUSR1 and at exit. **Proof: a PPM showing the gray desktop
pattern and the blinking "?" floppy**, the Mac's "no boot disk" screen.

**M3: System 7 boots.** `.Disk` on an HFS image (System 7.1 or 7.5 from the
local `.hda`/`.dsk` files), vCheckLoad plus `rsrc_patches.cpp`, the
SynchIdleTime idle patch, `PRECISE_TIMING` Time Manager, ADB from evdev.
Proof: Finder desktop in the PPM / on `/dev/fb0`. This is the point to measure
trap rates with real apps.

**M4: console box on hardware.** Video direct to `/dev/fb0` (DAFB on q800,
the SE/30 internal 512×342×1). Mouse and keyboard from evdev. Run on Snow
SE/30 and then a real Quadra over BlueSCSI. SCSI Manager → `SG_IO`
passthrough to real devices.

**M5: fast path and sandbox.** Kernel "Mac personality" (an m68k patch). In
tasks with that personality:

* the trap entry for line A writes the format-0 frame onto the user stack and
  jumps to the vector itself, with no signal;
* ORI/ANDI/MOVE SR and RTE are emulated against a per-task virtual SR in the
  kernel;
* virtual IRQs are delivered by the kernel on return to user mode.

That removes about 90% of the signal deliveries measured above. Add the
seccomp IP filter, an optional split into box and host processes, tap
networking, ExtFS, and the clipboard.

**M6.** Several boxes, and a window server that composites their frame
buffers.

## Open questions

* Whether any System 7 code path depends on an 882-format FSAVE frame.
  macbox writes 040-style frames everywhere, like Basilisk.
* Bus-error forwarding. A synthesized format-0 frame is enough for the bomb
  dialog. Code that expects to *resume* after a bus error (a few INITs probe
  hardware this way) would need the decoded access emulated or skipped.
  m68k has no skip helper in Basilisk's `CrossPlatform/sigsegv.cpp:490-516`
  (it only extracts the fault address).
* ROM writes. The ROM is mapped read/write, so stray writes silently modify
  it, which differs from hardware. Making it read-only needs an
  instruction-length decoder to skip the faulting write.
* Executor (a reimplementation) is not present locally. Only Retro68's
  launcher stubs mention it (`toolchain/Retro68/LaunchAPPL/Client/Executor.cc`).
  Basilisk II is the only reference used here.

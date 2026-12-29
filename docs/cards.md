# NuBus and PDS cards: support status and plan

Research round of 2026-12-16 (read-only survey of Linux 6.18.68, Basilisk II, QEMU 11, MAME sources and vintage Mac references). Nothing here is tested on real hardware yet. The review corrections at the end override the plan where they conflict.

## Work item status (2026-12-17)

The work items W0-W10 and P1-P5 are listed in section 7. Done in this round:

| item | status | where |
|---|---|---|
| W0 runbook | **Written**; the hardware run itself is the user's | docs/cards-runbook.md: main screen and depth, MODE32 on the IIcx, Q610 7-inch adapter limit (unverified), slot-IRQ/EtherTalk boot hang, serial console speed, what to send back |
| W1 card report | **Done** (QEMU only) | `rootfs/usr/bin/nubus-report` (BusyBox sh, ~15 KB): per slot the board name, vendor/part/revision/date (with `nubus.populate_procfs=1`), IDs and their names (Linux and NetBSD ID tables), the bound Linux driver and netdev, the status from this matrix, the slot-IRQ warning for cards without a driver, and an `UNIDENTIFIED` block for display cards with an unknown DrHW (the "TrueColor 24" path). `--full` adds dmesg, /proc, sysfs and hex dumps of every `/proc/bus/nubus` resource. `/etc/init.d/S10cards` prints one line per card at boot plus the palette warning; `cardreport` on the command line also writes `/var/log/nubus-report.txt` and `/home/mac/Mac/nubus-report.txt` (the Mac's "Unix" volume; `/home/mac/nubus-report.txt` before the sandbox moved the share to `~/Mac`). `tools/cards/mock-root.py` fakes /proc and /sys to test it without a Mac; `tools/cards/mkdeclrom.py` makes synthetic declaration ROMs for QEMU |
| W2 missing CLUT | **Done** (QEMU only) | `patches/kernel/0040`: macfb reports `FB_VISUAL_STATIC_PSEUDOCOLOR` and fails FBIOPUTCMAP with -EINVAL when it has no CLUT writer at 2/4/8 bpp, and logs `macfb: no palette (CLUT) driver for ... choose Thousands or Millions ...`. macbox (`video_fbdev.cpp`) detects it (or a FBIOPUTCMAP error, or "Generic NuBus" on an old kernel), writes a warning to its log and to the kernel log, keeps running at that depth and drops Mac palette changes (logged once). It does not declare the device fixed-CLUT to QuickDraw (not investigated) |
| W4 macfb fixes | **Done** (QEMU for the address match and the Toby name check; super slot space by code review only) | `patches/kernel/0041`: the card holding the frame buffer is found by address first (standard slot space or super slot space `0xs0000000-0xsFFFFFFF`, slots 9-E), whatever its sResources say, so onboard DAFB/V8 CLUT registers are never written for a card's frame buffer; logs `macfb: frame buffer is on the card in slot X (name)`. A Toby DrHW with board name "Samsung 768" gets no Toby palette and other non-"Toby frame" names a warning, as in NetBSD `grf_nubus.c` |
| W3, W5-W10, P1-P5, V1 | not started | |

Test evidence (QEMU 11 q800, kernel 6.18.68 with patches 0001, 0002, 0040, 0041, merged with the round-2 integration branch) is in section 8 at the end.

# NuBus / PDS card support plan for apple-linux (macbox)

Research only: nothing in the repo was changed. Kernel line numbers refer to linux-6.18.68 in the `apple-linux-work` volume.

## 0. What "a working driver" means here

Inside macbox, Mac OS never sees a physical card:
- macbox turns off NuBus slots and installs only its own virtual slot ROM (docs/macbox-design.md:171,181-182).
- It draws into Linux `/dev/fb0` (macbox/basilisk/video_fbdev.cpp).
- It reaches the network through Linux sockets via slirp (docs/networking.md).
- It always runs the F1ACAD13 ROM in 32-bit mode, whatever the host (docs/macbox-design.md:92-106).

So today a card "works" only through Linux:
- **Video:** Mac OS on the real ROM sets the card's mode before Penguin runs. Linux `macfb` then uses that framebuffer as-is. Colours at 2/4/8 bpp are right only if macfb can write the card's colour table (CLUT).
- **Ethernet:** any Linux netdev works, because macbox's slirp uses ordinary Linux sockets.
- **Everything else** (IIe Card, sound, SCSI, serial): there is no path today.

There are three possible routes for a card:
- **L, Linux driver:** macfb or a netdev, used by macbox as today.
- **P, passthrough:** macbox maps the real slot and runs the card's own declaration ROM and driver. Design and a QEMU q800 (040) prototype: [nubus-passthrough.md](nubus-passthrough.md).
- **V, virtual multi-monitor:** several Linux fbdevs exposed as several Basilisk monitors. This is a design only.

## 1. Cross-check of the four research reports

The reports agree on the main facts. I re-checked these points against the source:
- **macfb gives a CLUT to only three NuBus cards.** These are MDC (0x0019), TFB/Toby (0x0001) and JET (0x0029, the DuoDock's built-in video, not the 8•24 GC: `include/uapi/linux/nubus.h`) (`drivers/video/fbdev/macfb.c:655-686`). Everything else is "Generic NuBus". Confirmed.
- **FBIOPUTCMAP on a Generic card fails silently.** At 2/4/8 bpp, `macfb_setcolreg` returns 1 when no `macfb_setpalette` exists (macfb.c:452-458). `fb_set_cmap` breaks out of its loop but returns 0 and copies the map (`core/fbcmap.c:250-265`). Confirmed.
- **macbox can neither see nor avoid that failure.**
  - `fbdev_monitor_desc::set_palette` sends FBIOPUTCMAP only when `fb_fix.visual == FB_VISUAL_PSEUDOCOLOR`, and ignores the result (macbox/basilisk/video_fbdev.cpp:66-82).
  - So if macfb reported STATIC_PSEUDOCOLOR, macbox would skip the call silently rather than fix anything. The kernel fix and the macbox change have to go together.
- **The Ethernet ident tables are as reported** (mac8390.c:164-215, macsonic.c:376-399). One point needs a decision on real hardware: a card with DrSW 1 (`NUBUS_DRSW_APPLE`) and a DrHW other than 0x10f or 0x109 falls into mac8390's `default: MAC8390_APPLE`, and mac8390 probes before macsonic. That includes DrHW 0x110 (SONIC). It matters only if one of your LC-PDS cards reports DrSW 1 / DrHW 0x110 and also has a MAC-address resource 0x80. Unverified.
- **Network depends only on a Linux netdev.** docs/networking.md and rootfs/etc/init.d/rcS (eth0 only) confirm it.
- **Where the reports differ, it is only in emphasis:**
  - linux-video and testbeds recommend more macfb CLUT drivers.
  - passthrough argues that passthrough is the only general route for third-party and second cards.
  - These do not conflict. The plan below does the cheap Linux fixes first and keeps passthrough as the long-term route for cards without documentation and for second screens.
- **Testbed claims that add to linux-other:**
  - MAME emulates the Apple Ethernet NB Twisted-Pair (`enetnbtp`). That is the one Apple card with no Linux driver, so it can be tested in MAME if you have the card ROM.
  - QEMU's `nubus-macfb` with `romfile=` already reproduces the "Generic NuBus" path (testbeds runB.log, `fb0: Generic NuBus frame buffer device`).

**Not verified by anyone:**
- Which pseudo-slot a card in the Q610 PDS or NuBus adapter, or in the LC II PDS, appears in. It is believed to be E.
- Toby and JMFB palette details at 2/4 bpp, and DAFB at 2/4 bpp.
- Pixel layout at 24 bpp on third-party cards.
- Every statement about real third-party cards. No card ROM of any kind is on disk.

## 2. Compatibility matrix

Status today means kernel 6.18.68 with this project's config, booted by Penguin.
- "FB ok" means the framebuffer works at the depth chosen in Mac OS before boot.
- "CLUT" means 2/4/8-bpp colours are correct.

### Video

| Card | Bus / ID (DrHW) | Your machines | Route | Status today | Gap / next step |
|---|---|---|---|---|---|
| Quadra 610 onboard DAFB | onboard | Q610 | L | FB ok, CLUT ok (macfb.c:144-187,702-713). QEMU q800 shows `fb0: DAFB` at 800x600x8 | 2/4 bpp index mapping untested (QEMU `-g` test); 16 bpp untested (not in QEMU) |
| LC II onboard V8 | onboard | LC II | L | FB ok, CLUT code present (macfb.c:190-218,718-722) | Never run in any emulator or on hardware. No LC II ROM on disk for MAME. Real LC II test |
| Apple Macintosh II Video Card (Toby/TFB) | NuBus 0x0001 | IIcx, Q610 adapter | L | FB ok, CLUT ok at 8 bpp (macfb.c:278-303) | Index not inverted, while MAME's model inverts it. 2/4 bpp ordering unverified. Clones that claim 0x0001 (Samsung 768) would get the wrong code. Test in Snow `--toby` with ROM 342-0008 |
| Apple Display Card 4•8 / 8•24 (JMFB) | NuBus 0x0019 | IIcx, Q610 | L | FB ok, CLUT ok (macfb.c:255-275). 24-bit shown as 32 bpp truecolour | LUT byte lane (+0x200200 address, data byte) not checked against hardware. Test in Snow (default card, ROM 341-0868) |
| Apple 8•24 GC (accelerated) | NuBus 0x001D (not in Linux headers) | IIcx, Q610 | L (Generic); P long-term | FB ok; **no CLUT** | Registers undocumented and not in MAME. Use Thousands/Millions, or passthrough |
| Apple 24AC | NuBus 0x002B | IIcx, Q610 | L (Generic); P | FB ok; no CLUT | Registers unknown |
| Apple Hi-Res Monochrome / Hi-Res / Portrait / Two-Page | NuBus 0x14 / 0x13 / 0x17 / 0x06 (names from Linux comments only) | IIcx, Q610 | L | FB ok; 1 bpp ok; grey depths show whatever CLUT Mac OS left | MAME `m2hires`/`portrait`/`workstation` give register maps: S each, test in MAME with ROMs |
| RasterOps ColorBoard 264 | NuBus 0x13B | IIcx, Q610 | L | FB ok; CLUT at 2/4/8 bpp by patch 0220 (Bt473 at +0xFF7000/+0xFF7004, from MAME), not yet checked on the card | Check on the owner's IIcx with `fbcolors` and the ROM dump ("RasterOps ColorBoard 264" below). 24-bit pixel layout unverified (MAME: R, G and B banks, xRGB words) |
| RasterOps ColorBoard 364, 8/24 XLi, PaintBoard Prism GT, 24XLTV, 24MxTV | NuBus 0x26F, 0x2A0, 0x2A5, 0x2B7 | IIcx, Q610 | L (Generic); P | FB ok; no CLUT | Not in MAME, registers unknown. Needs the card plus a ROM dump; passthrough is the realistic route |
| RasterOps ColorVue 8LC (LC PDS) | LC PDS, believed slot E | LC II | L | FB ok if it is the main screen; no CLUT | MAME `ro8lc` exists only on the original `maclc` (prototype ROM) |
| SuperMac Spectrum/8 (III), Spectrum PDQ | NuBus 0x17B etc. | IIcx, Q610 | L | FB ok; no CLUT | MAME `spec8s3`/`specpdq` register maps: S-M |
| SuperMac GFX, Spectrum/24, Thunder/24, ThunderLight | NuBus 0x105, 0x17C, 0x2CB, 0x3D9 | IIcx, Q610 | L (Generic); P | FB ok; no CLUT | Undocumented (MAME has only Thunder IV GX); passthrough |
| Radius Two Page Display, Thunder IV GX | NuBus | IIcx, Q610 | L | FB ok; no CLUT | MAME `radiustpd`/`thunder4gx` (also the only emulated 16 bpp card): S-M |
| Radius GS/C, DirectColor/GX, PrecisionColor 8 / 24X / 24Xp / 8XJ | NuBus 0x153, 0x27C, 0x291, 0x40A, 0x406, 0x40B | IIcx, Q610 | L (Generic); P | FB ok; no CLUT | Undocumented; passthrough |
| E-Machines Futura SX (and other E-Machines) | NuBus 0x2AE | IIcx, Q610 | L (Generic); P | FB ok; no CLUT | Undocumented, not in MAME; passthrough |
| Sigma ColorMax, Micron Xceed, Lapis ProColorServer 8 | NuBus 0x07, 0x146, 0x292 | IIcx, Q610 | L | FB ok; no CLUT | Lapis PC8 in MAME (S); the others are undocumented |
| "TrueColor 24" (you mentioned it) | **not identified** | ? | L (Generic) at Millions | If it is a 24-bit NuBus card whose framebuffer is in standard slot space, it should work today at Millions as Generic 32 bpp (unverified); with patch 0041 also if it is in super slot space | Run `nubus-report` (booted with `nubus.populate_procfs=1`): it prints the card's own name, vendor, part, revision and DrHW and marks it UNIDENTIFIED. Unverified guesses: Truevision NuVista/NuVista+, or a RasterOps/SuperMac/Radius card under another name |
| Any video card that is **not** the main screen (menu bar) | any | IIcx with 2-3 cards; Q610 card plus DAFB | P (preferred) or V | **Not usable.** Penguin passes only `GetMainDevice()`, Linux has one bootinfo video record and macfb has one `fb_info` (macintosh.h:99-113; macfb.c:134) | Passthrough, or booter tags plus a nubusfb driver plus multi-monitor macbox (L each) |
| Card whose framebuffer is in super slot space (0xs0000000) | any | ? | L | Risky: macfb does not match it (macfb.c:658-660) and on a Q610 would write the DAFB CLUT | 3-line range fix; which cards are affected is unverified |
| Changing depth or resolution from macbox | all | all | P (or L per card) | ColorBoard 264: 1/2/4/8 bpp at once (patch 0222, unverified); any card whose slot PRAM byte Displays can find: at the next start (docs/desktop.md, \"Screen depth\"); others: not possible, macfb has no `check_var`/`set_par` | Choose depth in Displays > Screen, or in Monitors before Penguin |

**Works today on any card (unverified on hardware for third-party cards):** set the card to Thousands or Millions in the real Mac OS before booting Penguin. macfb then uses TRUECOLOR, no CLUT is involved, and macbox maps 16 to VDEPTH_16BIT and 32 to VDEPTH_32BIT (video_fbdev.cpp:84-93). The cost is memory bandwidth on 030 machines.

### Ethernet

Every route here is L (Linux netdev, used by macbox through slirp).

| Card | ID (DrSW/DrHW) | Your machines | Status today | Gap |
|---|---|---|---|---|
| Q610 onboard SONIC | platform | Q610 | Works (macsonic; tested in QEMU, docs/networking.md) | With a second NIC, rcS brings up only eth0, and a card may take eth0 |
| Apple EtherTalk NB / 3Com EtherLink NB (8390) | 0 / misc | IIcx, Q610 | Supported (mac8390 "apple") | Untested |
| Apple Ethernet NB Twisted-Pair (SONIC) | 0 / 0x118 | IIcx, Q610 | **Not supported** (mac8390.c:168-171 rejects it; macsonic has no case) | New macsonic variant, L. MAME `enetnbtp` can test it with ROM 341-1096; NetBSD 1997 patch is a starting point |
| Apple Ethernet LC Twisted-Pair (SONIC) | 0 / 0x119 | LC II | Supported (macsonic APPLE16) | Untested |
| Apple Ethernet LC (non-TP), if it reports 1 / 0x110 | 1 / 0x110? | LC II | Likely macsonic, but mac8390 probes first and its DrSW 1 default claims 0x110 | ID unverified; check the inventory and dmesg |
| Asante MacCon NuBus / MacCon-i | 0x104 | IIcx, Q610 | Supported (forced 16-bit) | Untested |
| Asante MacCon LC ("DaynaLink" SONIC) | 1 / 0x10f | LC II | Supported (macsonic) | Untested |
| Farallon EtherWave / EtherMac NuBus or LC; Sonic Systems | 0x10c | all | Supported (mac8390 "farallon") | Untested |
| Cabletron | */0x109 | IIcx, Q610 | Supported | Untested |
| DaynaPort NuBus 8390, DaynaPort E/LC | 0x10b / 0x115 / 0x11e | all | Supported (mac8390) | A SONIC-based Dayna card with DrSW 0x10b would be mis-sent to mac8390 (unverified) |
| Dayna SONIC NuBus | 0x10b / 0x101 | IIcx, Q610 | Code present, "haven't seen one yet" (macsonic.c:96) | Needs a hardware test |
| DaynaPort CS / LC-CS (CS8900, no declaration ROM) | none (slot E) | LC II | Driver exists but is **off** (`CONFIG_NET_VENDOR_CIRRUS`/`MAC89x0` not set) | Add 2 config lines if you own one |
| Kinetics EtherPort IIN, Interlan | 0x103 / 0x106, 0x100 | IIcx, Q610 | Supported | Untested |
| Cayman GatorCard PDS (SONIC) | 0x103 | ? | Probably mis-identified as Kinetics 8390 | Name check as NetBSD does, plus a macsonic case |
| API EtherRun LCa / Focus, Sonnet, SMC91C9x cards | 0x11a, 0x11d | LC II | Not supported | Needs a card plus a ROM dump |
| BlueSCSI DaynaPORT (SCSI Ethernet; offered in the README for IIcx and LC II) | SCSI | IIcx, LC II | **No Linux driver** | Userspace SG_IO-to-TUN bridge (CHR_DEV_SG and TUN are already on), M |

### Other cards

| Card | Route | Status | Gap |
|---|---|---|---|
| Apple IIe Card for LC | P only | **Not supported**: no Linux driver, and macbox disables slots | Needs passthrough plus slot interrupts; whether it also needs Mac hardware beyond its slot (sound, floppy) is unverified. Last priority |
| NuBus/PDS SCSI accelerators, serial/GPIB, sound and capture cards | P (or a per-card Linux driver) | Not supported | Low priority |
| CPU accelerators (DayStar Turbo 040 / PowerCache, IIci cache cards) | none needed | Should boot (kernel has 030, 040 and FPU emulation); untested | Keep the accelerator in 040 mode. Bus-master and cache coherency unknown. Passthrough must refuse bus masters |
| Radius Rocket (NuBus 040 co-processor) | none | Parsed as a CPU board, no driver | Out of scope; passthrough must block it (bus master) |

## 3. Recommended architecture

1. **Linux fbdev stays the main video path** (route L), on all three machines.
   - Make it honest. macfb reports STATIC_PSEUDOCOLOR when it has no CLUT writer. macbox then detects that, logs it, shows it in the boot console, and the docs tell you to use Thousands/Millions on such cards.
   - Add CLUT writers only for cards you actually own and for which register maps exist (MAME), each tested in MAME before hardware.
2. **Ethernet stays Linux netdev plus slirp.** Close the small gaps: multi-NIC rcS, MAC89x0 if needed, ID ambiguities resolved from real dumps. Write new drivers only for cards you own: the Apple NB TP SONIC card, or a BlueSCSI DaynaPORT bridge for the IIcx and LC II if they have no NuBus/PDS Ethernet card.
3. **Passthrough (route P) is the long-term route** for:
   - undocumented third-party cards (8•24 GC, RasterOps XLi/Prism, Radius PrecisionColor, E-Machines, SuperMac 24-bit);
   - second and third screens on the IIcx, and the Q610 card alongside the DAFB;
   - mode and depth switching;
   - Mac-only cards such as the IIe Card.

   Build it on the Q610/040 path first, with QEMU q800 plus an open test declaration ROM for `nubus-macfb`. Then do the 030 bus-error completion for the IIcx. Cards passed through need `nubus.passthrough=` and, for the boot card, `video=macfb:off` with a serial console. Refuse bus-master cards.
4. **Virtual multi-monitor (route V)** is deferred. It needs booter changes (Penguin has to be rebuilt with a classic Mac toolchain) plus Linux fbdev drivers per card. Use it only where Linux must own both screens.

## 4. Testbeds

- **QEMU 11 q800**, available now:
  - DAFB at every depth QEMU offers (no 16 bpp).
  - The NuBus ROM parser and `/proc` with synthetic ROMs (`romfile=`).
  - The Generic NuBus no-CLUT path (`-global nubus-macfb.romfile=`).
  - The passthrough prototype (040 only).
- **Snow** (`tools/snowdrive`): the only real IIcx path. It tests Toby and 8•24 CLUT code with your card ROMs (342-0008 or 341-0868) and the 030 passthrough later. It holds one card only.
- **MAME 0.289** (Homebrew bottle, not installed; installing needs your OK):
  - Machines: `maciicx`, `macqd610`, `macse30` (main ROMs present). `maclc2` needs an LC II ROM that is not on disk.
  - Cards: CB264, Spectrum/8 and PDQ, Radius TPD and Thunder IV GX, Lapis PC8, Apple Hi-Res/Portrait/Workstation, `enetnb`/`enetnbtp`/`asmc3nb`, and the LC PDS Ethernet cards.
  - Each card needs its ROM.
- **Real hardware:** the final word for everything, and the only test for undocumented cards, the Q610 PDS slot and the LC II V8.

## 5. Risks

- **No card ROMs on disk.** Most third-party claims cannot be tested until you dump your own cards.
- **Undocumented cards may never get a Linux CLUT driver.** Passthrough is the fallback, and it is a multi-week effort, harder on the 030 (format-$B bus-error completion) and with slot interrupts masked machine-wide on VIA2 machines (IIcx, Q610).
- **Inheriting the boot mode depends on Penguin.** It passes only the main screen and depends on what Mac OS set up. EMILE's behaviour, including whether it disables card VBL interrupts as Penguin does, is unverified.
- **Raising TASK_SIZE for passthrough is a core kernel change.** It looks small but must be regression-tested on the 030 and 040.
- **Bus-master cards would corrupt memory under passthrough.** 68k Macs have no IOMMU, so these cards must be blocked.
- **LC II at 10 MB:** any extra daemon (the DaynaPORT bridge) or a passthrough shadow costs RAM at the memory floor.

## 6. What you can provide

1. A list of the cards you own (maker, model, ROM chip labels), which machine and slot each is in, and the monitor attached.
2. From each machine, booted with `nubus.populate_procfs=1`:
   - `dmesg`
   - `/proc/nubus`, `/proc/bus/nubus/devices`, `/proc/fb`
   - the `od` dump of `/proc/bus/nubus/*`
   - `/sys/class/graphics/fb0/*`

   Item W1 makes this a single script.
3. Screen photos of fbcon and the macbox desktop at each depth set in Mac OS (1/4/8/16/32 bpp).
4. Declaration-ROM dumps you make yourself, with the W7 tool or an EPROM reader. Card ROMs for emulators: 341-0868 (8•24) or 342-0008 (Toby) for Snow; 264-1914/1915 for the MAME CB264; ROMs of any card you want tested in MAME.
5. Your OK to `brew install mame`.



## Review corrections (adversarial check of the plan)

- **Claim:** IIcx: 'In 24-bit mode Penguin's MMU walk maps 0x00s00000 to 0xFs000000, so the card match still works' (linux-video section 4; the plan's IIcx rows assume the framebuffer address always arrives in 0xFs000000-0xFsFFFFFF).
  **Problem:** This holds only when the main GDevice's baseAddr is a 24-bit address. Penguin 19 runs LogicalToPhysical on (*gdPMap)->baseAddr and has no StripAddress, pmVersion or SwapMMUMode handling (sources.debian.org penguin 19-3 Source/boot_helper.c, fetched this round). In 24-bit mode each slot shows only a 1 MB window ($s00000-$sFFFFF). Cards with more VRAM in use, such as an 8•24 at Millions or large monitors, use 32-bit-addressed pixmaps (baseAddr32), and what LogicalToPhysical returns for those in 24-bit mode is unverified. The repo already reports that the IIcx boots 24-bit without MODE32 (README.md:65, docs/se30-boot.md:139-151). At 16 MB in 24-bit mode the kernel panics, and README.md:18 lists the IIcx with 128 MB.
  **Correction:** Make MODE32 (or the 32-bit System Enabler) plus 32-bit addressing a precondition for the IIcx in the plan and the user runbook. Mark the 'Thousands/Millions workaround' as untested in 24-bit mode, and add a check that videoaddr falls inside the expected slot window.

- **Claim:** Penguin's new_videocard.c sends cscSetInterrupt to turn off interrupts on every video card in slots 0 and 9-E before booting (linux-video section 3; the plan's risk section relies on it).
  **Problem:** In the fetched new_videocard.c, slot_scan walks every sResource with a driver (spRefNum != 0) starting at slot 0. It never sets or checks category, type or DrSW, even though the comment says it does. So csCode 7 may also reach non-video drivers, where code 7 means something else. The call site in the boot path was not confirmed.
  **Correction:** Mark this as unverified (caller and filter). Do not count on Penguin to quiet cards, and add the Ethernet/slot-IRQ boot risk listed under 'missing'.

- **Claim:** Toby: 'Linux inverts the data but not the index; MAME inverts both' (linux-video matrix, plan video table, W5).
  **Problem:** MAME's nubus_m2video models the card hardware inverting every RAMDAC write, address and data alike (ramdac_w does data ^= 0xff, scratchpad/mame/nubus_m2video.cpp:303-317). It also inverts VRAM (vram_w ^ 0xffffffff). The inverted address cancels against the inverted pixel data, so at 8 bpp Linux's toby_setpalette (macfb.c:278-303, with colour data pre-inverted) is consistent with MAME's model. Only the 2/4-bpp index fill (regno<<(8-bpp) | 0xFF>>bpp) is actually open.
  **Correction:** Narrow the Toby open question to 1/2/4 bpp only. 8 bpp is consistent with MAME.

- **Claim:** Plan video table: Apple Macintosh II Video Card (Toby), RasterOps 24-bit cards and other large cards are listed for 'IIcx, Q610 adapter'.
  **Problem:** From memory, not verified: the Centris/Quadra 610 NuBus adapter takes a single 7-inch NuBus card with a limited power budget. The Macintosh II Video Card and many 24-bit third-party cards (RasterOps 24-bit and accelerated cards, SuperMac Thunder, Radius PrecisionColor) are full-length 12-inch cards and would not physically fit the Q610.
  **Correction:** Add a card-length/power column, or a note: on the Q610 only 7-inch NuBus cards (for example the 4•8 and 8•24) or 040-PDS cards apply. Confirm against Apple's Q610 developer note.

- **Claim:** W5: DAFB 2/4-bpp palette correctness can be verified in QEMU q800 with -g 800x600x{1,2,4}.
  **Problem:** QEMU's macfb/DAFB model (hw/display/macfb.c) was written partly to match Linux's and Mac OS's behaviour. A Linux-against-QEMU test at 2/4 bpp therefore says little about real DAFB index handling. The QEMU mode table also has only VGA 640x480/800x600 and 21-inch 1152x870 modes (scratchpad/qsrc/macfb.c:103-117), and no 16 bpp mode.
  **Correction:** Treat a QEMU pass as a smoke test only. Real verification needs the Q610 or Mac OS running natively in QEMU, comparing Mac OS's own CLUT writes with Linux's.

- **Claim:** P2: raising TASK_SIZE to 0xFF000000 with STACK_TOP pinned to 0xF0000000 is a roughly 5-line change that leaves the process layout unchanged.
  **Problem:** The kernel's separate supervisor and user roots and its supervisor-only TT1 (head.S:1192, 2040-2085: 030 FCB2/FCM mask, 040 TTR_KERNELMODE) are confirmed, and grep found only USER_PTRS_PER_PGD and KMAP_END as dependents. But TASK_UNMAPPED_BASE is 0xC0000000 (processor.h:71) and mmap allocates bottom-up, so with a larger TASK_SIZE ordinary mmaps can land in 0xF0000000-0xFEFFFFFF. A later MAP_FIXED of slot space would then silently clobber them. processor.h:41-42 also warns that the value is 'hardcoded into a few places'.
  **Correction:** Have macbox reserve 0xF9000000-0xFEFFFFFF early, using MAP_FIXED_NOREPLACE with PROT_NONE, or cap mmap_base. Keep the regression test on both the 030 and the 040.

- **Claim:** W2: macfb reports STATIC_PSEUDOCOLOR (or returns -EINVAL), and macbox then 'presents a fixed standard Mac 8-bit CLUT to QuickDraw'.
  **Problem:** Linux cannot read the real hardware CLUT of an unknown card: FBIOGETCMAP returns only the software copy that fb_set_cmap made (fbcmap.c:262-263), or fb_alloc_cmap's default. The 'standard CLUT' assumption is wrong if Mac OS was in Grays or on a greyscale card, where the colour indices map onto a grey ramp. Today video_fbdev.cpp:66-82 would also simply skip the ioctl, while QuickDraw keeps believing SetEntries worked.
  **Correction:** In W2, have macbox either declare the device fixed (gdType fixedType, if Basilisk's video.cpp supports it; unverified) or refuse indexed depths and tell the user to boot in Thousands/Millions. State that the actual CLUT cannot be known.


### Missing from the plan

- Boot-time slot interrupt hazard for Ethernet and other non-video cards on VIA2 machines (IIcx MAC_VIA_II, Q610 MAC_VIA_QUADRA; config.c:212-218, 379-386). linux-6.18.68 arch/m68k/mac/via.c:90-96 says that a network card brought up by a Mac OS driver may raise an interrupt while Linux boots, which can be fatal. Any card with no Linux driver (Apple NB TP SONIC, SCSI accelerators, sound cards) that leaves /NMRQ asserted makes Linux mask CA1, and with it every slot IRQ (via.c:526-541), which kills mac8390 as well. The plan needs a runbook item (AppleTalk off or set to LocalTalk, no Ethernet driver opened before Penguin) and a risk entry. W8 and W10 must not ship before this is understood.

- IIcx 24-bit vs 32-bit addressing (MODE32) as a precondition for card video, for memory above 8 MB, and for Millions. See the first error; it belongs in W0's runbook and in the IIcx matrix row.

- Q610 040-PDS cards (not through the NuBus adapter) are missing from the Ethernet and video tables: PDS Ethernet cards for the Centris/Quadra 610 (Asante, Farallon, Dayna 040-PDS), 040-PDS video cards, and the Apple Power Macintosh Upgrade Card (PowerPC 601). The upgrade card must be set to boot in 68040 mode, because Linux/m68k cannot use the 601. Slot number (believed E) and DrSW/DrHW are unverified.

- LC II: LC-PDS cards that carry a 68882 FPU (alone or combined with Ethernet). The LC II has no FPU and the kernel uses M68KFPU_EMU. Whether Penguin/bootinfo reports a PDS 68882 and Linux then uses it is unverified, but a real FPU would be a large macbox speed-up on the memory-floor machine. Also LC-PDS 030/040 accelerators (DayStar, Sonnet), which bring the same coherency questions as the IIcx accelerators.

- Grey-scale and monochrome large-screen cards (RasterOps ClearVue/GS, Radius Pivot / Full Page Display, Moniterm, Sigma L-View on NuBus) as a group. 1 bpp works today with no CLUT. At 8-bit grey with no CLUT driver, macbox's colour CLUT indices land on a grey ramp. The matrix only touches Apple Hi-Res/Portrait.

- Card length and power limits per machine: Q610 adapter 7-inch only (from memory), the LC II's LC-PDS form factor, and IIcx slots 9/A/B. Without these the 'Your machines' column overstates what fits.

- 'TrueColor 24' identification: the plan only asks. Name plausible candidates as unverified guesses (for example a Truevision NuVista/NuVista+ or another vendor's 24-bit card) and say the DrHW from /proc/bus/nubus/devices settles it. The QEMU romfile test path applies once dumped.

- 040 performance and cache mode for macbox's framebuffer mmap. pgprot_framebuffer forces _PAGE_NOCACHE_S (serialized) on the 040 (arch/m68k/include/asm/video.h:8-25), so every QuickDraw access to a NuBus card through the Q610 adapter is a serialized NuBus cycle. On the 030 it is _PAGE_NOCACHE030. Thousands/Millions over NuBus will be slow. Whether the ROM's 040 BlockMove/CopyBits uses MOVE16 into that mapping, and whether line bursts into NuBus slot space through the Q610 adapter are safe, is unverified and should be listed as a risk.

- Toby DrHW collision (W4) is listed, but the opposite risk is not: the default case gives 'Generic NuBus' to any card whose functional sResource is not category Display / type Video (macfb.c:663-665). A card exposing a different type for its active sResource would be skipped entirely and macfb would fall through to the onboard switch, which writes DAFB or V8 registers on the Q610 and LC II. This is the same failure mode as the super-slot case; W4 should treat it the same way (match the board by address first, then decide on the palette).

- W0 does not need W1 to start: the user can answer the card-list questions now. W5 and W7 should depend on W0, because Toby/JMFB verification matters only if the user owns those cards.


### Priorities after review

Promote a cheap P0 'card boot runbook' (docs only) ahead of W2. It should say: (1) set the card's depth (Thousands/Millions on cards without a palette driver) and make it the main screen in Mac OS before Penguin; (2) on the IIcx, install MODE32 and turn on 32-bit addressing; (3) turn AppleTalk/EtherTalk off or set it to LocalTalk and avoid opening Mac OS drivers for cards Linux will own or cannot drive (via.c:90-96 boot hang); (4) boot with nubus.populate_procfs=1 and collect /proc/bus/nubus. Move W5 and W7 behind W0, since they only matter for cards the user owns. Keep W2 at P0, but scope it as 'detect and refuse or warn' rather than 'fixed standard CLUT', because the real CLUT cannot be known. W8 (NB TP SONIC) should come after the slot-IRQ hazard is documented. Passthrough (P1-P5) stays last. Its effort is likely underestimated (P3 at 1-2 weeks is optimistic given the unidentified Slot Manager probe path), and the TASK_SIZE change needs an mmap-range reservation in macbox.


## Open questions for the owner of the hardware

- Which video cards do you own, and which machine and slot is each one in? Please give maker and model, for example Apple 8•24 / 8•24 GC / 4•8 / Macintosh II Video Card, RasterOps model, Radius, SuperMac, E-Machines. Which monitor is attached to each?

- What exactly is the 'TrueColor 24'? Who made it, and is it NuBus, LC PDS or 040 PDS? I could not identify it with confidence.

- Which Ethernet cards do you own? Maker, model, chip if visible (8390, SONIC, CS8900, SMC), and NuBus or LC PDS. Is any of them the Apple Ethernet NB Twisted-Pair, which has no Linux driver?

- Will the IIcx and LC II use a NuBus or PDS Ethernet card, or the BlueSCSI DaynaPORT? The DaynaPORT has no Linux driver yet.

- Do you own an Apple IIe Card, a sound or capture card, a SCSI accelerator card or a CPU accelerator (DayStar etc.) that you want to use?

- Can you boot each machine with a diagnostics option and send the card report (dmesg, /proc/bus/nubus) plus screen photos? If so, can you also run a small Mac-side ROM dumper, or read socketed card ROMs with an EPROM reader?

- May I install MAME (Homebrew bottle 0.289) on this host to test card drivers against emulated cards using ROMs you dump?

- On the IIcx, would you rather keep one card as the Linux console and use the other cards only through the later passthrough work, or is one screen enough for now?

## Testing cards in MAME

MAME 0.289 (Homebrew) emulates the IIcx (`maciicx`) and Quadra 610 (`macqd610`),
both "imperfect, good emulation", with NuBus cards in any IIcx slot (`-nb9`,
`-nba`, `-nbb`, ...): RasterOps ColorBoard 264 (`cb264`), SuperMac Spectrum/8
Series III (`spec8s3`) and Spectrum PDQ (`specpdq`), Radius Thunder IV GX
(`thunder4gx`), Radius Two Page Display (`radiustpd`), Apple 4•8/8•24
(`mdc48`/`mdc824`, the IIcx default), Macintosh II Video / Hi-Res / Portrait /
Workstation cards, Sigma LaserView, Moniterm Viking, Lapis ProColor Server 8,
and Ethernet: Apple NuBus Ethernet (`enetnb`), Ethernet NB Twisted-Pair
(`enetnbtp`), Asante MC3NB (`asmc3nb`).

`scripts/run-mame.sh [--check] SYSTEM [options]` runs it with ROMs from
`images/mame/roms/` (gitignored) and lists any missing file with the folder MAME
looks in. Present locally: the IIcx ROM (97221136, same as the SE/30) and both
Quadra 610 ROMs (F1ACAD13, F1A6F343). Missing: `342s0440-b.bin` (1 KB ADB
microcontroller ROM, needed by both machines) and every card ROM (e.g. the 8•24's
`3410868.bin`, the CB264's `264-1914.bin`/`264-1915.bin`). They are copyrighted
and not downloaded here: supply your own dumps.

Booting a Copland disk on `macqd610`, and how far it gets without
`342s0440-b.bin`, is in [mame-quadra.md](mame-quadra.md).

## RasterOps ColorBoard 264

The owner's IIcx has one in slot B (DrHW 0x13B, 640x480). Kernel patch
0220 gives macfb a palette (CLUT) writer for it, and patch 0221 lets root
read any card's declaration ROM to check such a writer against the
card's own driver.

**What the writer does.** MAME's model of the card
(`src/devices/bus/nubus/nubus_cb264.cpp`, BSD-3-Clause; only facts are
taken from it) has a Brooktree Bt473 RAMDAC in standard slot space:
write address at +0xFF7000, palette data at +0xFF7004, each the byte in
the most significant lane (D31-D24), red, green and blue written in turn,
the address counting on by itself. Below 8 bpp MAME looks pixel value v
up at v << (8 - bpp), while its notes name 0x3F/0x7F/0xBF/0xFF for 2 bpp,
so the writer fills every entry of v's group (2^(8 - bpp) entries): right
whichever way the card ties the Bt473's unused pixel inputs. It is chosen
only for DrHW 0x13B when the frame buffer is on that card (patch 0041's
match by address). At 1 bpp nothing changes (MONO01, Mac OS's black and
white); at 24 bpp (Millions, 32 bits a pixel to Linux) no palette is
used. `python3 tools/cards/rops264-clut-test.py` compiles the patch's
own functions on the host and checks the addresses, the order of writes
and the groups at every depth against a model of the Bt473.

**What is not known.** Nothing here has run on a real card: the address,
the lane, and whether the Bt473 is in its 8-bit or 6-bit mode (6-bit
would show as colours that are too bright or wrong in the top bits). MAME
on this host has no 264 ROM (`264-1914.bin`/`264-1915.bin`), so the card
was not run in MAME either. In QEMU (`q800`, `-global
nubus-macfb.romfile=` with a synthetic 0x13B ROM) the writer is selected,
but QEMU's card has no register at +0xFF7000 and an access there is a bus
error. `mkdeclrom.py --rom-size 131072` pads the ROM so that QEMU maps it
from +0xFE0000 and the writes land in ROM, where they are dropped; only
the selection, the absence of a fault and the ROM file are checked there
(`tools/desktop/screen-depth-test.py` on the Displays branch).

**Checking it on the IIcx** (as root, kernel with 0220 and 0221):

```sh
dmesg | grep -i macfb    # "slot B: RasterOps ColorBoard 264 palette through the Bt473 at +0xFF7000",
                         # fb0 "ColorBoard 264", and no "no palette (CLUT) driver" line
kill -STOP $(pidof desk); fbcolors -s 15; kill -CONT $(pidof desk)
```

Set the card to 256 colours (or 16, or 4) in Monitors before Penguin.
`fbcolors` draws a bar for each pixel value, loads a palette and prints
what the screen must show (at 8 bpp: red growing to the right, green
downwards). With the desktop running, the desktop pattern, the Apple menu
and the MacBox windows are in their own colours instead of Mac OS's
leftover table. Then dump the ROM:

```sh
nubus-report --rom /root/card-rom   # slot-B.rom, xpram.bin, fb0.txt, dmesg-video.txt
```

Copy the folder to the computer with the repository, under `out/`
(ignored by git; the ROM is RasterOps' copyrighted code: never commit or
share it), and run

```sh
python3 tools/cards/rom-scan.py out/iicx-264/slot-B.rom --out out/iicx-264/code
```

It prints the board ID, the sPRAMInit bytes, the driver and every video
mode (depth, row bytes, base offset), and lists where the driver and the
primary init use 0x00FF7000/0x00FF7004 (or 16-bit displacements 0x7000,
0x7004 from a base of +0xFF0000) and the depth register +0xFF6004. What
confirms the writer is the driver's SetEntries (Control, csCode 3; the
DRVR header gives the Control routine's offset): an index byte written to
+0xFF7000 and then three bytes per entry to +0xFF7004, as byte writes or
the top byte of long writes. A `lsr` by 2 of each colour before the write
would mean the 6-bit mode. Disassemble with the command rom-scan prints
(`m68k-linux-gnu-objdump -b binary -m m68k:68020 -D ...`; the docker build
image has it). The video modes' row bytes (1024 at 1 to 8 bpp in MAME)
and base offsets matter for changing the depth from Linux.

## 7. Work items

From the research plan (2026-12-16), with the review's reordering. Status
as of 2026-12-17 is in the table at the top.

| id | priority | what |
|---|---|---|
| W0 | P0 | Card inventory from the three machines and the boot runbook (docs/cards-runbook.md). User action, about an hour per machine |
| W1 | P0 | Card report (`nubus-report`), `nubus.populate_procfs=1` as a boot option |
| W2 | P0 | Report a missing CLUT honestly: macfb STATIC_PSEUDOCOLOR / -EINVAL plus a macbox warning; Thousands/Millions advice |
| W3 | P1 | Ethernet small fixes: DHCP on every ethN (not only eth0); `MAC89x0` only if a DaynaPort CS card exists |
| W4 | P1 | macfb: super slot match, Toby clone name check, match the board by address first |
| W5 | P1 | Verify DAFB/Toby/JMFB CLUT code at 1/2/4/8 bpp (emulators with user ROMs, then hardware) |
| W6 | P1 | Mac-side declaration-ROM dump tool (Retro68) for emulator tests with the user's cards |
| W7 | P2 | Per-card CLUT writers for owned cards MAME documents (CB264, Spectrum/8, TPD, Thunder IV GX, Lapis, Apple Hi-Res, ColorVue 8LC) |
| W8 | P2 | Driver for the Apple Ethernet NB Twisted-Pair (SONIC, DrHW 0x118), after the slot-IRQ hazard is understood |
| W9 | P2 | BlueSCSI DaynaPORT bridge (SG_IO to TUN) for the IIcx and LC II |
| W10 | P2 | Ethernet ID ambiguities (DrSW 1 / DrHW 0x110, GatorCard, Dayna SONIC) from real dumps |
| P1-P5 | P3-P4 | Passthrough: open test card ROM, kernel slot mapping and SIGBUS, macbox side on the 040, then the 030, then real cards |
| V1 | P5 | Several Linux fbdevs as several macbox monitors (deferred) |

## 8. Tests of the 2026-12-17 round

Tree: this branch merged with the round-2 integration branch
(`worktree-wf_1288fd86-654-1`: kernel patches 0001 and 0002, macbox
robustness, networking), kernel 6.18.68 plus patches 0001, 0002, 0040 and
0041, QEMU 11.1.2 `q800`, `scripts/qemu-test.py`. Synthetic declaration
ROMs from `tools/cards/mkdeclrom.py` (made-up IDs and names, no real card
ROM). `-global nubus-macfb.romfile=ROM` gives QEMU's built-in DAFB (which
QEMU models as a NuBus device in slot 9, frame buffer at 0xf9000e00) a
declaration ROM, so Linux sees "a card in slot 9 that holds the frame
buffer": the only way to put a card frame buffer in front of macfb under
`qemu -kernel`, since QEMU's bootinfo always points at that address. Logs
and screenshots: `out/cards-tests/<run>/` in this worktree (not in git).

| run | setup | result |
|---|---|---|
| c2 | plain q800, macbox desktop (system753.dsk) | `fb0: DAFB`, no macfb or macbox warning, `nubus-report --boot` prints nothing, desktop up at 300 s (`c2/shot-300s.png`). Non-regression OK |
| col-plain | plain q800, disk set to 256 colours (`scripts/mac-display-colors.py --colors` on a copy) | DAFB, palette loaded: blue desktop, colour Apple menu (`col-plain/shot-300s.png`) |
| col-generic | same disk, slot 9 ROM DrHW 0x13B ("Generic NuBus") | `macfb: frame buffer is on the card in slot 9 (...)`, `macfb: no palette (CLUT) driver for Generic NuBus video ...`, fb0 "Generic NuBus"; macbox logs the warning (also in dmesg) and `palette change dropped (256 entries)`; desktop up but in the wrong colours (grey desktop, black window frames: QEMU's DAC was never loaded) (`col-generic/shot-300s.png`). On a real Mac the DAC would hold the palette Mac OS left, not QEMU's |
| c1 | slot 9 Generic ROM + extra `nubus-macfb` cards in slot D (unknown DrHW 0x7777 with vendor info: the "TrueColor 24" stand-in) and slot E (Ethernet NB TP IDs, 0/0x118), `nubus.populate_procfs=1 cardreport`, desktop | boot lines `cards: slot 9 ... [screen]`, `slot D ...`, `slot E ... [NO LINUX DRIVER]`, the palette warning; `/var/log/nubus-report.txt` and `/home/mac/nubus-report.txt` written; desktop up (`c1/shot-300s.png`). The interactive `nubus-report` in this run printed "No NuBus or PDS cards found": `[ -s ]` on a /proc file (size 0); fixed and re-run in c3 |
| c3 | slot 9 ROM whose only functional sResource is category 6 (serial), not display/video; slots D and E as c1 | **W4**: macfb finds the board by address and calls it "Generic NuBus" (before 0041 this case fell through to the onboard DAFB code; since patch 0210 it falls through again, on purpose: a board with no display/video sResource cannot be the screen Mac OS drew on, so the frame buffer is taken for built-in video, and the log says `has no display sResource: taking it for built-in video`). Full `nubus-report` output: vendor/part/revision/date/serial of slot D, `UNIDENTIFIED` block, slot E "no Linux driver" plus the slot-IRQ warning, sRsrc names; `--full` = 291 lines with 20 hex-dumped resources |
| c-sam768 | slot 9 ROM DrHW 0x0001 (Toby), board name "Samsung 768 (synthetic)" | `macfb: slot 9: Samsung 768 (synthetic) reuses the Toby DrHW; no palette driver`, fb0 "Generic NuBus", palette warning |
| c-toby | slot 9 ROM DrHW 0x0001, board name "Toby frame buffer card (synthetic)" | fb0 "Toby", no warning (the Toby CLUT writes land in QEMU's VRAM: no visible check) |
| final | this branch merged with main at c97de7b (round 2 and the Linux Terminal merged), slot 9 Generic ROM + slot D unknown card, desktop | same kernel lines and macbox warnings as col-generic, `nubus-report` lists both cards with the slot D vendor block and the UNIDENTIFIED note, desktop up at 300 s (`final/shot-300s.png`) |
| mock | `tools/cards/mock-root.py` (IIcx with 8•24, unknown card and NB TP; Q610 with a Generic card at 8 bpp; `--pt` with a passthrough driver bound) under BusyBox sh in docker | report, `--boot` and `--full` outputs as intended |

Not tested: super slot space (QEMU cannot put the boot frame buffer
there; code review only), real cards of any kind, the 030 (Snow/MAME), 2/4
bpp, 16/32 bpp on a card, the macbox behaviour on an unpatched kernel with
a "Generic NuBus" card (code path present: warning only), anything on the
LC II, IIcx or Quadra 610.

### MAME check (2026-12-17)

`scripts/run-mame.sh --check` with MAME 0.289 and `images/mame/roms/`
(`out/cards-tests/mame-check.txt`):

| command | missing |
|---|---|
| `maciicx` (default card: 8•24, `nb_mdc824`) | `3410868.bin` (8•24 card ROM), `342s0440-b.bin` (ADB MCU) |
| `maciicx -nb9 ""` (no video card) | `342s0440-b.bin` |
| `maciicx -nb9 cb264` | `264-1914.bin`, `264-1915.bin`, `342s0440-b.bin` |
| `maciicx -nb9 enetnbtp` | `341-1096.bin`, `342s0440-b.bin` |
| `macqd610` | `342s0440-b.bin` |
| `macqd610 -nbe enetnbtp` | `341-1096.bin`, `342s0440-b.bin` |

MAME will not start a machine with a required ROM missing, and the 1 KB ADB
microcontroller ROM `342s0440-b.bin` is required by both machines, so
**nothing runs in MAME on this host**: no Linux boot, no card test. Once
that ROM is supplied, `macqd610` has every other file it needs (both
F1ACAD13 and F1A6F343 are present) and `maciicx` runs with `-nb9 ""` but
then has no screen; a card needs its own ROM. MAME's `macqd610` offers
NuBus slots C, D and E (`-nbc/-nbd/-nbe`), which is not the real machine's
single PDS slot with a one-card adapter. No ROM was downloaded.

`run-mame.sh` reported "All ROMs present" when MAME refused for another
reason (an unknown system or card name, e.g. a quoting mistake); it now
says "MAME refused" and exits 2.

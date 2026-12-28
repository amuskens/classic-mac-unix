# Roadmap: status, decisions and open items

Last updated 2026-12-20. This page collects what is built, the design
decisions taken so far (with the reasons), and what is still open. Details
live in the linked documents.

## 1. What is built

Most tests use QEMU (`q800`, a Quadra 800 with a 68040). The previous
desktop build has run on a physical Quadra 610. The [Phase 2 performance
builds](phase2.md) are ready for a hardware comparison on the Quadra 610
and a first trial on the IIcx.

| area | status | details |
|---|---|---|
| Linux 6.18 on 68k Macs, booting to System 7.5.3 in macbox | on main | [macbox-design.md](macbox-design.md) |
| Kernel "Mac personality": A-line traps and privileged instructions handled in the kernel, with an assembly fast path | on main | [kernel-personality.md](kernel-personality.md), [performance-030.md](performance-030.md) |
| 68030 speed-ups: per-trap cost on a 68030 cut about 4x (A-line 205 → 54 µs, macbox's own emulator calls 3,540 → 50 µs) | on main | [performance-030.md](performance-030.md) |
| Booting from a BlueSCSI `.hda`: Mac OS → Penguin → Linux (ext2 root) → macbox | on main | [disk-boot.md](disk-boot.md) |
| Networking inside the Mac (MacTCP over slirp) | on main | [networking.md](networking.md) |
| AppleTalk printing: "Linux Printer" in the Mac's Chooser over a private EtherTalk link, jobs to `macprintd` | branch `macbox/appletalk-print` | [appletalk.md](appletalk.md) |
| User accounts: default user `mac`, root locked, `doas` with your own password; macbox drops root and runs as the user | on main | [accounts.md](accounts.md) |
| Crash handling: bombs instead of process death, a supervisor that restarts the Mac with crash reports, a restart key (hold Control-Option-Command-Escape), a "not responding" box, Shut Down powers off | on main | [crash-handling.md](crash-handling.md) |
| Snapshots: save a booted Mac and start clones from it in about 0.1-2 s, sharing unchanged memory | on main | [snapshots.md](snapshots.md) |
| Prepare selected MacBoxes while idle on disk installations and manage cached variants | implemented | [Snapshots control panel](snapshots.md#preparing-desktop-apps-before-first-use) |
| Linux Terminal in the Apple menu | on main | [linux-terminal.md](linux-terminal.md) |
| Expedition, a small web browser for the native desktop (text, links, pictures, forms; HTTPS; no scripts or style sheets) | implemented | [expedition.md](expedition.md) |
| Remote Toolbox: `macalert`, `macask`, `macdialog`, `macfile`, shared clipboard `maccopy`/`macpaste` | on main | [remote-toolbox.md](remote-toolbox.md) |
| Native System 7-style Linux desktop (prototype; each Mac in its own window, a window menu) | on main | [desktop.md](desktop.md) |
| NuBus cards: `nubus-report`, a no-palette warning, a real-hardware runbook | on main | [cards.md](cards.md), [cards-runbook.md](cards-runbook.md) |
| NuBus card passthrough to one Mac (prototype: a passed-through video card is found and driven by Mac OS) | on main | [nubus-passthrough.md](nubus-passthrough.md) |
| Sandbox for each Mac (Landlock, seccomp, namespaces, limits) and several Macs at once (`macbox-run NAME`) | on main; the third red-team review's four follow-ups (Remote Toolbox path forgery, `/run` 1777, the shell question's colours, the shared snapshot folder) and its minors are fixed in branches `sandbox-r3/*` (one PR each, stacked) | [sandbox.md](sandbox.md) |

Known problems are listed in [known-issues.md](known-issues.md).

## 2. Decisions

### Supported hardware

The target is the **SE/30, the Mac II series and the Quadras**: a 68030 or
68040 with an MMU. The LC II (10 MB maximum) is optional and may be dropped;
stability and security features win over fitting the smallest machine.
See [hardware-support.md](hardware-support.md).

### Accounts and the Mac's shared folder

Like Mac OS X: everyone logs in as their own user; the default user is `mac`;
root is locked; administration goes through `doas` with the user's own
password. macbox starts as root only long enough to open its devices and map
low memory, then runs as the user ([accounts.md](accounts.md)).

The Mac's "Unix" volume is a dedicated shared folder (`~/Mac`), not the home
folder and not `/` (on main since the sandbox merge). Showing the whole home folder let Mac code rewrite the
user's shell startup files, which then ran outside the sandbox.

### Shut Down and Restart

- **Shut Down** in the main Mac shuts Linux down cleanly and powers the
  machine off, as on OS X. Machines without soft power stop at a "you can
  switch off now" message.
- **Restart** in the main Mac restarts only that Mac, which takes seconds; a
  full system restart is a separate command.
- In extra Macs (and in the desktop's Mac windows), Shut Down closes only
  that Mac.

### Filesystem

Planned, not built: an OS X-style top level (`/Applications`, `/Library`,
`/System`, `/Users`, `/Volumes`) with the Unix folders hidden from the Mac
Finder and a "show Unix files" switch; case-insensitive user folders (Unix
system folders stay case-sensitive); and an ext4 root with journaling
(about +380 KB of kernel). See [filesystem.md](filesystem.md).

### PowerPC and Mac OS 9 on the Quicksilver

The [G4 lab CD](../platform/powerpc/classic/README.md#g4-kvm-and-performance-cd)
includes a Book3S KVM kernel, a 7450-tuned TCG recovery path, the AltiVec
indexed viewer and a separate original-video boot choice. The default is
the Mac OS 9.2.1 snapshot. MacBench 5 on the physical G4 under optimized
TCG scored 75 for Processor and 36 for Floating Point in one run.

The reset-vector and MMIO smoke test passed on the physical G4. The
running OS 9 snapshot still uses TCG. The RV200 kept the console colors
on the real monitor. The temporary OS 9 viewer worked with those colors,
and the [desktop fallback](../platform/powerpc/classic/README.md#quicksilver-display-fallback)
passed an 8-bit virtual boot and offscreen tests on the G4.

1. Cold-boot the read-only 9.2.1 CD with KVM on the Quicksilver. Check
   firmware handoff, interrupts, Finder, keyboard and mouse. Capture boot
   progress if it stalls. Keep the TCG snapshot available for recovery.
2. Repeat MacBench 5 and the Finder timing test on identical disposable
   installed systems under KVM and optimized TCG. Repeat the workload
   under native Mac OS 9 on the same G4. Report processor, floating point,
   graphics and interaction times separately.
3. Trace the RV200 palette writes and check which hardware palette the
   active display uses. Verify the full Mac palette with a 256-index chart
   and check the optional software fallback on the next physical boot.

### Hardware cards: where this can beat Classic

Classic could not use PCI cards: Pro Tools TDM systems, capture cards, SCSI
cards and others needed a reboot into Mac OS 9. Here, a NuBus card can be
handed to one Mac so that the card's own Mac OS driver runs the real hardware
(NuBus passthrough, prototype on main). Candidates include NuBus Digidesign
audio cards and video capture cards. Cards that copy data straight into memory
(DMA) need more work, because Mac memory inside macbox is virtual.

The first PCI card to try is a Digi 001 in the G4, given to Mac OS 9 under
KVM ([pci-passthrough.md](pci-passthrough.md)). The host driver
and QEMU device pass their tests on emulated cards. No real card has been
tried.

## 3. Next step: one app per Mac

Goal: each Mac program runs in its own macbox, so Linux schedules them
preemptively and protects their memory from each other. A long Photoshop
filter must not freeze the Finder, and a crashed app takes down only its own
Mac. Inside one Mac, System 7 stays cooperative: Finder and Photoshop in the
same Mac still take turns. The preemption comes from running separate Macs.

The desktop now connects these pieces.

| piece | status |
|---|---|
| Several Macs at once, each its own Linux process with its own disk, memory, sandbox and supervisor (`macbox-run NAME`) | on main |
| Instant start from a snapshot, with unchanged memory shared between clones | on main ([snapshots.md](snapshots.md)) |
| A Mac in a window of the native desktop | on main: every Mac of `macbox-run` in its own window next to the console Mac, with focus, dragging, a window menu and a close box that shuts the Mac down ([desktop.md](desktop.md), section 5) |
| Clipboard and files between Linux and each Mac | on main ([remote-toolbox.md](remote-toolbox.md), shared folder) |
| One clipboard for the session, between Macs and Linux, kept by the desktop (`TEXT`, `styl`, `PICT`; a Mac gets it only when the user brings its window forward) | on main ([desktop.md](desktop.md) "Clipboard") |
| App Macs: a Mac that boots straight into one application on a shared frozen System disk, starts from a snapshot of the running application (clones in 0.2-0.35 s in QEMU, about 0.8 MB private memory each) and ends when the application quits (`doas macbox-app APP`) | on main ([app-macs.md](app-macs.md)); documents saved into ~/Mac stay there (ExtFS refuses to delete an open file, as HFS does) |
| App Macs with offscreen boot, document windows on the Linux desktop and app menus in the desktop bar | on main ([app-macs.md](app-macs.md) section 3, [desktop.md](desktop.md) section 5) |
| Application menu, Command-Tab and opening shared documents from Finder in an app Mac | on main ([app-macs.md](app-macs.md) section 6), tested with SimpleText |

- **Limits:** on a 68030 the CPU is shared, so two busy Macs each run at about
  half speed.

### What each app Mac runs

An app Mac runs System 7.5.3 with the following changes.

- **Boot straight into its app.** A System 7 disk's boot blocks name the
  startup application (normally "Finder"). macbox puts another name there
  as the Mac reads them (`startupapp`), and the application must be in the
  System Folder. Quitting the app shuts that Mac down. Done:
  [app-macs.md](app-macs.md).
- **Read a shared, frozen System disk** through its own copy-on-write delta
  (built for snapshots).
- **Start from a snapshot** taken just after the app launched, so it opens in
  about 0.1-2 s. Unchanged memory is shared between clones, so each app Mac
  mainly costs the memory its app changes.
- **Keep one ordinary Mac with the Finder** for browsing files and
  installing software. Some things expect a Finder (installers, "open
  document" sent from the Finder, desk accessories, PrintMonitor). The Finder
  can launch an app Mac for a shared document or reuse a running one.

### Extensions in app Macs

- **Color QuickDraw** (32-bit) is in the Quadra ROM that macbox uses, so every
  Mac has it whatever its System Folder holds. The same is true of most of the
  Toolbox.
- **One standard System Folder for all app Macs** rather than a hard strip:
  printing (Chooser drivers, PrintMonitor), QuickTime, ATM, fonts. Clones
  start from one snapshot, so those pages are shared and an extra extension
  costs almost nothing per Mac. Only per-session things go: the Finder, file
  sharing, AppleTalk where it is unused.
- **Per-app profiles** add what one app needs beyond that (a plug-in helper,
  a scanner driver).
- **Settings** (Chooser printer, page setup, fonts) live in the base; changing
  them needs an "update all app Macs" tool that refreshes the base snapshot.

## 4. Other open items

### Printing, including network printers

macbox cannot reach a printer today. Plan: make Linux look like an AppleTalk
LaserWriter, so the Mac needs nothing new.

1. macbox gets a private virtual Ethernet link to Linux (next to slirp)
   carrying AppleTalk. It is not exposed to the real network.
2. Linux runs AppleTalk (`CONFIG_ATALK`) and netatalk's `papd` (netatalk 4 has
   AppleTalk again). The Mac's stock LaserWriter 8 driver sees it in the
   Chooser as, for example, "Linux Printer" and sends it PostScript.
3. Linux forwards the job to a PostScript network printer (IPP, LPD or port
   9100), to a CUPS or print server on the network, or saves it as a `.ps`
   file in the shared folder.

- **Conversion** for non-PostScript printers (Ghostscript) and PDF output are
  too heavy for a 68030; they belong on a print server elsewhere.
- **Bonus:** netatalk can also serve AppleShare volumes, so Macs could see
  Linux folders and each other as ordinary file servers.
- **Needs:** the virtual AppleTalk link in macbox, sandbox rules for it, and
  netatalk built and sized for 68k.

### Serial passthrough

macbox builds with Basilisk's `serial_dummy`, so the Mac's modem and printer
ports go nowhere. Linux already drives the real SCC ports (`pmac_zilog`,
ttyS0/ttyS1; ttyS0 is the serial console during development).

- **Step 1, plain asynchronous serial:** Basilisk's `serial_unix.cpp` (in
  macemu) maps the Mac's port drivers (.AIn/.AOut, .BIn/.BOut) to a Linux tty
  chosen in the prefs: the printer port ttyS1, a USB serial adapter or a
  pseudo-terminal. That covers ImageWriter and StyleWriter printers, modems
  and serial terminals. Needs a sandbox rule for the device and the terminal
  ioctls, and one Mac per port.
- **Step 2, harder:** LocalTalk (synchronous SDLC at 230.4 kbit/s) and MIDI
  interfaces (external SCC clock) need SCC modes that a tty does not offer: a
  kernel SCC passthrough, built like the NuBus one, or a LocalTalk driver.

### Other open items

- **Real hardware:** first boots on the Quadra 610, IIcx and LC II (runbook in
  [cards-runbook.md](cards-runbook.md)); the 68030 paths (bus-error frames,
  speed-ups, passthrough) are tested only in emulators.
- **NuBus passthrough on a real VIA2 machine.** QEMU's VIA2 does not combine
  the slot interrupt lines the way the real chip does. A test with a patched
  QEMU was blocked and needs approval; the real test is on the IIcx or
  Quadra 610.
- **ROMs for MAME card tests** (supplied by the owner, never downloaded): the
  ADB microcontroller ROM `342s0440-b.bin` and the card ROMs listed in
  [cards.md](cards.md).
- **Card inventory:** the exact "TrueColor 24" card and the Ethernet cards
  (`nubus-report` output from the real machines).
- **24-bit ROMs:** the SE/30 and IIcx ROMs are not 32-bit clean; macbox uses
  the 32-bit-clean Quadra ROM whatever the host machine is.

## 5. Ideas tabled (not scheduled)

### MacBox as an app on Intel Linux

MacBox on x86-64 Linux, with Basilisk II's emulated 68k CPU and JIT in
place of the native CPU, installed as a package on a desktop such as pearOS
(KDE Plasma). Later: each Mac window as its own window with the Plasma
global menu, a PCIe (Thunderbolt) card bridge, and Intel Mac OS X apps in
a macOS VM. Design only: [intel.md](intel.md).

### A Linux-side Finder with the Toolbox look

The [Linux Finder](desktop.md#linux-finder) now runs as a native desktop
client, including folder windows, labels, Trash, Get Info and shared text
documents in SimpleText. It works before any Mac starts. Rendering with the
real Mac Toolbox through Remote Toolbox remains a possible later step.

Further work beyond the System 7 feature set includes

- path bar and typed paths, tabs, column view, Back/Forward;
- fast search over the whole disk, including Linux files;
- Unix owner and permissions in Get Info, a "show Unix files" switch
  (see [filesystem.md](filesystem.md)), "Open With…";
- every volume in one place: the Linux file system, HFS disks (through the
  Linux HFS driver), network shares, and each Mac's shared folder.

How it fits:

- **Toolbox rendering would need Remote Toolbox phase 2:** Linux programs owning Mac windows, lists and
  events. Phase 1 (dialogs, clipboard) is on main; phase 2 is a design only
  ([remote-toolbox.md](remote-toolbox.md)).
- **It could be the Finder Mac's startup application** instead of the real
  Finder (the boot blocks name the startup application), so the main Mac
  becomes a light shell for this Finder.
- **It ties into one app per Mac:** opening a document from it starts the
  right app Mac using the routing described in section 3.
- **Real Finder still needed sometimes:** installers, desk accessories and
  Finder-specific Apple events still want the real Finder; keep it available.
- **Costs:** each window update is a round trip between Linux and the Mac,
  which matters on a 68030; a list view must be built so that redraws stay
  inside the Mac and only the data crosses the channel. The alternative is
  drawing it with the native desktop toolkit ([desktop.md](desktop.md)),
  which is faster but is a System 7 look-alike rather than the real Toolbox.
- **Decision (2026-12-17): use the Toolbox.** The real ROM and System do the
  drawing (QuickDraw and the Window, Menu and Control Managers in the Quadra
  ROM; Chicago, window and control definitions and icons from the System
  file), so it looks exactly right, and nothing of Apple's has to be
  recreated or shipped: the user's own licensed ROM and System draw it. The
  native desktop stays the outer layer that shows the Macs as windows.

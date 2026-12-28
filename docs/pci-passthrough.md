# PCI card passthrough on the Power Mac G4

Status: the report tool, host driver and QEMU device exist and pass their
tests with emulated cards. None of it has run on a real G4, under KVM, with
Mac OS 9 or with a real card. Bus mastering, which the card may well need for
audio, is not supported yet.

Goal: Mac OS 9 under KVM on the Quicksilver drives a real PCI card with the
card's own Mac driver. The first card is a Digidesign Digi 001 with Pro
Tools LE. The Digi 001 is one card with no TDM cable to other cards. Its
PCI IDs, registers, interrupt use and bus mastering are undocumented as far
as we have found, so step 1 is to read them.

## 1. Read the card

Shut the G4 down and unplug it before fitting the card. Connect the
breakout box. Boot the current lab disc with the **KVM, lab root SSH on
port 2222** entry. No new disc is needed: the script runs over SSH. It only
reads sysfs, and never touches the card's registers or ROM. Root is needed
to see the card's capability list.

```sh
mkdir -p out/pci
ssh -i ~/.ssh/copland_g4_test -o IdentitiesOnly=yes -p 2222 root@HOST \
    'sh -s' < platform/powerpc/pci-report > out/pci/digi001.txt
```

Without the root entry, use `mac@HOST` and no `-p 2222`. That report lacks
only the capability list. Discs built from now on have `pci-report` in
`/usr/bin`.

| In the report | What it decides |
|---|---|
| Vendor, device and subsystem | How the host and OS 9 recognise the card |
| BARs | Memory regions can be mapped into the guest. I/O regions need each access forwarded |
| Interrupt and SHARED | A shared line needs the other device's driver to keep working while the guest owns the card |
| Command `bus-master`, min grant, max latency | A hint of DMA. Linux has not started the card, so a clear bit proves nothing |
| Expansion ROM | A driver may be in the ROM, and OpenBIOS would have to offer it to OS 9 |

## 2. Get a native baseline

Boot the G4 into Mac OS 9 from its own disk, without Copland. Install Pro
Tools LE from the owner's media, then record and play a short session. Note
the Mac OS and Pro Tools versions, buffer size and any errors. This shows
that the card, breakout box, software and authorisation work before
passthrough can be blamed for a fault.

## 3. Prototype

In order, stopping where one fails:

1. **Host driver.** Written, see [below](#the-host-driver).
2. **QEMU device.** Written, see [below](#the-qemu-device). Next, attach the
   Digi 001 to Mac OS 9 with a log. Success is OS 9 and the Digidesign
   driver finding the card.
3. **DMA**, only if the log shows that the card needs it. See below.

VFIO is not the starting point. The Quicksilver has no general IOMMU, and
QEMU does not support VFIO's no-IOMMU mode.

## DMA and safety

A card that masters the bus uses real memory addresses. OS 9 would give it
guest addresses, which point at Linux's own memory. Turned on without
translation, it can corrupt the host.

The idea to try is to reserve one contiguous block of host memory for all of
the guest's RAM. Every guest address then differs from the real one by one
fixed offset. That offset has to be added wherever the driver hands the card
an address, either in OS 9's own address calls or as the register write
passes through QEMU. Which works depends on the log from step 3.2.

There is still no protection from a wrong address. Anything in memory can be
overwritten, and the G4 kernel has drivers for the Mac's internal disks
([powerpc.md](powerpc.md#drivers)). For any test with bus mastering on, use
a disposable guest and disconnect the internal disks, or use a Mac whose
disks hold nothing of value.

## The host driver

`platform/powerpc/pci-pt/kernel.patch` adds `drivers/pci/pci-pt.c`. Build it into
the G4 kernels, and the device into QEMU, with `G4_PCI_PT=1` for
`scripts/build-g4-experimental.sh`. Then name the card on the kernel command line with the IDs from step 1:
`pci_pt=VENDOR:DEVICE`. Without that argument the driver does nothing.

`/dev/pci-pt-ADDRESS` then gives one root process the card's memory and I/O
regions, ROM, config space (read only) and interrupt. The file layout is
described at the top of the driver.

- **Bus mastering** is off, and this device cannot turn it on. Root can
  still do so through sysfs.
- **Interrupts.** The card is masked each time it interrupts, until the
  process has serviced it. A PCI 2.3 card is masked at the card and can
  share its line with other devices. An older card needs its line to
  itself: opening it fails if, for example, USB uses the same line. Moving
  the card to another slot may help.

## The QEMU device

`copland-pci-pt` (`platform/powerpc/pci-pt/copland_pci_pt.c`) shows the card
to a guest:

```
-device copland-pci-pt,host=0001:10:13.0,log=/dev/shm/card.log
```

`rom=off` hides the card's ROM. Opening the card needs root. The `classic`
launcher runs QEMU as the desktop user and does not attach a card yet. A root
helper can open it and pass it with `-add-fd` and `path=/dev/fdset/N`.

- **Every register access goes through QEMU.** KVM on this CPU maps all
  guest memory cached (`PTE_M` alone in `book3s_32_mmu_host.c`), which is
  wrong for card registers. This costs a trip to QEMU per access. How much
  that slows a real card is not measured.
- **The guest never writes the card's config space.** It can set its own bus
  master bit, and the log notes it. The card's stays off. The card's
  capability list is hidden.
- **Interrupts** are finished as VFIO does it: the guest's first access to
  the card after an interrupt unmasks the card, which interrupts again if it
  still wants service.
- **The log** has every config and register access with its time, and counts
  repeats. It should show whether the driver turns bus mastering on, and
  which addresses it hands the card.

## Tests

`scripts/test-pci-report.py` checks the report tool against invented
devices. Set `TEST_SHELL="busybox sh"` to run it under BusyBox.

`scripts/test-pci-pt.py VMLINUX` boots a patched kernel in QEMU's Power Mac
four times, with an e1000 and an RTL8139 or two e1000s. It checks register,
I/O and ROM access, both ways of masking, shared lines, permissions, and
that a card cannot write memory. As a control, the same write does land once
root turns bus mastering on. The kernel needs `CONFIG_PROC_PAGE_MONITOR`.

`scripts/test-pci-pt.py VMLINUX BZIMAGE QEMU-PPC` also tests the QEMU device.
An x86 Linux with the same driver stands in for the G4, and runs a Power Mac
guest that repeats the tests on the passed-through cards. It takes under a
minute. The device's big-endian PowerPC build is not covered.

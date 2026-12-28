# A FireWire card for Mac OS 9 in QEMU

A PCI card with an OHCI 1394 controller for QEMU 7.2's `mac99`, and a
FireWire hard disk that can be plugged into it. Mac OS 9.2.1's own FireWire
driver runs it: nothing is installed in the Mac.

    -device copland-firewire[,disk=PATH[,writable=on]]

`PATH` is a raw image of whole 512-byte blocks with an Apple partition map,
or a disk of the host's. Without `disk` nothing is plugged in; without
`writable=on` the disk is locked. Instead of the disk, a device on the
host's own FireWire bus can be plugged in:

    -device copland-firewire,bus=/dev/fwN|auto[,delay=MS]

    sh install-qemu.sh /path/to/qemu-7.2.20     # then configure and build
    COPLAND_FW_TRACE=1000 qemu-system-ppc ...   # print the first requests

QEMU needs a C++ compiler for it. For the G4, use `G4_FIREWIRE=1` with
`scripts/build-g4-experimental.sh`.

## A real FireWire disk

Linux's `firewire-ohci` and `firewire-sbp2` drivers show a FireWire disk as
`/dev/sdX`. Give that whole disk to the card and Mac OS 9 has it as a
FireWire disk again. It must not be mounted in Linux; the card refuses it if
it is. Its blocks must be 512 bytes, and it can be no larger than 2 TB.

The G4 kernel has the drivers for this from the branch `powerpc/all-drivers`
on. Only root can open `/dev/sdX` there, and the desktop runs the Mac as
`mac`, so root must first give that user the one disk, for example
`chown mac /dev/sda`. Check that it is the FireWire disk: the Mac's own
disks have the same kind of name.

This passes on the disk, not the bus. It is the better way for a disk:
`bus=` does not translate the addresses inside SBP-2 commands.

## A real FireWire device

`bus=auto` takes the first device on the host's bus, `bus=/dev/fw1` that one.
It need not be there when the Mac starts, and may be unplugged and plugged
in again. `fw-probe` lists what is on the bus and writes nothing to it. On
the G4 only root can open `/dev/fw*`; for the Mac, `chown mac /dev/fw1`.

`fw_linux.cpp` passes on, over Linux's `/dev/fw*`:

- the Mac's reads, writes and locks, each with the device's own answer. The
  whole Mac waits for it, at most 250 ms.
- what the device reads and writes in the Mac. An address that the Mac
  gives the device begins with the Mac's node number, which is another one
  on the real bus. The number is replaced when such an address goes by as
  one write of 8 bytes, or two of 4 one after the other.
- isochronous packets both ways, on the channels the Mac chose. Up to four
  streams each way.
- bus resets. The Mac's own resets do not reach the real bus.

The Mac's cycle timer follows the pace of the real one, so that neither side
runs ahead. Packets to the device are held `delay` ms (6 unless given, 2 to
20), so that a late tick of QEMU's leaves no gap; those from the device half
as long.
A gap is counted and made good with empty cycles, which are heard.

Not there: time stamps inside the packets (SYT) are not adjusted. A Digi 002
is known to ignore them; other audio interfaces may not.

**State**: tested only against the stand-in in `fw_test_audio.h`, with

    scripts/test-firewire-bus.sh QEMU OUT

which starts a G4 in QEMU with that stand-in on Linux's FireWire bus. No real
FireWire device, no Mac OS driver and no real G4 has run it yet.

## Files

| file | |
|---|---|
| `copland_firewire.c` | the QEMU PCI device |
| `copland_fw_core.*` | what it calls in the C++ files |
| `fw_ohci.*` | the controller, written from the OHCI 1394 specification 1.1 |
| `fw_sbp2_disk.*` | the disk: SBP-2 and the SCSI commands a disk driver sends |
| `fw_bus.h` | what a device on the bus must provide |
| `fw_linux.*` | a device on the host's own bus |
| `fw_test_audio.h` | a stand-in for a Digi 002, for tests (`test-audio=on`) |
| `fw-probe.c` | lists the devices on the host's bus |
| `test_fw.cpp` | drives controller and disk as a driver would |
| `test_fw_linux.cpp` | the same with a device behind `fw_linux.cpp` |

`fw_bus.h`, `fw_ohci.*`, `fw_sbp2_disk.*` and `test_fw.cpp` are the same as
in Copland Classic's `apple/core-ppc`. Change them there and here together. To run the test:

    g++ -std=c++14 -fsanitize=address,undefined test_fw.cpp fw_ohci.cpp \
        fw_sbp2_disk.cpp -o /tmp/test_fw && /tmp/test_fw

Given a block device of exactly 1 MB as its argument, the test overwrites
that device instead of a temporary file.

## Limits

- No dual-buffer isochronous reception; a driver that asks for it gets an
  error.
- One device. A disk must be there from the start.
- QEMU's snapshots do not hold the card. `savevm` refuses while it is there.
- A slow answer from a real disk holds up the whole Mac for that long.
- QEMU 7.2's `system_reset` leaves this Mac in the firmware, with or without
  the card. Quit QEMU and start it again.

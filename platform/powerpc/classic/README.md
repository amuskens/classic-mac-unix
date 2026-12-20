# G4 private live CD

Use the snapshot ISO in out/powerpc-lab. Burn it as a disc image. Start the
Quicksilver with C held down and allow time for GRUB to read the entire
initramfs. The default opens Mac OS 9.2.1. The next two entries select
Mac OS 8.1 and System 7.5.3. Desktop only and a diagnostic shell are
available if a guest fails. This build targets 768 MiB and New World boot.
The PM 7100 has a different boot path and hardware.

The G4 runs PowerPC Linux. GRUB loads the kernel and initramfs into RAM.
The live kernel build excludes internal disk drivers. Each window uses a
new copy of its QCOW2 disk in /dev/shm. Closing the window discards the
copy. Run one guest at a time. After closing the window use one of these
commands in the Copland terminal or as mac over SSH.

    classic 92
    classic 81
    classic 753

The SSH service belongs to the outer Copland system. The guests have no
network connection. The viewer speaks RFB over a private Unix socket.
The desktop's Classic Apps files are outside each guest. There is no
shared folder, clipboard bridge, sound setup or automatic app transfer.
Keep this image private. It includes local system software, saved RAM,
ROM data and the lab login configuration.

## What gets restored

* 92 restores a 128 MiB mac99 G4 machine running the boot environment
  from the user's Mac OS 9.2.1 CD. The read-only CD image was trimmed
  to its System Folder and desktop metadata. The VM state lives on a
  separate IDE image. This is a limited CD system. A full hard disk
  installation and persistent storage remain future work.
* 81 and 753 restore a 96 MiB Q800 running the 68k Linux kernel and
  MacBox with the matching ROM and HFS disk. The 8.1 image retains
  its original welcome notes. Their references to web features and
  persistent storage do not apply here.

These are QEMU 7.2.20 whole-machine snapshots named ready. The 9.2.1
guest bypasses the 68k MacBox executable. A native PowerPC MacBox
backend and direct import of .msnap files are separate work.

## Repack the local image

Run scripts/make-powerpc-snapshots.sh from this worktree with Docker
and qemu-img installed. It uses the existing private lab build, the
copland-ppc-work desktop objects, copland-ppc-build and copland-ppc-cd
images and the private out/powerpc-lab/classic directory. This is a
repack step. It does not download Apple media or create new snapshots.
Keep the emulators, firmware, libraries and guest disks together.
To check the result run the following in out/powerpc-lab.

    shasum -a 256 -c copland-g4-snapshots.iso.sha256
    qemu-system-ppc -M mac99 -cpu G4 -m 768 -g 800x600x32 \
      -boot d -cdrom copland-g4-snapshots.iso -device usb-kbd \
      -device usb-mouse -device virtio-rng-pci -nic none

## Photoshop 5 upgrade disc

Run PHOTOSHOP5=1 scripts/make-powerpc-snapshots.sh to package
out/powerpc-lab/copland-g4-photoshop5.iso. This preserves the other
ISOs and uses the paired 92 and cd92 files in out/powerpc-lab/photoshop5.
The two Quadra sessions load from a separate boot archive on this CD.
Reboot to move between PowerPC and Quadra sessions.

On the default 9.2.1 desktop, use Command-O on Install Adobe Photoshop.
Choose the automatic search for a prior installation. The Studio volume
contains the existing Photoshop 3.0.4 application. Adobe requires a
license decision, registered name and Photoshop 5 serial number. Use
Switch Disk to change the locked CD destination to Studio. The separate Update 5.0.2 folder on
the Mac OS 9.2.1 disc is for use after the base installation.

The Mac volume was initialized with Drive Setup and formatted as HFS.
The installer and updater come from aps-502-sit.bin with both Macintosh
forks preserved. The snapshot opens before installation. Anything you
install in the guest is lost on closing Classic or restarting Copland.

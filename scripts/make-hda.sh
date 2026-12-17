#!/bin/bash
# Build a bootable SCSI disk image for a real 68k Mac (BlueSCSI: HD00_512.hda =
# SCSI ID 0, 512-byte blocks) and for QEMU q800 with the real Quadra ROM.
#
#   scripts/make-hda.sh [OUT]          (default out/HD00_512.hda)
#
# Layout (Apple partition map; Linux numbers partitions by map entry):
#   sda1  Apple_partition_map
#   sda2  Apple_Driver43     SCSI driver, copied from TEMPLATE
#   sda3  Apple_HFS "MacOS"  System 7.5.3 (MACVOL). The Mac boots from it, and
#                            it is also macbox's Mac disk (/etc/macbox/prefs).
#   sda4  Apple_HFS "Linux Boot"  Penguin, the kernel and the initramfs
#   sda5  Apple_UNIX_SVR2 "Linux root"  ext2 root filesystem (as A/UX and
#                            Debian m68k type their root partitions)
#
# Boot chain: ROM -> driver -> Mac OS 7.5.3 -> Finder launches the Startup
# Items app "Boot Linux" (tools/bootlinux) -> it launches Penguin from the
# "Linux Boot" volume -> Penguin reads its prefs from the System Folder, loads
# Linux Boot:vmlinux and boots with root=/dev/sda5 -> rcS -> S50macbox runs
# macbox on /dev/sda3. Inside macbox only sda3 exists: "Boot Linux" finds no
# "Linux Boot" volume and quits, so Penguin never starts inside macbox
# (docs/disk-boot.md).
#
# Env:
#   KERNEL    kernel ELF for Penguin       (default out/vmlinux.stripped)
#   INITRD    initramfs: the root fs contents, and a rescue ramdisk on
#             "Linux Boot"                 (default out/initramfs.cpio.gz)
#   MACVOL    bare HFS volume with System 7.5.3 (default images/system753.dsk;
#             copied, never modified)
#   TEMPLATE  bootable device image to take the DDM + driver from
#             (default ~/repo/macemu/MacOS81.hda; read only)
#   ROOT_MB   ext2 root size (default 64)   BOOT_MB "Linux Boot" size (default 16)
#   CMDLINE   kernel command line (default below)
#   DELAY     Penguin boot delay in seconds (default 3)
#   RAMSIZE   macbox ramsize in MB written to /etc/macbox/prefs (default: keep)
#   MAC_MINIMAL 1: rename Extensions and Control Panels to "... (Disabled)",
#             as Extensions Manager does, so Penguin gets enough memory on an
#             8 MB machine in 24-bit mode (SE/30, IIcx, LC II; docs/disk-boot.md)
#   SCREEN    screen size macbox will have = the size Mac OS runs the display
#             at before Penguin (default 640x480; "none" leaves Display
#             Preferences alone): scripts/mac-display-colors.py makes it
#             start in 256 colours instead of 256 grays
#   E2FSCK    static m68k e2fsck for the root (default out/e2fsck/e2fsck,
#             built by scripts/build.sh); /init runs "e2fsck -p" on it
#
# Host requirements: bash, python3, docker with the apple-linux-build image
# (scripts/build.sh builds it; mke2fs runs in it), hfsutils (hformat, hmount,
# hcopy, hattrib, hls, hdel, hmkdir, hrename, humount; Homebrew "hfsutils"
# on macOS, Debian "hfsutils"). Optional: "cp -c" (APFS clone; plain cp is
# the fallback). Written for macOS; nothing in it is macOS-only.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
out=${1:-out/HD00_512.hda}
kernel=${KERNEL:-out/vmlinux.stripped}
initrd=${INITRD:-out/initramfs.cpio.gz}
macvol=${MACVOL:-images/system753.dsk}
template=${TEMPLATE:-$HOME/repo/macemu/MacOS81.hda}
root_mb=${ROOT_MB:-64}
boot_mb=${BOOT_MB:-16}
delay=${DELAY:-3}
# "ro": /init checks the root with e2fsck before it mounts it read-write
cmdline=${CMDLINE:-root=/dev/sda5 rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 macbox}
screen=${SCREEN:-640x480}
e2fsck=${E2FSCK:-out/e2fsck/e2fsck}
penguin=scripts/snow/penguin/Penguin-19.hqx
bootlinux=tools/bootlinux/BootLinux.bin
prefs_tpl=scripts/snow/penguin/Penguin-Prefs-753.macbin
for f in "$kernel" "$initrd" "$macvol" "$template" "$penguin" "$prefs_tpl" "$bootlinux" "$e2fsck"; do
    [ -f "$f" ] || { echo "make-hda: missing $f" >&2; exit 1; }
done

work=$(mktemp -d "$root/out/hda-work.XXXXXX")
hfshome=$work/home          # hfsutils keeps its current volume in ~/.hcwd
mkdir -p "$hfshome"
H() { HOME=$hfshome "$@"; }
cleanup() { H humount >/dev/null 2>&1 || true; rm -rf "$work"; }
trap cleanup EXIT

# ------------------------------------------------------------ ext2 root (sda5)
# The initramfs contents, plus what changes when they live on a disk.
cp "$initrd" "$work/initrd.gz"
cp "$e2fsck" "$work/e2fsck"
docker run --rm -v "$work:/w" -e ROOT_MB="$root_mb" -e RAMSIZE="${RAMSIZE:-}" \
    -e HUID="$(id -u)" -e HGID="$(id -g)" apple-linux-build sh -ec '
  command -v mke2fs >/dev/null || { apt-get update -qq && apt-get install -y -qq e2fsprogs; } >/dev/null 2>&1
  mkdir /r && cd /r && gzip -dc /w/initrd.gz | cpio -idm --quiet
  mkdir -p proc sys dev tmp run mnt root var/log
  # macbox Mac disk = the System 7.5.3 partition
  sed -i "s|^disk .*|disk /dev/sda3|" etc/macbox/prefs
  [ -n "$RAMSIZE" ] && sed -i "s|^ramsize .*|ramsize $RAMSIZE|" etc/macbox/prefs
  printf "/dev/root\t/\text2\trw,noatime\t0 1\n" > etc/fstab
  install -m 755 /w/e2fsck sbin/e2fsck
  ln -sf /proc/mounts etc/mtab        # e2fsck checks whether / is mounted
  mke2fs -q -t ext2 -b 1024 -m 0 -L aux68root -d /r /w/rootfs.ext2 ${ROOT_MB}M
  chown $HUID:$HGID /w/rootfs.ext2'

# ------------------------------------------------------- "Linux Boot" HFS (sda4)
dd if=/dev/zero of="$work/boot.hfs" bs=1048576 count="$boot_mb" 2>/dev/null
H hformat -l "Linux Boot" "$work/boot.hfs" >/dev/null
H hmount "$work/boot.hfs" >/dev/null
H hcopy -b "$penguin" ":Penguin"
H hcopy -r "$kernel" ":vmlinux"
H hcopy -r "$initrd" ":initrd.gz"
H hattrib -t BINA -c PNGN ":vmlinux"
H hattrib -t BINA -c PNGN ":initrd.gz"
H hls -l
H humount >/dev/null

python3 scripts/penguin-setup.py --vol "$work/boot.hfs" --template "$prefs_tpl" \
    --cmdline "$cmdline" --delay "$delay" --penguin Penguin \
    --prefs-out "$work/prefs.bin"

# --------------------------------------------------- System 7.5.3 volume (sda3)
cp -c "$macvol" "$work/mac.hfs" 2>/dev/null || cp "$macvol" "$work/mac.hfs"
chmod u+w "$work/mac.hfs"
H hmount "$work/mac.hfs" >/dev/null
sysf=$(H hls -1 ":" | grep '^System Folder' | head -1)
H hmkdir ":$sysf:Preferences" 2>/dev/null || true
H hdel ":$sysf:Preferences:Penguin Prefs" 2>/dev/null || true
H hcopy -m "$work/prefs.bin" ":$sysf:Preferences:Penguin Prefs"
H hmkdir ":$sysf:Startup Items" 2>/dev/null || true
H hdel ":$sysf:Startup Items:Boot Linux" 2>/dev/null || true
H hcopy -m "$bootlinux" ":$sysf:Startup Items:Boot Linux"
H hdel ":Shutdown Check" 2>/dev/null && echo "removed Shutdown Check" || true
if [ "${MAC_MINIMAL:-0}" = 1 ]; then
    for d in Extensions "Control Panels"; do
        H hrename ":$sysf:$d" ":$sysf:$d (Disabled)" && echo "disabled $d"
    done
fi
H hls -la ":$sysf:Startup Items"
H humount >/dev/null
python3 scripts/mac-shutdown-warning.py "$work/mac.hfs" --off
# macbox's screen in 256 colours (Display Preferences 'scrn' for this size)
[ "$screen" = none ] || python3 scripts/mac-display-colors.py "$work/mac.hfs" --colors --size "$screen"

# ------------------------------------------------------------------ assemble
mkdir -p "$(dirname "$out")"
python3 scripts/hda-assemble.py --template "$template" --out "$out" \
    "Apple_HFS:MacOS:$work/mac.hfs" \
    "Apple_HFS:Linux Boot:$work/boot.hfs" \
    "Apple_UNIX_SVR2:Linux root:$work/rootfs.ext2"
ls -l "$out"

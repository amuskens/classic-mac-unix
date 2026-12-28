#!/bin/bash
# Boot Copland OS on QEMU's Quadra 800 straight into the Mac OS desktop
# (macbox running System 7.5.3 from images/system753.dsk on /dev/sda).
#
#   scripts/run-desktop.sh               # window; Linux shell on serial (View > serial0)
#   DISK=path/to/disk scripts/run-desktop.sh
#   scripts/run-desktop.sh --headless    # no window (screendump via monitor)
#   scripts/run-desktop.sh --reset       # throw away changes made to the Mac disk
#   scripts/run-desktop.sh --apps        # (re)install Linux Terminal etc. into the
#                                        # overlay first (scripts/install-mac-apps.sh)
#
# The disk image itself is never modified: changes go to a copy-on-write
# overlay (out/desktop-overlay.qcow2) that persists between runs.
set -euo pipefail
cd "$(dirname "$0")/.."
DISK=${DISK:-images/system753.dsk}
RAM=${RAM:-128}
[ -f "$DISK" ] || { echo "no disk image at $DISK"; exit 1; }
OVL=out/desktop-overlay.qcow2
DISPLAY_ARGS=(-serial vc)
while [ $# -gt 0 ]; do
    case "$1" in
        --headless) DISPLAY_ARGS=(-display none -serial stdio); shift;;
        --reset) rm -f "$OVL"; shift;;
        --apps) INSTALL_APPS=1; shift;;
        *) break;;
    esac
done
[ "${INSTALL_APPS:-0}" = 1 ] && DISK="$DISK" OVL="$OVL" scripts/install-mac-apps.sh
[ -f "$OVL" ] || qemu-img create -q -f qcow2 -F raw -b "$PWD/$DISK" "$OVL"
exec qemu-system-m68k -audio none -M q800 -m "$RAM" -g 800x600x8 \
    -kernel out/vmlinux -initrd out/initramfs.cpio.gz \
    -append "console=ttyS0 console=tty0 macbox" \
    -drive file="$OVL",format=qcow2,if=none,id=macdisk \
    -device scsi-hd,drive=macdisk,scsi-id=0 \
    -nic user,model=dp83932 \
    -name "Copland OS: Mac OS desktop" \
    "${DISPLAY_ARGS[@]}" "$@"

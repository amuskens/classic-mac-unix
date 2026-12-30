#!/bin/bash
# Build the 68030 test disk after scripts/build.sh. It starts Finder first
# and launches the minimal SimpleText profile only on demand. See
# docs/iicx-test.md for 32-bit addressing and NuBus video requirements.
set -euo pipefail
cd "$(dirname "$0")/.."
out=${1:-out/iicx/phase2/HD30_512.hda}
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
if [ -e "$out" ] || [ -L "$out" ]; then
    echo "Choose a new IIcx image path. $out already exists." >&2
    exit 1
fi

# Preserve Extensions and Control Panels on the real Mac's startup volume.
# A stock IIcx needs MODE32 there. Keep this policy out of Quadra builds.
work=$(mktemp -d "$PWD/out/iicx-boot.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
"$R/bin/m68k-apple-macos-gcc" -Os -Wall -Wno-multichar -DREQUIRE_32BIT \
    -o "$work/code.bin" tools/bootlinux/bootlinux.c
"$R/bin/Rez" tools/bootlinux/bootlinux.r -I"$R/RIncludes" \
    --copy "$work/code.bin" -o "$work/BootLinux.bin" -t APPL -c BtLx

# The clean Apple system keeps the two setup panels in a disabled
# folder. Activate them on a private copy only. An explicit BOOTVOL
# comes from the operator and may already have the IIcx configured.
if [ -z "${BOOTVOL:-}" ]; then
    src=${COPLAND_SYSTEM753:-out/system753}/system.dsk
    export BOOTVOL="$work/startup.dsk"
    cp -c "$src" "$BOOTVOL" 2>/dev/null || cp "$src" "$BOOTVOL"
    chmod u+w "$BOOTVOL"
    H() { HOME="$work" "$@"; }
    H hmount "$BOOTVOL"
    for panel in Memory Monitors; do
        H hrename ":System Folder:Control Panels (Disabled):$panel" ":System Folder:Control Panels:$panel"
    done
    H humount
fi

# An 040 snapshot is incompatible with a 030. Let the machine prepare
# its own SimpleText snapshot on the first launch. Keep the desktop idle
# while testing the display or switching to the standalone Mac.
unset CMDLINE RECORDED_CMDLINE PHOTOSHOP_MB OTBASE
export BOOTLINUX="$work/BootLinux.bin" MAC_MINIMAL=0 MAC_ON_DEMAND=1
export APPSET=minimal APPBASE=${APPBASE:-${COPLAND_SYSTEM753:-out/system753}/minimal.dsk}
export SCREEN=${SCREEN:-640x480} RAMSIZE=${RAMSIZE:-6} ROOT_MB=${ROOT_MB:-320}
# The IIcx is on the small memory tier: its 16 MB swap file comes written
# with the image, so its first boot only runs mkswap (S07swap)
export SWAP_MB=${SWAP_MB:-16}
scripts/make-hda.sh "$out"
echo "IIcx disk prepared. A stock IIcx requires MODE32 7.5 and 32-bit addressing."

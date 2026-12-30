#!/bin/bash
# One disk image for the Quadra 610, the IIcx and the PowerBook Duo 230
# (docs/universal-image.md), written once per SD card.
#
#   scripts/make-universal.sh [options]
#     --cards LIST     card ids, comma-separated (default: a). Each card gets
#                      its own root partition name, "Linux Boot" name,
#                      Penguin command line and /etc/copland/card. Every
#                      other file is the same build.
#     --stamp N        shorthand for --cards a,b,...  (N cards, N <= 26)
#     --overnight CONF install CONF as /etc/copland/overnight.conf, which
#                      starts the unattended tests (docs/overnight-tests.md)
#     --remote-key PUB Ed25519 public key for SSH as mac (docs/remote-access.md)
#     --panic SECS     add panic=SECS: a kernel panic reboots after SECS
#     --no-serial CARD leave console=ttyS0 off this card's command line
#                      (repeatable; for a Duo that hangs in the early boot)
#     --update-keys F  pin this keyring of update repository keys, with
#     --update-repo URL and --update-channel NAME (docs/update-client.md);
#                      the profile is portable
#     --out DIR        default out/universal-image
#     --no-rom         a card that may leave the owner's hands: no Mac ROM
#                      and nothing made from one (the initramfs must come
#                      from NO_ROM=1 scripts/build.sh), and Copland Installer
#                      on the startup volume to save the user's own ROM
#                      ("Beta images without a ROM" in docs/universal-image.md);
#                      NO_ROM=1 in the environment does the same
#
# Before it: scripts/build.sh (the default "portable" profile: one 68030 +
# 68040 kernel, -m68030 userland) and the clean System 7.5.3 disks
# (docs/system753.md). The 68040-only quadra profile must not go on these
# cards: its binaries stop on a 68030 (docs/desktop-portability.md).
# Needs Retro68 (RETRO68) for the 32-bit-checking Boot Linux, as make-iicx.sh.
#
# Output: DIR/card-ID/HD00_512.hda for each card, and DIR/cards.txt with
# each card's root name, command line and checksum. Copy a card's image to
# its SD card as HD00_512.hda (Quadra, Duo: SCSI ID 0) or HD30_512.hda
# (IIcx: ID 3); the name only sets the SCSI ID.
set -euo pipefail
cd "$(dirname "$0")/.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
cards=a out=out/universal-image overnight= remote_key= panic= noserial=, no_rom=${NO_ROM:-0}
update_keys= update_repo= update_channel=
while [ $# -gt 0 ]; do
    case $1 in
        --cards) cards=$2; shift 2;;
        --stamp)
            [[ $2 =~ ^[1-9][0-9]?$ ]] && [ "$2" -le 26 ] || { echo "make-universal: --stamp 1-26" >&2; exit 1; }
            cards=$(python3 -c "import string,sys; print(','.join(string.ascii_lowercase[:int(sys.argv[1])]))" "$2")
            shift 2;;
        --overnight) overnight=$2; shift 2;;
        --remote-key) remote_key=$2; shift 2;;
        --panic) [[ $2 =~ ^[1-9][0-9]{0,3}$ ]] || { echo "make-universal: --panic SECS" >&2; exit 1; }
            panic=$2; shift 2;;
        --no-serial) noserial="$noserial$2,"; shift 2;;
        --update-keys) update_keys=$2; shift 2;;
        --update-repo) update_repo=$2; shift 2;;
        --update-channel) update_channel=$2; shift 2;;
        --out) out=$2; shift 2;;
        --no-rom) no_rom=1; shift;;
        -h|--help) sed -n '2,37p' "$0"; exit 0;;
        *) echo "make-universal: unknown option $1" >&2; exit 1;;
    esac
done
IFS=, read -r -a card_list <<< "$cards"
for c in "${card_list[@]}"; do
    [[ $c =~ ^[A-Za-z0-9_-]{1,16}$ ]] || { echo "make-universal: bad card id '$c'" >&2; exit 1; }
done
[ -z "$overnight" ] || [ -f "$overnight" ] || { echo "make-universal: no $overnight" >&2; exit 1; }
if [ -n "$remote_key" ]; then
    [ -f "$remote_key" ] || { echo "make-universal: no $remote_key" >&2; exit 1; }
    [ -x out/remote/dropbearmulti ] || { echo "make-universal: run scripts/build-remote.sh first" >&2; exit 1; }
fi

# The portable build only: both CPU types in the kernel, 68030 userland
grep -qx CONFIG_M68030=y out/kernel.config && grep -qx CONFIG_M68040=y out/kernel.config || {
    echo "make-universal: out/ is not a portable (68030 + 68040) build; run scripts/build.sh" >&2; exit 1; }
grep -qx CONFIG_ADB_PMU=y out/kernel.config ||
    echo "make-universal: WARNING: kernel without CONFIG_ADB_PMU: no keyboard or trackball on a Duo" >&2
if [ "$no_rom" = 1 ]; then
    echo "make-universal: --no-rom: no Mac ROM on the cards; each user installs their own at first boot"
elif [ ! -f images/quadra.rom ]; then
    echo "make-universal: WARNING: no images/quadra.rom: the cards run the desktop without Mac OS" >&2
fi

work=$(mktemp -d "$PWD/out/universal.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
# Boot Linux that stops in Mac OS unless 32-bit addressing is on (the
# IIcx's ROM is not 32-bit clean; on the Quadra and the Duo it is a no-op)
"$R/bin/m68k-apple-macos-gcc" -Os -Wall -Wno-multichar -DREQUIRE_32BIT \
    -o "$work/code.bin" tools/bootlinux/bootlinux.c
"$R/bin/Rez" tools/bootlinux/bootlinux.r -I"$R/RIncludes" \
    --copy "$work/code.bin" -o "$work/BootLinux.bin" -t APPL -c BtLx
# The real Mac's startup volume, with Memory (32-bit addressing) and
# Monitors (depth before Linux starts) enabled, as for the IIcx
if [ -z "${BOOTVOL:-}" ]; then
    src=${COPLAND_SYSTEM753:-out/system753}/system.dsk
    export BOOTVOL="$work/startup.dsk"
    cp -c "$src" "$BOOTVOL" 2>/dev/null || cp "$src" "$BOOTVOL"
    chmod u+w "$BOOTVOL"
    H() { HOME="$work" "$@"; }
    H hmount "$BOOTVOL" >/dev/null
    for panel in Memory Monitors; do
        H hrename ":System Folder:Control Panels (Disabled):$panel" ":System Folder:Control Panels:$panel" 2>/dev/null ||
            H hls ":System Folder:Control Panels:$panel" >/dev/null
    done
    H humount
fi

kernel_sum=$(cksum < out/vmlinux.stripped | cut -d' ' -f1)
initrd_sum=$(cksum < out/initramfs.cpio.gz | cut -d' ' -f1)
build_id="$(git rev-parse --short HEAD)$(git diff --quiet HEAD -- . ':!out' 2>/dev/null || echo -dirty) $(date -u +%Y%m%dT%H%MZ) k$kernel_sum i$initrd_sum"
echo "make-universal: build $build_id, cards ${card_list[*]}"

unset CMDLINE RECORDED_CMDLINE PHOTOSHOP_MB OTBASE RAMSIZE SCREEN_SIZE NO_ROM MAC_INSTALLER UPDATE_KEYS UPDATE_REPO UPDATE_CHANNEL UPDATE_PROFILE
if [ "$no_rom" = 1 ]; then
    # The user saves their own Mac's ROM with Copland Installer's Save ROM
    # (docs/installer.md); S04macrom installs it at the next boot
    RETRO68=$R tools/installer/build.sh >/dev/null
    export NO_ROM=1 MAC_INSTALLER=out/installer/CoplandInstaller.bin
fi
export BOOTLINUX="$work/BootLinux.bin" BOOT_UNIQUE=1 MAC_MINIMAL=0 MAC_ON_DEMAND=1
export APPSET=minimal APPBASE=${APPBASE:-${COPLAND_SYSTEM753:-out/system753}/minimal.dsk}
# The Duo's panel is 640x400, the IIcx's monitor is the owner's: leave
# Display Preferences alone, so each Mac keeps the depth Monitors chose
export SCREEN=none ROOT_MB=${ROOT_MB:-384} BUILD_ID="$build_id"
# The IIcx and the Duo are on the small and tiny memory tiers: their 16 MB
# swap file comes written with the image, so their first boot only runs
# mkswap. The Quadra 610 removes it at its first boot (S07swap).
export SWAP_MB=${SWAP_MB:-16}
[ -z "$panic" ] || export CMDLINE_EXTRA="panic=$panic"
[ -z "$overnight" ] || export OVERNIGHT="$overnight"
[ -z "$remote_key" ] || export REMOTE_KEY="$remote_key"
if [ -n "$update_keys$update_repo$update_channel" ]; then
    [ -n "$update_keys" ] && [ -n "$update_repo" ] && [ -n "$update_channel" ] ||
        { echo "make-universal: --update-keys, --update-repo and --update-channel go together" >&2; exit 1; }
    export UPDATE_KEYS="$update_keys" UPDATE_REPO="$update_repo" UPDATE_CHANNEL="$update_channel" UPDATE_PROFILE=portable
fi
mkdir -p "$out"
list=$out/cards.txt
{ echo "# build $build_id"; [ "$no_rom" = 0 ] || echo "# no Mac ROM (--no-rom)"; printf '# card\troot\tsha256\tcommand line\n'; } > "$list.new"
for c in "${card_list[@]}"; do
    img=$out/card-$c/HD00_512.hda
    mkdir -p "$out/card-$c"
    rm -f "$img"
    serial=1; [[ $noserial == *",$c,"* ]] && serial=0
    CARD=$c SERIAL_CONSOLE=$serial scripts/make-hda.sh "$img" > "$out/card-$c/make-hda.log" 2>&1 || {
        tail -20 "$out/card-$c/make-hda.log" >&2; echo "make-universal: card $c failed" >&2; exit 1; }
    line=$(python3 - "$img" <<'PY'
import struct, sys
f = open(sys.argv[1], "rb")
f.seek(512); n = struct.unpack(">I", f.read(8)[4:8])[0]
for i in range(1, n + 1):
    f.seek(512 * i); e = f.read(512)
    if e[48:80].split(b"\0")[0] == b"Apple_UNIX_SVR2":
        print(e[16:48].split(b"\0")[0].decode()); break
PY
)
    cmd=$(LC_ALL=C sed -n 's/^make-hda: command line: //p' "$out/card-$c/make-hda.log" | head -1)
    sum=$(shasum -a 256 "$img" | cut -d' ' -f1)
    printf '%s\t%s\t%s\t%s\n' "$c" "$line" "$sum" "$cmd" >> "$list.new"
    echo "  card $c: $img ($line)"
done
mv "$list.new" "$list"
cat "$list"

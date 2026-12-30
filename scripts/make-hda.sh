#!/bin/bash
# Build a bootable SCSI disk image for a real 68k Mac (BlueSCSI: HD00_512.hda =
# SCSI ID 0, 512-byte blocks) and for QEMU q800 with the real Quadra ROM.
#
#   scripts/make-hda.sh [OUT]          (default out/HD00_512.hda)
#
# Layout (Apple partition map; Linux numbers partitions by map entry):
#   sda1  Apple_partition_map
#   sda2  Apple_Driver43     SCSI driver, copied from TEMPLATE
#   sda3  Apple_HFS "MacOS"  System 7.5.3 (BOOTVOL, default MACVOL): the real
#                            Mac boots from it. It holds Penguin's prefs (the
#                            kernel command line) and "Boot Linux". Only root
#                            can write it; macbox never gets it.
#   sda4  Apple_HFS "Linux Boot"  Penguin, the kernel and the initramfs
#   sda5  Apple_UNIX_SVR2 "Linux root"  ext2 root filesystem (as A/UX and
#                            Debian m68k type their root partitions)
#   sda6  Linux_macbox "Mac" System 7.5.3 (MACVOL): macbox's Mac disk, which
#                            the user's Mac writes. Not Apple_HFS, so the real
#                            Mac's driver never mounts it and nothing on it
#                            runs outside macbox (docs/accounts.md, "Boot
#                            volume").
#
# Boot chain: ROM -> driver -> Mac OS 7.5.3 (sda3) -> Finder launches the
# Startup Items app "Boot Linux" (tools/bootlinux) -> it launches Penguin from
# the "Linux Boot" volume -> Penguin reads its prefs from the System Folder,
# loads its own vmlinux and boots by Apple partition label -> rcS -> the tty1
# login runs macbox-start -> macbox, as the user, on /dev/sda6 (docs/disk-boot.md).
#
# Env:
#   KERNEL    kernel ELF for Penguin       (default out/vmlinux.stripped)
#   INITRD    initramfs: the root fs contents, and a rescue ramdisk on
#             "Linux Boot"                 (default out/initramfs.cpio.gz)
#   MACVOL    bare HFS volume with System 7.5.3 for macbox (default
#             clean console when built, otherwise images/system753.dsk)
#   BOOTVOL   bare HFS volume the real Mac boots from (clean system or MACVOL).
#             Any System 7 volume that can run Penguin will do.
#   BOOTLINUX optional Boot Linux MacBinary launcher (the IIcx build uses
#             one that checks for 32-bit addressing before starting Penguin)
#   ROOTSHELL 1: honour "rootshell" on the kernel command line (a root shell
#             on the serial console, for tests). Default 0: the disk's root
#             has no /etc/rootshell and autologin ignores the word.
#   TEMPLATE  bootable device image to take the DDM + driver from
#             (default ~/repo/macemu/MacOS81.hda; read only)
#   ROOT_MB   ext2 root size (default 64)   BOOT_MB "Linux Boot" size (default 16)
#   APPBASE   optional frozen HFS app image for desktop snapshots. Supply a
#             mkappdisk.sh image with SimpleText. Defaults to a 384 MiB root
#             and enables desktop when CMDLINE is not set.
#   APPSET    full (default), minimal, network or printing, matching APPBASE
#             With clean disks, APPSET alone selects a matching base.
#             Use finder for the network profile with Finder integration.
#   PHOTOSHOP_MB  enable the Photoshop profile with this much guest RAM
#             (requires APPBASE prepared with tools/appmacs/add-photoshop.py)
#   OTBASE    optional second, Open Transport-enabled Finder disk alongside
#             APPBASE. Adds an independent OpenTransport snapshot profile.
#   FONT_SOURCE  local System 7.5.3 disk with Easy Install fonts (default
#             images/system753.dsk). Only needed to fill missing families in
#             older app and console disks. Set to none for custom font sets.
#   MAC_ON_DEMAND 1: boot only the native desktop, start Mac OS on request
#             and opt the bundled mac account out of idle snapshot preparation.
#             Requires APPBASE and the default CMDLINE.
#   CMDLINE   kernel command line (default below)
#   CMDLINE_EXTRA  words to append to the command line, default or not
#             (mac_ram=SIZE for 24-bit Macs with more than 8 MB)
#   RECORDED_CMDLINE  what /etc/boot-cmdline says the line should be (default
#             CMDLINE). Tests only: a different value makes a disk whose
#             Penguin prefs look changed, to show rcS's check (docs/accounts.md)
#   DELAY     Penguin boot delay in seconds (default 3)
#   RAMSIZE   macbox ramsize in MB written to /etc/macbox/prefs (default: keep)
#   MAC_MINIMAL 1: rename Extensions and Control Panels to "... (Disabled)",
#             as Extensions Manager does, so Penguin gets enough memory on an
#             8 MB machine in 24-bit mode (SE/30, IIcx, LC II; docs/disk-boot.md)
#   SCREEN    screen size macbox will have = the size Mac OS runs the display
#             at before Penguin (default 640x480; "none" leaves Display
#             Preferences alone): scripts/mac-display-colors.py makes it
#             start in 256 colours instead of 256 grays
#   MAC_APPS  0: do not install Linux Terminal and Linux Toolbox into the
#             macbox volume (default 1; scripts/install-mac-apps.sh)
#   REMOTE_KEY  optional Ed25519 public key for mac (run scripts/build-remote.sh first)
#   MAC_PASSWORD_HASH  optional password for mac, as an SHA-256 crypt hash
#             ('$5$...', e.g. from "openssl passwd -5"). Without it mac has
#             none, and the desktop asks for one, full screen, at the first
#             boot (docs/accounts.md, "First password"): set it for disks
#             that boot unattended (--overnight cards, remote test disks).
#   E2FSCK    static m68k e2fsck for the root (default out/e2fsck/e2fsck,
#             built by scripts/build.sh); /init runs "e2fsck -p" on it
#   CARD      universal image (scripts/make-universal.sh): this card's id,
#             written to /etc/copland/card (S05machine names the Mac after it)
#   BUILD_ID  written to /etc/copland/build, the same on every card of a build
#   OVERNIGHT overnight test configuration, installed as root's 0600
#             /etc/copland/overnight.conf (docs/overnight-tests.md)
#   BOOT_UNIQUE 1: give "Linux Boot" its unique name also with a custom
#             BOOTLINUX built from tools/bootlinux (which accepts both)
#   SERIAL_CONSOLE 0: leave console=ttyS0 off the default command line
#   NO_ROM    1: an image that may leave the owner's hands: stop if the
#             initramfs holds a Mac ROM or widgets.bin (build it with
#             NO_ROM=1 scripts/build.sh). The user's own ROM is installed
#             at first boot (S04macrom; docs/universal-image.md, "Beta images
#             without a ROM"). The System 7.5.3 volumes are not affected.
#   SWAP_MB   4 to 64: put a swap file of this size on the root, written
#             and ready for mkswap, as /var/lib/copland/swapfile.new, so a
#             small machine does not write it itself at the first boot
#             (S07swap, docs/low-ram.md, "Swap"). 0 (default): none. A machine
#             that wants no swap or another size removes or resizes it.
#   UPDATE_KEYS  keyring of the update repository's public keys (lines
#             "key HEX EXPIRES NAME" from tools/update/copland-repo keygen),
#             pinned as /etc/copland-update/keys: copland-update trusts
#             nothing else (docs/update-client.md). Needs UPDATE_REPO,
#             UPDATE_CHANNEL and UPDATE_PROFILE too.
#   UPDATE_REPO  the repository's URL (http:// or https://)
#   UPDATE_CHANNEL  this image's channel, e.g. quadra, iicx, duo, 030
#   UPDATE_PROFILE  portable or quadra: the CPU profile of this build
#   UPDATE_DEADLINE  seconds a trial boot waits for "copland-update commit"
#             before it restarts into the committed slot (default 600)
#   MAC_INSTALLER  optional Copland Installer (MacBinary, tools/installer/
#             build.sh) to put at the top of the boot volume, so the user
#             can save their Mac's ROM with it (docs/installer.md)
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
clean=${COPLAND_SYSTEM753:-out/system753}
if [ -n "${COPLAND_SYSTEM753:-}" ] || [ -d "$clean" ]; then
    if [ -z "${MACVOL:-}" ]; then
        MACVOL="$clean/console.dsk"
        BOOTVOL=${BOOTVOL:-"$clean/system.dsk"}
    fi
    if [ -z "${APPBASE:-}" ]; then
        case ${APPSET:-} in
            minimal|network|printing) APPBASE="$clean/$APPSET.dsk" ;;
            finder) APPBASE="$clean/finder.dsk"; APPSET=network ;;
            ""|full) ;;
            *) echo "make-hda: invalid APPSET" >&2; exit 1 ;;
        esac
    fi
fi
macvol=${MACVOL:-images/system753.dsk}
bootvol=${BOOTVOL:-$macvol}
template=${TEMPLATE:-$HOME/repo/macemu/MacOS81.hda}
root_mb=${ROOT_MB:-64}
boot_mb=${BOOT_MB:-16}
delay=${DELAY:-3}
swap_mb=${SWAP_MB:-0}
case $swap_mb in
    0) ;;
    [4-9]|[1-5][0-9]|6[0-4]) ;;
    *) echo "make-hda: SWAP_MB is 0 or 4 to 64" >&2; exit 1 ;;
esac
# "ro": /init checks the root with e2fsck before it mounts it read-write
# A lower SCSI ID may get sda. Give this image its own APM root name.
root_name="Linux root"
cmdline=${CMDLINE:-}
if [ -z "$cmdline" ]; then
    root_name=Copland-$(python3 -c 'import secrets; print(secrets.token_hex(8))')
    cmdline="root=PARTLABEL=$root_name rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 macbox"
fi
if [ -n "${APPBASE:-}" ]; then
    [ -s "$APPBASE" ] && [ -f "$APPBASE" ] || { echo "make-hda: invalid APPBASE" >&2; exit 1; }
    case ${APPSET:-full} in full|minimal|network|printing) ;; *) echo "make-hda: invalid APPSET" >&2; exit 1;; esac
    root_mb=${ROOT_MB:-384}
    [ -n "${CMDLINE:-}" ] || cmdline="$cmdline desktop"
fi
if [ "${MAC_ON_DEMAND:-0}" = 1 ]; then
    [ -n "${APPBASE:-}" ] && [ -z "${CMDLINE:-}" ] || {
        echo "make-hda: MAC_ON_DEMAND needs APPBASE and the default command line" >&2; exit 1;
    }
    cmdline=${cmdline% macbox desktop}" desktop"
fi
if [ -z "${CMDLINE:-}" ]; then
    [ "${SERIAL_CONSOLE:-1}" = 1 ] || cmdline=${cmdline/ console=ttyS0/}
fi
# Words appended to whichever command line was chosen above, e.g.
# CMDLINE_EXTRA=mac_ram=32M for an SE/30 or IIcx in 24-bit mode with more
# than 8 MB (Penguin sees only 8 MB there; patches/kernel/0091), or panic=60.
if [ -n "${CMDLINE_EXTRA:-}" ]; then
    [[ $CMDLINE_EXTRA =~ ^[A-Za-z0-9_.=,:\ -]+$ ]] || { echo "make-hda: invalid CMDLINE_EXTRA" >&2; exit 1; }
    cmdline="$cmdline $CMDLINE_EXTRA"
fi
if [ -n "${CARD:-}" ]; then
    [[ $CARD =~ ^[A-Za-z0-9_-]{1,16}$ ]] || { echo "make-hda: invalid CARD" >&2; exit 1; }
fi
if [ -n "${OVERNIGHT:-}" ]; then
    [ -f "$OVERNIGHT" ] || { echo "make-hda: no $OVERNIGHT" >&2; exit 1; }
fi
if [ -n "${MAC_PASSWORD_HASH:-}" ]; then
    [[ $MAC_PASSWORD_HASH =~ ^\$5\$(rounds=[0-9]+\$)?[./0-9A-Za-z]{1,16}\$[./0-9A-Za-z]{43}$ ]] ||
        { echo "make-hda: MAC_PASSWORD_HASH: an SHA-256 crypt hash (\$5\$...)" >&2; exit 1; }
fi
if [ -n "${PHOTOSHOP_MB:-}" ]; then
    [[ -n ${APPBASE:-} && $PHOTOSHOP_MB =~ ^[1-9][0-9]?$ && $PHOTOSHOP_MB -ge 8 ]] || {
        echo "make-hda: PHOTOSHOP_MB needs APPBASE and 8-99 MB" >&2; exit 1;
    }
fi
if [ -n "${OTBASE:-}" ]; then
    [ -n "${APPBASE:-}" ] || { echo "make-hda: OTBASE requires APPBASE or APPSET=finder" >&2; exit 1; }
    [ -f "$OTBASE" ] && [ -s "$OTBASE" ] || { echo "make-hda: invalid OTBASE" >&2; exit 1; }
    root_mb=${ROOT_MB:-$((root_mb + ($(wc -c < "$OTBASE") + 1048575) / 1048576 + 32))}
fi
if [ -n "${UPDATE_KEYS:-}" ]; then
    [ -f "$UPDATE_KEYS" ] && grep -Eq '^key [0-9a-f]{64} [0-9]{1,18}( |$)' "$UPDATE_KEYS" &&
        ! grep -Ev '^(key [0-9a-f]{64} [0-9]{1,18}( [!-~]+)?|revoke [0-9a-f]{16}|#.*|)$' "$UPDATE_KEYS" >/dev/null ||
        { echo "make-hda: UPDATE_KEYS: a keyring of copland-repo public keys" >&2; exit 1; }
    ! grep -q copland-update-secret "$UPDATE_KEYS" || { echo "make-hda: UPDATE_KEYS holds a secret key" >&2; exit 1; }
    [[ ${UPDATE_REPO:-} =~ ^https?://[A-Za-z0-9.:@%_/~+-]+$ ]] || { echo "make-hda: UPDATE_REPO: an http:// or https:// URL" >&2; exit 1; }
    [[ ${UPDATE_CHANNEL:-} =~ ^[a-z0-9][a-z0-9._-]{0,31}$ ]] || { echo "make-hda: UPDATE_CHANNEL: a channel name" >&2; exit 1; }
    case ${UPDATE_PROFILE:-} in portable|quadra) ;; *) echo "make-hda: UPDATE_PROFILE: portable or quadra" >&2; exit 1;; esac
    [[ ${UPDATE_DEADLINE:-600} =~ ^[1-9][0-9]{1,4}$ ]] || { echo "make-hda: UPDATE_DEADLINE: seconds" >&2; exit 1; }
fi
echo "make-hda: command line: $cmdline"
screen=${SCREEN:-640x480}
e2fsck=${E2FSCK:-out/e2fsck/e2fsck}
penguin=scripts/snow/penguin/Penguin-19.hqx
bootlinux=${BOOTLINUX:-tools/bootlinux/BootLinux.bin}
prefs_tpl=scripts/snow/penguin/Penguin-Prefs-753.macbin
for f in "$kernel" "$initrd" "$macvol" "$bootvol" "$template" "$penguin" "$prefs_tpl" "$bootlinux" "$e2fsck" ${MAC_INSTALLER:+"$MAC_INSTALLER"}; do
    [ -f "$f" ] || { echo "make-hda: missing $f" >&2; exit 1; }
done

work=$(mktemp -d "$root/out/hda-work.XXXXXX")
hfshome=$work/home          # hfsutils keeps its current volume in ~/.hcwd
mkdir -p "$hfshome"
H() { HOME=$hfshome "$@"; }
cleanup() { H humount >/dev/null 2>&1 || true; rm -rf "$work"; }
trap cleanup EXIT

# Cached app disks may predate the font installation step in build753.sh.
# Fill only private copies, before packaging or snapshotting. Never change
# the inputs or the physical Mac's startup volume.
prepare_fonts() {
    [ -n "${APPBASE:-}" ] && [ "${FONT_SOURCE:-}" != none ] || return 0
    chmod u+w "$1"
    python3 tools/appmacs/standard_fonts.py --install-from "${FONT_SOURCE:-images/system753.dsk}" "$1"
}

# ------------------------------------------------------------ ext2 root (sda5)
# The initramfs contents, plus what changes when they live on a disk.
cp "$initrd" "$work/initrd.gz"
if [ "$root_name" != "Linux root" ]; then
    touch "$work/relative-root"
fi
cp "$e2fsck" "$work/e2fsck"
cp desktop/blue-ridge-{640,800}.idx "$work/"
[ -z "${OVERNIGHT:-}" ] || cp "$OVERNIGHT" "$work/overnight.conf"
[ -z "${MAC_PASSWORD_HASH:-}" ] || printf '%s\n' "$MAC_PASSWORD_HASH" > "$work/mac-password-hash"
if [ -n "${UPDATE_KEYS:-}" ]; then
    mkdir "$work/update"
    cp "$UPDATE_KEYS" "$work/update/keys"
    printf '%s\n' "$UPDATE_REPO" > "$work/update/repo"
    printf '%s\n' "$UPDATE_CHANNEL" > "$work/update/channel"
    printf '%s\n' "$UPDATE_PROFILE" > "$work/update/profile"
    printf 'deadline %s\n' "${UPDATE_DEADLINE:-600}" > "$work/update/conf"
fi
if [ -n "${REMOTE_KEY:-}" ]; then
    ssh-keygen -lf "$REMOTE_KEY" >/dev/null
    awk 'NR != 1 || $1 != "ssh-ed25519" || $2 !~ /^[A-Za-z0-9+\/=]+$/ {exit 1}
         {print $1, $2} END {if (NR != 1) exit 1}' "$REMOTE_KEY" > "$work/authorized_keys"
    cp out/remote/dropbearmulti "$work/dropbearmulti"
fi
if [ -n "${APPBASE:-}" ]; then
    cp -c "$APPBASE" "$work/appbase.dsk" 2>/dev/null || cp "$APPBASE" "$work/appbase.dsk"
    prepare_fonts "$work/appbase.dsk"
    # Private Macs (macbox-local) start without the Finder only when the
    # base has the Linux Toolbox agent in its System Folder: a startup
    # application that is not there stops the boot (docs/app-macs.md).
    rm -f "$work/appbase.shell"
    hfs_home=$(mktemp -d)
    if HOME=$hfs_home hmount "$work/appbase.dsk" >/dev/null 2>&1; then
        if HOME=$hfs_home hls -l ":System Folder" 2>/dev/null | grep -Eq '^f +APPL/LTBX .* Linux Toolbox$'; then
            echo "Linux Toolbox" > "$work/appbase.shell"
        fi
        HOME=$hfs_home humount >/dev/null 2>&1 || true
    fi
    rm -rf "$hfs_home"
fi
if [ -n "${OTBASE:-}" ]; then
    cp -c "$OTBASE" "$work/otbase.dsk" 2>/dev/null || cp "$OTBASE" "$work/otbase.dsk"
    prepare_fonts "$work/otbase.dsk"
fi
# Read the System artwork only from build copies. The boot copy is prepared
# for Penguin later. Minimal Systems may supply only monochrome icons.
cp -c "$bootvol" "$work/boot-mac.hfs" 2>/dev/null || cp "$bootvol" "$work/boot-mac.hfs"
python3 scripts/application-icon.py "$work/application.rsrc" \
    "$work/otbase.dsk" "$work/appbase.dsk" "$work/boot-mac.hfs"
# Profiles start their application from the frozen base, which Linux does
# not mount. Save the icon of every application in its System Folder as
# Finder sidecars. The docker step gives each profile those of its
# startupapp.
rm -rf "$work/profile-icons"
if [ -n "${APPBASE:-}" ]; then
    python3 scripts/profile-icons.py "$work/profile-icons" "$work/appbase.dsk"
fi
docker run --rm -v "$work:/w" -e CARD="${CARD:-}" -e BUILD_ID="${BUILD_ID:-}" -e PHOTOSHOP_MB -e ROOT_MB="$root_mb" -e MAC_ON_DEMAND="${MAC_ON_DEMAND:-0}" -e APPSET="${APPSET:-full}" -e RAMSIZE="${RAMSIZE:-}" -e NO_ROM="${NO_ROM:-0}" -e SWAP_MB="$swap_mb" \
    -e CMDLINE="${RECORDED_CMDLINE:-$cmdline}" -e ROOTSHELL="${ROOTSHELL:-0}" -e HUID="$(id -u)" -e HGID="$(id -g)" apple-linux-build sh -ec '
  command -v mke2fs >/dev/null || { apt-get update -qq && apt-get install -y -qq e2fsprogs; } >/dev/null 2>&1
  mkdir /r && cd /r && gzip -dc /w/initrd.gz | cpio -idm --quiet
  if [ "$NO_ROM" = 1 ]; then
    for f in etc/macbox/ROM usr/share/desktop/widgets.bin; do
      [ ! -e "$f" ] || { echo "make-hda: NO_ROM=1, but the initramfs has /$f: rebuild it with NO_ROM=1 scripts/build.sh" >&2; exit 1; }
    done
  fi
  mkdir -p proc sys dev tmp run mnt root var/log
  if [ -f /w/appbase.dsk ]; then
    install -D -m 0444 /w/appbase.dsk var/lib/macbox/appbase.dsk
    if [ -f /w/appbase.shell ]; then install -m 0444 /w/appbase.shell var/lib/macbox/appbase.shell; fi
    echo "#@set $APPSET" >> etc/macbox/apps/SimpleText
    if [ "$APPSET" = minimal ]; then sed -i "s/^ramsize .*/ramsize 2/" etc/macbox/apps/SimpleText; fi
  fi
  if [ -n "$PHOTOSHOP_MB" ]; then
    sed -e "s/^startupapp .*/startupapp Photoshop/" -e "s/^ramsize .*/ramsize $PHOTOSHOP_MB/" \
        -e "s/^#@nap SimpleText$/#@nap Photoshop/" \
        -e "s/^#@creator .*/#@creator 8BIM/" -e "/^# /d" etc/macbox/apps/SimpleText > etc/macbox/apps/Photoshop
    install -d -m 0700 var/lib/macbox-settings
    echo "$PHOTOSHOP_MB 0 0" > var/lib/macbox-settings/501-p-Photoshop
  fi
  # A profile on the app base shows the icon of the application it starts.
  for profile in etc/macbox/apps/*; do
    [ -f "$profile" ] || continue
    grep -qx "disk /var/lib/macbox/appbase.dsk" "$profile" || continue
    app=$(sed -n "s/^startupapp[[:space:]]\{1,\}//p" "$profile" | head -n 1)
    case $app in ""|.*|*/*) continue ;; esac
    [ -f "/w/profile-icons/.finf/$app" ] && [ -f "/w/profile-icons/.rsrc/$app" ] || continue
    install -D -m 0644 "/w/profile-icons/.finf/$app" "etc/macbox/apps/.finf/${profile##*/}"
    install -D -m 0644 "/w/profile-icons/.rsrc/$app" "etc/macbox/apps/.rsrc/${profile##*/}"
  done
  if [ "$MAC_ON_DEMAND" = 1 ]; then
    # Avoid launching an installer helper just to check the boot flags.
    sed -i "/macbox-local --prepare/d" etc/desk/session
    touch etc/desk/low-overhead
    # SimpleText is the only profile prepared by default. Keep the toggle
    # in Snapshots usable and leave any explicit preference alone.
    prefs=home/mac/.snapshot-preferences
    if [ ! -e "$prefs/SimpleText" ]; then
      install -d -o 501 -g 20 -m 0700 "$prefs"
      echo 0 > "$prefs/SimpleText"
      chown 501:20 "$prefs/SimpleText"
    fi
  fi
  if [ -f /w/otbase.dsk ]; then
    install -D -m 0444 /w/otbase.dsk var/lib/macbox/otbase.dsk
    {
      echo "#@finder"
      echo "disk /var/lib/macbox/otbase.dsk"
      echo "screen win/640/480"
      sed "s/^ramsize .*/ramsize 12/" etc/macbox/local
    } > etc/macbox/apps/OpenTransport
  fi
  # macbox Mac disk = its own System 7.5.3 partition, never the boot volume
  if [ -f /w/relative-root ]; then
    grep -q copland-mac init || { echo "Rebuild initramfs with scripts/build.sh" >&2; exit 1; }
    # Inert until /init resolves the siblings of the mounted root.
    sed -i "s|^disk .*|disk /dev/copland-mac|" etc/macbox/prefs
    echo /dev/copland-boot > etc/macbox/bootvol
  else
    sed -i "s|^disk .*|disk /dev/sda6|" etc/macbox/prefs
    echo /dev/sda3 > etc/macbox/bootvol
  fi
  # The boot volume and the command line the booter should pass; rcS
  # compares /proc/cmdline with it (docs/accounts.md, "Boot volume")
  printf "%s\n" "$CMDLINE" > etc/boot-cmdline
  chmod 0644 etc/macbox/bootvol etc/boot-cmdline
  [ "$ROOTSHELL" = 1 ] || rm -f etc/rootshell
  # a password for mac chosen when the disk is made (only if it has none)
  if [ -f /w/mac-password-hash ]; then
    h=$(cat /w/mac-password-hash)
    awk -F: -v OFS=: -v h="$h" "\$1 == \"mac\" && \$2 == \"\" { \$2 = h } { print }" etc/shadow > etc/shadow.new
    cat etc/shadow.new > etc/shadow && rm etc/shadow.new
    grep -q "^mac:\\\$5\\\$" etc/shadow || { echo "make-hda: could not set the password of mac" >&2; exit 1; }
  fi
  [ -n "$RAMSIZE" ] && sed -i "s|^ramsize .*|ramsize $RAMSIZE|" etc/macbox/prefs
  printf "/dev/root\t/\text2\trw,noatime\t0 1\n" > etc/fstab
  if [ -n "$CARD" ]; then
    install -d -m 0755 etc/copland
    printf "card=%s\n" "$CARD" > etc/copland/card
    printf "%s\n" "$BUILD_ID" > etc/copland/build
    chmod 0644 etc/copland/card etc/copland/build
  fi
  # the update repository this image trusts (docs/update-client.md)
  if [ -d /w/update ]; then
    install -d -m 0755 etc/copland-update
    for f in keys repo channel profile conf; do install -m 0644 -o 0 -g 0 /w/update/$f etc/copland-update/$f; done
  fi
  if [ -f /w/overnight.conf ]; then
    install -d -m 0755 etc/copland
    install -m 0600 -o 0 -g 0 /w/overnight.conf etc/copland/overnight.conf
  fi
  if [ -f /w/authorized_keys ]; then
    install -m 755 /w/dropbearmulti usr/sbin/dropbear
    ln -s dropbear usr/sbin/dropbearkey
    install -D -m 644 /w/authorized_keys etc/remote/authorized_keys
    echo "quadra-remote:x:781:mac" >> etc/group
    echo 7 > etc/remote/mode
  fi
  mkdir -p usr/share/desktop
  install -m 644 /w/blue-ridge-*.idx usr/share/desktop/
  if [ -f /w/application.rsrc ]; then
    install -m 644 /w/application.rsrc usr/share/desktop/
  fi
  if [ "$SWAP_MB" != 0 ]; then
    # Every 1 KB block non-zero: mke2fs -d leaves all-zero blocks out (holes),
    # and swapon refuses a file with holes. mkswap on the Mac writes the header.
    install -d -m 0755 var/lib/copland
    tr "\000" "\377" < /dev/zero | head -c $((SWAP_MB * 1048576)) > var/lib/copland/swapfile.new
    chown 0:0 var/lib/copland/swapfile.new && chmod 0600 var/lib/copland/swapfile.new
  fi
  install -m 755 /w/e2fsck sbin/e2fsck
  ln -sf /proc/mounts etc/mtab        # e2fsck checks whether / is mounted
  mke2fs -q -t ext2 -b 1024 -m 0 -L aux68root -d /r /w/rootfs.ext2 ${ROOT_MB}M
  chown $HUID:$HGID /w/rootfs.ext2'

# ------------------------------------------------------- "Linux Boot" HFS (sda4)
dd if=/dev/zero of="$work/boot.hfs" bs=1048576 count="$boot_mb" 2>/dev/null
# Alias Manager may resolve an identically named "Linux Boot" on a
# lower SCSI ID, even when the ROM chose the right System Folder.
# The stock launcher recognizes the unique name. Keep the legacy name
# for custom launchers that have their own volume lookup.
boot_name="Linux Boot"
if { [ -z "${BOOTLINUX:-}" ] || [ "${BOOT_UNIQUE:-0}" = 1 ]; } && [ "$root_name" != "Linux root" ]; then
    boot_name="Linux Boot ${root_name#Copland-}"
fi
H hformat -l "$boot_name" "$work/boot.hfs" >/dev/null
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

# --------------------------------------- boot volume, System 7.5.3 (sda3)
chmod u+w "$work/boot-mac.hfs"
H hmount "$work/boot-mac.hfs" >/dev/null
sysf=$(H hls -1 ":" | grep '^System Folder' | head -1)
H hmkdir ":$sysf:Preferences" 2>/dev/null || true
H hdel ":$sysf:Preferences:Penguin Prefs" 2>/dev/null || true
H hcopy -m "$work/prefs.bin" ":$sysf:Preferences:Penguin Prefs"
H hmkdir ":$sysf:Startup Items" 2>/dev/null || true
H hdel ":$sysf:Startup Items:Boot Linux" 2>/dev/null || true
H hcopy -m "$bootlinux" ":$sysf:Startup Items:Boot Linux"
H hdel ":Shutdown Check" 2>/dev/null && echo "boot volume: removed Shutdown Check" || true
if [ -n "${MAC_INSTALLER:-}" ]; then
    H hdel ":Copland Installer" 2>/dev/null || true
    H hcopy -m "$MAC_INSTALLER" ":Copland Installer"
fi
if [ "${MAC_MINIMAL:-0}" = 1 ]; then
    for d in Extensions "Control Panels"; do
        H hrename ":$sysf:$d" ":$sysf:$d (Disabled)" && echo "disabled $d"
    done
fi
H hls -la ":$sysf:Startup Items"
H humount >/dev/null
python3 scripts/mac-shutdown-warning.py "$work/boot-mac.hfs" --off
[ "$screen" = none ] || python3 scripts/mac-display-colors.py "$work/boot-mac.hfs" --colors --size "$screen"

# ------------------------------------------- macbox's Mac disk, System 7.5.3 (sda6)
# No Penguin prefs and no "Boot Linux" here: this volume never boots the real Mac.
cp -c "$macvol" "$work/mac.hfs" 2>/dev/null || cp "$macvol" "$work/mac.hfs"
chmod u+w "$work/mac.hfs"
prepare_fonts "$work/mac.hfs"
H hmount "$work/mac.hfs" >/dev/null
sysf=$(H hls -1 ":" | grep '^System Folder' | head -1)
H hdel ":$sysf:Preferences:Penguin Prefs" 2>/dev/null && echo "macbox volume: removed Penguin Prefs" || true
H hdel ":$sysf:Startup Items:Boot Linux" 2>/dev/null && echo "macbox volume: removed Boot Linux" || true
H hdel ":Shutdown Check" 2>/dev/null && echo "macbox volume: removed Shutdown Check" || true
H humount >/dev/null
# Linux Terminal (Apple menu) and the Remote Toolbox agent (Startup Items).
# Safe here: this volume only ever runs inside macbox. Needs Retro68 to build
# them the first time (scripts/install-mac-apps.sh); MAC_APPS=0 skips it.
if [ "${MAC_APPS:-1}" = 1 ]; then
    HFS_HOME=$hfshome scripts/install-mac-apps.sh "$work/mac.hfs" ||
        echo "make-hda: WARNING: Linux Terminal / Linux Toolbox not installed (scripts/install-mac-apps.sh failed)"
fi
python3 scripts/mac-shutdown-warning.py "$work/mac.hfs" --off
# macbox's screen in 256 colours (Display Preferences 'scrn' for this size)
[ "$screen" = none ] || python3 scripts/mac-display-colors.py "$work/mac.hfs" --colors --size "$screen"

# ------------------------------------------------------------------ assemble
mkdir -p "$(dirname "$out")"
python3 scripts/hda-assemble.py --template "$template" --out "$out" \
    "Apple_HFS:MacOS:$work/boot-mac.hfs" \
    "Apple_HFS:Linux Boot:$work/boot.hfs" \
    "Apple_UNIX_SVR2:$root_name:$work/rootfs.ext2" \
    "Linux_macbox:Mac:$work/mac.hfs"
ls -l "$out"

#!/bin/sh
# install-qemu.sh QEMU-SOURCE: put the FireWire card into a QEMU 7.2 source tree.
# Safe to run again; the files are replaced and the two lists get one line each.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
misc=$1/hw/misc
grep -qx '7\.2\..*' "$1/VERSION" || { echo "$1 is not QEMU 7.2" >&2; exit 1; }
mkdir -p "$misc/copland-firewire"
for f in copland_firewire.c copland_fw_core.cpp copland_fw_core.h fw_bus.h \
    fw_ohci.cpp fw_ohci.h fw_sbp2_disk.cpp fw_sbp2_disk.h \
    fw_linux.cpp fw_linux.h fw_test_audio.h; do
    cmp -s "$here/$f" "$misc/copland-firewire/$f" || cp "$here/$f" "$misc/copland-firewire/$f"
done
grep -q COPLAND_FIREWIRE "$misc/Kconfig" || cat >>"$misc/Kconfig" <<'END'

config COPLAND_FIREWIRE
    bool
    default y if PCI_DEVICES
    depends on PCI
END
# A tree that had the card before fw_linux.cpp lacks that one line
if grep -q COPLAND_FIREWIRE "$misc/meson.build" && ! grep -q fw_linux "$misc/meson.build"; then
    sed "s|^  'copland-firewire/fw_ohci.cpp',|&\\
  'copland-firewire/fw_linux.cpp',|" "$misc/meson.build" > "$misc/meson.new"
    mv "$misc/meson.new" "$misc/meson.build"
fi
grep -q COPLAND_FIREWIRE "$misc/meson.build" || cat >>"$misc/meson.build" <<'END'

softmmu_ss.add(when: 'CONFIG_COPLAND_FIREWIRE', if_true: files(
  'copland-firewire/copland_firewire.c',
  'copland-firewire/copland_fw_core.cpp',
  'copland-firewire/fw_ohci.cpp',
  'copland-firewire/fw_sbp2_disk.cpp',
  'copland-firewire/fw_linux.cpp',
))
END

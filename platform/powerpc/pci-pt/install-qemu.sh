#!/bin/sh
# install-qemu.sh QEMU-SOURCE: put the passthrough device into a QEMU 7.2
# source tree. Safe to run again.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
misc=$1/hw/misc
grep -qx '7\.2\..*' "$1/VERSION" || { echo "$1 is not QEMU 7.2" >&2; exit 1; }
cmp -s "$here/copland_pci_pt.c" "$misc/copland_pci_pt.c" || cp "$here/copland_pci_pt.c" "$misc/"
grep -q COPLAND_PCI_PT "$misc/Kconfig" || cat >>"$misc/Kconfig" <<'END'

config COPLAND_PCI_PT
    bool
    default y if PCI_DEVICES
    depends on PCI && LINUX
END
grep -q COPLAND_PCI_PT "$misc/meson.build" || cat >>"$misc/meson.build" <<'END'

softmmu_ss.add(when: 'CONFIG_COPLAND_PCI_PT', if_true: files('copland_pci_pt.c'))
END

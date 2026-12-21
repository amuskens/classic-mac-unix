#!/bin/bash
# Private G4 CD. The system media and the lab login must stay local.
set -euo pipefail
umask 077
cd "$(dirname "$0")/.."
base=out/powerpc-lab
src=platform/powerpc/classic
for disk in "$base"/{photoshop5/92,classic/81,classic/753}; do
    qemu-img info "$disk" | grep -qw ready
done
if [ -s "$base/photoshop5/92kvm" ]; then
    qemu-img info "$base/photoshop5/92kvm" | grep -qw kvm
fi
for disk in "$base"/{photoshop5/cd92,experimental/cold/{cold,tools}.qcow2}; do
    qemu-img check "$disk"
    qemu-img info --output=json "$disk" | python3 -c '
import json,sys
d=json.load(sys.stdin)
if d["format"]!="qcow2" or d.get("snapshots") or d.get("backing-filename"):
    sys.exit("Expected a standalone disk without saved machine state")'
done
for pair in quick:cold quicktools:tools; do
    disk="$base/experimental/cold/${pair%:*}.qcow2"
    qemu-img check "$disk"
    qemu-img info --output=json "$disk" | python3 -c '
import json,sys
d=json.load(sys.stdin)
if d.get("backing-filename")!=sys.argv[1] or "finder" not in [s["name"] for s in d.get("snapshots",[])]:
    sys.exit("Expected a Finder snapshot with relative backing file")' "${pair#*:}.qcow2"
done
if ! docker image inspect copland-ppc-cd >/dev/null 2>&1; then
    sed '1s/copland-ppc-build/g4-qbuild/' docker/Dockerfile.powerpc-cd |
        docker build -t copland-ppc-cd -f - docker
fi
docker run --rm -v copland-ppc-work:/work -v "$PWD":/src g4-qbuild bash -ec '
    G4_FP=1 bash /src/scripts/build-g4-experimental.sh
    G4_CD=1 bash /src/scripts/pack-g4-experimental.sh
    for archive in photo bench quadra; do
        bash /src/scripts/test-g4-kvm.sh "$archive" vmlinux-rv200
    done
    bash /src/scripts/test-g4-kvm.sh bench vmlinux
    bash /src/scripts/test-g4-kvm.sh photo vmlinux
    bash /src/scripts/test-g4-kvm.sh photo vmlinux-video
'
docker run --rm -v "$PWD/$base":/out \
    -v "$PWD/$src/kvm-grub.cfg":/grub.cfg:ro copland-ppc-cd bash -ec '
    set -o pipefail
    umask 077
    mkdir -p /tmp/cd/boot/grub
    grub-script-check /grub.cfg
    cp /grub.cfg /tmp/cd/boot/grub/
    cd /out/experimental
    cp vmlinux vmlinux-rv200 vmlinux-video photo.gz bench.gz quadra.gz /tmp/cd/boot/
    while read -r cmd path rest; do
        case "$cmd" in linux|initrd) test -s "/tmp/cd$path" ;; esac
    done </grub.cfg
    grub-mkrescue -d /usr/lib/grub/powerpc-ieee1275 -o /tmp/live.iso /tmp/cd -volid COPLAND_G4
    xorriso -indev /tmp/live.iso -report_system_area plain >/tmp/partitions
    grep Apple_HFS /tmp/partitions
    xorriso -osirrox on -indev /tmp/live.iso -extract /System/Library/CoreServices/BootX /tmp/BootX
    test -s /tmp/BootX
    test "$(stat -c %s /tmp/live.iso)" -le 734003200
    cd /out
    cp /tmp/live.iso copland-g4-kvm.iso.tmp
    mv copland-g4-kvm.iso.tmp copland-g4-kvm.iso
    sha256sum copland-g4-kvm.iso >copland-g4-kvm.iso.sha256
'
(cd "$base"; shasum -a 256 -c copland-g4-kvm.iso.sha256)

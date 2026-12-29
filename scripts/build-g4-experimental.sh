#!/bin/bash
# Run in the existing private g4-qbuild container, with /src and /work mounted.
set -euo pipefail
export ARCH=powerpc CROSS_COMPILE=powerpc-linux-gnu-
lab=/src/out/powerpc-lab
out=$lab/experimental
mkdir -p "$out" /work/build-g4
src=/src/platform/powerpc/classic
scratch=$(mktemp -d)
kernel=/work/linux-6.18.68
qemu=/work/qemu-7.2.20
cleanup() {
    if [ -f "$scratch/misc-kconfig" ]; then cp "$scratch/misc-kconfig" "$qemu/hw/misc/Kconfig"; fi
    if [ -f "$scratch/misc-meson" ]; then cp "$scratch/misc-meson" "$qemu/hw/misc/meson.build"; fi
    if [ -f "$scratch/helper" ]; then cp "$scratch/helper" "$qemu/target/ppc/helper.h"; fi
    if [ -f "$scratch/fpimpl" ]; then cp "$scratch/fpimpl" "$qemu/target/ppc/translate/fp-impl.c.inc"; fi
    if [ -f "$scratch/offb" ]; then cp "$scratch/offb" "$kernel/drivers/video/fbdev/offb.c"; fi
    if [ -f "$scratch/fpu" ]; then cp "$scratch/fpu" "$qemu/target/ppc/fpu_helper.c"; fi
    if [ -d "$scratch/qemu" ]; then cp -r "$scratch/qemu/." "$qemu/"; rm -r "$scratch/qemu"; fi
    if [ -d "$scratch/kvm" ]; then cp -r "$scratch/kvm/." "$kernel/"; rm -r "$scratch/kvm"; fi
    if [ -f "$scratch/config" ]; then cp "$scratch/config" "$kernel/.config"; fi
    if [ -d "$scratch/pci" ]; then
        cp "$scratch/pci"/* "$kernel/drivers/pci/"
        rm -r "$scratch/pci"
        rm -f "$kernel/drivers/pci/pci-pt.c"
    fi
    rm -f "$scratch"/{config,fpu,helper,fpimpl,offb,misc-kconfig,misc-meson}
    rmdir "$scratch"
}
trap cleanup EXIT
cd /work/build-g4
export PKG_CONFIG=pkg-config
test -e /work/sys/lib || ln -s usr/lib /work/sys/lib
export PKG_CONFIG_LIBDIR=/work/sys/usr/lib/powerpc-linux-gnu/pkgconfig:/work/sys/usr/share/pkgconfig PKG_CONFIG_SYSROOT_DIR=/work/sys
# The FireWire card is C++. Its runtime is linked in: the CD does not carry it.
cxxlink=
if [ "${G4_FIREWIRE:-0}" = 1 ] || [ "${G4_PCI_PT:-0}" = 1 ]; then
    cp "$qemu/hw/misc/Kconfig" "$scratch/misc-kconfig"
    cp "$qemu/hw/misc/meson.build" "$scratch/misc-meson"
fi
if [ "${G4_PCI_PT:-0}" = 1 ]; then sh "$src/../pci-pt/install-qemu.sh" "$qemu"; fi
if [ "${G4_FIREWIRE:-0}" = 1 ]; then
    command -v powerpc-linux-gnu-g++ >/dev/null || {
        echo "G4_FIREWIRE=1 needs the package g++-powerpc-linux-gnu" >&2
        exit 1
    }
    sh "$src/../firewire/install-qemu.sh" "$qemu"
    cxxlink='-static-libstdc++ -static-libgcc'
fi
# Every QEMU built here takes the KVM PR magic page (-cpu host,magic-page=).
mkdir "$scratch/qemu"
(cd "$qemu" && cp --parents target/ppc/{cpu.h,cpu_init.c,kvm.c,kvm_ppc.h,machine.c,trace-events} \
    "$scratch/qemu/")
patch -d "$qemu" -p1 --batch --forward < "$src/qemu-kvm-magic-page.patch"
/work/qemu-7.2.20/configure \
    --cross-prefix=powerpc-linux-gnu- \
    --cpu=ppc \
    '--extra-cflags=--sysroot=/work/sys -I/work/sys/usr/include -I/work/sys/usr/include/powerpc-linux-gnu -O3 -mcpu=7450' \
    '--extra-ldflags=-L/work/sys/usr/lib/powerpc-linux-gnu -Wl,-rpath-link,/work/sys/usr/lib/powerpc-linux-gnu '"$cxxlink" \
    '--extra-cxxflags=-O3 -mcpu=7450' \
    --target-list=ppc-softmmu \
    --disable-docs \
    --disable-werror \
    --disable-debug-info \
    --disable-tools \
    --disable-user \
    --disable-guest-agent \
    --disable-modules \
    --without-default-features \
    --enable-fdt=system \
    --enable-vnc \
    --enable-tcg \
    --enable-kvm \
    --disable-slirp \
    --disable-pie
ninja -j"${JOBS:-6}" qemu-system-ppc
powerpc-linux-gnu-strip -o "$out/ppc" qemu-system-ppc
if [ "${G4_FP:-0}" = 1 ]; then
    cp "$qemu/target/ppc/fpu_helper.c" "$scratch/fpu"
    patch -d "$qemu" -p1 --batch --forward < "$src/g4-fp.patch"
    ninja -j"${JOBS:-6}" qemu-system-ppc
    powerpc-linux-gnu-strip -o "$out/ppcfp" qemu-system-ppc
    cp "$qemu/target/ppc/helper.h" "$scratch/helper"
    cp "$qemu/target/ppc/translate/fp-impl.c.inc" "$scratch/fpimpl"
    patch -d "$qemu" -p1 --batch --forward < "$src/fusion.patch"
    ninja -j"${JOBS:-6}" qemu-system-ppc
    powerpc-linux-gnu-strip -o "$out/ppcfuse" qemu-system-ppc
    install "$src/fastfp" "$src/fastfuse" "$out/"
    powerpc-linux-gnu-gcc -Wall -O2 -mcpu=7450 -static -s "$src/check-fp.c" -o "$out/check-fp"
fi
make -C /src/desktop -j"${JOBS:-6}" DESK_CROSS=powerpc-linux-gnu- CPUFLAGS=-mcpu=7450 OPT=-O3 \
    OBJ=/work/desktop-7450 OUT=/work/g4test-bin
powerpc-linux-gnu-gcc -Wall -O3 -mcpu=7450 -static -s -I/src/desktop/src \
    "$src/viewer.c" /work/desktop-7450/{deskc,gfx,clip,vt}.o -o "$out/viewer"
powerpc-linux-gnu-gcc -Wall -O3 -mcpu=7450 -static -s "$src/check-indexed.c" -o "$out/check-indexed"
powerpc-linux-gnu-gcc -Wall -O2 -mcpu=7450 -static -s "$src/finder-time.c" -o "$out/finder-time"
# Firmware for the magic page test in test-g4-kvm.sh.
powerpc-linux-gnu-as -o "$scratch/fw.o" "$src/kvm-magic-fw.S"
powerpc-linux-gnu-ld -N -Ttext=0xfff00000 -e _start -o "$out/kvm-magic-fw.elf" "$scratch/fw.o"
powerpc-linux-gnu-as --defsym LOW=1 -o "$scratch/fw.o" "$src/kvm-magic-fw.S"
powerpc-linux-gnu-ld -N -Ttext=0xfff00000 -e _start -o "$out/kvm-magic-fw-low.elf" "$scratch/fw.o"
rm "$scratch/fw.o"
install "$src/fast" "$src/classic" "$src/classic-time" "$out/"
cd /work/linux-6.18.68
# Use a private config and restore the shared kernel configuration afterwards.
cp .config "$scratch/config"
mkdir "$scratch/kvm"
cp --parents arch/powerpc/include/asm/kvm_book3s.h arch/powerpc/kvm/book3s.h \
    arch/powerpc/include/asm/kvm_host.h arch/powerpc/include/uapi/asm/kvm.h \
    arch/powerpc/kvm/{book3s,book3s_emulate,emulate,book3s_pr,book3s_32_mmu,book3s_32_mmu_host,book3s_mmu_hpte,powerpc}.c \
    "$scratch/kvm/"
patch -p1 --batch --forward < "$src/book3s-pending.patch"
patch -p1 --batch --forward < "$src/kvm-classic-guest.patch"
patch -p1 --batch --forward < "$src/kvm-pr-fewer-exits.patch"
patch -p1 --batch --forward < "$src/kvm-pr-magic-page.patch"
if [ "${G4_PCI_PT:-0}" = 1 ]; then
    mkdir "$scratch/pci"
    cp drivers/pci/Kconfig drivers/pci/Makefile "$scratch/pci/"
    patch -p1 --batch --forward < "$src/../pci-pt/kernel.patch"
fi
cp "$lab/kernel.config" .config
scripts/config -e VIRTUALIZATION -e KVM_BOOK3S_32 -e KEXEC
if [ "${G4_PCI_PT:-0}" = 1 ]; then scripts/config -e PCI_PASSTHROUGH_NOIOMMU; fi
make -s olddefconfig
grep -qx CONFIG_KVM_BOOK3S_32=y .config
if [ "${G4_PCI_PT:-0}" = 1 ]; then grep -qx CONFIG_PCI_PASSTHROUGH_NOIOMMU=y .config; fi
make -s -j"${JOBS:-6}" vmlinux
cp .config "$out/kernel.config"
powerpc-linux-gnu-strip -o "$out/vmlinux" vmlinux
# Keep the original display driver available on the same disc.
cp drivers/video/fbdev/offb.c "$scratch/offb"
patch -p1 --batch --forward < "$src/../offb-bluestone-rv200.patch"
make -s -j"${JOBS:-6}" vmlinux
powerpc-linux-gnu-strip -o "$out/vmlinux-rv200" vmlinux
# A third kernel adds the native ATI and NVIDIA drivers. offb stays as the
# fallback for cards they do not claim.
scripts/config -e FB_RADEON -e FB_RADEON_I2C -e FB_ATY128 -e FB_ATY -e FB_ATY_CT \
    -e FB_NVIDIA -e FB_NVIDIA_I2C
make -s olddefconfig
for option in FB_RADEON FB_ATY128 FB_ATY FB_NVIDIA; do
    grep -qx "CONFIG_$option=y" .config
done
make -s -j"${JOBS:-6}" vmlinux
powerpc-linux-gnu-strip -o "$out/vmlinux-video" vmlinux
cd "$out"
if [ "${G4_FP:-0}" = 1 ]; then
    install "$src/test-fp" "$out/"
    printf '%s\n' 'dir /dev 755 0 0' 'nod /dev/console 600 0 0 c 5 1' \
        "file /init $out/check-fp 755 0 0" >check-fp.list
    "$kernel/usr/gen_init_cpio" check-fp.list | gzip -1 >check-fp.gz
fi
mkdir -p probe/dev
powerpc-linux-gnu-gcc -Wall -O2 -static -s /src/platform/powerpc/classic/kvm-smoke.c -o probe/init
printf '%s\n' 'dir /dev 755 0 0' 'nod /dev/console 600 0 0 c 5 1' \
    "file /init $out/probe/init 755 0 0" >probe.list
/work/linux-6.18.68/usr/gen_init_cpio probe.list | gzip -1 >probe.gz
# With the magic page cases the probe took 283 s on a busy M1 (228 s without).
timeout 600 /work/build-arm/qemu-system-ppc -L "$lab/classic" \
    -M mac99,via=pmu -cpu G4 -m 256 -kernel vmlinux -initrd probe.gz \
    -append console=ttyS0,38400 -nic none -display none -serial stdio -monitor none \
    >probe.log 2>&1
grep 'KVM PASS' probe.log
grep 'MAGIC PASS' probe.log

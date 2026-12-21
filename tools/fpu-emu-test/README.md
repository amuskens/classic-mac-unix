# FPU emulator test (test only)

Checks kernel patch 0111: the m68k FPU emulator emulates what it supports
and sends SIGILL for an F-line it cannot run, instead of taking the same
trap for ever. QEMU's q800 only accepts a 68040 with an FPU, so the test
kernel adds a boot word, `fpu_emu_test`, that treats the FPU as absent
and routes TRAP #13 to `fpu_emu` (`kernel/0901-*.patch`, never in
`patches/kernel/`).

    BUILD_VOLUME=apple-linux-work-fpu KERNEL_EXTRA=tools/fpu-emu-test/kernel scripts/build.sh
    tools/fpu-emu-test/run.sh out/vmlinux-test out/fpu-emu-sigill/qemu.log

`run.sh` builds `fpu-emu-test.c` statically, makes it the `/init` of a
one-file initramfs and boots QEMU headless. Each case prints PASS or FAIL;
a kernel that loops shows `TIMEOUT`. Instructions behind `trap #13` go
through the emulator; the `native` case is an opcode QEMU rejects, which
reaches `fpu_emu` through the real line F vector.

This does not run the 68030 entry path (no PC2 copy), which is what a
PowerBook Duo 230 or other FPU-less 68030 uses.

# apple-linux (working name)

An A/UX-style OS for 68k Macs: a current Linux kernel underneath, with classic
Mac OS (System 7) running natively on the 68k CPU in one or more sandboxed
"macbox" processes. The Finder in the first macbox is the desktop. Linux
provides memory protection between boxes, restart on crash, real networking
(TCP/IP, TLS proxy, SSH, file sharing) and drivers.

**Minimum spec: 68030 with FPU (SE/30, IIcx, IIci).** Primary dev target:
Quadra 800 (QEMU `q800`). Snow emulates the SE/30 and IIcx with a PMMU, for
testing at the minimum spec.

## Layout

| path | what |
|---|---|
| `docker/` | build image: Debian + `m68k-linux-gnu` cross toolchain |
| `config/kernel.fragment` | merged over `mac_defconfig` (030+040, small, initramfs) |
| `config/busybox.fragment` | static BusyBox |
| `rootfs/` | initramfs overlay (`/init`, inittab, rcS) |
| `macbox/` | native m68k Linux programs for the Mac OS sandbox (currently `trapbench`) |
| `scripts/build.sh` | builds `out/vmlinux` and `out/initramfs.cpio.gz` in docker |
| `scripts/run-qemu.sh` | boots them on QEMU's Quadra 800 |

```
scripts/build.sh                       # first build takes ~15-20 min (kernel)
SKIP_KERNEL=1 scripts/build.sh         # userland only, ~1 min
scripts/run-qemu.sh                    # window + serial console here
scripts/run-qemu.sh --headless         # serial only; Ctrl-A X quits
RAM=8 scripts/run-qemu.sh --headless   # test small-RAM configs
```

Toolchains: the Linux side uses the cross compiler in docker (it needs a
Linux libc). Mac-side pieces such as driver shims and INITs that run inside
System 7 will use Retro68 from `~/repo/toolchain`.

## Plan

1. **Linux boots** on q800, then on SE/30/IIcx (Snow, via a bootloader), then real hardware.
2. **macbox, slow path**: a user process maps low memory at 0, loads a
   32-bit-clean ROM and System 7, and runs them in user mode. A-line traps and
   privileged instructions are handled through SIGILL. `trapbench` measures that cost.
3. **Kernel "Mac personality"** (m68k patch): a virtual SR kept per process,
   with A-line traps sent straight to the process's own handler, skipping signal delivery.
4. **Driver shims** (Retro68, inside System 7) that call Linux: disk, video (fbdev mmap),
   ADB/evdev, Ethernet/AppleTalk (tap), SCSI passthrough (SG_IO), serial, sound.
5. **Host integration**: Linux volume on the Mac desktop, clipboard, terminal app,
   local TLS proxy for classic browsers.
6. Multiple macboxes and a window server.

## Open design questions

- **24-bit ROMs.** The SE/30 and IIcx ROMs are not 32-bit clean. A macbox
  probably uses a 32-bit-clean ROM (IIci or Quadra) no matter what the host
  machine is, as Basilisk II does. The other option is a 24-bit-mode address
  space set up by the kernel.
- `vm.mmap_min_addr=0` is set system-wide for now. It should apply only to
  macbox processes.
- Kernel size: `mac_defconfig` is large. Cut it down to fit an 8 MB SE/30.

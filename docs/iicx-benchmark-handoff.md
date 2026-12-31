# IIcx update verification and benchmark handoff

The real Macintosh IIcx booted the integrated portable kernel
`p68bb9d9e` with userland `3bc83b1` and boot hook `af51faa`
(integration `b8240d2`). The SD update was verified by full readback,
and a complete original image is retained for recovery.

After authenticating over SSH, the live installation matched all 27
payload hashes. The ext2 root was writable, late startup completed,
15,896 KiB of swap was active, and one desktop server was running.
The 68030/68882 machine reported a physical ColorBoard 264 framebuffer
at 640×480 and 8 bits per pixel.

## MacBox startup and connection failures

Saved logs from the updated system show startup failures in both the
6 MiB private Speedometer guest and the 4 MiB Bluebox guest. Their first
observed bus errors were at ROM offset `0xe962`. The fault address was
`0x70003f00` in the private guest and `0x2c2c0004` in Bluebox. The
subsequent Mac exception handler repeatedly faulted at PC `0x20e1e`
while accessing `0x22152a78`, ending in SIGSEGV. The initial fault's
cause remains open. See [crash-handling.md](crash-handling.md) for the
known secondary exception handling failure.

The SSH connection later stopped responding and timed out. A queued
controlled launch failed before session acknowledgement, so no fresh
launch was confirmed. A new TCP probe also timed out. Linux logs show
intermittent SCSI arbitration timeouts. Any relationship between those
timeouts and the SSH failure remains unverified.

## Resume on hardware

1. Reconnect using the existing verified SSH host key. Confirm the
   installed build and inspect current MacBox processes before sending
   a launch command. Use the existing SD backup and recovery instructions
   if a rollback is needed.
2. Run one controlled Speedometer launch and capture the first fault,
   including the ROM base, register state, instruction and effective
   address. Record guest RAM and FPU configuration. If the startup fault
   reproduces, compare with a known booting build under the same settings.
3. After the guest boots reliably, validate host and guest clocks and
   measure five complete Speedometer 4.02 overall Performance Ratings.
   Record CPU, Graphics, Disk, Math, Overall and iteration counts, plus
   display depth, disk and guest RAM. Keep diagnostic captures outside
   the measured interval.

The supplied native overall baseline of approximately 0.28 gives a
provisional target of approximately 0.252. The local Speedometer records
contain an SE/30 reference with a different display and disk setup,
and supply no matched IIcx native result. The updated IIcx has no valid
overall rating yet.

The operator's deployment archive for 30 December retains the original
SD image and readback verification. The overnight evidence archive
retains the live verification logs, startup fault logs and SSH outcome.

// Confinement of macprintd's children (docs/printing.md, "Security"):
// the PICT converter runs as nobody with a seccomp filter that allows only
// I/O on descriptors it already has and memory management; the network
// sender runs as nobody without new privileges.
#ifndef MP_SANDBOX_H
#define MP_SANDBOX_H

#include <stddef.h>

// setgroups/setgid/setuid for good; no-op if we are not root (tests)
bool sb_drop(unsigned uid, unsigned gid);
// no_new_privs and resource limits (0 = leave alone)
void sb_limits(unsigned long cpu_s, unsigned long fsize, unsigned long as, unsigned long nofile);
// The converter's seccomp filter; false if the kernel refused it
bool sb_seccomp_convert();
// Closes every descriptor >= from except `keep` (-1 for none)
void sb_close_from(int from, int keep);

#endif

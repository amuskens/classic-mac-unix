/*
 *  sandbox_macbox.h - confinement of a macbox and everything running in it
 *  (sandbox_macbox.cpp, docs/sandbox.md)
 */
#ifndef SANDBOX_MACBOX_H
#define SANDBOX_MACBOX_H

#include <sys/types.h>

// After MacboxUserInit(), before anything else (still root, one thread):
// per-instance lock, pids cgroup, namespaces (macbox becomes PID 2 of its
// own PID namespace under a small init), the Linux Terminal's shell helper
// process, and macbox's Landlock domain (inherited by every thread created
// later). argv is overwritten for the extra processes' names.
void MacboxSandboxInit(int argc, char **argv);

// A privileged descriptor that only the Mac process may keep (the MacBox
// TT window, /dev/macbox-tt): MacboxSandboxInit's other processes
// (macbox-ns, macbox-init, the Linux Terminal's helper) close it at once.
// Call before MacboxSandboxInit.
void MacboxSandboxMacOnlyFd(int fd);

// After MacboxDropPrivileges(): resource limits and the seccomp filter
// (all threads). mac_end = first address above Mac RAM + ROM.
void MacboxSandboxLock(uint32 mac_end);

// scsi_macbox.cpp: the SCSI devices given to the Mac (docs/scsi-passthrough.md),
// opened in InitAll; the filter allows SG_IO on these descriptors only
int MacboxScsiFds(int *fds, int max);

// Linux Terminal shells (pty_macbox.cpp)
bool SandboxTerminalAllowed(void);	// false: "nolinuxterminal" or helper failed
bool SandboxPtyHelper(void);		// true: shells live in the helper process
// New shell on a new pseudo-terminal, in the helper. Returns the master fd
// (non-blocking, close-on-exec) or -1; *pid = the shell's pid.
int SandboxPtyOpen(int rows, int cols, pid_t *pid, char *slave, size_t slave_len);
// how: 0 = the process, 1 = its process group, 2 = every process of its session
void SandboxPtySignal(pid_t pid, int sig, int how);
// Called (from a macbox thread) when a shell of the helper exits
void SandboxPtySetExitHandler(void (*fn)(pid_t pid, int status));

// The shell's environment and folder (HOME, USER, cwd): the Mac's user and
// share, never root's
void SandboxShellEnv(const char **home, const char **user);
// MACBOX_TOOLBOX for the shells: this Mac's own Remote Toolbox socket ("" =
// none), and MACBOX_INSTANCE: this Mac's instance name
const char *SandboxShellToolbox(void);
const char *SandboxInstance(void);

// The share (extfs) folder as checked while root (O_RDONLY|O_DIRECTORY), or
// -1: the Remote Toolbox resolves Standard File paths from it
int SandboxShareFd(void);

#endif

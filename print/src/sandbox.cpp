#include "sandbox.h"

#include <dirent.h>
#include <errno.h>
#include <grp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

bool sb_drop(unsigned uid, unsigned gid)
{
    if (geteuid() != 0) return true;
    if (setgroups(0, 0) || setgid(gid) || setuid(uid)) return false;
    // must not be able to get root back
    return setuid(0) != 0 && geteuid() == uid && getegid() == gid;
}

void sb_limits(unsigned long cpu_s, unsigned long fsize, unsigned long as, unsigned long nofile)
{
#ifdef __linux__
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
#endif
    struct rlimit r;
    if (cpu_s) { r.rlim_cur = cpu_s; r.rlim_max = cpu_s + 5; setrlimit(RLIMIT_CPU, &r); }
    if (fsize) { r.rlim_cur = r.rlim_max = fsize; setrlimit(RLIMIT_FSIZE, &r); }
    if (as) { r.rlim_cur = r.rlim_max = as; setrlimit(RLIMIT_AS, &r); }
    if (nofile) { r.rlim_cur = r.rlim_max = nofile; setrlimit(RLIMIT_NOFILE, &r); }
    r.rlim_cur = r.rlim_max = 0;
    setrlimit(RLIMIT_CORE, &r);
}

void sb_close_from(int from, int keep)
{
    // /proc may be missing; descriptors are few, a bounded loop will do
    long max = sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > 4096) max = 4096;
    for (int fd = from; fd < max; fd++)
        if (fd != keep) close(fd);
}

#ifdef __linux__
#if defined(__m68k__)
#define MP_AUDIT_ARCH AUDIT_ARCH_M68K
#elif defined(__x86_64__)
#define MP_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define MP_AUDIT_ARCH AUDIT_ARCH_AARCH64
#elif defined(__i386__)
#define MP_AUDIT_ARCH AUDIT_ARCH_I386
#elif defined(__arm__)
#define MP_AUDIT_ARCH AUDIT_ARCH_ARM
#endif
#endif

bool sb_seccomp_convert()
{
#if defined(__linux__) && defined(MP_AUDIT_ARCH)
    static const int allow[] = {
        __NR_read, __NR_write, __NR_close, __NR_exit, __NR_exit_group,
        __NR_brk, __NR_munmap, __NR_mremap, __NR_madvise,
        __NR_rt_sigreturn, __NR_rt_sigprocmask, __NR_getpid, __NR_gettid,
#ifdef __NR_writev
        __NR_writev,
#endif
#ifdef __NR_lseek
        __NR_lseek,
#endif
#ifdef __NR__llseek
        __NR__llseek,
#endif
#ifdef __NR_mmap
        __NR_mmap,
#endif
#ifdef __NR_mmap2
        __NR_mmap2,
#endif
#ifdef __NR_fstat
        __NR_fstat,
#endif
#ifdef __NR_fstat64
        __NR_fstat64,
#endif
#ifdef __NR_newfstatat
        __NR_newfstatat,
#endif
#ifdef __NR_fstatat64
        __NR_fstatat64,
#endif
#ifdef __NR_statx
        __NR_statx,
#endif
#ifdef __NR_sigreturn
        __NR_sigreturn,
#endif
#ifdef __NR_clock_gettime
        __NR_clock_gettime,
#endif
#ifdef __NR_clock_gettime64
        __NR_clock_gettime64,
#endif
#ifdef __NR_getrandom
        __NR_getrandom,
#endif
#ifdef __NR_futex
        __NR_futex,
#endif
        // m68k: thread pointer and atomics go through the kernel
#ifdef __NR_get_thread_area
        __NR_get_thread_area,
#endif
#ifdef __NR_atomic_cmpxchg_32
        __NR_atomic_cmpxchg_32,
#endif
#ifdef __NR_atomic_barrier
        __NR_atomic_barrier,
#endif
    };
    enum { N = sizeof allow / sizeof allow[0] };
    struct sock_filter f[4 + 2 * N + 1];
    int k = 0;
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, MP_AUDIT_ARCH, 1, 0);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    f[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    for (int i = 0; i < N; i++) {
        f[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (unsigned)allow[i], 0, 1);
        f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    f[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL);
    struct sock_fprog prog = { (unsigned short)k, f };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return false;
    return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) == 0;
#else
    return false;
#endif
}

/*
 * web_policy.h - the system calls Expedition's network helper makes, for
 * its own filter (tools/expedition/fetch.c) and for the filter of the
 * process that starts it (web_confine.c): a filter is inherited, so the
 * starter's must let through all that the helper will need.
 *
 * The lists are for m68k. They were written from the code (musl 1.2.5,
 * libcurl 8.23 without its threaded resolver, Mbed TLS 3.6) and then
 * corrected from runs in QEMU with every refusal logged; see "Confinement"
 * in docs/expedition.md.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DESK_WEB_POLICY_H
#define DESK_WEB_POLICY_H

#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include "confine.h"

/* The cookie jar's folder, in the home folder. It holds nothing else: the
 * helper may write in it, and must not reach the bookmarks that way. */
#define WEB_COOKIE_DIR ".config/expedition-cookies"
/* What the helper reads besides: libcurl's certificates and the resolver's
 * two files. */
#define WEB_CA_FILE "/etc/ssl/certs/ca-certificates.crt"

#define POLICY_ANY 0xffffffffu

/* Three calls with 32-bit times have one name in glibc's headers and
 * another in musl's: their m68k numbers. */
enum { POLICY_NR_gettimeofday = 78, POLICY_NR_clock_gettime = 260, POLICY_NR_clock_nanosleep = 262 };

/* Sockets of the Internet only: no Unix sockets (the desktop's, a Mac's
 * Remote Toolbox, the print service), no netlink, no packet sockets. */
static const uint32_t policy_inet[] = { AF_INET, AF_INET6 };
/* A new file is never executable, set-id or sticky: the mode's bits. A C
 * library passes mode 0 when it opens without creating. */
static const uint32_t policy_zero[] = { 0 };
#define POLICY_MODE 07111
/* fcntl for a descriptor's flags and no more. Not F_SETOWN and F_SETSIG,
 * with which the kernel would send a signal of the caller's choosing to a
 * process of its choosing when a pipe has something to read; not locks. */
static const uint32_t policy_fcntl[] = { F_GETFD, F_SETFD, F_GETFL, F_SETFL, F_DUPFD_CLOEXEC };
#define POLICY_FCNTL { __NR_fcntl, policy_fcntl, 5, 1, POLICY_ANY, 0 }, { __NR_fcntl64, policy_fcntl, 5, 1, POLICY_ANY, 0 }

/*
 * The helper. Not here, and so refused: execve, fork and clone, kill and
 * ptrace, listen and accept, socketpair, the socketcall multiplexer (musl
 * makes the direct calls, and falls back to it only on ENOSYS), ioctl,
 * chmod by name, links, mkdir, mount, limits and everything newer.
 */
#define POLICY_HELPER \
	/* m68k keeps the thread pointer in the kernel: every errno costs this */ \
	{ __NR_get_thread_area }, \
	{ __NR_read }, { __NR_write }, { __NR_readv }, { __NR_writev }, { __NR_close }, \
	{ __NR_poll }, { __NR_ppoll }, { __NR_ppoll_time64 }, \
	{ POLICY_NR_clock_gettime }, { __NR_clock_gettime64 }, { POLICY_NR_gettimeofday }, { __NR_time }, \
	{ __NR_nanosleep }, { POLICY_NR_clock_nanosleep }, { __NR_clock_nanosleep_time64 }, \
	/* sockets, made for the Internet only; binding a TCP port is Landlock's to refuse */ \
	{ __NR_socket, policy_inet, 2, 0, POLICY_ANY, EAFNOSUPPORT }, \
	{ __NR_connect }, { __NR_bind }, { __NR_sendto }, { __NR_recvfrom }, { __NR_sendmsg }, { __NR_recvmsg }, \
	{ __NR_getsockopt }, { __NR_setsockopt }, { __NR_getsockname }, { __NR_getpeername }, { __NR_shutdown }, \
	{ __NR_socketcall, NULL, 0, 0, 0, ENOSYS }, \
	/* files: the certificates, the resolver's two, the cookie jar */ \
	{ __NR_open, policy_zero, 1, 2, POLICY_MODE, EACCES }, { __NR_openat, policy_zero, 1, 3, POLICY_MODE, EACCES }, \
	{ __NR_lseek }, { __NR__llseek }, { __NR_fstat64 }, { __NR_stat64 }, { __NR_lstat64 }, { __NR_fstatat64 }, { __NR_statx }, \
	POLICY_FCNTL, { __NR_access }, { __NR_faccessat }, \
	{ __NR_rename }, { __NR_renameat }, { __NR_renameat2 }, { __NR_unlink }, { __NR_unlinkat }, \
	/* libcurl gives the new jar the old one's mode, and keeps no jar if it may not */ \
	{ __NR_fchmod, policy_zero, 1, 1, POLICY_MODE, EACCES }, \
	/* the C library asks whether a file is a terminal */ \
	{ __NR_ioctl, NULL, 0, 0, 0, ENOTTY }, \
	/* memory */ \
	{ __NR_brk }, { __NR_mmap2 }, { __NR_munmap }, { __NR_mremap }, { __NR_madvise }, { __NR_mprotect }, \
	/* libcurl's wake-up descriptor */ \
	{ __NR_eventfd2 }, { __NR_pipe }, { __NR_pipe2 }, \
	{ __NR_getrandom }, { __NR_getpid }, { __NR_gettid }, { __NR_getuid32 }, { __NR_geteuid32 }, \
	{ __NR_rt_sigaction }, { __NR_rt_sigprocmask }, { __NR_rt_sigreturn }, { __NR_sigreturn }, { __NR_restart_syscall }, \
	{ __NR_exit }, { __NR_exit_group }

#endif

/*
 *  fast_tp.h - MacBox's threads read their thread pointer without a system call
 *
 *  glibc on m68k reads the thread pointer (TLS: errno, malloc's tcache,
 *  a mutex owner, pthread_self, the cancellation state around poll) with
 *  __m68k_read_tp, which is the system call get_thread_area. Under
 *  Speedometer on a 68030 MacBox's threads made about 60 of them a
 *  second, each through the seccomp entry path; the desk input thread
 *  made 42 of them.
 *
 *  fast_tp_asm.S replaces glibc's __m68k_read_tp. A small table holds
 *  stack ranges [lo, hi) and the thread pointer of the one thread that
 *  runs on each. When the stack pointer is inside a range the pointer
 *  comes from the table, otherwise from the system call as before.
 *
 *  - The Mac thread has three ranges: Mac RAM (EMUL_OPs run MacBox's C
 *    code on the Mac's own stack, asm_support.S), its signal stack and
 *    the main stack.
 *  - Every thread made with pthread_create (wrapped at link time, see
 *    the Makefile) adds its stack when it starts and removes it before
 *    it ends, also on pthread_exit and cancellation.
 *  - A fork child keeps only the forking thread's ranges.
 *
 *  MACBOX_FAST_TP=0 in the environment (or on the kernel command line,
 *  which macbox-start passes on) turns it off: every read is the system
 *  call again.
 */
#ifndef FAST_TP_H
#define FAST_TP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FAST_TP_SLOTS 12

#ifdef __cplusplus
extern "C" {
#endif
// Read by fast_tp_asm.S, 16 bytes per slot. hi 0: an empty slot (it
// never matches). A slot opens by its hi word, written last, and closes
// by it, written first. owner is only for the C side.
struct macbox_fast_tp_slot {
	uint32_t lo, hi, tp, owner;
};
extern struct macbox_fast_tp_slot macbox_fast_tp[FAST_TP_SLOTS];
void *__m68k_read_tp(void);
#ifdef __cplusplus
}
#endif

// The portable reference for fast_tp_asm.S: the pointer for a stack
// pointer, or 0 when the system call has to answer.
static inline uint32_t fast_tp_lookup(const struct macbox_fast_tp_slot *t, int n, uint32_t sp)
{
	for (int i = 0; i < n; i++)
		if (sp >= t[i].lo && sp < t[i].hi)
			return t[i].tp;
	return 0;
}

#ifdef __cplusplus
// Call first thing in main(), before any thread starts: the main
// stack's slot, and slots for the threads from now on. Returns true when
// the fast path is on.
bool macbox_fast_tp_init(void);
// On the main thread: one more stack of it, "Mac RAM" or "signal stack".
void macbox_fast_tp_add(const char *what, void *start, size_t size);
#endif

#endif

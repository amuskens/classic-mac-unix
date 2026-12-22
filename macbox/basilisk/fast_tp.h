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
// Read by fast_tp_asm.S, 16 bytes per slot. owner is only for the C
// side. An empty slot has lo FAST_TP_EMPTY_LO and hi 0, so it never
// matches. fast_tp_asm.S reads lo and hi with one instruction (MOVEM),
// so no thread switch falls between the two reads: it sees every slot as
// it is before or after each single store of fast_tp_slot_open() and
// fast_tp_slot_close(). Those write in an order where no such state
// covers a range that was never one thread's own: open writes hi before
// lo, and close writes lo first. (With lo 0 for an empty slot, a reader
// that read lo before an open and hi after it would have taken [0, hi)
// as the new thread's stack.)
struct macbox_fast_tp_slot {
	uint32_t lo, hi, tp, owner;
};
#define FAST_TP_EMPTY_LO 0xffffffffu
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

#ifndef FAST_TP_STORE
#define FAST_TP_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#endif
// Open slot S for [lo, hi): the thread pointer, then hi, then lo, which
// makes it match.
static inline void fast_tp_slot_open(struct macbox_fast_tp_slot *s, uint32_t lo, uint32_t hi, uint32_t tp)
{
	FAST_TP_STORE(&s->tp, tp);
	FAST_TP_STORE(&s->hi, hi);
	FAST_TP_STORE(&s->lo, lo);
}
// Close slot S: lo first, which stops it matching. owner is the caller's.
static inline void fast_tp_slot_close(struct macbox_fast_tp_slot *s)
{
	FAST_TP_STORE(&s->lo, FAST_TP_EMPTY_LO);
	FAST_TP_STORE(&s->hi, 0u);
	FAST_TP_STORE(&s->tp, 0u);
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

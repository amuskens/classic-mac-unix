/*
 *  fast_tp.cpp - the stack ranges of fast_tp_asm.S (see fast_tp.h)
 */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

#include "fast_tp.h"

struct macbox_fast_tp_slot macbox_fast_tp[FAST_TP_SLOTS];

static bool fast_tp_on;

// Below the main stack's mapping the kernel keeps stack_guard_gap (1 MB
// by default) free of other mappings, so a little of it can count as
// the stack too. A deeper stack is still right: it takes the system call.
#define FAST_TP_BELOW (128 * 1024)

static uint32_t read_tp_syscall(void)
{
	return (uint32_t)syscall(__NR_get_thread_area);
}

// Take a free slot for [lo, hi) of the calling thread (owner: any
// non-zero tag). The slot opens with its hi word, after the rest.
static int slot_add(uint32_t lo, uint32_t hi, uint32_t tp, uint32_t owner)
{
	if (!tp || lo >= hi)
		return -1;
	for (int i = 0; i < FAST_TP_SLOTS; i++) {
		uint32_t free_owner = 0;
		if (!__atomic_compare_exchange_n(&macbox_fast_tp[i].owner, &free_owner, owner, false,
		                                 __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
			continue;
		__atomic_store_n(&macbox_fast_tp[i].tp, tp, __ATOMIC_SEQ_CST);
		__atomic_store_n(&macbox_fast_tp[i].lo, lo, __ATOMIC_SEQ_CST);
		__atomic_store_n(&macbox_fast_tp[i].hi, hi, __ATOMIC_SEQ_CST);
		return i;
	}
	return -1;
}

// Close a slot (hi first) and give it back.
static void slot_clear(int i)
{
	__atomic_store_n(&macbox_fast_tp[i].hi, 0, __ATOMIC_SEQ_CST);
	__atomic_store_n(&macbox_fast_tp[i].lo, 0, __ATOMIC_SEQ_CST);
	__atomic_store_n(&macbox_fast_tp[i].tp, 0, __ATOMIC_SEQ_CST);
	__atomic_store_n(&macbox_fast_tp[i].owner, 0, __ATOMIC_SEQ_CST);
}

// A fork child has only the thread that called fork: drop every other
// thread's ranges, whose stacks glibc may hand to the child's next thread.
// owner is the thread pointer of the slot's thread (also for slot 0 while
// it waits for Mac RAM).
static void fast_tp_atfork_child(void)
{
	uint32_t tp = read_tp_syscall();
	for (int i = 0; i < FAST_TP_SLOTS; i++) {
		uint32_t owner = __atomic_load_n(&macbox_fast_tp[i].owner, __ATOMIC_SEQ_CST);
		if (owner && owner != tp)
			slot_clear(i);
	}
}

// The mapping that holds sp, and the end of the one below it.
static bool stack_mapping(uint32_t sp, uint32_t &lo, uint32_t &hi, uint32_t &below)
{
	FILE *f = fopen("/proc/self/maps", "r");
	if (!f)
		return false;
	char line[256];
	uint32_t prev_end = 0;
	bool found = false;
	while (fgets(line, sizeof line, f)) {
		unsigned long a, b;
		if (sscanf(line, "%lx-%lx", &a, &b) != 2)
			continue;
		if (sp >= a && sp < b) {
			lo = a; hi = b; below = prev_end;
			found = true;
			break;
		}
		prev_end = b;
	}
	fclose(f);
	return found;
}

// Slot 0 is kept for Mac RAM, where most reads come from.
static uint32_t main_tp;
// Why the fast path is off, logged with the Mac thread's last stack.
static const char *off_reason = "not set up";

bool macbox_fast_tp_init(void)
{
	const char *e = getenv("MACBOX_FAST_TP");
	if (e && !strcmp(e, "0")) {
		off_reason = "MACBOX_FAST_TP=0";
		return false;
	}
	uint32_t here = (uint32_t)(uintptr_t)__builtin_frame_address(0);
	uint32_t lo, hi, below;
	if (!stack_mapping(here, lo, hi, below)) {
		off_reason = "main stack not found";
		return false;
	}
	uint32_t tp = read_tp_syscall();
	uint32_t main_lo = lo - below > FAST_TP_BELOW ? lo - FAST_TP_BELOW : below;
	macbox_fast_tp[0].owner = tp;
	if (slot_add(main_lo, hi, tp, tp) < 0) {
		memset(macbox_fast_tp, 0, sizeof macbox_fast_tp);
		return false;
	}
	// Check the assembly against the system call and the C reference.
	if ((uint32_t)(uintptr_t)__m68k_read_tp() != tp ||
	    fast_tp_lookup(macbox_fast_tp, FAST_TP_SLOTS, here) != tp) {
		memset(macbox_fast_tp, 0, sizeof macbox_fast_tp);
		off_reason = "the fast path disagreed with get_thread_area";
		return false;
	}
	main_tp = tp;
	pthread_atfork(NULL, NULL, fast_tp_atfork_child);
	__atomic_store_n(&fast_tp_on, true, __ATOMIC_SEQ_CST);
	return true;
}

void macbox_fast_tp_add(const char *what, void *start, size_t size)
{
	if (!__atomic_load_n(&fast_tp_on, __ATOMIC_SEQ_CST)) {
		if (!strcmp(what, "signal stack"))
			printf("macbox: thread pointers by system call (%s)\n", off_reason);
		return;
	}
	if (read_tp_syscall() != main_tp)
		return;
	uint32_t lo = (uint32_t)(uintptr_t)start, hi = lo + (uint32_t)size;
	bool mac_ram = !strcmp(what, "Mac RAM") && !macbox_fast_tp[0].hi;
	if (mac_ram) {
		__atomic_store_n(&macbox_fast_tp[0].tp, main_tp, __ATOMIC_SEQ_CST);
		__atomic_store_n(&macbox_fast_tp[0].lo, lo, __ATOMIC_SEQ_CST);
		__atomic_store_n(&macbox_fast_tp[0].hi, hi, __ATOMIC_SEQ_CST);
	} else if (slot_add(lo, hi, main_tp, main_tp) < 0) {
		printf("macbox: no thread-pointer slot for the %s\n", what);
		return;
	}
	// One line, once the Mac thread's stacks are all known.
	if (!strcmp(what, "signal stack")) {
		const macbox_fast_tp_slot &r = macbox_fast_tp[0], &m = macbox_fast_tp[1];
		printf("macbox: thread pointers without a system call (Mac RAM %08x-%08x, main stack %08x-%08x, "
		       "signal stack %08x-%08x, and each new thread's stack)\n", r.lo, r.hi, m.lo, m.hi, lo, hi);
	}
}

/*
 *  pthread_create, wrapped (-Wl,--wrap=pthread_create): the new thread
 *  puts its stack in the table first and takes it out last.
 */

extern "C" int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

struct fast_tp_start {
	void *(*fn)(void *);
	void *arg;
};

static void fast_tp_thread_end(void *slot)
{
	int i = (int)(intptr_t)slot;
	if (i >= 0)
		slot_clear(i);
}

static void *fast_tp_thread(void *p)
{
	fast_tp_start s = *(fast_tp_start *)p;
	free(p);
	int slot = -1;
	pthread_attr_t a;
	if (pthread_getattr_np(pthread_self(), &a) == 0) {
		void *addr;
		size_t size;
		if (pthread_attr_getstack(&a, &addr, &size) == 0) {
			uint32_t tp = read_tp_syscall();
			slot = slot_add((uint32_t)(uintptr_t)addr, (uint32_t)(uintptr_t)addr + (uint32_t)size, tp, tp);
		}
		pthread_attr_destroy(&a);
	}
	void *ret;
	pthread_cleanup_push(fast_tp_thread_end, (void *)(intptr_t)slot);
	ret = s.fn(s.arg);
	pthread_cleanup_pop(1);
	return ret;
}

extern "C" int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
	if (!__atomic_load_n(&fast_tp_on, __ATOMIC_SEQ_CST))
		return __real_pthread_create(t, attr, fn, arg);
	fast_tp_start *s = (fast_tp_start *)malloc(sizeof *s);
	if (!s)
		return __real_pthread_create(t, attr, fn, arg);
	s->fn = fn;
	s->arg = arg;
	int err = __real_pthread_create(t, attr, fast_tp_thread, s);
	if (err)
		free(s);
	return err;
}

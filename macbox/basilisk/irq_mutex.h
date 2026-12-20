#ifndef MACBOX_IRQ_MUTEX_H
#define MACBOX_IRQ_MUTEX_H

#include <errno.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

// Private, non-recursive mutex for the two short critical sections on the
// VBL and input paths. The m68k pthread fast path uses get_thread_area
// syscalls to track ownership. We don't need owner IDs or recursive locks
// for these two words. Don't spin on a uniprocessor if the owner sleeps.
class IrqMutex {
	// 0 free, 1 locked, 2 locked with possible sleepers. A woken waiter
	// always acquires with 2, ensuring the next unlock continues the chain.
	alignas(4) int state = 0;
public:
	void lock()
	{
		int free = 0;
		if (__atomic_compare_exchange_n(&state, &free, 1, false,
		                                __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return;
		int saved = errno;
		while (__atomic_exchange_n(&state, 2, __ATOMIC_ACQUIRE))
			syscall(__NR_futex, &state, FUTEX_WAIT_PRIVATE, 2, NULL, NULL, 0);
		errno = saved;
	}

	void unlock()
	{
		if (__atomic_exchange_n(&state, 0, __ATOMIC_RELEASE) == 2) {
			int saved = errno;
			syscall(__NR_futex, &state, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
			errno = saved;
		}
	}
};
#endif

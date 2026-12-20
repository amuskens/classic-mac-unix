// Linux host: g++ -O2 -pthread tools/speed/irq-mutex-test.cpp -o /tmp/irq-test
#include "../../macbox/basilisk/irq_mutex.h"
#include <cassert>
#include <pthread.h>
#include <sched.h>

static IrqMutex lock;
static unsigned total;
static void *worker(void *)
{
	for (int i = 0; i < 50000; ++i) {
		errno = EDOM;
		lock.lock();
		unsigned prior = total;
		if (!(i % 997)) sched_yield();
		total = prior + 1;
		lock.unlock();
		assert(errno == EDOM);
	}
	return nullptr;
}

int main()
{
	alarm(30);
	pthread_t threads[6];
	for (auto &id : threads) assert(!pthread_create(&id, nullptr, worker, nullptr));
	for (auto id : threads) assert(!pthread_join(id, nullptr));
	assert(total == 300000);
}

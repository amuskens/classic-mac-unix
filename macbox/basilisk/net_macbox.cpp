/*
 *  net_macbox.cpp - macbox glue for Basilisk II's Unix Ethernet driver
 *  (third_party/basilisk/src/Unix/ether_unix.cpp) and its slirp NAT.
 *
 *  GPL v2, like the Basilisk II code it links against.
 */

#include "sysdeps.h"

#include <pthread.h>
#include <stdio.h>

// sysdeps.h: called by ether_unix.cpp before it creates its receive and
// slirp threads. macbox runs no real-time threads. glibc's default thread
// stack is 8 MB (RLIMIT_STACK): only touched pages use RAM, but it is 8 MB of
// address space and commit charge per thread, too much on a 10 MB LC II.
// The receive thread needs a few hundred bytes; the slirp thread a 1.5 KB
// frame buffer, three fd_sets and printf. 128 KB leaves plenty of margin.
#define MACBOX_NET_STACK (128 * 1024)
void Set_pthread_attr(pthread_attr_t *attr, int priority)
{
	pthread_attr_init(attr);
	pthread_attr_setstacksize(attr, MACBOX_NET_STACK);
}

// Frame counters kept by ether_unix.cpp
extern volatile uint32 ether_stat_tx, ether_stat_tx_bytes, ether_stat_tx_drop;
extern volatile uint32 ether_stat_rx, ether_stat_rx_bytes, ether_stat_rx_unclaimed;
extern volatile uint32 ether_stat_rx_drop, ether_stat_irq;
extern volatile uint32 ether_stat_gate_wait, ether_stat_gate_timeout;
extern volatile uint32 ether_stat_gate_strict, ether_stat_gate_tcp;

// One line for the SIGUSR2 sampler. Async-signal-safe: snprintf on plain
// integers only, no locks, no allocation.
int macbox_ether_stats(char *buf, int size)
{
	return snprintf(buf, size,
		"  ether: tx %u frames %u bytes (%u dropped)  rx %u frames %u bytes (%u no handler, %u dropped)  irqs %u"
		"  rx gate: waited %u, gave up %u (frames: %u strict, %u tcp)\n",
		(unsigned)ether_stat_tx, (unsigned)ether_stat_tx_bytes, (unsigned)ether_stat_tx_drop,
		(unsigned)ether_stat_rx, (unsigned)ether_stat_rx_bytes, (unsigned)ether_stat_rx_unclaimed,
		(unsigned)ether_stat_rx_drop, (unsigned)ether_stat_irq,
		(unsigned)ether_stat_gate_wait, (unsigned)ether_stat_gate_timeout,
		(unsigned)ether_stat_gate_strict, (unsigned)ether_stat_gate_tcp);
}

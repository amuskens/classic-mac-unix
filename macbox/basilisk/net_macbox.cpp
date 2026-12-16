/*
 *  net_macbox.cpp - macbox glue for Basilisk II's Unix Ethernet driver
 *  (third_party/basilisk/src/Unix/ether_unix.cpp) and its slirp NAT.
 *
 *  GPL v2, like the Basilisk II code it links against.
 */

#include "sysdeps.h"

#include <pthread.h>
#include <stdio.h>

// sysdeps.h: called by ether_unix.cpp before it creates its receive thread.
// macbox runs no real-time threads; default attributes.
void Set_pthread_attr(pthread_attr_t *attr, int priority)
{
	pthread_attr_init(attr);
}

// Frame counters kept by ether_unix.cpp
extern volatile uint32 ether_stat_tx, ether_stat_tx_bytes, ether_stat_tx_drop;
extern volatile uint32 ether_stat_rx, ether_stat_rx_bytes, ether_stat_rx_unclaimed;
extern volatile uint32 ether_stat_rx_drop, ether_stat_irq;

// One line for the SIGUSR2 sampler. Async-signal-safe: snprintf on plain
// integers only, no locks, no allocation.
int macbox_ether_stats(char *buf, int size)
{
	return snprintf(buf, size,
		"  ether: tx %u frames %u bytes (%u dropped)  rx %u frames %u bytes (%u no handler, %u dropped)  irqs %u\n",
		(unsigned)ether_stat_tx, (unsigned)ether_stat_tx_bytes, (unsigned)ether_stat_tx_drop,
		(unsigned)ether_stat_rx, (unsigned)ether_stat_rx_bytes, (unsigned)ether_stat_rx_unclaimed,
		(unsigned)ether_stat_rx_drop, (unsigned)ether_stat_irq);
}

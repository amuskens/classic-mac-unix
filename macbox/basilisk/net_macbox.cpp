/*
 *  net_macbox.cpp - macbox glue for Basilisk II's Unix Ethernet driver
 *  (third_party/basilisk/src/Unix/ether_unix.cpp) and its slirp NAT.
 *
 *  GPL v2, like the Basilisk II code it links against.
 */

#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <linux/if_tun.h>

#include "prefs.h"
#include "user_macbox.h"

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
extern volatile uint32 ether_stat_at_tx, ether_stat_at_rx, ether_stat_at_drop;

// One line for the SIGUSR2 sampler. Async-signal-safe: snprintf on plain
// integers only, no locks, no allocation.
int macbox_ether_stats(char *buf, int size)
{
	return snprintf(buf, size,
		"  ether: tx %u frames %u bytes (%u dropped)  rx %u frames %u bytes (%u no handler, %u dropped)  irqs %u"
		"  rx gate: waited %u, gave up %u (frames: %u strict, %u tcp)"
		"  appletalk: tx %u rx %u dropped %u\n",
		(unsigned)ether_stat_tx, (unsigned)ether_stat_tx_bytes, (unsigned)ether_stat_tx_drop,
		(unsigned)ether_stat_rx, (unsigned)ether_stat_rx_bytes, (unsigned)ether_stat_rx_unclaimed,
		(unsigned)ether_stat_rx_drop, (unsigned)ether_stat_irq,
		(unsigned)ether_stat_gate_wait, (unsigned)ether_stat_gate_timeout,
		(unsigned)ether_stat_gate_strict, (unsigned)ether_stat_gate_tcp,
		(unsigned)ether_stat_at_tx, (unsigned)ether_stat_at_rx, (unsigned)ether_stat_at_drop);
}

/*
 *  AppleTalk (docs/appletalk.md). slirp only carries IP and ARP, so the
 *  Mac's EtherTalk frames (atalk_frame.h) go to a tap of their own,
 *  "atmacN", where macpapd is the one other node: the Mac's Chooser finds
 *  the Linux printers there. One tap per macbox: each Mac gets a private
 *  link, as it gets a private slirp NAT, so Macs restored from the same
 *  snapshot (same AppleTalk node address) never meet.
 *
 *  Made here, as root, before Landlock and seccomp (MacboxSandboxInit):
 *  afterwards macbox only reads and writes the descriptor. The tap is not
 *  persistent, so it disappears with macbox. Its owner is the Mac's user,
 *  which tells macpapd whose print jobs these are. The kernel's own
 *  stacks must not answer whatever Mac code writes into the tap: no ARP
 *  on it, strict reverse-path filtering (nothing is routed through it, so
 *  every IP packet from it is dropped), and macpapd uses an Ethernet
 *  address that is not the tap's (frames to it are PACKET_OTHERHOST, which
 *  IP and the kernel's AppleTalk ignore).
 */
static int at_fd = -1;
static char at_name[IFNAMSIZ];

int macbox_atalk_fd(void) { return at_fd; }

void NetMacboxPrepare(void)
{
	const char *ether = PrefsFindString("ether");
	if (!ether || strcmp(ether, "slirp") != 0 || PrefsFindBool("noappletalk"))
		return;
	if (geteuid() != 0) {
		printf("macbox: ether: not root, no AppleTalk link (docs/appletalk.md)\n");
		return;
	}
	int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		printf("macbox: ether: /dev/net/tun: %s; no AppleTalk link\n", strerror(errno));
		return;
	}
	struct ifreq ifr;
	memset(&ifr, 0, sizeof ifr);
	ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
	strcpy(ifr.ifr_name, "atmac%d");
	if (ioctl(fd, TUNSETIFF, &ifr) < 0) {
		printf("macbox: ether: TUNSETIFF: %s; no AppleTalk link\n", strerror(errno));
		close(fd);
		return;
	}
	memcpy(at_name, ifr.ifr_name, IFNAMSIZ);
	at_name[IFNAMSIZ - 1] = 0;
	uid_t uid;
	gid_t gid;
	MacboxTargetIds(&uid, &gid);
	if (ioctl(fd, TUNSETOWNER, (unsigned long)uid) < 0 || ioctl(fd, TUNSETGROUP, (unsigned long)gid) < 0)
		printf("macbox: ether: %s: cannot set its owner: %s\n", at_name, strerror(errno));

	// No reverse path through it: every IP packet from it is dropped
	char path[96];
	snprintf(path, sizeof path, "/proc/sys/net/ipv4/conf/%s/rp_filter", at_name);
	int pfd = open(path, O_WRONLY | O_CLOEXEC);
	if (pfd < 0 || write(pfd, "1", 1) != 1)
		printf("macbox: ether: %s: cannot turn on rp_filter: %s\n", at_name, strerror(errno));
	if (pfd >= 0)
		close(pfd);

	// Up, without ARP
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	memset(&ifr, 0, sizeof ifr);
	memcpy(ifr.ifr_name, at_name, IFNAMSIZ);
	if (s < 0 || ioctl(s, SIOCGIFFLAGS, &ifr) < 0 ||
	    (ifr.ifr_flags |= IFF_UP | IFF_NOARP, ioctl(s, SIOCSIFFLAGS, &ifr) < 0)) {
		printf("macbox: ether: %s: cannot bring it up: %s; no AppleTalk link\n", at_name, strerror(errno));
		if (s >= 0)
			close(s);
		close(fd);	// (the tap goes with it)
		return;
	}
	close(s);
	at_fd = fd;
	printf("macbox: ether: AppleTalk frames go to %s (private link to macpapd), the rest to slirp\n", at_name);
}

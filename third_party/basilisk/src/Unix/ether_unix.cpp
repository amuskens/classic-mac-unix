/*
 *  ether_unix.cpp - Ethernet device driver, Unix specific stuff (Linux and FreeBSD)
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"

/*
 *  NOTES concerning MacOS X issues:
 *  - poll() does not exist in 10.2.8, but is available in 10.4.4
 *  - select(), and very likely poll(), are not cancellation points. So
 *    the ethernet thread doesn't stop on exit. An explicit check is
 *    performed to workaround this problem.
 */
#if (defined __APPLE__ && defined __MACH__) || ! defined HAVE_POLL
#define USE_POLL 0
#else
#define USE_POLL 1
#endif

// Define to let the slirp library determine the right timeout for select()
#define USE_SLIRP_TIMEOUT 1

#ifdef HAVE_SYS_POLL_H
#include <sys/poll.h>
#endif

#ifdef __sun__
#define BSD_COMP 1
#endif

#include <sys/ioctl.h>
#include <sys/socket.h>

#ifdef ENABLE_MACOSX_ETHERHELPER

#ifdef __APPLE__
#include <net/if_dl.h>
#endif

#ifdef __linux__
#include <linux/if_packet.h>
#endif

#include <sys/socket.h>
#include <ifaddrs.h>
#endif

#include <sys/wait.h>
#include <netinet/in.h>
#include <pthread.h>
#include <semaphore.h>
#include <sched.h>			// macbox: sched_yield() in rx_gate()
#ifdef MACBOX
#include "atalk_frame.h"		// macbox: AppleTalk frames go to a tap (docs/appletalk.md)
#endif
#include <errno.h>
#include <stdio.h>
#include <signal.h>
#include <map>
#include <string>

#if defined(__FreeBSD__) || defined (__sun__) || defined(sgi) || (defined(__APPLE__) && defined(__MACH__))
#include <net/if.h>
#endif

#if defined(HAVE_LINUX_IF_H) && defined(HAVE_LINUX_IF_TUN_H)
#include <linux/if.h>
#include <linux/if_tun.h>
#endif

#if defined(HAVE_NET_IF_H) && defined(HAVE_NET_IF_TUN_H)
#include <net/if.h>
#include <net/if_tun.h>
#endif

#ifdef HAVE_SLIRP
#include "libslirp.h"
#include "ctl.h"
#endif

#ifdef HAVE_LIBVDEPLUG
extern "C" {
#include <libvdeplug.h>
}
#endif

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "user_strings.h"
#include "ether.h"
#include "ether_defs.h"

#ifndef NO_STD_NAMESPACE
using std::map;
#endif

#define DEBUG 0
#include "debug.h"

#define STATISTICS 0
#define MONITOR 0


// Ethernet device types
enum {
	NET_IF_SHEEPNET,
	NET_IF_ETHERTAP,
	NET_IF_TUNTAP,
	NET_IF_SLIRP,
	NET_IF_VDE,
	NET_IF_ETHERHELPER
};


#ifdef ENABLE_MACOSX_ETHERHELPER
extern "C" {
	extern FILE * run_tool(const char *if_name, const char *tool_name);
}
#endif

// Constants
#if ENABLE_TUNTAP
static const char ETHERCONFIG_FILE_NAME[] = DATADIR "/tunconfig";
#endif

// Global variables
static int fd = -1;							// fd of sheep_net device
static pthread_t ether_thread;				// Packet reception thread
static pthread_attr_t ether_thread_attr;	// Packet reception thread attributes
static bool thread_active = false;			// Flag: Packet reception thread installed
static sem_t int_ack;						// Interrupt acknowledge semaphore
static bool udp_tunnel;						// Flag: UDP tunnelling active, fd is the socket descriptor
static int net_if_type = -1;				// Ethernet device type
static char *net_if_name = NULL;			// TUN/TAP device name
static const char *net_if_script = NULL;	// Network config script
static pthread_t slirp_thread;				// Slirp reception thread
static bool slirp_thread_active = false;	// Flag: Slirp reception threadinstalled
static int slirp_output_fd = -1;			// fd of slirp output pipe
static int slirp_input_fds[2] = { -1, -1 };	// fds of slirp input pipe
#ifdef HAVE_LIBVDEPLUG
static VDECONN *vde_conn;
#endif
#ifdef SHEEPSHAVER
static bool net_open = false;				// Flag: initialization succeeded, network device open
static uint8 ether_addr[6];					// Our Ethernet address
#else
const bool ether_driver_opened = true;		// Flag: is the MacOS driver opened?
#endif


#ifdef ENABLE_MACOSX_ETHERHELPER
static uint8 packet_buffer[2048];
#endif

// macbox: frame counters, printed by the SIGUSR2 sampler (main_macbox.cpp)
volatile uint32 ether_stat_tx, ether_stat_tx_bytes, ether_stat_tx_drop;	// Mac -> network
volatile uint32 ether_stat_rx, ether_stat_rx_bytes, ether_stat_rx_unclaimed;	// network -> Mac
volatile uint32 ether_stat_rx_drop, ether_stat_irq;

// macbox: MACBOX_NET_TRACE=1 in the environment (e.g. on the kernel command
// line, which init passes on) logs a one-line summary of every frame.
static bool net_trace = false;

// macbox: receive gate (see receive_func() and rx_gate()). The Mac thread
// bumps tx_seq before and after its send() to slirp and, once send() has
// returned, records the time and the Mac's progress counters
// (main_macbox.cpp). 32-bit loads and stores are atomic on m68k.
extern uint32 macbox_mac_progress(void);	// traps etc. at interrupt mask 0
extern uint32 macbox_mac_irqs(void);		// virtual interrupts taken
extern bool macbox_mac_counters_ok(void);	// false: the two above do not move
extern uint32 macbox_tick_count(void);		// 60 Hz tick thread periods
static volatile uint32 tx_seq;			// +1 before and after send(): odd = inside send()
static bool in_ether_irq;			// Mac thread is in ether_do_interrupt()
static volatile uint32 last_tx_in_irq;		// last transmit came from a protocol handler
static volatile uint32 last_tx_usec;		// low 32 bits of GetTicks_usec() after send()
static volatile uint32 last_tx_progress;	// macbox_mac_progress() after send()
static volatile uint32 last_tx_irqs;		// macbox_mac_irqs() after send()
static volatile uint32 last_tx_ticks;		// macbox_tick_count() after send()
static uint32 rx_progress_min = 2;		// MACBOX_NET_PROGRESS overrides
static uint32 rx_turnaround_usec = 0;		// MACBOX_NET_TURNAROUND_US: extra wall-time floor
static uint32 rx_irqs_min = 2;			// MACBOX_NET_TICKS overrides
static uint32 rx_gate_max_usec = 1000000;	// last resort (MACBOX_NET_GATE_MAX_US)
static const uint32 rx_gate_tcp_max_usec = 200000;	// last resort for TCP segments
static const uint32 rx_gate_late_usec = 100000;	// transmit this long ago: relaxed
volatile uint32 ether_stat_gate_wait, ether_stat_gate_timeout;	// sampler
volatile uint32 ether_stat_gate_strict, ether_stat_gate_tcp;	// frames per class
volatile uint32 ether_stat_at_tx, ether_stat_at_rx, ether_stat_at_drop;	// AppleTalk tap

// macbox: the Mac's AppleTalk link (net_macbox.cpp), -1 if none
#ifdef MACBOX
extern int macbox_atalk_fd(void);
#else
static int macbox_atalk_fd(void) { return -1; }
static int macbox_atalk_frame(const uint8 *, int) { return 0; }
#endif

static uint16 get16(const uint8 *p) { return (p[0] << 8) | p[1]; }

// One line per frame. Everything is bounds-checked against len: a short or
// malformed frame (bad IP header length, IP total length larger than the
// frame) is reported as such, never read past.
static void trace_frame(const char *dir, const uint8 *p, int len)
{
	if (len < 14)
		return;
	char buf[192];
	int n = snprintf(buf, sizeof buf, "macbox: ether %s %4d ", dir, len);
#define ADD(...) do { if (n < (int)sizeof buf) n += snprintf(buf + n, sizeof buf - n, __VA_ARGS__); } while (0)
	uint16 type = get16(p + 12);
	const uint8 *ip = p + 14;
	int avail = len - 14;			// bytes after the Ethernet header
	if (type == 0x0806 && avail >= 28)
		ADD("ARP %s %d.%d.%d.%d -> %d.%d.%d.%d",
			ip[7] == 1 ? "request" : "reply", ip[14], ip[15], ip[16], ip[17], ip[24], ip[25], ip[26], ip[27]);
	else if (type == 0x0800 && avail >= 20) {
		int hl = (ip[0] & 15) * 4, proto = ip[9];
		int tot = get16(ip + 2);
		ADD("IP %d.%d.%d.%d -> %d.%d.%d.%d ",
			ip[12], ip[13], ip[14], ip[15], ip[16], ip[17], ip[18], ip[19]);
		if (hl < 20 || hl > tot || tot > avail) {
			// slirp's ip_input drops these too; Ethernet padding (tot < avail) is fine
			ADD("malformed (header %d, total %d, frame has %d)", hl, tot, avail);
		} else if (proto == 1 && tot - hl >= 8) {
			// ICMP: type, id/seq and whether the IP and ICMP checksums add up
			const uint8 *l4 = ip + hl;
			uint32 sum = 0, isum = 0;
			for (int i = 0; i + 1 < hl; i += 2)
				isum += get16(ip + i);
			for (int i = hl; i + 1 < tot; i += 2)
				sum += get16(ip + i);
			if ((tot - hl) & 1)
				sum += ip[tot - 1] << 8;
			while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
			while (isum >> 16) isum = (isum & 0xffff) + (isum >> 16);
			ADD("ICMP type %d id %d seq %d ttl %d, IP sum %s, ICMP sum %s",
				l4[0], get16(l4 + 4), get16(l4 + 6), ip[8],
				isum == 0xffff ? "ok" : "BAD", sum == 0xffff ? "ok" : "BAD");
		}
		else if ((proto == 6 || proto == 17) && tot - hl >= 4)
			ADD("%s %d -> %d", proto == 6 ? "TCP" : "UDP", get16(ip + hl), get16(ip + hl + 2));
		else
			ADD("proto %d", proto);
	} else if (macbox_atalk_frame(p, len) == 1 && avail >= 8 + 13) {
		// DDP (long header): addresses, sockets and type
		const uint8 *d = p + 22;
		ADD("DDP %u.%u:%u -> %u.%u:%u type %u len %u", get16(d + 6), d[9], d[11], get16(d + 4), d[8], d[10],
			d[12], get16(d) & 0x3ff);
		if (d[12] == 3 && (get16(d) & 0x3ff) >= 13 + 8)
			ADD(" ATP %s tid %u pap %u", (d[13] & 0xc0) == 0x40 ? "TReq" : (d[13] & 0xc0) == 0x80 ? "TResp" : "TRel",
				get16(d + 15), d[18]);
	} else if (macbox_atalk_frame(p, len) == 2 && avail >= 8 + 28) {
		const uint8 *a = p + 22;
		int fn = get16(a + 6);
		ADD("AARP %s %u.%u -> %u.%u", fn == 1 ? "request" : fn == 2 ? "response" : fn == 3 ? "probe" : "?",
			get16(a + 15), a[17], get16(a + 25), a[27]);
	} else
		ADD("type 0x%04x", type);
#undef ADD
	printf("%s\n", buf);
}

// Attached network protocols, maps protocol type to MacOS handler address
static map<uint16, uint32> net_protocols;

// Prototypes
static void *receive_func(void *arg);
static void *slirp_receive_func(void *arg);
static int16 ether_do_add_multicast(uint8 *addr);
static int16 ether_do_del_multicast(uint8 *addr);
static int16 ether_do_write(uint32 arg);
static void ether_do_interrupt(void);
static void slirp_add_redirs();
static int slirp_add_redir(const char *redir_str);

#ifdef ENABLE_MACOSX_ETHERHELPER
static int get_mac_address(const char* dev, unsigned char *addr);
static bool open_ether_helper(const std::string &if_name);
static int read_packet(void);
#endif

/*
 *  Start packet reception thread
 */

static bool start_thread(void)
{
	if (sem_init(&int_ack, 0, 0) < 0) {
		printf("WARNING: Cannot init semaphore");
		return false;
	}

	// macbox: the helper threads must never take SIGUSR1 (virtual
	// interrupt, sent to the Mac thread) or SIGUSR2 (sampler). New threads
	// inherit the creator's mask, so block both around pthread_create().
	sigset_t block, old;
	sigemptyset(&block);
	sigaddset(&block, SIGUSR1);
	sigaddset(&block, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &block, &old);

	bool ok = true;
	Set_pthread_attr(&ether_thread_attr, 1);
	thread_active = (pthread_create(&ether_thread, &ether_thread_attr, receive_func, NULL) == 0);
	if (!thread_active) {
		printf("WARNING: Cannot start Ethernet thread");
		ok = false;
	} else
		pthread_setname_np(ether_thread, "macbox-ether");	// macbox: for ps/top

#ifdef HAVE_SLIRP
	if (ok && net_if_type == NET_IF_SLIRP) {
		// macbox: same attributes (small stack, see Set_pthread_attr())
		slirp_thread_active = (pthread_create(&slirp_thread, &ether_thread_attr, slirp_receive_func, NULL) == 0);
		if (!slirp_thread_active) {
			printf("WARNING: Cannot start slirp reception thread\n");
			ok = false;
		} else
			pthread_setname_np(slirp_thread, "macbox-slirp");
	}
#endif

	pthread_sigmask(SIG_SETMASK, &old, NULL);
	return ok;
}


/*
 *  Stop packet reception thread
 */

static void stop_thread(void)
{
#ifdef HAVE_SLIRP
	if (slirp_thread_active) {
#ifdef HAVE_PTHREAD_CANCEL
		pthread_cancel(slirp_thread);
#endif
		pthread_join(slirp_thread, NULL);
		slirp_thread_active = false;
	}
#endif

	if (thread_active) {
#ifdef HAVE_PTHREAD_CANCEL
		pthread_cancel(ether_thread);
#endif
		pthread_join(ether_thread, NULL);
		sem_destroy(&int_ack);
		thread_active = false;
	}
}


/*
 *  Execute network script up|down
 */

static bool execute_network_script(const char *action)
{
	if (net_if_script == NULL || net_if_name == NULL)
		return false;

	int pid = fork();
	if (pid >= 0) {
		if (pid == 0) {
			char *args[4];
			args[0] = (char *)net_if_script;
			args[1] = net_if_name;
			args[2] = (char *)action;
			args[3] = NULL;
			execv(net_if_script, args);
			exit(1);
		}
		int status;
		while (waitpid(pid, &status, 0) != pid);
		return WIFEXITED(status) && WEXITSTATUS(status) == 0;
	}

	return false;
}


/*
 *  Initialization
 */

bool ether_init(void)
{
	int val;
	char str[256];

	// Do nothing if no Ethernet device specified
	const char *name = PrefsFindString("ether");
#ifdef ENABLE_MACOSX_ETHERHELPER
	std::string slave_dev;
#endif
	if (name == NULL)
		return false;

	net_trace = getenv("MACBOX_NET_TRACE") != NULL;
	if (getenv("MACBOX_NET_TURNAROUND_US"))
		rx_turnaround_usec = atoi(getenv("MACBOX_NET_TURNAROUND_US"));
	if (getenv("MACBOX_NET_PROGRESS"))
		rx_progress_min = atoi(getenv("MACBOX_NET_PROGRESS"));
	if (getenv("MACBOX_NET_TICKS"))
		rx_irqs_min = atoi(getenv("MACBOX_NET_TICKS"));
	if (getenv("MACBOX_NET_GATE_MAX_US"))
		rx_gate_max_usec = atoi(getenv("MACBOX_NET_GATE_MAX_US"));
	// (the "no Mac progress counters" notice is in main_macbox.cpp: this
	// runs before the kernel personality is set up)

	// Determine Ethernet device type
	net_if_type = -1;
	if (strncmp(name, "tap", 3) == 0) {
		net_if_type = NET_IF_ETHERTAP;
		printf("selected Ethernet device type tap\n");
	}
#if ENABLE_TUNTAP
	else if (strcmp(name, "tun") == 0) {
		net_if_type = NET_IF_TUNTAP;
		printf("selected Ethernet device type tun\n");
	}
#endif
#ifdef HAVE_SLIRP
	else if (strcmp(name, "slirp") == 0) {
		net_if_type = NET_IF_SLIRP;
		printf("selected Ethernet device type slirp\n");
	}
#endif
#ifdef HAVE_LIBVDEPLUG
	else if (strcmp(name, "vde") == 0) {
		net_if_type = NET_IF_VDE;
		printf("selected Ethernet device type VDE\n");
	}
	else if (strncmp(name, "vde:", 4) == 0) {
		net_if_type = NET_IF_VDE;
		vde_sock = strdup(name+4);
		printf("selected Ethernet device type VDE\n");
	}
#endif
#ifdef ENABLE_MACOSX_ETHERHELPER
	else if (strncmp(name, "etherhelper", 10) == 0)
		 net_if_type = NET_IF_ETHERHELPER;
#endif
	else {
		net_if_type = NET_IF_SHEEPNET;
		printf("selected Ethernet device type sheep_net\n");
	}

	// Don't raise SIGPIPE, let errno be set to EPIPE
	struct sigaction sigpipe_sa;
	if (sigaction(SIGPIPE, NULL, &sigpipe_sa) == 0) {
		if (sigpipe_sa.sa_handler == SIG_DFL || sigpipe_sa.sa_handler == SIG_IGN) {
			sigfillset(&sigpipe_sa.sa_mask);
			sigpipe_sa.sa_flags = 0;
			sigpipe_sa.sa_handler = SIG_IGN;
			sigaction(SIGPIPE, &sigpipe_sa, NULL);
		}
		// If something else in the process has installed a SIGPIPE handler (SDL kmsdrm?),
		// and wants to eat our unwanted signals instead, that's fine too.
	}

#ifdef HAVE_SLIRP
	// Initialize slirp library
	if (net_if_type == NET_IF_SLIRP) {
		if (slirp_init() < 0) {
			sprintf(str, "%s", GetString(STR_SLIRP_NO_DNS_FOUND_WARN));
			WarningAlert(str);
			return false;
		}

		// macbox: packet socketpairs instead of pipes. A pipe is a byte
		// stream, so two frames queued back to back came out of one read()
		// as one frame (the second was lost). One packet = one frame.
		// SOCK_SEQPACKET, not SOCK_DGRAM: a datagram socket can also
		// sendto() any pathname socket, which the sandbox does not allow
		// Mac code (docs/sandbox.md).
		// slirp -> Mac: slirp thread writes fds[1], Mac thread reads fd.
		int fds[2];
		if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds) < 0)
			return false;
		fd = fds[0];
		slirp_output_fd = fds[1];

		// Mac -> slirp: Mac thread writes [1], slirp thread reads [0]
		if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, slirp_input_fds) < 0)
			return false;
		printf("macbox: ether: slirp user-mode NAT, Mac net 10.0.2.0/24 (gateway 10.0.2.2, DNS 10.0.2.3, DHCP 10.0.2.15)%s\n",
		       slirp_update_dns() ? "" : ", no host DNS yet");

		// Set up port redirects
		slirp_add_redirs();
	}
#endif

	// Open sheep_net or ethertap or TUN/TAP device
	char dev_name[16];
	switch (net_if_type) {
	case NET_IF_ETHERTAP:
		sprintf(dev_name, "/dev/%s", name);
		break;
	case NET_IF_TUNTAP:
		strcpy(dev_name, "/dev/net/tun");
		break;
	case NET_IF_SHEEPNET:
		strcpy(dev_name, "/dev/sheep_net");
		break;
#ifdef ENABLE_MACOSX_ETHERHELPER
	case NET_IF_ETHERHELPER: {
		std::string device(name);
		size_t pos;

		pos = device.find('/');
		if(pos != device.npos) {
			slave_dev = device.substr(pos + 1);
		}

		if(slave_dev.size() == 0) {
			WarningAlert("No network device specified.");
			return false;
		}

		return open_ether_helper(slave_dev);
	}

#endif
	}

#ifdef HAVE_LIBVDEPLUG
	//vde switch information
	int port = 0;
	char *init_group = NULL;
	mode_t mode = 0700;

	struct vde_open_args args = {
		.port = port,
		.group = init_group,
		.mode = mode,
	};

	if (net_if_type == NET_IF_VDE) {
		/* calling vde open to open the vde connection to the vde switch */
		vde_conn = vde_open(vde_sock, (char *)"macemu", &args);

		if (!vde_conn) {
			D(bug("VDE open failed\n"));
			return -1;
		} else {
			/* for select/poll when this fd receive data, there are
			 * packets to recv(call vde_recv) */
			fd = vde_datafd(vde_conn);
		}
	}
#endif

	if (net_if_type != NET_IF_SLIRP && net_if_type != NET_IF_VDE) {
		fd = open(dev_name, O_RDWR);
		if (fd < 0) {
			sprintf(str, GetString(STR_NO_SHEEP_NET_DRIVER_WARN), dev_name, strerror(errno));
			WarningAlert(str);
			goto open_error;
		}
	}

#if ENABLE_TUNTAP
	// Open TUN/TAP interface
	if (net_if_type == NET_IF_TUNTAP) {
		struct ifreq ifr;
		memset(&ifr, 0, sizeof(ifr));
		ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
		strcpy(ifr.ifr_name, "tun%d");
		if (ioctl(fd, TUNSETIFF, (void *) &ifr) != 0) {
			sprintf(str, GetString(STR_SHEEP_NET_ATTACH_WARN), strerror(errno));
			WarningAlert(str);
			goto open_error;
		}

		// Get network config script file path
		net_if_script = PrefsFindString("etherconfig");
		if (net_if_script == NULL)
			net_if_script = ETHERCONFIG_FILE_NAME;

		// Start network script up
		if (net_if_script == NULL) {
			sprintf(str, GetString(STR_TUN_TAP_CONFIG_WARN), "script not found");
			WarningAlert(str);
			goto open_error;
		}
		net_if_name = strdup(ifr.ifr_name);
		if (!execute_network_script("up")) {
			sprintf(str, GetString(STR_TUN_TAP_CONFIG_WARN), "script execute error");
			WarningAlert(str);
			goto open_error;
		}
		D(bug("Connected to host network interface: %s\n", net_if_name));
	}
#endif

#if defined(__linux__)
	// Attach sheep_net to selected Ethernet card
	if (net_if_type == NET_IF_SHEEPNET && ioctl(fd, SIOCSIFLINK, name) < 0) {
		sprintf(str, GetString(STR_SHEEP_NET_ATTACH_WARN), strerror(errno));
		WarningAlert(str);
		goto open_error;
	}
#endif

	// Set nonblocking I/O
#ifdef USE_FIONBIO
	int nonblock = 1;
	if (ioctl(fd, FIONBIO, &nonblock) < 0) {
		sprintf(str, GetString(STR_BLOCKING_NET_SOCKET_WARN), strerror(errno));
		WarningAlert(str);
		goto open_error;
	}
#else
	val = fcntl(fd, F_GETFL, 0);
	if (val < 0 || fcntl(fd, F_SETFL, val | O_NONBLOCK) < 0) {
		sprintf(str, GetString(STR_BLOCKING_NET_SOCKET_WARN), strerror(errno));
		WarningAlert(str);
		goto open_error;
	}
#endif

	// Get Ethernet address
	if (net_if_type == NET_IF_ETHERTAP || net_if_type == NET_IF_TUNTAP) {
		pid_t p = getpid();	// If configured for multicast, ethertap requires that the lower 32 bit of the Ethernet address are our PID
		ether_addr[0] = 0xfe;
		ether_addr[1] = 0xfd;
		ether_addr[2] = p >> 24;
		ether_addr[3] = p >> 16;
		ether_addr[4] = p >> 8;
		ether_addr[5] = p;
#ifdef HAVE_SLIRP
	} else if (net_if_type == NET_IF_SLIRP) {
		ether_addr[0] = 0x52;
		ether_addr[1] = 0x54;
		ether_addr[2] = 0x00;
		ether_addr[3] = 0x12;
		ether_addr[4] = 0x34;
		ether_addr[5] = 0x56;
#endif
#ifdef HAVE_LIBVDEPLUG
	} else if (net_if_type == NET_IF_VDE) {
		ether_addr[0] = 0x52;
		ether_addr[1] = 0x54;
		ether_addr[2] = 0x00;
		ether_addr[3] = 0x12;
		ether_addr[4] = 0x34;
		ether_addr[5] = 0x56;
#endif
	} else
		ioctl(fd, SIOCGIFADDR, ether_addr);
	D(bug("Ethernet address %02x %02x %02x %02x %02x %02x\n", ether_addr[0], ether_addr[1], ether_addr[2], ether_addr[3], ether_addr[4], ether_addr[5]));

	// Start packet reception thread
	if (!start_thread())
		goto open_error;

	// Everything OK
	return true;

open_error:
	stop_thread();

	if (fd > 0) {
		close(fd);
		fd = -1;
	}
	if (slirp_input_fds[0] >= 0) {
		close(slirp_input_fds[0]);
		slirp_input_fds[0] = -1;
	}
	if (slirp_input_fds[1] >= 0) {
		close(slirp_input_fds[1]);
		slirp_input_fds[1] = -1;
	}
	if (slirp_output_fd >= 0) {
		close(slirp_output_fd);
		slirp_output_fd = -1;
	}
	return false;
}


/*
 *  Deinitialization
 */

void ether_exit(void)
{
	// Stop reception threads
	stop_thread();

	// Shut down TUN/TAP interface
	if (net_if_type == NET_IF_TUNTAP)
		execute_network_script("down");

	// Free TUN/TAP device name
	if (net_if_name)
		free(net_if_name);

	// Close sheep_net device
	if (fd > 0)
		close(fd);

	// Close slirp input buffer
	if (slirp_input_fds[0] >= 0)
		close(slirp_input_fds[0]);
	if (slirp_input_fds[1] >= 0)
		close(slirp_input_fds[1]);

	// Close slirp output buffer
	if (slirp_output_fd > 0)
		close(slirp_output_fd);

#ifdef HAVE_LIBVDEPLUG
	// Close vde_connection
	if (net_if_type == NET_IF_VDE)
		vde_close(vde_conn);
#endif
#if STATISTICS
	// Show statistics
	printf("%ld messages put on write queue\n", num_wput);
	printf("%ld error acks\n", num_error_acks);
	printf("%ld packets transmitted (%ld raw, %ld normal)\n", num_tx_packets, num_tx_raw_packets, num_tx_normal_packets);
	printf("%ld tx packets dropped because buffer full\n", num_tx_buffer_full);
	printf("%ld packets received\n", num_rx_packets);
	printf("%ld packets passed upstream (%ld Fast Path, %ld normal)\n", num_rx_fastpath + num_unitdata_ind, num_rx_fastpath, num_unitdata_ind);
	printf("EtherIRQ called %ld times\n", num_ether_irq);
	printf("%ld rx packets dropped due to low memory\n", num_rx_no_mem);
	printf("%ld rx packets dropped because no stream found\n", num_rx_dropped);
	printf("%ld rx packets dropped because stream not ready\n", num_rx_stream_not_ready);
	printf("%ld rx packets dropped because no memory for unitdata_ind\n", num_rx_no_unitdata_mem);
#endif
}


/*
 *  Glue around low-level implementation
 */

#ifdef SHEEPSHAVER
// Error codes
enum {
	eMultiErr		= -91,
	eLenErr			= -92,
	lapProtErr		= -94,
	excessCollsns	= -95
};

// Initialize ethernet
void EtherInit(void)
{
	net_open = false;

	// Do nothing if the user disabled the network
	if (PrefsFindBool("nonet"))
		return;

	net_open = ether_init();
}

// Exit ethernet
void EtherExit(void)
{
	ether_exit();
	net_open = false;
}

// Get ethernet hardware address
void AO_get_ethernet_address(uint32 arg)
{
	uint8 *addr = Mac2HostAddr(arg);
	if (net_open)
		OTCopy48BitAddress(ether_addr, addr);
	else {
		addr[0] = 0x12;
		addr[1] = 0x34;
		addr[2] = 0x56;
		addr[3] = 0x78;
		addr[4] = 0x9a;
		addr[5] = 0xbc;
	}
	D(bug("AO_get_ethernet_address: got address %02x%02x%02x%02x%02x%02x\n", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]));
}

// Add multicast address
void AO_enable_multicast(uint32 addr)
{
	if (net_open)
		ether_do_add_multicast(Mac2HostAddr(addr));
}

// Disable multicast address
void AO_disable_multicast(uint32 addr)
{
	if (net_open)
		ether_do_del_multicast(Mac2HostAddr(addr));
}

// Transmit one packet
void AO_transmit_packet(uint32 mp)
{
	if (net_open) {
		switch (ether_do_write(mp)) {
		case noErr:
			num_tx_packets++;
			break;
		case excessCollsns:
			num_tx_buffer_full++;
			break;
		}
	}
}

// Copy packet data from message block to linear buffer
static inline int ether_arg_to_buffer(uint32 mp, uint8 *p)
{
	return ether_msgb_to_buffer(mp, p);
}

// Ethernet interrupt
void EtherIRQ(void)
{
	D(bug("EtherIRQ\n"));
	num_ether_irq++;

	OTEnterInterrupt();
	ether_do_interrupt();
	OTLeaveInterrupt();

	// Acknowledge interrupt to reception thread
	D(bug(" EtherIRQ done\n"));
	sem_post(&int_ack);
}
#else
// Add multicast address
int16 ether_add_multicast(uint32 pb)
{
	return ether_do_add_multicast(Mac2HostAddr(pb + eMultiAddr));
}

// Disable multicast address
int16 ether_del_multicast(uint32 pb)
{
	return ether_do_del_multicast(Mac2HostAddr(pb + eMultiAddr));
}

// Transmit one packet
int16 ether_write(uint32 wds)
{
	return ether_do_write(wds);
}

// Copy packet data from WDS to linear buffer
static inline int ether_arg_to_buffer(uint32 wds, uint8 *p)
{
	return ether_wds_to_buffer(wds, p);
}

// Dispatch packet to protocol handler
static void ether_dispatch_packet(uint32 p, uint32 length)
{
	// Get packet type
	uint16 type = ReadMacInt16(p + 12);

	// Look for protocol
	uint16 search_type = (type <= 1500 ? 0 : type);
	if (net_protocols.find(search_type) == net_protocols.end()) {
		ether_stat_rx_unclaimed++;
		return;
	}
	uint32 handler = net_protocols[search_type];

	// No default handler
	if (handler == 0)
		return;
	if (net_trace)
		trace_frame("rx", Mac2HostAddr(p), length);
	ether_stat_rx++;
	ether_stat_rx_bytes += length;

	// Copy header to RHA
	Mac2Mac_memcpy(ether_data + ed_RHA, p, 14);
	D(bug(" header %08x%04x %08x%04x %04x\n", ReadMacInt32(ether_data + ed_RHA), ReadMacInt16(ether_data + ed_RHA + 4), ReadMacInt32(ether_data + ed_RHA + 6), ReadMacInt16(ether_data + ed_RHA + 10), ReadMacInt16(ether_data + ed_RHA + 12)));

	// Call protocol handler
	M68kRegisters r;
	r.d[0] = type;									// Packet type
	r.d[1] = length - 14;							// Remaining packet length (without header, for ReadPacket)
	r.a[0] = p + 14;								// Pointer to packet (Mac address, for ReadPacket)
	r.a[3] = ether_data + ed_RHA + 14;				// Pointer behind header in RHA
	r.a[4] = ether_data + ed_ReadPacket;			// Pointer to ReadPacket/ReadRest routines
	D(bug(" calling protocol handler %08x, type %08x, length %08x, data %08x, rha %08x, read_packet %08x\n", handler, r.d[0], r.d[1], r.a[0], r.a[3], r.a[4]));
	Execute68k(handler, &r);
}

// Ethernet interrupt
void EtherInterrupt(void)
{
	D(bug("EtherIRQ\n"));
	ether_stat_irq++;
	ether_do_interrupt();

	// Acknowledge interrupt to reception thread
	D(bug(" EtherIRQ done\n"));
	sem_post(&int_ack);
}
#endif


/*
 *  Reset
 */

void ether_reset(void)
{
	net_protocols.clear();
}


/*
 *  Add multicast address
 */

static int16 ether_do_add_multicast(uint8 *addr)
{
	switch (net_if_type) {
	case NET_IF_ETHERTAP:
	case NET_IF_SHEEPNET:
		if (ioctl(fd, SIOCADDMULTI, addr) < 0) {
			D(bug("WARNING: Couldn't enable multicast address\n"));
			if (net_if_type == NET_IF_ETHERTAP) {
				return noErr;
			} else {
				return eMultiErr;
			}
		}
		return noErr;
	default:
		return noErr;
	}
}


/*
 *  Delete multicast address
 */

static int16 ether_do_del_multicast(uint8 *addr)
{
	switch (net_if_type) {
	case NET_IF_ETHERTAP:
	case NET_IF_SHEEPNET:
		if (ioctl(fd, SIOCDELMULTI, addr) < 0) {
			D(bug("WARNING: Couldn't disable multicast address\n"));
			return eMultiErr;
		}
		return noErr;
	default:
		return noErr;
	}
}


/*
 *  Attach protocol handler
 */

int16 ether_attach_ph(uint16 type, uint32 handler)
{
	if (net_protocols.find(type) != net_protocols.end())
		return lapProtErr;
	net_protocols[type] = handler;
	// macbox: Mac-side evidence that the .ENET driver is open and in use
	// (0x0800 IP, 0x0806 ARP, 0 = 802.3/AppleTalk)
	printf("macbox: ether: Mac attached protocol handler type 0x%04x at %08x\n", type, handler);
	return noErr;
}


/*
 *  Detach protocol handler
 */

int16 ether_detach_ph(uint16 type)
{
	if (net_protocols.erase(type) == 0)
		return lapProtErr;
	return noErr;
}


/*
 *  Transmit raw ethernet packet
 */

static int16 ether_do_write(uint32 arg)
{
	// Copy packet to buffer
	uint8 packet[1516], *p = packet;
	int len = 0;
#if defined(__linux__)
	if (net_if_type == NET_IF_ETHERTAP) {
		*p++ = 0;	// Linux ethertap discards the first 2 bytes
		*p++ = 0;
		len += 2;
	}
#endif
	len += ether_arg_to_buffer(arg, p);

#if MONITOR
	bug("Sending Ethernet packet:\n");
	for (int i=0; i<len; i++) {
		bug("%02x ", packet[i]);
	}
	bug("\n");
#endif

	// Transmit packet
#ifdef HAVE_SLIRP
	if (net_if_type == NET_IF_SLIRP) {
		// One datagram per frame. MSG_DONTWAIT: if the slirp thread has
		// fallen behind, drop the frame (as a busy NIC would) rather than
		// block the Mac thread.
		if (net_trace)
			trace_frame(in_ether_irq ? "tx (rx irq)" : "tx", packet, len);
		// macbox: AppleTalk to its tap, everything else to slirp
		// (docs/appletalk.md). macpapd answers as fast as slirp does, so
		// the same receive gate bookkeeping applies.
		int at_fd = macbox_atalk_fd();
		bool atalk = at_fd >= 0 && macbox_atalk_frame(packet, len);
		// Receive gate bookkeeping (receive_func()): the stamps are taken
		// after send() returns, because on a single CPU the slirp thread
		// can run (and answer) inside send().
		tx_seq++;
		ssize_t sent = atalk ? write(at_fd, packet, len) : send(slirp_input_fds[1], packet, len, MSG_DONTWAIT);
		if (atalk) {
			if (sent == len)
				ether_stat_at_tx++;
			else
				ether_stat_at_drop++;
		}
		last_tx_progress = macbox_mac_progress();
		last_tx_irqs = macbox_mac_irqs();
		last_tx_ticks = macbox_tick_count();
		last_tx_in_irq = in_ether_irq;
		last_tx_usec = (uint32)GetTicks_usec();
		tx_seq++;
		if (sent != len) {
			ether_stat_tx_drop++;
			return noErr;
		}
		ether_stat_tx++;
		ether_stat_tx_bytes += len;
		return noErr;
	} else
#endif
#ifdef HAVE_LIBVDEPLUG
	if (net_if_type == NET_IF_VDE) {
		if (fd == -1) {	// which means vde service is not running
			D(bug("WARNING: Couldn't transmit VDE packet\n"));
			return excessCollsns;
		}

		if (vde_conn == NULL) {
			D(bug("WARNING: vde_conn is NULL\n"));
			return -1;
		}

		if (vde_send(vde_conn, packet, len, 0) < 0) {
			return excessCollsns;
		}

		return noErr;
	} else
#endif
#ifdef ENABLE_MACOSX_ETHERHELPER
	if (net_if_type == NET_IF_ETHERHELPER) {
		unsigned short pkt_len;

		pkt_len = len;
		if (write(fd, &pkt_len, 2) < 2) {
			return excessCollsns;
		}

		if (write(fd, packet, len) < len) {
			return excessCollsns;
		}
		return noErr;
	} else
#endif
	if (write(fd, packet, len) < 0) {
		D(bug("WARNING: Couldn't transmit packet\n"));
		return excessCollsns;
	} else
		return noErr;
}


/*
 *  Start UDP packet reception thread
 */

bool ether_start_udp_thread(int socket_fd)
{
	fd = socket_fd;
	udp_tunnel = true;
	return start_thread();
}


/*
 *  Stop UDP packet reception thread
 */

void ether_stop_udp_thread(void)
{
	stop_thread();
	fd = -1;
}


/*
 *  SLIRP output buffer glue
 */

#ifdef HAVE_SLIRP
int slirp_can_output(void)
{
	return 1;
}

void slirp_output(const uint8 *packet, int len)
{
	// Never block the slirp thread on a Mac that is not reading (masked
	// interrupts, driver closed): drop like a full receive ring.
	if (send(slirp_output_fd, packet, len, MSG_DONTWAIT) != len)
		ether_stat_rx_drop++;
}

// macbox: one select() over slirp's sockets *and* the Mac's frame queue, so
// a frame from the Mac is handled at once and an idle slirp sleeps (the
// original polled the queue and woke up every 2 ms even when idle).
void *slirp_receive_func(void *arg)
{
	const int in_fd = slirp_input_fds[0];
	bool dns_known = slirp_update_dns();
	time_t next_dns_try = 0;
	time_t last_dns_try = 0;
	// macbox: slirp_select_fill() returns -1 only when slirp has no timer
	// to run (no TCP socket, no IP fragment, no UDP socket that expires).
	// Then every event reaches select() through a descriptor (a frame from
	// the Mac on in_fd, the AppleTalk tap, which is opened before this
	// thread starts, a socket), so the select needs no timeout once the
	// host's DNS server is known. Until then (and a Mac without a network
	// never has one) it sleeps until the next retry: every 30 s, or at once
	// when the Mac sends a frame, at most every 2 s. Each wake once a
	// second cost a busy 16 MHz Mac about 0.4% of its time
	// (docs/background-wakes.md). MACBOX_SLIRP_IDLE_WAKE=1 or
	// /etc/macbox/no-quiet-wakes keeps the old wake once a second and the
	// retry every 5 s.
	const char *iw = getenv("MACBOX_SLIRP_IDLE_WAKE");
	const bool idle_wake = (iw && strcmp(iw, "0")) || access("/etc/macbox/no-quiet-wakes", F_OK) == 0;

	for (;;) {
		fd_set rfds, wfds, xfds;
		int nfds = -1;
		FD_ZERO(&rfds);
		FD_ZERO(&wfds);
		FD_ZERO(&xfds);
		int timeout = slirp_select_fill(&nfds, &rfds, &wfds, &xfds);
		FD_SET(in_fd, &rfds);
		if (in_fd > nfds)
			nfds = in_fd;
		const int at_fd = macbox_atalk_fd();	// macbox: AppleTalk tap
		if (at_fd >= 0) {
			FD_SET(at_fd, &rfds);
			if (at_fd > nfds)
				nfds = at_fd;
		}
		bool untimed = timeout < 0 && !idle_wake;
		if (untimed && !dns_known) {	// until the next DNS retry
			time_t now = time(NULL);
			timeout = next_dns_try > now ? (int)(next_dns_try - now) * 1000000 : 0;
			untimed = false;
		} else if (timeout < 0)		// nothing pending: wake once a second at most
			timeout = 1000000;
		struct timeval tv;
		tv.tv_sec = timeout / 1000000;
		tv.tv_usec = timeout % 1000000;
		int n = select(nfds + 1, &rfds, &wfds, &xfds, untimed ? NULL : &tv);
		if (n < 0) {
			FD_ZERO(&rfds);
			FD_ZERO(&wfds);
			FD_ZERO(&xfds);
		}
		bool from_mac = n > 0 && FD_ISSET(in_fd, &rfds);
		FD_CLR(in_fd, &rfds);
		bool from_tap = at_fd >= 0 && n > 0 && FD_ISSET(at_fd, &rfds);
		if (at_fd >= 0)
			FD_CLR(at_fd, &rfds);

		// macbox: AppleTalk frames from the tap join the Mac's receive
		// queue (and its gate) like slirp's output. Only AppleTalk: the
		// kernel may put other frames on the tap (none are expected).
		if (from_tap) {
			uint8 frame[1516];
			ssize_t len;
			for (int i = 0; i < 64 && (len = read(at_fd, frame, sizeof(frame))) > 0; i++) {
				if (!macbox_atalk_frame(frame, len))
					continue;
				ether_stat_at_rx++;
				slirp_output(frame, len);
			}
		}

		// Sockets and TCP timers first (the fd sets are only valid for the
		// sockets that existed at slirp_select_fill time) ...
		slirp_select_poll(&rfds, &wfds, &xfds);

		// ... then every frame the Mac has queued
		if (from_mac) {
			uint8 packet[1516];
			ssize_t len;
			while ((len = recv(in_fd, packet, sizeof(packet), MSG_DONTWAIT)) > 0)
				slirp_input(packet, len);
		}

		// No host resolver at start-up (DHCP still running)? Retry.
		if (!dns_known) {
			time_t now = time(NULL);
			if (now >= next_dns_try || (from_mac && !idle_wake && now >= last_dns_try + 2)) {
				last_dns_try = now;
				dns_known = slirp_update_dns();
				if (dns_known)
					printf("macbox: ether: host DNS server found, Mac DNS 10.0.2.3 forwards to it\n");
				else
					next_dns_try = now + (idle_wake ? 5 : 30);
			}
		}

		pthread_testcancel();
	}
	return NULL;
}
#else
int slirp_can_output(void)
{
	return 0;
}

void slirp_output(const uint8 *packet, int len)
{
}
#endif


/*
 *  macbox: wait until the Mac has run since its last transmit (see
 *  receive_func()). Always waits while the Mac thread is inside send()
 *  (tx_seq odd). Then, counted from when send() returned, by the class of
 *  the frame at the head of the receive queue (rx_frame_class()):
 *   - strict (ICMP, UDP, ARP, anything not TCP): MacTCP's ipctlEchoICMP
 *     and UDP/DNS requests must be queued before the reply arrives, or the
 *     reply is dropped. Required: rx_irqs_min (2) virtual interrupts, at
 *     least one of the tick thread's 60 Hz periods, and mainline progress
 *     (a trap at interrupt mask 0) observed after the first of those
 *     interrupts. Two interrupts alone are not proof that the Mac ran: a
 *     flag set again while the first handler runs gives a second interrupt
 *     right at its RTE, with no mainline code in between. Traps at mask 0
 *     cannot come from an interrupt handler, so progress seen after the
 *     first interrupt was taken means the interrupted code ran on.
 *   - TCP: rx_progress_min (2) traps at mask 0. TCP does not lose a segment
 *     that arrives early (MacTCP queues before it transmits, and anything
 *     lost is retransmitted), and holding every ACK for two ticks cost
 *     uploads 30-45% of their throughput.
 *   - transmit from a protocol handler called by ether_do_interrupt()
 *     (ACKs for received data), any class: rx_progress_min traps at mask 0;
 *     our next interrupt cannot be taken before that handler has returned.
 *  A frame that arrives when the last transmit is more than
 *  rx_gate_late_usec ago passes once the Mac has taken rx_irqs_min
 *  interrupts and made progress since. All counters count only what the Mac
 *  thread actually executes, so a CPU hog or the slirp thread running
 *  instead of the Mac does not open the gate (a wall-time delay did, on a
 *  slow single CPU). With the kernel fast path they include the kernel's
 *  counters (main_macbox.cpp); without them (MACBOX_PERSONALITY=nostats)
 *  strict frames wait for 2 tick periods instead. rx_turnaround_usec adds
 *  an optional wall-time floor. rx_gate_max_usec (strict; 1 s) and
 *  rx_gate_tcp_max_usec (200 ms) are last resorts (counted).
 *
 *  Only the head frame is classified; ether_do_interrupt() then delivers
 *  everything queued, so a strict frame queued behind a TCP segment can
 *  arrive early (rare: the tests ping with no TCP traffic running).
 */

enum { RX_STRICT, RX_TCP };

static int rx_frame_class(void)
{
	if (net_if_type != NET_IF_SLIRP)
		return RX_STRICT;
	uint8 h[34];
	ssize_t n = recv(fd, h, sizeof h, MSG_PEEK | MSG_DONTWAIT);
	if (n >= 34 && get16(h + 12) == 0x0800 && h[23] == 6)	// IPv4, TCP
		return RX_TCP;
	return RX_STRICT;
}

static void rx_gate(void)
{
	uint32 start = (uint32)GetTicks_usec();
	bool waited = false;
	int cls = rx_frame_class();
	bool counters = macbox_mac_counters_ok();
	uint32 cap = cls == RX_TCP && rx_gate_tcp_max_usec < rx_gate_max_usec ? rx_gate_tcp_max_usec : rx_gate_max_usec;
	bool marked = false, mainline = false;
	uint32 mark = 0;
	if (cls == RX_TCP)
		ether_stat_gate_tcp++;
	else
		ether_stat_gate_strict++;
	for (int i = 0;; i++) {
		uint32 seq = tx_seq;
		uint32 progress = macbox_mac_progress() - last_tx_progress;
		uint32 irqs = macbox_mac_irqs() - last_tx_irqs;
		uint32 ticks = macbox_tick_count() - last_tx_ticks;
		uint32 now = (uint32)GetTicks_usec();
		uint32 since_tx = now - last_tx_usec;
		// mainline progress after the first interrupt since the transmit
		if (!marked && irqs >= 1) {
			marked = true;
			mark = progress;
		} else if (marked && progress != mark)
			mainline = true;
		bool ran;
		if (!counters)
			ran = cls == RX_TCP || last_tx_in_irq || ticks >= 2;
		else if (last_tx_in_irq || cls == RX_TCP)
			ran = progress >= rx_progress_min;
		else
			ran = irqs >= rx_irqs_min && (mainline || (since_tx >= rx_gate_late_usec && progress >= 1)) &&
			      ticks >= 1;
		if (!(seq & 1) && seq == tx_seq &&
		    ((ran && since_tx >= rx_turnaround_usec) || since_tx >= cap))
			break;
		if (now - start >= cap) {
			ether_stat_gate_timeout++;
			break;
		}
		waited = true;
		// Let the Mac thread run. sched_yield() rather than a sleep: with
		// HZ=100 and no high-resolution timers any sleep lasts 10-20 ms.
		// If the Mac thread is not runnable, yielding returns at once, so
		// fall back to sleeping after a while.
		if (i < 100)
			sched_yield();
		else
			Delay_usec(1000);
	}
	if (waited)
		ether_stat_gate_wait++;
}

/*
 *  Packet reception thread
 */

static void *receive_func(void *arg)
{
	for (;;) {

		// Wait for packets to arrive
#if USE_POLL
		struct pollfd pf = {fd, POLLIN, 0};
		int res = poll(&pf, 1, -1);
		// macbox: a signal is not an error. glibc interrupts every thread
		// when macbox drops root (set*id() runs on all threads,
		// docs/accounts.md); this thread used to end there, and the Mac
		// never received another frame.
		if (res < 0 && errno == EINTR)
			continue;
#else
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		// A NULL timeout could cause select() to block indefinitely,
		// even if it is supposed to be a cancellation point [MacOS X]
		struct timeval tv = { 0, 20000 };
		int res = select(fd + 1, &rfds, NULL, NULL, &tv);
#ifdef HAVE_PTHREAD_TESTCANCEL
		pthread_testcancel();
#endif
		if (res == 0 || (res == -1 && errno == EINTR))
			continue;
#endif
		if (res <= 0)
			break;

#ifdef ENABLE_MACOSX_ETHERHELPER
		if (net_if_type == NET_IF_ETHERHELPER) {
			if (read_packet() < 1) {
				break;
			}
		}
#endif
		if (ether_driver_opened) {
			// Trigger Ethernet interrupt
			D(bug(" packet received, triggering Ethernet interrupt\n"));
			// macbox: receive gate. slirp answers in the same instant the
			// Mac sends (the Mac thread's send() wakes the slirp thread,
			// which wakes this one). An interrupt raised then is taken when
			// the driver's write call returns, before MacTCP has queued its
			// request, and MacTCP drops the reply (every ICMP echo timed
			// out). Real Ethernet is never that fast. So hold the interrupt
			// until the Mac has made progress since its last transmit
			// returned. Wall time alone is not enough: on a slow single CPU
			// the slirp thread can use it up while the Mac thread is still
			// inside send().
#ifdef MACBOX
			// The gate waits for guest progress. Wake a quiet application
			// before entering it, not just when the packet IRQ is posted.
			extern void MacboxWakeOnInput(void);
			MacboxWakeOnInput();
#endif
			rx_gate();
			SetInterruptFlag(INTFLAG_ETHER);
			TriggerInterrupt();

			// Wait for interrupt acknowledge by EtherInterrupt()
			sem_wait(&int_ack);
		} else
			Delay_usec(20000);
	}
	return NULL;
}


/*
 *  Ethernet interrupt - activate deferred tasks to call IODone or protocol handlers
 */

void ether_do_interrupt(void)
{
	// Call protocol handler for received packets
	EthernetPacket ether_packet;
	uint32 packet = ether_packet.addr();
	ssize_t length;
	in_ether_irq = true;	// macbox: see rx_gate()
	for (;;) {

#ifndef SHEEPSHAVER
		if (udp_tunnel) {

			// Read packet from socket
			struct sockaddr_in from;
			socklen_t from_len = sizeof(from);
			length = recvfrom(fd, Mac2HostAddr(packet), 1514, 0, (struct sockaddr *)&from, &from_len);
			if (length < 14)
				break;
			ether_udp_read(packet, length, &from);

		} else
#endif
#ifdef ENABLE_MACOSX_ETHERHELPER
		if (net_if_type == NET_IF_ETHERHELPER) {
			unsigned short *pkt_len;
			uint32 p = packet;

			pkt_len = (unsigned short *)packet_buffer;
			length = *pkt_len;
			memcpy(Mac2HostAddr(packet), pkt_len + 1, length);
			ether_dispatch_packet(p, length);
			break;
		} else
#endif
		{
#ifdef HAVE_LIBVDEPLUG
			if (net_if_type == NET_IF_VDE) {
				length = vde_recv(vde_conn, Mac2HostAddr(packet), 1514, 0);
			} else
#endif
			{
				// Read packet from sheep_net device
#if defined(__linux__)
				length = read(fd, Mac2HostAddr(packet), net_if_type == NET_IF_ETHERTAP ? 1516 : 1514);
#else
				length = read(fd, Mac2HostAddr(packet), 1514);
#endif
			}

			if (length < 14)
				break;

#if MONITOR
			bug("Receiving Ethernet packet:\n");
			for (int i=0; i<length; i++) {
				bug("%02x ", ReadMacInt8(packet + i));
			}
			bug("\n");
#endif

			// Pointer to packet data (Ethernet header)
			uint32 p = packet;
#if defined(__linux__)
			if (net_if_type == NET_IF_ETHERTAP) {
				p += 2;			// Linux ethertap has two random bytes before the packet
				length -= 2;
			}
#endif

			// Dispatch packet
			ether_dispatch_packet(p, length);
		}
	}
	in_ether_irq = false;
}

// Helper function for port forwarding
static int get_str_sep(char *buf, int buf_size, const char **pp, int sep)
{
	const char *p, *p1;
	int len;
	p = *pp;
	p1 = strchr(p, sep);
	if (!p1)
		return -1;
	len = p1 - p;
	p1++;
	if (buf_size > 0) {
		if (len > buf_size - 1)
			len = buf_size - 1;
		memcpy(buf, p, len);
		buf[len] = '\0';
	}
	*pp = p1;
	return 0;
}

// Set up port forwarding for slirp
static void slirp_add_redirs()
{
	int index = 0;
	const char *str;
	while ((str = PrefsFindString("redir", index++)) != NULL) {
		slirp_add_redir(str);
	}
}

// Add a port forward/redirection for slirp
static int slirp_add_redir(const char *redir_str)
{
	// code adapted from qemu source
	struct in_addr guest_addr = {0};
	int host_port, guest_port;
	const char *p;
	char buf[256];
	int is_udp;
	char *end;
	char str[256];

	p = redir_str;
	if (!p || get_str_sep(buf, sizeof(buf), &p, ':') < 0) {
		goto fail_syntax;
	}
	if (!strcmp(buf, "tcp") || buf[0] == '\0') {
		is_udp = 0;
	} else if (!strcmp(buf, "udp")) {
		is_udp = 1;
	} else {
		goto fail_syntax;
	}

	if (get_str_sep(buf, sizeof(buf), &p, ':') < 0) {
		goto fail_syntax;
	}
	host_port = strtol(buf, &end, 0);
	if (*end != '\0' || host_port < 1 || host_port > 65535) {
		goto fail_syntax;
	}

	if (get_str_sep(buf, sizeof(buf), &p, ':') < 0) {
		goto fail_syntax;
	}
	// 0.0.0.0 doesn't seem to work, so default to a client address
	// if none is specified
	if (buf[0] == '\0' ?
			!inet_aton(CTL_LOCAL, &guest_addr) :
			!inet_aton(buf, &guest_addr)) {
		goto fail_syntax;
	}

	guest_port = strtol(p, &end, 0);
	if (*end != '\0' || guest_port < 1 || guest_port > 65535) {
		goto fail_syntax;
	}

	if (slirp_redir(is_udp, host_port, guest_addr, guest_port) < 0) {
		sprintf(str, "could not set up host forwarding rule '%s'", redir_str);
		WarningAlert(str);
		return -1;
	}
	return 0;

 fail_syntax:
	sprintf(str, "invalid host forwarding rule '%s'", redir_str);
	WarningAlert(str);
	return -1;
}

#ifdef ENABLE_MACOSX_ETHERHELPER
static int get_mac_address(const char* dev, unsigned char *addr)
{
	struct ifaddrs *ifaddrs, *next;
	int ret = -1;
#ifdef __APPLE__
	struct sockaddr_dl *sa;
#endif

#ifdef __linux__
	struct sockaddr_ll *sa;
#endif
	if (getifaddrs(&ifaddrs) != 0) {
		perror("getifaddrs");
		return -1;
	}

	next = ifaddrs;
	while (next != NULL) {
		switch (next->ifa_addr->sa_family) {
#ifdef __APPLE__
		case AF_LINK:
			if (!strcmp(dev, next->ifa_name)) {
				sa = (struct sockaddr_dl *)next->ifa_addr;
				memcpy(addr, LLADDR(sa), 6);
				ret = 0;
			}
			break;
#endif

#ifdef __linux__
		case AF_PACKET:
			if (!strcmp(dev, next->ifa_name)) {
				sa = (struct sockaddr_ll *)next->ifa_addr;
				memcpy(addr, sa->sll_addr, 6);
				ret = 0;
			}
			break;
#endif
		default:
			break;
		}
		next = next->ifa_next;
	}

	freeifaddrs(ifaddrs);

	return ret;
}

static bool open_ether_helper(const std::string &if_name)
{
	FILE *fp;
	char str[64];
	std::string dev_name;
	size_t pos;

	fp = run_tool(if_name.c_str(), "etherhelpertool");
	if (fp == NULL) {
		snprintf(str, sizeof(str), "Unable to run ether helper helper tool.");
		WarningAlert(str);
		return false;
	}

	pos = if_name.find('/');
	dev_name = if_name;
	if(pos != if_name.npos) {
		dev_name.erase(pos);
	}

	if(strncmp(if_name.c_str(), "tap", 3) != 0) {
		if (get_mac_address(dev_name.c_str(), ether_addr) != 0) {
			snprintf(str, sizeof(str), "Unable to find interface %s.",
				 dev_name.c_str());
			WarningAlert(str);
			return false;
		}
	} else {
		/* There is something special about this address. */
		pid_t p = getpid();
		ether_addr[0] = 0xfe;
		ether_addr[1] = 0xfd;
		ether_addr[2] = p >> 24;
		ether_addr[3] = p >> 16;
		ether_addr[4] = p >> 8;
		ether_addr[5] = p;
	}

	fd = dup(fileno(fp));
	fclose(fp);

	if (start_thread() == false) {
		close(fd);
		fd = -1;
		return false;
	}

	return true;
}

static int read_packet()
{
	int index;
	unsigned short *pkt_len;
	int ret = -1;

	pkt_len = (unsigned short *)packet_buffer;

	index = 0;
	while (1) {
		if (index < 2) {
			ret = read(fd, packet_buffer + index, 2 - index);
		} else {
			ret = read(fd, packet_buffer + index, *pkt_len - index + 2);
		}

		if (ret < 1) {
			fprintf(stderr, "%s: read() returned %d.\n", __func__, ret);
			break;
		}

		index += ret;

		if (index > 1) {
			if (*pkt_len > (sizeof(packet_buffer) + 2)) {
				fprintf(stderr, "%s: pkt_len (%d) too large.\n", __func__, *pkt_len);
				break;
			}

			if (index == (*pkt_len + 2)) {
				ret = *pkt_len;
				break;
			}
		}
	}

	return ret;
}

#endif


/*
 *  macbox snapshot (docs/snapshots.md): Mac driver globals and the attached
 *  protocol handlers. The network itself (slirp and its connections) starts
 *  afresh in a restored instance.
 */

#include "snapshot.h"

bool EtherSnapshotSave(SnapBuf &b)
{
	if (PrefsFindBool("udptunnel")) {
		snapshot_refusal = "AppleTalk UDP tunnel";
		return false;
	}
	b.u32(ether_data);
	b.u32(net_protocols.size());
	for (map<uint16, uint32>::iterator i = net_protocols.begin(); i != net_protocols.end(); ++i) {
		b.u16(i->first);
		b.u32(i->second);
	}
	return true;
}

bool EtherSnapshotRestore(SnapReader &r)
{
	ether_data = r.u32();
	uint32 n = r.u32();
	net_protocols.clear();
	for (uint32 i = 0; i < n && !r.bad; i++) {
		uint16 type = r.u16();
		net_protocols[type] = r.u32();
	}
	return r.done();
}

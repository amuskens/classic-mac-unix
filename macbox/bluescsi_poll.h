#ifndef BLUESCSI_POLL_H
#define BLUESCSI_POLL_H
/* When bluescsi-wifi next asks an adapter for received frames.
 *
 * Every poll is a whole SCSI command. On a Quadra 610 one costs whatever
 * is running about 9 ms, most of it with interrupts masked, so 22 idle
 * polls a second took 20% of the processor (docs/quadra-speed.md). The
 * firmware has no interrupt and no way to ask how much is waiting.
 *
 * Kept free of system calls for the host test tools/speed/wifi-poll-test.c. */

/* The firmware ends a reply once it holds this many frame bytes and
 * clears the "more" flag of its last frame, even with frames left. Its
 * ring holds 19 frames. One more empties it. */
#define WIFI_REPLY_CAP 3048
#define WIFI_POLL_FAST 20
#define WIFI_POLL_BACKLOG 4

struct wifi_poll {
	int idle_ms;    /* current interval between idle polls */
	int idle_max;   /* its ceiling on the adapter that carries the network */
	int standby_ms; /* its ceiling on a standby adapter, 0 to treat it like any other */
	int old;        /* BLUESCSI_WIFI_FAST_POLL=1: the policy before this file */
};

/* A read returned `frames` frames of `bytes` bytes in total. `unicast` is
 * set if one was addressed to this adapter alone. `standby` is set while
 * this interface has no IPv4 address and another interface has one.
 * Returns the milliseconds until the next read. */
static inline int wifi_poll_next(struct wifi_poll *p, int unicast, int frames, int bytes, int standby)
{
	if (p->old) {
		/* Any frame, broadcast included, restarted fast polling and
		 * was followed by a second read one millisecond later. */
		if (frames) p->idle_ms = WIFI_POLL_FAST;
		else if (p->idle_ms < 100) p->idle_ms += 10;
		return frames ? 1 : p->idle_ms;
	}
	int max = standby && p->standby_ms > p->idle_max ? p->standby_ms : p->idle_max;
	int full = bytes >= WIFI_REPLY_CAP;
	if (unicast) {
		p->idle_ms = WIFI_POLL_FAST;
	} else if (!standby && (full || frames >= WIFI_POLL_BACKLOG)) {
		/* Broadcast chatter must not keep an idle Mac polling at full
		 * rate, but the ring must not fill either. */
		p->idle_ms /= 2;
	} else {
		p->idle_ms += p->idle_ms < 100 ? 10 : 25;
	}
	if (p->idle_ms > max) p->idle_ms = max;
	if (p->idle_ms < WIFI_POLL_FAST) p->idle_ms = WIFI_POLL_FAST;
	/* Nobody consumes a standby adapter's broadcasts. Leave the rest. */
	return unicast || (full && !standby) ? 1 : p->idle_ms;
}

/* A frame was sent: a reply is likely. Returns the latest next read. */
static inline int wifi_poll_sent(struct wifi_poll *p)
{
	p->idle_ms = WIFI_POLL_FAST;
	return 10;
}
#endif

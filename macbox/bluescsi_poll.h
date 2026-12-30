#ifndef BLUESCSI_POLL_H
#define BLUESCSI_POLL_H
/* When bluescsi-wifi next asks an adapter for received frames.
 *
 * Every poll is a whole SCSI command. On a Quadra 610 idle polling by
 * two workers (63 ESP interrupts a second, an estimated 22 commands) took
 * about 20% of the processor from a computing process, roughly 9 ms a
 * command. Where that time goes, selection with interrupts masked or the
 * worker itself, has not been measured (docs/quadra-speed.md). The
 * firmware has no interrupt and no way to ask how much is waiting.
 *
 * Kept free of system calls for the host test tools/speed/wifi-poll-test.c. */

/* The firmware ends a reply once it holds this many frame bytes and
 * clears the "more" flag of its last frame, even with frames left. Its
 * ring has 20 slots and holds 19 frames. The 20th empties it, so a read
 * returns the count modulo 20 and cannot show that the ring wrapped. */
#define WIFI_REPLY_CAP 3048
#define WIFI_POLL_FAST 20
#define WIFI_POLL_BACKLOG 4
#define WIFI_POLL_READ 10    /* what a read itself takes, about */
#define WIFI_POLL_SAFE 8     /* frames an idle window may collect at the rate just seen */
#define WIFI_POLL_CHECK 40   /* the short window that settles a suspected wrap */
#define WIFI_POLL_CHECK_EVERY 2000
#define WIFI_POLL_SKEW 16

struct wifi_poll {
	int idle_ms;    /* current interval between idle polls */
	int idle_max;   /* its ceiling on the adapter that carries the network */
	int standby_ms; /* its ceiling on a standby adapter, 0 to treat it like any other */
	int old;        /* BLUESCSI_WIFI_FAST_POLL=1: the policy before this file */
	int last_ms;    /* the wait before the read now reported, 0 if unknown */
	int check_ms;   /* time since the last short window */
	int odd;        /* every other silent window is a little shorter */
	int quiet_standby; /* a standby adapter's ceiling under the quiet hint, 0 for WIFI_QUIET_STANDBY */
	int ramp;       /* percent each read without news multiplies the interval by, 0 to add 10 or 25 ms (wifi_poll_ramp) */
};

/* The quiet ramp. Without it the interval climbs by 10 ms a read to
 * 100 ms and by 25 ms after that: from 20 ms to the quiet hint's 1 s
 * ceiling takes 44 reads and about 20 s. Each of them is a SCSI command
 * (two ESP interrupts or more) taken from a computing Mac, and every
 * frame for this Mac or sent, a window opened over RFB or one key,
 * starts the climb again. On the Quadra 610 that was about 15 reads in
 * a 5 s Speedometer CPU test after the Return that started it.
 *
 * While desk's quiet hint is shown and the Mac it is for says it is busy
 * (DESK_BUSY: no idle point for 500 ms, /run/desk/busy), the worker sets
 * `ramp` when turned on, at 150: the interval grows half again a read, 20, 30,
 * 45, 67 ... 757 ms, and reaches 1 s in 10 reads and about 2.3 s. Only
 * reads that bring nothing for this Mac grow it. The rules that shorten
 * it apply as before and after the growth: a frame for this Mac or one
 * sent (20 ms), a backlog (half), and WIFI_POLL_SAFE, so no window may
 * collect more than 8 frames at the rate just seen. The short check
 * window after a long one is unchanged. What it costs: a frame that
 * comes 2 to 20 s after the last one waits up to 1 s instead of less
 * (none waits longer than the ceiling), and broadcast chatter that
 * starts in that time can lose more frames before the rate rule sees it
 * (wifi-poll-test.c bounds both).
 *
 * The busy hint comes 0.5 s after the Mac's last idle point and goes at
 * the next one, and Speedometer reaches an idle point every 1 to 2 s to
 * draw its counter, so in a CPU test the ramp takes part only between
 * them: the host test counts about 15 to 17 reads in the 5 s instead of
 * 12, against 23 linear.
 *
 * WIFI_QUIET_RAMP is the factor to use; until an A/B on the Quadra shows
 * it pays, the worker's default is WIFI_QUIET_RAMP_DEFAULT, 0 (linear),
 * and BLUESCSI_WIFI_QUIET_RAMP or /etc/bluescsi-wifi-quiet-ramp turns it
 * on (macbox/bluescsi-wifi.c). */
#define WIFI_QUIET_RAMP 150
#define WIFI_QUIET_RAMP_DEFAULT 0
static inline int wifi_poll_ramp(const struct wifi_poll *p)
{
	if (p->ramp > 100 && !p->old) {
		int next = p->idle_ms * p->ramp / 100;
		return next > p->idle_ms + 10 ? next : p->idle_ms + 10;
	}
	return p->idle_ms + (p->idle_ms < 100 ? 10 : 25);
}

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
	/* These frames arrived in about `span` ms, unless the read followed
	 * the last one at once and only fetched what that one left. */
	int span = p->last_ms > 1 ? p->last_ms + WIFI_POLL_READ : 0;
	if (p->check_ms < WIFI_POLL_CHECK_EVERY) p->check_ms += p->last_ms + WIFI_POLL_READ;
	if (unicast) {
		p->idle_ms = WIFI_POLL_FAST;
	} else if (!standby && (full || frames >= WIFI_POLL_BACKLOG)) {
		/* Broadcast chatter must not keep an idle Mac polling at full
		 * rate, but the ring must not fill either. */
		p->idle_ms /= 2;
	} else {
		p->idle_ms = wifi_poll_ramp(p);
	}
	if (p->idle_ms > max) p->idle_ms = max;
	/* Never wait so long that, at the rate just seen, the next window
	 * could come near the 20 frames that empty the ring. */
	if (!standby && frames && span) {
		int safe = WIFI_POLL_SAFE * span / frames - WIFI_POLL_READ;
		if (p->idle_ms > safe) p->idle_ms = safe;
	}
	if (p->idle_ms < WIFI_POLL_FAST) p->idle_ms = WIFI_POLL_FAST;
	/* Nobody consumes a standby adapter's broadcasts. Leave the rest. */
	int wait = unicast || (full && !standby) ? 1 : p->idle_ms;
	/* A few frames after a long window may be all that a wrapped ring
	 * kept. One short window, in which it cannot wrap, shows the true
	 * rate, and the rule above then shortens the interval. Rationed,
	 * so that the odd broadcast on a quiet LAN costs little. */
	if (!standby && frames && frames < WIFI_POLL_BACKLOG && span > 100 &&
	    wait > WIFI_POLL_CHECK && p->check_ms >= WIFI_POLL_CHECK_EVERY) {
		wait = WIFI_POLL_CHECK;
		p->check_ms = 0;
	}
	/* A steady rate that fills the ring exactly once per window would
	 * leave nothing to see, read after read. It cannot do that to
	 * windows of two lengths. */
	if (!standby && !frames && wait >= 100 && (p->odd ^= 1)) wait -= WIFI_POLL_SKEW;
	p->last_ms = wait;
	return wait;
}

/* desk's quiet hint (/run/desk/quiet, docs/quadra-speed.md "Quiet
 * host"): while a Mac is the active window, idle reads come at most every
 * `quiet_ms` instead of the normal ceiling, and a standby adapter reads
 * every `quiet_standby` ms (WIFI_QUIET_STANDBY unless set). On the Quadra
 * the reads took about 7% of a computing Mac. Everything that shortens
 * the interval still does: a frame for this Mac or one sent, a backlog,
 * and the rate rule that keeps the ring from wrapping. So a ping or an
 * SSH keystroke waits at most one quiet window, and then the adapter is
 * fast again. `base_idle` and `base_standby` are the ceilings without the
 * hint; quiet_ms 0 ignores it. Leaving quiet mode brings the interval
 * back down at once.
 *
 * A standby adapter is a spare without an address while another
 * interface has one: nothing reads its frames, so under the hint it is
 * all but parked. With two adapters on the Quadra the spare was half of
 * the polling. It was read every 5 s under the first version of the
 * hint; now every 10 s, and its status every 10 s instead of 3 s
 * (wifi_refresh_ms). BLUESCSI_WIFI_QUIET_STANDBY_MS=5000 gives the first
 * version back. */
#define WIFI_QUIET_STANDBY 10000
#define WIFI_QUIET_STANDBY_FIRST 5000
#define WIFI_REFRESH 3000
#define WIFI_REFRESH_BUSY 400
static inline int wifi_quiet_standby(const struct wifi_poll *p)
{
	return p->quiet_standby > 0 ? p->quiet_standby : WIFI_QUIET_STANDBY;
}
static inline void wifi_poll_quiet(struct wifi_poll *p, int quiet, int quiet_ms,
                                   int base_idle, int base_standby)
{
	int on = quiet && quiet_ms > base_idle && !p->old;
	int spare = wifi_quiet_standby(p);
	p->idle_max = on ? quiet_ms : base_idle;
	p->standby_ms = on && base_standby && base_standby < spare ? spare : base_standby;
	if (p->idle_ms > p->idle_max) p->idle_ms = p->idle_max;
}

/* When to ask the adapter for its state (link, scan, join) again: soon
 * while it scans or joins, every 3 s otherwise, and for a standby
 * adapter under the quiet hint as seldom as it reads. The quiet hint and
 * the standby state are themselves looked at then. */
static inline int wifi_refresh_ms(const struct wifi_poll *p, int busy, int quiet, int standby)
{
	if (busy) return WIFI_REFRESH_BUSY;
	int spare = wifi_quiet_standby(p);
	if (quiet && standby && !p->old && p->standby_ms && spare > WIFI_QUIET_STANDBY_FIRST)
		return spare;
	return WIFI_REFRESH;
}

/* A frame was sent: a reply is likely. Returns the latest next read. */
static inline int wifi_poll_sent(struct wifi_poll *p)
{
	p->idle_ms = WIFI_POLL_FAST;
	p->last_ms = 0; /* the caller reads sooner than was planned */
	return 10;
}
/* Which adapter carries the network. Automatic DHCP gives one interface
 * an address (lease() in bluescsi-wifi.c), so the first adapter to ask
 * keeps the network until it loses its link. bswifi0 is the one meant to
 * carry it: the first adapter found, or the first associated one at
 * probe time. A spare that joined sooner must not take its place. */
#define WIFI_PRIMARY_GRACE 45000 /* ms bswifi0 gets to ask first */

struct wifi_peers {
	int primary;         /* this is bswifi0 */
	int own_addr;        /* this interface has an IPv4 address */
	int other_addr;      /* eth0 or another bswifi interface has one */
	int primary_present; /* this is a spare and bswifi0 exists */
	int primary_wait;    /* ms this spare has seen bswifi0 without an address */
};

/* Polled once a second: a spare without an address while another
 * interface has one. bswifi0 is never slowed, so it finds its lease and
 * stays reachable at once whatever the spares do. */
static inline int wifi_standby(const struct wifi_peers *w, int link_up)
{
	return link_up && !w->primary && !w->own_addr && w->other_addr;
}

/* May this adapter ask for an automatic address now? Not while any
 * interface has one, and a spare not until bswifi0 has been without one
 * for the grace: at boot, while it joins and asks, and after it lost
 * its link, in case it comes back. */
static inline int wifi_may_lease(const struct wifi_peers *w)
{
	if (w->own_addr || w->other_addr) return 0;
	return w->primary || !w->primary_present || w->primary_wait >= WIFI_PRIMARY_GRACE;
}
#endif

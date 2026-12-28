/* Host: cc -O2 -Wall tools/speed/wifi-poll-test.c -o /tmp/wifi-poll-test && /tmp/wifi-poll-test */
#include "../../macbox/bluescsi_poll.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

/* Reads in `ms` of silence. A read takes about 10 ms itself. */
static int quiet_reads(struct wifi_poll *p, int ms, int standby)
{
	int n = 0;
	for (int t = 0; t < ms; n++) t += 10 + wifi_poll_next(p, 0, 0, 0, standby);
	return n;
}

/* Small broadcast frames at `rate` a second for `secs` seconds, with
 * nothing for this Mac, into the firmware's ring: 20 slots, and the 20th
 * frame empties it (scsiNetworkEnqueue). Returns the frames lost after
 * the first `grace` ms, and the reads in the last ten seconds. */
static int chatter(struct wifi_poll *p, int rate, int standby, int secs, int grace, int *reads)
{
	int lost = 0, held = 0, wait = wifi_poll_next(p, 0, 0, 0, standby);
	*reads = 0;
	for (int t = 0, owed = 0; t < secs * 1000;) {
		t += wait + 10;
		owed += (wait + 10) * rate;
		for (; owed >= 1000; owed -= 1000)
			if (++held == 20) {
				if (t > grace) lost += 20;
				held = 0;
			}
		if (t > (secs - 10) * 1000) ++*reads;
		wait = wifi_poll_next(p, 0, held, held * 64, standby);
		held = 0;
	}
	return lost;
}

/* Two adapters on one board, as on the Quadra 610: bswifi0 (the primary)
 * and bswifi1 (a spare), with no eth0. Each joins the network from the
 * board's INI at `join` ms, loses it at `drop` ms (0: never) and joins
 * again at `rejoin` ms (0: never). A worker tries lease() at most every
 * 3 s, DHCP takes 3 s, one runs at a time, and the lease script's address
 * stays until the link drops (bluescsi-wifi.c). Steps of 100 ms. */
struct worker { int join, drop, rejoin, link, addr, dhcp_end, dhcp_after, pending, seen, standby_ms, slowed_primary; };

static void boot(struct worker *w, int secs)
{
	int lock = 0;
	for (int t = 0; t < secs * 1000; t += 100) {
		for (int i = 0; i < 2; i++) {
			struct worker *a = &w[i], *o = &w[!i];
			int link = t >= a->join && !(a->drop && t >= a->drop && !(a->rejoin && t >= a->rejoin));
			if (link && !a->link) a->pending = 1;
			if (!link && a->link) { a->addr = 0; if (a->dhcp_end) a->dhcp_end = 0, lock = 0; }
			a->link = link;
			if (a->dhcp_end && t >= a->dhcp_end) a->addr = 1, a->dhcp_end = 0, lock = 0;
			/* The spare watches bswifi0 from its own process. */
			if (i) a->seen = o->addr ? 0 : a->seen + 100;
			struct wifi_peers p = {!i, a->addr, o->addr, i, i ? a->seen : 0};
			if (wifi_standby(&p, a->link)) {
				a->standby_ms += 100;
				if (!i) a->slowed_primary = 1;
			}
			if (a->link && a->pending && t >= a->dhcp_after && !a->dhcp_end) {
				a->dhcp_after = t + 3000;
				if (!lock && wifi_may_lease(&p)) lock = 1, a->dhcp_end = t + 3000, a->pending = 0;
			}
		}
	}
}

int main(void)
{
	const struct wifi_poll normal = {WIFI_POLL_FAST, 250, 1000, 0, 0, 0, 0};
	const struct wifi_poll old = {WIFI_POLL_FAST, 250, 1000, 1, 0, 0, 0};
	struct wifi_poll p = normal;
	int reads;

	/* Silence: 30, 40 ... 100, 125 ... 250, then 250 for good. From
	 * 100 ms up every other silent window is 16 ms shorter. */
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 30);
	for (int i = 0; i < 6; i++) wifi_poll_next(&p, 0, 0, 0, 0);
	assert(p.idle_ms == 90 && wifi_poll_next(&p, 0, 0, 0, 0) == 100 - WIFI_POLL_SKEW);
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 125);
	for (int i = 0; i < 21; i++) wifi_poll_next(&p, 0, 0, 0, 0);
	assert(p.idle_ms == 250 && wifi_poll_next(&p, 0, 0, 0, 0) == 250);
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 250 - WIFI_POLL_SKEW);
	assert(quiet_reads(&p, 10000, 0) == 40);

	/* One broadcast frame after a long window may be what a wrapped
	 * ring kept: look again 40 ms later, at most once in two seconds.
	 * Nothing then means a quiet LAN, and nothing changes. */
	assert(wifi_poll_next(&p, 0, 1, 64, 0) == WIFI_POLL_CHECK && p.idle_ms == 250);
	wifi_poll_next(&p, 0, 0, 0, 0);
	assert(wifi_poll_next(&p, 0, 1, 64, 0) == 250);
	assert(quiet_reads(&p, 2000, 0) == 8);
	/* Four frames in that short window are 80 a second, 20 in 250 ms:
	 * the interval drops to what collects eight. */
	assert(wifi_poll_next(&p, 0, 2, 128, 0) == WIFI_POLL_CHECK);
	assert(wifi_poll_next(&p, 0, 4, 256, 0) == 90 && p.idle_ms == 90);
	quiet_reads(&p, 3000, 0);
	assert(p.idle_ms == 250);
	/* A frame for this Mac: read again at once, then every 20 ms. */
	assert(wifi_poll_next(&p, 1, 1, 64, 0) == 1 && p.idle_ms == 20);
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 30);
	/* A frame sent has the same effect, with the read due in 10 ms. */
	p.idle_ms = 250;
	assert(wifi_poll_sent(&p) == 10 && p.idle_ms == 20);

	/* A reply that reached the firmware's limit leaves frames behind:
	 * read again at once, and more often from now on. */
	p.idle_ms = 250;
	assert(wifi_poll_next(&p, 0, 2, WIFI_REPLY_CAP, 0) == 1 && p.idle_ms == 125);
	/* Several small frames: the ring was filling. Never under 20 ms. */
	assert(wifi_poll_next(&p, 0, 4, 256, 0) == 62);
	assert(wifi_poll_next(&p, 0, 3, 192, 0) == 72);
	for (int i = 0; i < 8; i++) assert(wifi_poll_next(&p, 0, 19, 19 * 64, 0) >= 20);
	assert(p.idle_ms == 20);

	/* Broadcast chatter with nothing for this Mac, from fast polling
	 * and from the idle ceiling, where a wrapped ring looks like a
	 * quiet one. */
	for (int rate = 1; rate <= 200; rate++) {
		p = normal;
		int lost = chatter(&p, rate, 0, 60, 0, &reads);
		if (getenv("WIFI_POLL_TABLE")) printf("%3d/s from 20 ms: lost %d, %d reads", rate, lost, reads);
		assert(lost == 0);
		if (rate <= 4) assert(reads <= 44); /* a quiet LAN: 4 a second */
		p = normal;
		p.idle_ms = p.last_ms = p.idle_max;
		p.check_ms = WIFI_POLL_CHECK_EVERY; /* after a long silence */
		lost = chatter(&p, rate, 0, 60, 0, &reads);
		if (getenv("WIFI_POLL_TABLE")) printf("; from 250 ms: lost %d, %d reads\n", lost, reads);
		/* The windows before the short one can still wrap: at most
		 * five rings' worth, once, however long the chatter lasts. */
		assert(lost <= 100);
		if (rate <= 4) assert(reads <= 44);
	}
	/* The old policy read a second time after every frame. */
	p = old;
	chatter(&p, 2, 0, 20, 0, &reads);
	assert(reads > 130);

	/* Standby: one read a second, whatever is broadcast. */
	p = normal;
	assert(quiet_reads(&p, 30000, 1) < 60);
	assert(p.idle_ms == 1000 && quiet_reads(&p, 10000, 1) == 10);
	assert(wifi_poll_next(&p, 0, 19, 19 * 64, 1) == 1000);
	assert(wifi_poll_next(&p, 0, 2, WIFI_REPLY_CAP, 1) == 1000);
	/* It still answers a frame of its own at once, */
	assert(wifi_poll_next(&p, 1, 1, 64, 1) == 1 && p.idle_ms == 20);
	/* and returns to the normal ceiling when it takes over. */
	p.idle_ms = 1000;
	assert(wifi_poll_next(&p, 0, 0, 0, 0) >= 250 - WIFI_POLL_SKEW && p.idle_ms == 250);
	/* BLUESCSI_WIFI_STANDBY_MS=0: an adapter like any other. */
	p = normal;
	p.standby_ms = 0;
	quiet_reads(&p, 30000, 1);
	assert(p.idle_ms == 250);
	/* BLUESCSI_WIFI_IDLE_MS=100: the earlier ceiling. */
	p = normal;
	p.idle_max = 100;
	quiet_reads(&p, 30000, 0);
	assert(p.idle_ms == 100);

	/* desk's quiet hint: idle reads every second at most, a standby
	 * adapter every 10 s; a frame for this Mac is fast at once. */
	p = normal;
	wifi_poll_quiet(&p, 1, 1000, 250, 1000);
	assert(p.idle_max == 1000 && p.standby_ms == WIFI_QUIET_STANDBY);
	quiet_reads(&p, 60000, 0);
	assert(p.idle_ms == 1000 && quiet_reads(&p, 10000, 0) <= 11);
	assert(wifi_poll_next(&p, 1, 1, 64, 0) == 1 && p.idle_ms == 20);
	quiet_reads(&p, 3000000, 1); /* it climbs 25 ms a read */
	assert(p.idle_ms == WIFI_QUIET_STANDBY);
	/* Broadcast chatter while quiet: the ring rule still holds. */
	for (int rate = 1; rate <= 200; rate++) {
		p = normal;
		wifi_poll_quiet(&p, 1, 1000, 250, 1000);
		assert(chatter(&p, rate, 0, 60, 0, &reads) == 0);
		if (rate <= 2) assert(reads <= 22);
		p = normal;
		wifi_poll_quiet(&p, 1, 1000, 250, 1000);
		p.idle_ms = p.last_ms = p.idle_max;
		p.check_ms = WIFI_POLL_CHECK_EVERY;
		/* Chatter that starts after a quiet 1 s window can wrap the
		 * ring for longer before the short window sees it: from
		 * about 60 broadcasts a second, up to 500 frames (2.5 s of
		 * them), once. Normal polling loses at most 100. */
		assert(chatter(&p, rate, 0, 60, 0, &reads) <= 500);
	}
	/* The hint goes: the normal ceilings, the interval down at once. */
	wifi_poll_quiet(&p, 0, 1000, 250, 1000);
	assert(p.idle_max == 250 && p.standby_ms == 1000 && p.idle_ms <= 250);
	/* BLUESCSI_WIFI_QUIET_MS=0, or a ceiling already above it: no change. */
	p = normal;
	wifi_poll_quiet(&p, 1, 0, 250, 1000);
	assert(p.idle_max == 250 && p.standby_ms == 1000);
	wifi_poll_quiet(&p, 1, 1000, 2000, 0);
	assert(p.idle_max == 2000 && p.standby_ms == 0);
	p = old;
	wifi_poll_quiet(&p, 1, 1000, 250, 1000);
	assert(p.idle_max == 250);

	/* A spare under the hint: its status every 10 s too; busy, the
	 * carrier and no hint keep the 3 s or 0.4 s. */
	p = normal;
	assert(wifi_refresh_ms(&p, 0, 0, 0) == WIFI_REFRESH);
	assert(wifi_refresh_ms(&p, 0, 1, 0) == WIFI_REFRESH);
	assert(wifi_refresh_ms(&p, 0, 0, 1) == WIFI_REFRESH);
	assert(wifi_refresh_ms(&p, 0, 1, 1) == WIFI_QUIET_STANDBY);
	assert(wifi_refresh_ms(&p, 1, 1, 1) == WIFI_REFRESH_BUSY);
	/* BLUESCSI_WIFI_QUIET_STANDBY_MS=5000: the first version of the hint. */
	p = normal;
	p.quiet_standby = WIFI_QUIET_STANDBY_FIRST;
	wifi_poll_quiet(&p, 1, 1000, 250, 1000);
	assert(p.standby_ms == 5000 && wifi_refresh_ms(&p, 0, 1, 1) == WIFI_REFRESH);
	/* No standby ceiling (BLUESCSI_WIFI_STANDBY_MS=0) or the old policy:
	 * the spare is not parked. */
	p = normal;
	p.standby_ms = 0;
	wifi_poll_quiet(&p, 1, 1000, 250, 0);
	assert(p.standby_ms == 0 && wifi_refresh_ms(&p, 0, 1, 1) == WIFI_REFRESH);
	p = old;
	assert(wifi_refresh_ms(&p, 0, 1, 1) == WIFI_REFRESH);

	/* BLUESCSI_WIFI_FAST_POLL=1: the earlier policy exactly. */
	p = old;
	for (int i = 0; i < 30; i++) wifi_poll_next(&p, 0, 0, 0, 1);
	assert(p.idle_ms == 100 && wifi_poll_next(&p, 0, 0, 0, 1) == 100);
	assert(wifi_poll_next(&p, 0, 1, 64, 0) == 1 && p.idle_ms == 20);
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 30);

	/* The boot seen on the Quadra: the spare (SCSI ID 4) joins first and
	 * must not take the address meant for bswifi0 (SCSI ID 2), and
	 * bswifi0 must never be polled slowly while it waits for it. */
	struct worker w[2] = {{.join = 15000}, {.join = 5000}};
	boot(w, 120);
	assert(!w[0].slowed_primary);
	assert(w[0].addr && !w[1].addr);
	assert(w[1].standby_ms > 60000); /* the idle spare still saves its reads */
	/* The other order, as on a usual boot. */
	struct worker same[2] = {{.join = 5000}, {.join = 6000}};
	boot(same, 60);
	assert(same[0].addr && !same[1].addr && !same[0].slowed_primary);
	/* bswifi0 never joins: the spare takes over after the grace. */
	struct worker alone[2] = {{.join = 1 << 30}, {.join = 5000}};
	boot(alone, 120);
	assert(alone[1].addr && !alone[0].addr);
	/* bswifi0 loses the network for a few seconds: it keeps its address
	 * role, the spare does not step in. */
	struct worker blip[2] = {{.join = 5000, .drop = 60000, .rejoin = 70000}, {.join = 5000}};
	boot(blip, 120);
	assert(blip[0].addr && !blip[1].addr && !blip[0].slowed_primary);
	/* bswifi0 loses it for good: the spare carries the network. */
	struct worker lost[2] = {{.join = 5000, .drop = 60000}, {.join = 5000}};
	boot(lost, 180);
	assert(lost[1].addr && !lost[0].addr);

	puts("BlueSCSI Wi-Fi poll policy passed.");
	return 0;
}

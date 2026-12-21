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

	/* BLUESCSI_WIFI_FAST_POLL=1: the earlier policy exactly. */
	p = old;
	for (int i = 0; i < 30; i++) wifi_poll_next(&p, 0, 0, 0, 1);
	assert(p.idle_ms == 100 && wifi_poll_next(&p, 0, 0, 0, 1) == 100);
	assert(wifi_poll_next(&p, 0, 1, 64, 0) == 1 && p.idle_ms == 20);
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 30);

	puts("BlueSCSI Wi-Fi poll policy passed.");
	return 0;
}

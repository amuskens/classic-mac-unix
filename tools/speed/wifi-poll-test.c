/* Host: cc -O2 -Wall tools/speed/wifi-poll-test.c -o /tmp/wifi-poll-test && /tmp/wifi-poll-test */
#include "../../macbox/bluescsi_poll.h"
#include <assert.h>
#include <stdio.h>

/* Reads in `ms` of silence. A read takes about 10 ms itself. */
static int quiet_reads(struct wifi_poll *p, int ms, int standby)
{
	int n = 0;
	for (int t = 0; t < ms; n++) t += 10 + wifi_poll_next(p, 0, 0, 0, standby);
	return n;
}

/* Small broadcast frames at `rate` a second, with nothing for this Mac.
 * Returns the most frames ever waiting in the firmware's ring after the
 * first second, and the reads in the last ten seconds. */
static int chatter(struct wifi_poll *p, int rate, int standby, int *reads)
{
	int worst = 0, wait = wifi_poll_next(p, 0, 0, 0, standby);
	*reads = 0;
	for (int t = 0, owed = 0; t < 20000;) {
		t += wait + 10;
		owed += (wait + 10) * rate;
		int frames = owed / 1000;
		owed %= 1000;
		if (t > 1000 && frames > worst) worst = frames;
		if (t > 10000) ++*reads;
		if (frames > 19) frames = 0; /* the ring wrapped: all are lost */
		wait = wifi_poll_next(p, 0, frames, frames * 64, standby);
	}
	return worst;
}

int main(void)
{
	const struct wifi_poll normal = {WIFI_POLL_FAST, 250, 1000, 0};
	const struct wifi_poll old = {WIFI_POLL_FAST, 250, 1000, 1};
	struct wifi_poll p = normal;
	int reads;

	/* Silence: 30, 40 ... 100, 125 ... 250, then 250 for good. */
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 30);
	for (int i = 0; i < 7; i++) wifi_poll_next(&p, 0, 0, 0, 0);
	assert(p.idle_ms == 100);
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 125);
	for (int i = 0; i < 20; i++) wifi_poll_next(&p, 0, 0, 0, 0);
	assert(p.idle_ms == 250 && wifi_poll_next(&p, 0, 0, 0, 0) == 250);
	assert(quiet_reads(&p, 10000, 0) == 39);

	/* One broadcast frame changes nothing. The firmware's queue was
	 * emptied by the read that returned it. */
	assert(wifi_poll_next(&p, 0, 1, 64, 0) == 250);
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

	/* Broadcast chatter with nothing for this Mac. The ring holds 19. */
	for (int rate = 1; rate <= 200; rate++) {
		p = normal;
		assert(chatter(&p, rate, 0, &reads) < 19);
		if (rate <= 4) assert(reads <= 40); /* a quiet LAN: 4 a second */
	}
	/* The old policy read a second time after every frame. */
	p = old;
	chatter(&p, 2, 0, &reads);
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
	assert(wifi_poll_next(&p, 0, 0, 0, 0) == 250);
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

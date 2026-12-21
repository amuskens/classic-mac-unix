/*
 * test_at.c - host tests for at.c: frames, AARP, NBP, ATP and PAP as
 * LaserWriter 8 drives them, and the PostScript query answers.
 *
 *   make -C appletalk test        (any host C compiler)
 *
 * A fake Mac builds the frames byte by byte from Inside AppleTalk, so the
 * test does not reuse at.c's own encoders.
 */
#define _GNU_SOURCE
#include "at.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ------------------------------------------------------------ captured output */

#define MAXF 64
static uint8_t frames[MAXF][1514];
static int flen[MAXF], nframes;

static void t_send(void *ctx, const uint8_t *f, int len)
{
	(void)ctx;
	if (nframes < MAXF) {
		memcpy(frames[nframes], f, len);
		flen[nframes++] = len;
	}
}

struct job {
	char title[64], app[32], target[32];
	uint8_t *data;
	size_t len;
	int ended, aborted;
	int page_w, page_h;
};
static struct job jobs[8];
static int njobs;
static int refuse_end;

static void *t_open(void *ctx, const struct at_jobinfo *info)
{
	(void)ctx;
	struct job *j = &jobs[njobs++];
	memset(j, 0, sizeof *j);
	strcpy(j->title, info->title);
	strcpy(j->app, info->app);
	strcpy(j->target, info->target);
	j->page_w = info->page_w;
	j->page_h = info->page_h;
	return j;
}
static int t_data(void *job, const uint8_t *p, size_t n)
{
	struct job *j = job;
	j->data = realloc(j->data, j->len + n);
	memcpy(j->data + j->len, p, n);
	j->len += n;
	return 0;
}
static int t_end(void *job, char *msg, size_t size)
{
	struct job *j = job;
	j->ended = 1;
	if (refuse_end) {
		snprintf(msg, size, "no such printer");
		return -1;
	}
	snprintf(msg, size, "job 7");
	return 0;
}
static void t_abort(void *job) { ((struct job *)job)->aborted = 1; }
static int verbose;
static void t_log(const char *fmt, ...)
{
	if (!verbose) return;
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
}

static const struct at_ops ops = { t_send, t_open, t_data, t_end, t_abort, t_log };

/* ------------------------------------------------------------ the fake Mac */

static const uint8_t mac_mac[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static const uint8_t bcast[6] = { 0x09, 0x00, 0x07, 0xff, 0xff, 0xff };
#define MAC_NET 0xff3a
#define MAC_NODE 77
static uint32_t now = 1000;

static int frame(uint8_t *f, const uint8_t *dst, int aarp, const uint8_t *p, int n)
{
	memcpy(f, dst, 6);
	memcpy(f + 6, mac_mac, 6);
	f[12] = (uint8_t)((n + 8) >> 8);
	f[13] = (uint8_t)(n + 8);
	static const uint8_t ddp[8] = { 0xaa, 0xaa, 0x03, 0x08, 0x00, 0x07, 0x80, 0x9b };
	static const uint8_t arp[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x80, 0xf3 };
	memcpy(f + 14, aarp ? arp : ddp, 8);
	memcpy(f + 22, p, n);
	int len = 22 + n;
	while (len < 60) f[len++] = 0;	/* Ethernet padding: the length field rules */
	return len;
}

static uint16_t cksum(const uint8_t *p, int n)
{
	unsigned ck = 0;
	for (int i = 0; i < n; i++) {
		ck = (ck + p[i]) & 0xffff;
		ck = ((ck << 1) | (ck >> 15)) & 0xffff;
	}
	return ck ? ck : 0xffff;
}

static void mac_ddp(struct at_link *l, uint16_t dnet, uint8_t dnode, uint8_t dsock, uint8_t ssock, uint8_t type,
                    const uint8_t *data, int n, int with_cksum)
{
	uint8_t d[600], f[1514];
	int len = 13 + n;
	d[0] = (uint8_t)(len >> 8);
	d[1] = (uint8_t)len;
	d[2] = d[3] = 0;
	d[4] = dnet >> 8; d[5] = dnet & 0xff;
	d[6] = MAC_NET >> 8; d[7] = MAC_NET & 0xff;
	d[8] = dnode; d[9] = MAC_NODE; d[10] = dsock; d[11] = ssock; d[12] = type;
	memcpy(d + 13, data, n);
	if (with_cksum) {
		uint16_t c = cksum(d + 4, len - 4);
		d[2] = c >> 8; d[3] = c & 0xff;
	}
	int fl = frame(f, dnode == 255 ? bcast : (const uint8_t *)"\x02\x00\x41\x54\x00\xfd", 0, d, len);
	at_input(l, f, fl, now);
}

/* Parsed DDP frame from the node */
struct ddp {
	uint16_t dnet, snet;
	uint8_t dnode, snode, dsock, ssock, type;
	uint8_t data[600];
	int n;
	uint8_t dst_mac[6];
};

static int get_ddp(int i, struct ddp *d)
{
	const uint8_t *f = frames[i];
	if (flen[i] < 60) return 0;
	int l = f[12] << 8 | f[13];
	if (memcmp(f + 14, "\xaa\xaa\x03\x08\x00\x07\x80\x9b", 8) != 0) return 0;
	const uint8_t *p = f + 22;
	int dlen = (p[0] & 3) << 8 | p[1];
	if (dlen != l - 8) return 0;
	if ((p[2] || p[3]) && cksum(p + 4, dlen - 4) != (p[2] << 8 | p[3])) return 0;
	d->dnet = p[4] << 8 | p[5]; d->snet = p[6] << 8 | p[7];
	d->dnode = p[8]; d->snode = p[9]; d->dsock = p[10]; d->ssock = p[11]; d->type = p[12];
	d->n = dlen - 13;
	memcpy(d->data, p + 13, d->n);
	memcpy(d->dst_mac, f, 6);
	return 1;
}

static void mac_atp(struct at_link *l, uint8_t dsock, uint8_t ssock, uint8_t ctrl, uint8_t bm, uint16_t tid,
                    const uint8_t user[4], const uint8_t *data, int n)
{
	uint8_t a[600];
	a[0] = ctrl; a[1] = bm; a[2] = tid >> 8; a[3] = tid & 0xff;
	memcpy(a + 4, user, 4);
	if (n) memcpy(a + 8, data, n);
	mac_ddp(l, 0xff00, 253, dsock, ssock, 3, a, 8 + n, 1);
}

/* ------------------------------------------------------------ tests */

static void test_frames(void)
{
	uint8_t f[100];
	const uint8_t *p;
	int n;
	uint8_t d[20] = { 0 };
	int len = frame(f, bcast, 0, d, 20);
	CHECK(at_frame_kind(f, len, &p, &n) == AT_FRAME_DDP && n == 20 && p == f + 22);
	len = frame(f, bcast, 1, d, 20);
	CHECK(at_frame_kind(f, len, &p, &n) == AT_FRAME_AARP);
	f[12] = 0x08; f[13] = 0x00;		/* IPv4 EtherType */
	CHECK(at_frame_kind(f, len, NULL, NULL) == AT_FRAME_NONE);
	len = frame(f, bcast, 0, d, 20);
	f[19] = 0x08;				/* other SNAP protocol */
	CHECK(at_frame_kind(f, len, NULL, NULL) == AT_FRAME_NONE);
	len = frame(f, bcast, 0, d, 20);
	f[13] = 200;				/* length beyond the frame */
	CHECK(at_frame_kind(f, len, NULL, NULL) == AT_FRAME_NONE);
	CHECK(at_frame_kind(f, 21, NULL, NULL) == AT_FRAME_NONE);
	/* checksum: zero bytes rotate to zero, which is sent as 0xffff */
	CHECK(at_ddp_checksum((const uint8_t *)"\0\0", 2) == 0xffff);
	CHECK(at_ddp_checksum((const uint8_t *)"\x01", 1) == 2);
	CHECK(at_ddp_checksum((const uint8_t *)"\x80\x00", 2) == cksum((const uint8_t *)"\x80\x00", 2));
}

static void test_nbp_match(void)
{
	CHECK(at_nbp_match((const uint8_t *)"=", 1, "Linux Printer"));
	CHECK(at_nbp_match((const uint8_t *)"linux printer", 13, "Linux Printer"));
	CHECK(!at_nbp_match((const uint8_t *)"Linux", 5, "Linux Printer"));
	CHECK(at_nbp_match((const uint8_t *)"Lin\xc5", 4, "Linux Printer"));
	CHECK(at_nbp_match((const uint8_t *)"\xc5ter", 4, "Linux Printer"));
	CHECK(at_nbp_match((const uint8_t *)"L\xc5r", 3, "Linux Printer"));
	CHECK(!at_nbp_match((const uint8_t *)"X\xc5", 2, "Linux Printer"));
	CHECK(at_nbp_match((const uint8_t *)"LaserWriter", 11, "LaserWriter"));
}

static char *answer(const char *ps)
{
	static char s[4096];
	struct at_query q;
	struct at_buf out = { 0 };
	memset(&q, 0, sizeof q);
	/* fed in pieces, so lines are split across calls */
	size_t n = strlen(ps);
	for (size_t i = 0; i < n; i += 7) at_query_feed(&q, (const uint8_t *)ps + i, n - i < 7 ? n - i : 7, &out);
	at_query_end(&q, &out);
	size_t k = out.len < sizeof s - 1 ? out.len : sizeof s - 1;
	if (k) memcpy(s, out.p, k);
	s[k] = 0;
	at_buf_free(&out);
	return s;
}

static void test_queries(void)
{
	CHECK(strcmp(answer("%!PS-Adobe-3.0 Query\r%%?BeginFeatureQuery: *LanguageLevel\r"
	                    "/languagelevel where {pop languagelevel} {1} ifelse 2 string cvs print\r"
	                    "%%?EndFeatureQuery: Unknown\r%%EOF\r"), "\"2\"\r") == 0);
	CHECK(strcmp(answer("%%?BeginFeatureQuery: *InstalledMemory\rcode\r%%?EndFeatureQuery: Unknown\r"),
	             "8Meg\r") == 0);
	CHECK(strcmp(answer("%%?BeginFeatureQuery: *Duplex\rcode\r%%?EndFeatureQuery: Unknown\r"),
	             "Unknown\r") == 0);
	CHECK(strcmp(answer("%%?BeginQuery: ADOIsBinaryOK?\rcode\r%%?EndQuery: False\r"), "true\n") == 0);
	CHECK(strcmp(answer("%%?BeginQuery: SomethingElse\rcode\r%%?EndQuery: 0\r"), "0\r") == 0);
	CHECK(strcmp(answer("%%?BeginFontQuery: Times-Roman Zapf-Foo\n%%+ Courier\n%%?EndFontQuery: *\n"),
	             "/Times-Roman:Yes\n/Zapf-Foo:No\n/Courier:Yes\n*\n") == 0);
	CHECK(strcmp(answer("%%?BeginPrinterQuery\rcode\r%%?EndPrinterQuery: Unknown\r"),
	             "1\r(2014.106)\r(LaserWriter 16/600 PS)\r") == 0);
	char *fl = answer("%%?BeginFontListQuery\r%%?EndFontListQuery: *\r");
	CHECK(strstr(fl, "/Times-Roman\n") && strstr(fl, "/ZapfDingbats\n") && strcmp(fl + strlen(fl) - 2, "*\n") == 0);
	CHECK(strcmp(answer("%%?BeginVMStatus\rcode\r%%?EndVMStatus: 0 0 0\r"), "0 0 0\r") == 0);
	/* \r\n line ends and a last line without one */
	CHECK(strcmp(answer("%%?BeginQuery: X\r\n%%?EndQuery: yes"), "yes\r") == 0);
	/* outside a query block nothing is answered */
	CHECK(strcmp(answer("%!PS\r/Times-Roman findfont\rshowpage\r"), "") == 0);
}

static void reset(void) { nframes = 0; }

static void test_aarp_nbp(struct at_link *l)
{
	/* AARP request: who has ff00.253? */
	uint8_t a[28] = { 0, 1, 0x80, 0x9b, 6, 4, 0, 1 };
	memcpy(a + 8, mac_mac, 6);
	a[14] = 0; a[15] = MAC_NET >> 8; a[16] = MAC_NET & 0xff; a[17] = MAC_NODE;
	a[24] = 0; a[25] = 0xff; a[26] = 0x00; a[27] = 253;
	uint8_t f[100];
	reset();
	at_input(l, f, frame(f, bcast, 1, a, 28), now);
	CHECK(nframes == 1);
	CHECK(nframes && memcmp(frames[0], mac_mac, 6) == 0 && frames[0][29] == 2 /* response */);
	CHECK(nframes && frames[0][37] == 0xff && frames[0][38] == 0x00 && frames[0][39] == 253);
	CHECK(nframes && memcmp(frames[0] + 40, mac_mac, 6) == 0);
	/* a probe for a different node is left alone */
	a[7] = 3; a[27] = 12;
	reset();
	at_input(l, f, frame(f, bcast, 1, a, 28), now);
	CHECK(nframes == 0);

	/* NBP LkUp =:LaserWriter@* as the Chooser broadcasts it */
	uint8_t nbp[64];
	int n = 0;
	nbp[n++] = 0x21; nbp[n++] = 42;			/* LkUp, 1 tuple, id 42 */
	nbp[n++] = MAC_NET >> 8; nbp[n++] = MAC_NET & 0xff; nbp[n++] = MAC_NODE; nbp[n++] = 0xfd; nbp[n++] = 0;
	nbp[n++] = 1; nbp[n++] = '=';
	nbp[n++] = 11; memcpy(nbp + n, "LaserWriter", 11); n += 11;
	nbp[n++] = 1; nbp[n++] = '*';
	reset();
	mac_ddp(l, 0, 255, 2, 0xfd, 2, nbp, n, 0);
	struct ddp d;
	CHECK(nframes == 1 && get_ddp(0, &d));
	CHECK(d.type == 2 && d.dnode == MAC_NODE && d.dnet == MAC_NET && d.dsock == 0xfd && d.ssock == 2);
	CHECK(memcmp(d.dst_mac, mac_mac, 6) == 0);
	CHECK(d.data[0] == 0x32 && d.data[1] == 42);	/* LkUp-Reply, 2 names */
	CHECK(d.data[2] == 0xff && d.data[3] == 0x00 && d.data[4] == 253 && d.data[5] == 0x80);
	CHECK(d.data[7] == 13 && memcmp(d.data + 8, "Linux Printer", 13) == 0);
	CHECK(memmem(d.data, d.n, "Second", 6) != NULL);
	/* a lookup for one name, directed (NBP confirm) */
	n = 7;
	nbp[n++] = 6; memcpy(nbp + n, "second", 6); n += 6;
	nbp[n++] = 11; memcpy(nbp + n, "LaserWriter", 11); n += 11;
	nbp[n++] = 1; nbp[n++] = '*';
	reset();
	mac_ddp(l, 0xff00, 253, 2, 0xfd, 2, nbp, n, 1);
	CHECK(nframes == 1 && get_ddp(0, &d) && d.data[0] == 0x31 && d.data[5] == 0x81);
	/* other types get nothing */
	n = 7;
	nbp[n++] = 1; nbp[n++] = '=';
	nbp[n++] = 8; memcpy(nbp + n, "AFPServer", 8); n += 8;
	nbp[n++] = 1; nbp[n++] = '*';
	reset();
	mac_ddp(l, 0, 255, 2, 0xfd, 2, nbp, n, 0);
	CHECK(nframes == 0);
}

/* One PAP job: open, the node reads it, end of file, the Mac reads the
 * answer, close. Returns the bytes the node sent back. */
static int run_job2(struct at_link *l, uint8_t connid, const char *ps, size_t len, char *reply, size_t rsize,
                    int lose_one, const char *second, char *reply2, size_t rsize2)
{
	const uint8_t WS = 0xfc, RS = 0xfb;	/* the Mac's request and responding sockets */
	struct ddp d;
	uint16_t tid = 100 + connid * 10;
	uint8_t u[4] = { connid, 1, 0, 0 };
	uint8_t od[4] = { RS, 8, 0, 0 };
	reset();
	mac_atp(l, 0x80, WS, 0x40 | 0x20, 1, tid, u, od, 4);	/* OpenConn, XO */
	CHECK(nframes == 2);
	CHECK(get_ddp(0, &d) && d.data[0] == (0x80 | 0x10) && d.data[4] == connid && d.data[5] == 2);
	CHECK(d.data[8] == 0x80 && d.data[9] == 8 && d.data[10] == 0 && d.data[11] == 0);
	CHECK(d.dsock == WS);
	/* the retried OpenConn gets the same answer, no second request */
	reset();
	mac_atp(l, 0x80, WS, 0x40 | 0x20, 1, tid, u, od, 4);
	CHECK(nframes == 1 && get_ddp(0, &d) && d.data[5] == 2);
	CHECK(at_link_conns(l) >= 1);
	reset();
	mac_atp(l, 0x80, WS, 0xc0, 0, tid, u, NULL, 0);	/* TRel */
	CHECK(nframes == 0);

	/* the node's SendData request */
	struct ddp req;
	now += 10;
	at_tick(l, now);
	uint16_t seq_expect = 1;
	size_t off = 0;
	int rounds = 0;
	/* (the request was frame 1 of the OpenConn exchange: ask again) */
	now += 5000;
	reset();
	at_tick(l, now);	/* READ retried after 5 s */
	CHECK(nframes >= 1 && get_ddp(0, &req));
	for (;;) {
		CHECK(req.type == 3 && req.dsock == RS && (req.data[0] & 0xe0) == 0x60);
		CHECK(req.data[4] == connid && req.data[5] == 3);
		CHECK((req.data[6] << 8 | req.data[7]) == seq_expect);
		uint16_t rtid = req.data[2] << 8 | req.data[3];
		uint8_t bm = req.data[1];
		int npk = 0;
		int eof = 0;
		while (npk < 8 && (bm & (1 << npk))) {
			size_t k = len - off > 512 ? 512 : len - off;
			if (off + k == len) eof = 1;
			uint8_t ud[4] = { connid, 4, (uint8_t)eof, 0 };
			int last = eof || npk == 7;
			if (!(lose_one && rounds == 1 && npk == 2)) {
				reset();
				mac_atp(l, 0x80, RS, 0x80 | (last ? 0x10 : 0), npk, rtid, ud, (const uint8_t *)ps + off, (int)k);
			}
			off += k;
			npk++;
			if (eof) break;
		}
		if (lose_one && rounds == 1) {
			/* packet 2 of the second round was lost: no TRel yet, and
			 * the retried request asks for that packet only */
			CHECK(nframes == 0);
			now += 5000;
			reset();
			at_tick(l, now);
			CHECK(nframes == 1 && get_ddp(0, &req) && req.data[1] == 0x04);
			uint8_t ud[4] = { connid, 4, 0, 0 };
			reset();
			mac_atp(l, 0x80, RS, 0x80, 2, rtid, ud, (const uint8_t *)ps + 8 * 512 + 2 * 512, 512);
		}
		rounds++;
		/* complete: a TRel, then the next request (or nothing at EOF) */
		CHECK(nframes >= 1 && get_ddp(0, &d) && d.data[0] == 0xc0 &&
		      (d.data[2] << 8 | d.data[3]) == rtid);
		if (eof) {
			CHECK(nframes == 1);
			break;
		}
		CHECK(nframes == 2 && get_ddp(1, &req));
		seq_expect++;
	}

	/* the Mac reads the node's output: answers, then EOF */
	size_t got = 0;
	int eof = 0;
	uint16_t read2_tid = 0;
	int reads = 0;
	for (int i = 0; i < 8 && !eof; i++) {
		reads++;
		uint8_t ru[4] = { connid, 3, 0, (uint8_t)(i + 1) };
		reset();
		mac_atp(l, 0x80, WS, 0x60, 0xff, (uint16_t)(tid + 1 + i), ru, NULL, 0);
		CHECK(nframes >= 1);
		int next_read = 0;
		uint16_t next_tid = 0;
		for (int k = 0; k < nframes; k++) {
			CHECK(get_ddp(k, &d));
			if ((d.data[0] & 0xc0) == 0x40) {
				/* after its end of file the node asks for the next
				 * job on the same connection, as papd does */
				CHECK(eof && d.dsock == RS && d.data[4] == connid && d.data[5] == 3 &&
				      (d.data[6] << 8 | d.data[7]) == seq_expect + 1);
				next_read = 1;
				next_tid = (uint16_t)(d.data[2] << 8 | d.data[3]);
				continue;
			}
			CHECK((d.data[0] & 0xc0) == 0x80 && d.data[4] == connid && d.data[5] == 4);
			if (d.data[6]) eof = 1;
			size_t c = (size_t)d.n - 8;
			if (got + c < rsize) memcpy(reply + got, d.data + 8, c);
			got += c;
		}
		CHECK(next_read == eof);
		if (next_read) read2_tid = next_tid;
		/* a duplicate request is answered from the cache */
		if (i == 0) {
			int before = nframes;
			reset();
			mac_atp(l, 0x80, WS, 0x60, 0x01, (uint16_t)(tid + 1 + i), ru, NULL, 0);
			CHECK(nframes == 1 && before >= 1);
		}
		mac_atp(l, 0x80, WS, 0xc0, 0, (uint16_t)(tid + 1 + i), ru, NULL, 0);
	}
	CHECK(eof);
	if (got < rsize) reply[got] = 0;
	/* the Mac reads on: nothing more until a next job, so the request
	 * waits (no second end of file) */
	uint8_t ru[4] = { connid, 3, 0, (uint8_t)(reads + 1) };
	reset();
	mac_atp(l, 0x80, WS, 0x60, 0xff, (uint16_t)(tid + 9), ru, NULL, 0);
	CHECK(nframes == 0);
	if (second) {
		/* a second job on the connection (Auto Setup's second query):
		 * its answer goes out on the waiting request */
		uint8_t ud[4] = { connid, 4, 1, 0 };
		reset();
		mac_atp(l, 0x80, RS, 0x80 | 0x10, 0, read2_tid, ud, (const uint8_t *)second, (int)strlen(second));
		if (verbose) printf("second: tid %u, %d frames\n", read2_tid, nframes);
		CHECK(nframes >= 2 && get_ddp(0, &d) && d.data[0] == 0xc0);	/* TRel */
		size_t got2 = 0;
		int eof2 = 0;
		for (int k = 1; k < nframes; k++) {
			CHECK(get_ddp(k, &d));
			if ((d.data[0] & 0xc0) != 0x80) continue;	/* (the READ for a third job) */
			CHECK(d.dsock == WS && (d.data[2] << 8 | d.data[3]) == (uint16_t)(tid + 9));
			if (d.data[6]) eof2 = 1;
			size_t c = (size_t)d.n - 8;
			if (got2 + c < rsize2) memcpy(reply2 + got2, d.data + 8, c);
			got2 += c;
		}
		CHECK(eof2);
		if (got2 < rsize2) reply2[got2] = 0;
		mac_atp(l, 0x80, WS, 0xc0, 0, (uint16_t)(tid + 9), ru, NULL, 0);
	}
	uint8_t cu[4] = { connid, 6, 0, 0 };
	reset();
	mac_atp(l, 0x80, WS, 0x60, 1, tid + 50, cu, NULL, 0);	/* CloseConn */
	CHECK(nframes == 1 && get_ddp(0, &d) && d.data[5] == 7);
	return (int)got;
}

static int run_job(struct at_link *l, uint8_t connid, const char *ps, size_t len, char *reply, size_t rsize,
                   int lose_one)
{
	return run_job2(l, connid, ps, len, reply, rsize, lose_one, NULL, NULL, 0);
}

static void test_pap(struct at_link *l)
{
	/* SendStatus */
	struct ddp d;
	uint8_t su[4] = { 0, 8, 0, 0 };
	reset();
	mac_atp(l, 0x80, 0xfc, 0x40, 1, 9, su, NULL, 0);
	CHECK(nframes == 1 && get_ddp(0, &d) && d.data[5] == 9);
	CHECK(d.n > 13 && memcmp(d.data + 13, "status: idle", 12) == 0 && d.data[12] == 12);

	/* a query job: nothing printed, answers returned */
	const char *q = "%!PS-Adobe-3.0 Query\r%%?BeginFeatureQuery: *LanguageLevel\rcode\r"
	                "%%?EndFeatureQuery: Unknown\r%%?BeginQuery: ADOIsBinaryOK?\rcode\r%%?EndQuery: False\r%%EOF\r";
	char reply[8192];
	int jobs_before = njobs;
	int n = run_job(l, 3, q, strlen(q), reply, sizeof reply, 0);
	CHECK(n == 9 && memcmp(reply, "\"2\"\rtrue\n", 9) == 0);
	CHECK(njobs == jobs_before);
	CHECK(at_link_conns(l) == 0);

	/* LaserWriter 8's Auto Setup: two query jobs on one connection */
	const char *q2 = "%!PS-Adobe-3.0 Query\r%%?BeginFeatureQuery: *Option2\rcode\r%%?EndFeatureQuery: Unknown\r"
	                 "%%?BeginQuery: ADORamSize\rcode\r%%?EndQuery: Unknown\r%%EOF\r";
	char reply2[256] = "";
	n = run_job2(l, 6, q, strlen(q), reply, sizeof reply, 0, q2, reply2, sizeof reply2);
	CHECK(n == 9 && memcmp(reply, "\"2\"\rtrue\n", 9) == 0);
	CHECK(strcmp(reply2, "False\r\"8388608\"\n") == 0);
	CHECK(njobs == jobs_before);
	CHECK(at_link_conns(l) == 0);

	/* a print job of 3 rounds (9000 bytes), one response packet lost */
	static char ps[9000];
	strcpy(ps, "%!PS-Adobe-3.0\r%%Title: (My Letter)\r%%Creator: (SimpleText: LaserWriter 8 8.3.4)\r"
	           "%%DocumentMedia: A4 595 842 0 () ()\r%%BoundingBox: 30 31 582 761\r"
	           "%%EndComments\r");
	size_t k = strlen(ps);
	for (; k < sizeof ps - 1; k++) ps[k] = "0123456789abcdef\r"[k % 17];
	ps[sizeof ps - 1] = '\r';
	n = run_job(l, 4, ps, sizeof ps, reply, sizeof reply, 1);
	CHECK(njobs == jobs_before + 1);
	struct job *j = &jobs[jobs_before];
	CHECK(strcmp(j->title, "My Letter") == 0 && strcmp(j->app, "SimpleText") == 0);
	CHECK(strcmp(j->target, "Office") == 0);
	CHECK(j->page_w == 595 && j->page_h == 842);	/* from %%DocumentMedia */
	CHECK(j->len == sizeof ps && memcmp(j->data, ps, sizeof ps) == 0);
	CHECK(j->ended && !j->aborted);
	CHECK(n == 0);

	/* the print service refuses: the Mac is told with a PostScript error */
	refuse_end = 1;
	const char *small = "%!PS-Adobe-3.0\r%%Title: x\r%%EndComments\rshowpage\r";
	n = run_job(l, 5, small, strlen(small), reply, sizeof reply, 0);
	refuse_end = 0;
	CHECK(n > 0 && strstr(reply, "%%[ Error: no such printer") != NULL);

	/* a Mac that disappears mid-job: dropped after 2 minutes, job aborted */
	uint8_t u[4] = { 6, 1, 0, 0 };
	uint8_t od[4] = { 0xfb, 8, 0, 0 };
	reset();
	mac_atp(l, 0x80, 0xfc, 0x60, 1, 500, u, od, 4);
	CHECK(nframes == 2 && get_ddp(1, &d));
	uint16_t rtid = d.data[2] << 8 | d.data[3];
	uint8_t ud[4] = { 6, 4, 0, 0 };
	const char *part = "%!PS-Adobe-3.0\r%%Title: lost\r%%EndComments\rshowpage\r";
	mac_atp(l, 0x80, 0xfb, 0x90, 0, rtid, ud, (const uint8_t *)part, (int)strlen(part));
	CHECK(njobs == jobs_before + 3 && !jobs[njobs - 1].ended);
	for (int i = 0; i < 30; i++) { now += 5000; at_tick(l, now); }
	CHECK(at_link_conns(l) == 0 && jobs[njobs - 1].aborted);

	/* busy: AT_MAX_CONNS connections, the next gets 0xffff */
	for (int i = 0; i < AT_MAX_CONNS; i++) {
		uint8_t ou[4] = { (uint8_t)(20 + i), 1, 0, 0 };
		mac_atp(l, 0x80, 0xfc, 0x60, 1, (uint16_t)(600 + i), ou, od, 4);
	}
	uint8_t ou[4] = { 30, 1, 0, 0 };
	reset();
	mac_atp(l, 0x80, 0xfc, 0x60, 1, 700, ou, od, 4);
	CHECK(nframes == 1 && get_ddp(0, &d) && d.data[10] == 0xff && d.data[11] == 0xff);
	/* and a socket with no printer behind it is ignored */
	reset();
	mac_atp(l, 0x85, 0xfc, 0x60, 1, 701, ou, od, 4);
	CHECK(nframes == 0);
}

int main(int argc, char **argv)
{
	verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
	at_init(&ops);
	struct at_printer p[2];
	memset(p, 0, sizeof p);
	strcpy(p[0].name, "Linux Printer");
	strcpy(p[0].target, "Office");
	strcpy(p[1].name, "Second");
	at_set_printers(p, 2);
	struct at_link *l = at_link_new(NULL);

	test_frames();
	test_nbp_match();
	test_queries();
	test_aarp_nbp(l);
	test_pap(l);
	at_link_free(l);
	printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
	return failures != 0;
}

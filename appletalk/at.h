/*
 * at.h - a minimal AppleTalk node for one private EtherTalk link
 * (docs/appletalk.md). AARP, DDP, NBP lookups, ATP and a PAP server that
 * answers LaserWriter 8's PostScript queries and hands print jobs on.
 *
 * No I/O here: frames come in through at_input() and go out through the
 * send callback, jobs through the job callbacks. macpapd.c does the I/O;
 * test_at.c drives the same code on the host.
 *
 * (C) 2026 apple-linux project, GPL v2.
 */
#ifndef AT_H
#define AT_H

#include <stddef.h>
#include <stdint.h>

/* Our node on every link. There is no router on a private link, so the
 * Mac stays in the startup range (0xff00-0xfffe) and talks to us
 * directly; we must never advertise that range as a router would
 * (docs/appletalk.md, "Addresses"). */
#define AT_NET		0xff00
#define AT_NODE		253
#define AT_SOCK_NIS	2	/* NBP */
#define AT_SOCK_BASE	0x80	/* printer i listens on socket 0x80 + i */
#define AT_MAX_PRINTERS	8
#define AT_MAX_CONNS	4	/* PAP connections per link */

/* Frame kinds (at_frame_kind) */
#define AT_FRAME_NONE	0
#define AT_FRAME_DDP	1	/* 802.2 SNAP 08-00-07 / 0x809b */
#define AT_FRAME_AARP	2	/* 802.2 SNAP 00-00-00 / 0x80f3 */

struct at_printer {
	char name[33];		/* NBP object, the name in the Chooser */
	char target[32];	/* macprintd printer ("" = default network printer) */
};

struct at_jobinfo {
	int printer;		/* index into the printer table */
	char printer_name[33];	/* its NBP name */
	char target[32];	/* its macprintd printer */
	char title[64];		/* %%Title, or "" */
	char app[32];		/* %%Creator, or "" */
	int page_w, page_h;	/* points */
};

struct at_ops {
	/* One complete Ethernet frame (header included, padded to 60) */
	void (*send)(void *link_ctx, const uint8_t *frame, int len);
	/* A print job begins; NULL = cannot (the reason goes to the log) */
	void *(*job_open)(void *link_ctx, const struct at_jobinfo *info);
	/* <0: the job failed; the rest of it is dropped */
	int (*job_data)(void *job, const uint8_t *p, size_t n);
	/* The Mac sent end of file. 0 = queued, msg says the job id; <0 = msg
	 * says why not. Frees the job. */
	int (*job_end)(void *job, char *msg, size_t msglen);
	/* The Mac went away or closed early. Frees the job. */
	void (*job_abort)(void *job);
	void (*log)(const char *fmt, ...);
};

struct at_link;

void at_init(const struct at_ops *ops);
/* The names we publish; copies the table. Open connections keep theirs. */
void at_set_printers(const struct at_printer *p, int n);
int at_printer_count(void);

struct at_link *at_link_new(void *ctx);
void at_link_free(struct at_link *l);	/* aborts open jobs */
void at_input(struct at_link *l, const uint8_t *frame, int len, uint32_t now_ms);
/* Timers (ATP retries, tickles, time-outs). Returns how many ms until it
 * wants to be called again; 0xffffffff = no timer pending. */
uint32_t at_tick(struct at_link *l, uint32_t now_ms);
int at_link_conns(const struct at_link *l);

/* Pieces exported for the tests */
int at_frame_kind(const uint8_t *f, int len, const uint8_t **payload, int *plen);
uint16_t at_ddp_checksum(const uint8_t *p, int n);
int at_nbp_match(const uint8_t *pat, int patlen, const char *name);

/* PostScript query answering (LaserWriter 8 asks before every job) */
struct at_buf {
	uint8_t *p;
	size_t len, cap;
};
void at_buf_add(struct at_buf *b, const void *p, size_t n);
void at_buf_free(struct at_buf *b);

struct at_query {
	char line[512];
	int len;
	int overflow;
	int inq;		/* inside %%?Begin ... %%?End */
	int kind;
	char arg[64];
};
void at_query_feed(struct at_query *q, const uint8_t *p, size_t n, struct at_buf *out);
void at_query_end(struct at_query *q, struct at_buf *out);	/* end of file */

#endif

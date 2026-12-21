/*
 * at.c - a minimal AppleTalk node for one private EtherTalk link: AARP,
 * DDP, NBP lookups, ATP (both sides, exactly-once responses) and a PAP
 * server. See at.h and docs/appletalk.md.
 *
 * Protocol references: Inside AppleTalk, 2nd edition (AARP, DDP, NBP, ATP,
 * PAP chapters) and Adobe's Document Structuring Conventions 3.0 (queries).
 * netatalk 2.2's papd (University of Michigan, GPL) was read to match the
 * answers LaserWriter 8 is known to accept; no code was copied.
 *
 * (C) 2026 apple-linux project, GPL v2.
 */
#include "at.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- tables */

static const struct at_ops *ops;
static struct at_printer printers[AT_MAX_PRINTERS];
static int nprinters;

void at_init(const struct at_ops *o) { ops = o; }

void at_set_printers(const struct at_printer *p, int n)
{
	if (n > AT_MAX_PRINTERS) n = AT_MAX_PRINTERS;
	memset(printers, 0, sizeof printers);
	for (int i = 0; i < n; i++) printers[i] = p[i];
	nprinters = n;
}

int at_printer_count(void) { return nprinters; }

#define LOG(...) do { if (ops && ops->log) ops->log(__VA_ARGS__); } while (0)

/* Our Ethernet address: locally administered, never the tap's own (so the
 * kernel treats frames for us as PACKET_OTHERHOST and never routes or
 * answers them itself; docs/appletalk.md, "Security") */
static const uint8_t our_mac[6] = { 0x02, 0x00, 0x41, 0x54, 0x00, AT_NODE };
static const uint8_t at_bcast[6] = { 0x09, 0x00, 0x07, 0xff, 0xff, 0xff };
static const uint8_t snap_ddp[8] = { 0xaa, 0xaa, 0x03, 0x08, 0x00, 0x07, 0x80, 0x9b };
static const uint8_t snap_aarp[8] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00, 0x80, 0xf3 };

/* LaserWriter 8 is told it talks to a LaserWriter 16/600 PS: PostScript
 * level 2, the 35 standard fonts, Type 42 (TrueType) downloads. Those are
 * the values of that printer's PPD, so LaserWriter 8's Auto Setup finds
 * its PPD when it is installed and uses Generic otherwise. */
#define PS_PRODUCT	"LaserWriter 16/600 PS"
#define PS_VERSION	"2014.106"
#define PS_REVISION	"1"

static const char *const fonts35[] = {
	"AvantGarde-Book", "AvantGarde-BookOblique", "AvantGarde-Demi", "AvantGarde-DemiOblique",
	"Bookman-Demi", "Bookman-DemiItalic", "Bookman-Light", "Bookman-LightItalic",
	"Courier", "Courier-Bold", "Courier-BoldOblique", "Courier-Oblique",
	"Helvetica", "Helvetica-Bold", "Helvetica-BoldOblique", "Helvetica-Narrow",
	"Helvetica-Narrow-Bold", "Helvetica-Narrow-BoldOblique", "Helvetica-Narrow-Oblique",
	"Helvetica-Oblique", "NewCenturySchlbk-Bold", "NewCenturySchlbk-BoldItalic",
	"NewCenturySchlbk-Italic", "NewCenturySchlbk-Roman", "Palatino-Bold", "Palatino-BoldItalic",
	"Palatino-Italic", "Palatino-Roman", "Symbol", "Times-Bold", "Times-BoldItalic",
	"Times-Italic", "Times-Roman", "ZapfChancery-MediumItalic", "ZapfDingbats",
};
#define NFONTS ((int)(sizeof fonts35 / sizeof fonts35[0]))

/* PPD main keywords LaserWriter 8 asks for with %%?BeginFeatureQuery,
 * answered as the PPD's value (quotes included, as netatalk does) */
static const char *const features[][2] = {
	{ "*LanguageLevel", "\"2\"" },
	{ "*PSVersion", "\"(" PS_VERSION ") " PS_REVISION "\"" },
	{ "*Product", "\"(" PS_PRODUCT ")\"" },
	{ "*ModelName", "\"Apple " PS_PRODUCT "\"" },
	{ "*NickName", "\"Apple " PS_PRODUCT " v" PS_VERSION "\"" },
	{ "*FreeVM", "\"1539456\"" },
	{ "*ColorDevice", "False" },
	{ "*TTRasterizer", "Type42" },
	{ "*?Resolution", "600dpi" },
	{ "*FaxSupport", "None" },
	/* the installable options of that PPD, which Auto Setup asks for in a
	 * second query job (with the PPD's *?InstalledMemory, *?Option2 and
	 * *?Option3 code): 8 MB, no cassette, no envelope feeder */
	{ "*InstalledMemory", "8Meg" },
	{ "*Option2", "False" },
	{ "*Option3", "False" },
};

/* ---------------------------------------------------------------- buffers */

void at_buf_add(struct at_buf *b, const void *p, size_t n)
{
	if (!n) return;
	if (b->len + n > b->cap) {
		size_t c = b->cap ? b->cap : 256;
		while (c < b->len + n) c *= 2;
		uint8_t *q = realloc(b->p, c);
		if (!q) return;		/* out of memory: drop (answers are tiny) */
		b->p = q;
		b->cap = c;
	}
	memcpy(b->p + b->len, p, n);
	b->len += n;
}

static void buf_str(struct at_buf *b, const char *s) { at_buf_add(b, s, strlen(s)); }

static void buf_consume(struct at_buf *b, size_t n)
{
	if (n >= b->len) { b->len = 0; return; }
	memmove(b->p, b->p + n, b->len - n);
	b->len -= n;
}

void at_buf_free(struct at_buf *b)
{
	free(b->p);
	b->p = NULL;
	b->len = b->cap = 0;
}

/* ---------------------------------------------------------------- queries */

enum { Q_DEFAULT, Q_QUERY, Q_FEATURE, Q_FONT, Q_FONTLIST, Q_PRINTER };

static int starts(const char *l, const char *p) { return strncmp(l, p, strlen(p)) == 0; }

/* The text after the first ':' with leading blanks removed */
static const char *after_colon(const char *l)
{
	const char *p = strchr(l, ':');
	if (!p) return "";
	p++;
	while (*p == ' ' || *p == '\t') p++;
	return p;
}

static void first_word(const char *s, char *out, size_t size)
{
	size_t n = 0;
	while (*s && *s != ' ' && *s != '\t' && n + 1 < size) out[n++] = *s++;
	out[n] = 0;
}

static void answer_fonts(const char *s, struct at_buf *out)
{
	for (;;) {
		while (*s == ' ' || *s == '\t') s++;
		if (!*s) break;
		char name[128];
		first_word(s, name, sizeof name);
		s += strlen(name);
		while (*s && *s != ' ' && *s != '\t') s++;	/* (truncated name) */
		int have = 0;
		for (int i = 0; i < NFONTS; i++)
			if (strcmp(name, fonts35[i]) == 0) have = 1;
		buf_str(out, "/");
		buf_str(out, name);
		buf_str(out, have ? ":Yes\n" : ":No\n");
	}
}

static void query_line(struct at_query *q, const char *l, struct at_buf *out)
{
	if (!q->inq) {
		if (!starts(l, "%%?Begin")) return;
		q->inq = 1;
		q->arg[0] = 0;
		if (starts(l, "%%?BeginQuery")) {
			q->kind = Q_QUERY;
			first_word(after_colon(l), q->arg, sizeof q->arg);
		} else if (starts(l, "%%?BeginFeatureQuery")) {
			q->kind = Q_FEATURE;
			first_word(after_colon(l), q->arg, sizeof q->arg);
		} else if (starts(l, "%%?BeginFontQuery")) {
			q->kind = Q_FONT;
			answer_fonts(after_colon(l), out);
		} else if (starts(l, "%%?BeginFontListQuery"))
			q->kind = Q_FONTLIST;
		else if (starts(l, "%%?BeginPrinterQuery"))
			q->kind = Q_PRINTER;
		else
			q->kind = Q_DEFAULT;
		return;
	}
	if (q->kind == Q_FONT && starts(l, "%%+")) {
		answer_fonts(l + 3, out);
		return;
	}
	if (!starts(l, "%%?End"))
		return;		/* the query's PostScript: a printer would run it */
	q->inq = 0;
	const char *answer = NULL;
	switch (q->kind) {
	case Q_QUERY:
		if (strcmp(q->arg, "ADOIsBinaryOK?") == 0)
			answer = "true\n";
		else if (strcmp(q->arg, "RBISpoolerID") == 0)
			answer = "(PAPD Spooler) 1.0 (macpapd)\n";
		else if (strcmp(q->arg, "ADORamSize") == 0)
			answer = "\"8388608\"\n";
		else if (strcmp(q->arg, "RBIUAMListQuery") == 0)
			answer = "*\n";
		break;
	case Q_FEATURE:
		for (size_t i = 0; i < sizeof features / sizeof features[0]; i++)
			if (strcmp(q->arg, features[i][0]) == 0) {
				buf_str(out, features[i][1]);
				answer = "\r";
			}
		break;
	case Q_FONT:
		answer = "*\n";
		break;
	case Q_FONTLIST:
		for (int i = 0; i < NFONTS; i++) {
			buf_str(out, "/");
			buf_str(out, fonts35[i]);
			buf_str(out, "\n");
		}
		answer = "*\n";
		break;
	case Q_PRINTER:
		/* revision, version, product: what `revision == version ==
		 * product ==` in statusdict prints on a real LaserWriter */
		answer = PS_REVISION "\r(" PS_VERSION ")\r(" PS_PRODUCT ")\r";
		break;
	}
	if (answer) {
		buf_str(out, answer);
		return;
	}
	/* Anything else: the default the query itself names after the colon
	 * of its %%?End line ("%%?EndFeatureQuery: Unknown") */
	buf_str(out, after_colon(l));
	buf_str(out, "\r");
}

void at_query_feed(struct at_query *q, const uint8_t *p, size_t n, struct at_buf *out)
{
	for (size_t i = 0; i < n; i++) {
		uint8_t c = p[i];
		if (c == '\r' || c == '\n') {
			if (q->len && !q->overflow) {
				q->line[q->len] = 0;
				query_line(q, q->line, out);
			}
			q->len = 0;
			q->overflow = 0;
			continue;
		}
		if (q->len + 1 < (int)sizeof q->line)
			q->line[q->len++] = (char)c;
		else
			q->overflow = 1;	/* no DSC line is that long: ignore it */
	}
}

void at_query_end(struct at_query *q, struct at_buf *out)
{
	static const uint8_t nl = '\n';
	at_query_feed(q, &nl, 1, out);	/* a last line without its CR */
}

/* ---------------------------------------------------------------- frames */

int at_frame_kind(const uint8_t *f, int len, const uint8_t **payload, int *plen)
{
	if (len < 22) return AT_FRAME_NONE;
	int l = f[12] << 8 | f[13];		/* 802.3 length, not an EtherType */
	if (l > 1500 || l < 8 || 14 + l > len) return AT_FRAME_NONE;
	int kind;
	if (memcmp(f + 14, snap_ddp, 8) == 0) kind = AT_FRAME_DDP;
	else if (memcmp(f + 14, snap_aarp, 8) == 0) kind = AT_FRAME_AARP;
	else return AT_FRAME_NONE;
	if (payload) *payload = f + 22;
	if (plen) *plen = l - 8;
	return kind;
}

uint16_t at_ddp_checksum(const uint8_t *p, int n)
{
	uint16_t ck = 0;
	for (int i = 0; i < n; i++) {
		ck += p[i];
		ck = (uint16_t)((ck << 1) | (ck >> 15));
	}
	return ck ? ck : 0xffff;
}

/* ---------------------------------------------------------------- link */

struct mac_ent {
	uint16_t net;
	uint8_t node;
	uint8_t mac[6];
	int used;
};

/* An ATP response kept for an exactly-once request until the requester
 * releases it (TRel) or its release timer runs out */
struct resp {
	struct resp *next;
	uint16_t net, tid;
	uint8_t node, sock, from;	/* from: our socket */
	int npkt;
	uint32_t expires;
	uint8_t user[8][4];
	uint16_t dlen[8];
	uint8_t data[8][578];
};

struct conn {
	int printer;
	char pname[33], target[32];
	uint16_t cnet;
	uint8_t cnode, csock, connid, cquantum, sock;
	uint16_t open_tid;
	uint32_t heard, sent;

	/* our SendData request to the Mac */
	int req_active;
	uint16_t req_tid, seq;
	uint8_t req_pending;
	uint32_t req_time;
	uint16_t rlen[8];
	uint8_t reof;
	uint8_t rbuf[8][512];

	/* the Mac's SendData request to us (it reads our output) */
	int cread;
	uint16_t cread_tid, rseq;
	uint8_t cread_sock, cread_bitmap, cread_xo, cread_trel;

	struct at_buf out;	/* query answers, errors */
	int in_eof, out_eof;

	int mode;		/* 0 undecided, 1 query job, 2 print job */
	struct at_buf hdr;	/* the start of a print job, for its comments */
	int hdr_done;
	struct at_query q;
	void *job;
	int job_failed;
	unsigned long bytes;
};

struct at_link {
	void *ctx;
	struct mac_ent macs[8];
	int mac_next;
	uint16_t tid;
	struct conn *conns[AT_MAX_CONNS];
	struct resp *resps;
	int nresps;
};

struct at_link *at_link_new(void *ctx)
{
	struct at_link *l = calloc(1, sizeof *l);
	if (!l) return NULL;
	l->ctx = ctx;
	l->tid = 1;
	return l;
}

static void conn_free(struct at_link *l, int i)
{
	struct conn *c = l->conns[i];
	if (!c) return;
	if (c->job && ops->job_abort) ops->job_abort(c->job);
	at_buf_free(&c->out);
	at_buf_free(&c->hdr);
	free(c);
	l->conns[i] = NULL;
}

void at_link_free(struct at_link *l)
{
	if (!l) return;
	for (int i = 0; i < AT_MAX_CONNS; i++) {
		if (l->conns[i] && l->conns[i]->job)
			LOG("PAP: link gone, print job for \"%s\" abandoned", l->conns[i]->pname);
		conn_free(l, i);
	}
	while (l->resps) {
		struct resp *r = l->resps;
		l->resps = r->next;
		free(r);
	}
	free(l);
}

int at_link_conns(const struct at_link *l)
{
	int n = 0;
	for (int i = 0; i < AT_MAX_CONNS; i++) n += l->conns[i] != NULL;
	return n;
}

static void learn(struct at_link *l, uint16_t net, uint8_t node, const uint8_t *mac)
{
	if (node == 0 || node == 255 || (mac[0] & 1)) return;
	for (int i = 0; i < 8; i++)
		if (l->macs[i].used && l->macs[i].net == net && l->macs[i].node == node) {
			memcpy(l->macs[i].mac, mac, 6);
			return;
		}
	struct mac_ent *e = &l->macs[l->mac_next++ & 7];
	e->used = 1;
	e->net = net;
	e->node = node;
	memcpy(e->mac, mac, 6);
}

static const uint8_t *lookup(struct at_link *l, uint16_t net, uint8_t node)
{
	for (int i = 0; i < 8; i++)
		if (l->macs[i].used && l->macs[i].node == node && l->macs[i].net == net)
			return l->macs[i].mac;
	for (int i = 0; i < 8; i++)	/* the Mac calls itself net 0 at times */
		if (l->macs[i].used && l->macs[i].node == node)
			return l->macs[i].mac;
	return at_bcast;	/* unknown: the Mac receives AppleTalk broadcasts */
}

static void send_frame(struct at_link *l, const uint8_t *dst, const uint8_t *snap, const uint8_t *p, int n)
{
	uint8_t f[1514];
	if (n > 1500 - 8) return;
	memcpy(f, dst, 6);
	memcpy(f + 6, our_mac, 6);
	f[12] = (uint8_t)((n + 8) >> 8);
	f[13] = (uint8_t)(n + 8);
	memcpy(f + 14, snap, 8);
	memcpy(f + 22, p, n);
	int len = 22 + n;
	if (len < 60) {
		memset(f + len, 0, 60 - len);
		len = 60;
	}
	ops->send(l->ctx, f, len);
}

static void send_ddp(struct at_link *l, uint16_t dnet, uint8_t dnode, uint8_t dsock, uint8_t ssock,
                     uint8_t type, const uint8_t *data, int n)
{
	uint8_t d[600];
	if (n > 586) return;
	int len = 13 + n;
	d[0] = (uint8_t)((len >> 8) & 3);	/* hop count 0 */
	d[1] = (uint8_t)len;
	d[4] = (uint8_t)(dnet >> 8); d[5] = (uint8_t)dnet;
	d[6] = AT_NET >> 8; d[7] = AT_NET & 0xff;
	d[8] = dnode; d[9] = AT_NODE;
	d[10] = dsock; d[11] = ssock; d[12] = type;
	memcpy(d + 13, data, n);
	uint16_t ck = at_ddp_checksum(d + 4, len - 4);
	d[2] = (uint8_t)(ck >> 8);
	d[3] = (uint8_t)ck;
	send_frame(l, lookup(l, dnet, dnode), snap_ddp, d, len);
}

/* ---------------------------------------------------------------- AARP */

static void aarp_input(struct at_link *l, const uint8_t *src_mac, const uint8_t *p, int n)
{
	if (n < 28) return;
	if (p[0] != 0 || p[1] != 1 || p[2] != 0x80 || p[3] != 0x9b || p[4] != 6 || p[5] != 4) return;
	int fn = p[6] << 8 | p[7];
	uint16_t snet = p[15] << 8 | p[16];
	uint8_t snode = p[17];
	uint16_t dnet = p[25] << 8 | p[26];
	uint8_t dnode = p[27];
	if (fn == 1 || fn == 2)		/* request, response: a real address */
		learn(l, snet, snode, p + 8);
	if ((fn == 1 || fn == 3) && dnode == AT_NODE && dnet == AT_NET) {
		/* who has us (1), or a Mac trying our address (3): answer */
		uint8_t r[28];
		memcpy(r, p, 6);
		r[6] = 0; r[7] = 2;
		memcpy(r + 8, our_mac, 6);
		r[14] = 0; r[15] = AT_NET >> 8; r[16] = AT_NET & 0xff; r[17] = AT_NODE;
		memcpy(r + 18, p + 8, 6);
		memcpy(r + 24, p + 14, 4);
		send_frame(l, src_mac, snap_aarp, r, 28);
	}
}

/* ---------------------------------------------------------------- NBP */

static int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

/* NBP name matching: case-insensitive; "=" alone matches anything; one
 * "≈" (0xC5 in MacRoman) matches any run of characters */
int at_nbp_match(const uint8_t *pat, int patlen, const char *name)
{
	int nlen = (int)strlen(name);
	if (patlen == 1 && pat[0] == '=') return 1;
	int star = -1;
	for (int i = 0; i < patlen; i++)
		if (pat[i] == 0xc5) { star = i; break; }
	if (star < 0) {
		if (patlen != nlen) return 0;
		for (int i = 0; i < nlen; i++)
			if (lc(pat[i]) != lc((uint8_t)name[i])) return 0;
		return 1;
	}
	int pre = star, post = patlen - star - 1;
	if (pre + post > nlen) return 0;
	for (int i = 0; i < pre; i++)
		if (lc(pat[i]) != lc((uint8_t)name[i])) return 0;
	for (int i = 0; i < post; i++)
		if (lc(pat[star + 1 + i]) != lc((uint8_t)name[nlen - post + i])) return 0;
	return 1;
}

static const char nbp_type[] = "LaserWriter";

static void nbp_input(struct at_link *l, uint16_t snet, uint8_t snode, const uint8_t *d, int n)
{
	if (n < 2) return;
	int fn = d[0] >> 4, count = d[0] & 15;
	if ((fn != 1 && fn != 2) || count < 1) return;	/* BrRq, LkUp */
	const uint8_t *t = d + 2, *end = d + n;
	if (end - t < 5) return;
	uint16_t rnet = t[0] << 8 | t[1];
	uint8_t rnode = t[2], rsock = t[3];
	const uint8_t *s = t + 5, *obj, *type, *zone;
	if (s >= end || s + 1 + s[0] > end) return;
	obj = s; s += 1 + s[0];
	if (s >= end || s + 1 + s[0] > end) return;
	type = s; s += 1 + s[0];
	if (s >= end || s + 1 + s[0] > end) return;
	zone = s;
	(void)zone;	/* one zone ("*"): every zone name is ours */
	if (rnet == 0) rnet = snet;
	if (rnode == 0) rnode = snode;

	uint8_t r[586];
	int len = 2, found = 0;
	for (int i = 0; i < nprinters && found < 15; i++) {
		const char *name = printers[i].name;
		if (!at_nbp_match(obj + 1, obj[0], name) || !at_nbp_match(type + 1, type[0], nbp_type))
			continue;
		int need = 5 + 1 + (int)strlen(name) + 1 + (int)strlen(nbp_type) + 2;
		if (len + need > (int)sizeof r) break;
		r[len++] = AT_NET >> 8; r[len++] = AT_NET & 0xff;
		r[len++] = AT_NODE; r[len++] = (uint8_t)(AT_SOCK_BASE + i); r[len++] = (uint8_t)i;
		r[len++] = (uint8_t)strlen(name);
		memcpy(r + len, name, strlen(name)); len += (int)strlen(name);
		r[len++] = (uint8_t)strlen(nbp_type);
		memcpy(r + len, nbp_type, strlen(nbp_type)); len += (int)strlen(nbp_type);
		r[len++] = 1; r[len++] = '*';
		found++;
	}
	if (!found) return;
	r[0] = (uint8_t)(3 << 4 | found);	/* LkUp-Reply */
	r[1] = d[1];
	send_ddp(l, rnet, rnode, rsock, AT_SOCK_NIS, 2, r, len);
}

/* ---------------------------------------------------------------- ATP */

#define ATP_TREQ 0x40
#define ATP_TRESP 0x80
#define ATP_TREL 0xc0
#define ATP_XO 0x20
#define ATP_EOM 0x10

/* PAP function codes (in the second ATP user byte) */
#define PAP_OPEN 1
#define PAP_OPENREPLY 2
#define PAP_READ 3
#define PAP_DATA 4
#define PAP_TICKLE 5
#define PAP_CLOSE 6
#define PAP_CLOSEREPLY 7
#define PAP_SENDSTATUS 8
#define PAP_STATUS 9

#define PAP_QUANTUM 8		/* 512-byte packets the Mac may send us at a time */
#define READ_RETRY_MS 5000
#define TICKLE_MS 60000
#define CONN_TIMEOUT_MS 120000

static void send_treq(struct at_link *l, uint16_t net, uint8_t node, uint8_t dsock, uint8_t ssock, int xo,
                      uint8_t bitmap, uint16_t tid, const uint8_t user[4])
{
	uint8_t a[8];
	a[0] = ATP_TREQ | (xo ? ATP_XO : 0);	/* release timer 30 s */
	a[1] = bitmap;
	a[2] = (uint8_t)(tid >> 8); a[3] = (uint8_t)tid;
	memcpy(a + 4, user, 4);
	send_ddp(l, net, node, dsock, ssock, 3, a, 8);
}

static void send_resp_pkts(struct at_link *l, struct resp *r, uint8_t bitmap)
{
	for (int i = 0; i < r->npkt; i++) {
		if (!(bitmap & (1 << i))) continue;
		uint8_t a[8 + 578];
		a[0] = ATP_TRESP | (i == r->npkt - 1 ? ATP_EOM : 0);
		a[1] = (uint8_t)i;
		a[2] = (uint8_t)(r->tid >> 8); a[3] = (uint8_t)r->tid;
		memcpy(a + 4, r->user[i], 4);
		memcpy(a + 8, r->data[i], r->dlen[i]);
		send_ddp(l, r->net, r->node, r->sock, r->from, 3, a, 8 + r->dlen[i]);
	}
}

static struct resp *resp_find(struct at_link *l, uint16_t net, uint8_t node, uint8_t sock, uint16_t tid)
{
	for (struct resp *r = l->resps; r; r = r->next)
		if (r->net == net && r->node == node && r->sock == sock && r->tid == tid) return r;
	return NULL;
}

static void resp_drop(struct at_link *l, struct resp *gone)
{
	for (struct resp **pp = &l->resps; *pp; pp = &(*pp)->next)
		if (*pp == gone) {
			*pp = gone->next;
			free(gone);
			l->nresps--;
			return;
		}
}

static const uint32_t trel_ms[8] = { 30000, 60000, 120000, 240000, 480000, 30000, 30000, 30000 };

/* Answer a request with R (packets filled in); kept for XO requests */
static void respond(struct at_link *l, struct resp *r, uint8_t bitmap, int xo, uint8_t trel, uint32_t now)
{
	send_resp_pkts(l, r, bitmap);
	if (!xo) {
		free(r);
		return;
	}
	while (l->nresps >= 16 && l->resps) {	/* oldest first out */
		struct resp *o = l->resps;
		while (o->next) o = o->next;
		resp_drop(l, o);
	}
	r->expires = now + trel_ms[trel & 7];
	r->next = l->resps;
	l->resps = r;
	l->nresps++;
}

static struct resp *resp_new(uint16_t net, uint8_t node, uint8_t sock, uint8_t from, uint16_t tid)
{
	struct resp *r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->net = net; r->node = node; r->sock = sock; r->from = from; r->tid = tid;
	return r;
}

/* ---------------------------------------------------------------- PAP */

static const char *printer_status(int printer)
{
	(void)printer;
	return "status: idle";
}

static int pstr(uint8_t *d, const char *s)
{
	size_t n = strlen(s);
	if (n > 255) n = 255;
	d[0] = (uint8_t)n;
	memcpy(d + 1, s, n);
	return (int)n + 1;
}

static void start_read(struct at_link *l, struct conn *c, uint32_t now)
{
	if (++c->seq == 0) c->seq = 1;
	c->req_tid = l->tid++;
	c->req_active = 1;
	c->req_pending = (uint8_t)((1u << PAP_QUANTUM) - 1);
	c->reof = 0;
	memset(c->rlen, 0, sizeof c->rlen);
	c->req_time = now;
	c->sent = now;
	uint8_t u[4] = { c->connid, PAP_READ, (uint8_t)(c->seq >> 8), (uint8_t)c->seq };
	send_treq(l, c->cnet, c->cnode, c->csock, c->sock, 1, c->req_pending, c->req_tid, u);
}

/* Our output (answers, errors, end of file) for a waiting SendData */
static void flush_output(struct at_link *l, struct conn *c, uint32_t now)
{
	if (!c->cread || (!c->out.len && !c->out_eof)) return;
	struct resp *r = resp_new(c->cnet, c->cnode, c->cread_sock, c->sock, c->cread_tid);
	if (!r) return;
	/* as many packets as the Mac has buffers for: its flow quantum and
	 * the low bits of its request's bitmap */
	int max = 0;
	while (max < 8 && max < c->cquantum && (c->cread_bitmap & (1 << max))) max++;
	if (!max) max = 1;
	int n = 0;
	size_t off = 0;
	do {
		size_t k = c->out.len - off > 512 ? 512 : c->out.len - off;
		if (k) memcpy(r->data[n], c->out.p + off, k);
		r->dlen[n] = (uint16_t)k;
		off += k;
		n++;
	} while (off < c->out.len && n < max);
	int eof = c->out_eof && off == c->out.len;
	for (int i = 0; i < n; i++) {
		r->user[i][0] = c->connid;
		r->user[i][1] = PAP_DATA;
		r->user[i][2] = (uint8_t)eof;
		r->user[i][3] = 0;
	}
	r->npkt = n;
	buf_consume(&c->out, off);
	c->cread = 0;
	c->sent = now;
	respond(l, r, c->cread_bitmap, c->cread_xo, c->cread_trel, now);
	if (eof) {
		/* Both ends have said end of file: the job is over, but not
		 * the connection. LaserWriter 8 sends its next job on it (the
		 * Chooser's Auto Setup sends two queries in a row), so ask for
		 * more, as papd does, and start the next job from scratch. */
		c->in_eof = c->out_eof = 0;
		c->mode = 0;
		c->hdr_done = c->job_failed = 0;
		c->bytes = 0;
		at_buf_free(&c->hdr);
		memset(&c->q, 0, sizeof c->q);
		start_read(l, c, now);
	}
}

static void copy_comment(const char *line, const char *key, char *out, size_t size)
{
	const char *p = line + strlen(key);
	while (*p == ' ' || *p == '\t') p++;
	size_t n = 0;
	if (*p == '(') {	/* a PostScript string: (My Document) */
		p++;
		while (*p && *p != ')' && n + 1 < size) out[n++] = *p++;
	} else
		while (*p && n + 1 < size) out[n++] = *p++;
	while (n && (out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
	out[n] = 0;
}

/* The DSC header comments of a print job: title, application, page size */
static void parse_header(const struct at_buf *h, struct at_jobinfo *info)
{
	char line[256];
	size_t i = 0;
	int bbox_h = 0, media_w = 0, media_h = 0;
	while (i < h->len) {
		size_t n = 0;
		while (i < h->len && h->p[i] != '\r' && h->p[i] != '\n') {
			if (n + 1 < sizeof line) line[n++] = (char)h->p[i];
			i++;
		}
		while (i < h->len && (h->p[i] == '\r' || h->p[i] == '\n')) i++;
		line[n] = 0;
		if (starts(line, "%%Title:") && !info->title[0])
			copy_comment(line, "%%Title:", info->title, sizeof info->title);
		else if (starts(line, "%%Creator:") && !info->app[0])
			copy_comment(line, "%%Creator:", info->app, sizeof info->app);
		else if (starts(line, "%%BoundingBox:")) {
			int x0, y0, x1, y1;
			if (sscanf(line + 14, "%d %d %d %d", &x0, &y0, &x1, &y1) == 4) bbox_h = y1;
		} else if (starts(line, "%%DocumentMedia:") && !media_w) {
			/* "%%DocumentMedia: Default 612 792 0 () ()", as
			 * LaserWriter 8 writes it: the paper chosen in Page Setup */
			char name[64];
			int w, ht;
			if (sscanf(line + 16, "%63s %d %d", name, &w, &ht) == 3 && w > 0 && ht > 0 && w < 10000 &&
			    ht < 10000) {
				media_w = w;
				media_h = ht;
			}
		}
	}
	/* LaserWriter 8's creator is "SimpleText: LaserWriter 8 8.3.4": the
	 * application is the part before the driver */
	char *drv = strstr(info->app, ": ");
	if (drv) {
		size_t k = strlen(drv + 2);	/* (it may be cut short) */
		if (strncmp(drv + 2, "LaserWriter", k < 11 ? k : 11) == 0) *drv = 0;
	}
	info->page_w = 612;	/* US Letter, A4 when the drawing is taller */
	info->page_h = 792;
	if (media_w) {
		info->page_w = media_w;
		info->page_h = media_h;
	} else if (bbox_h > 792) {
		info->page_w = 595;
		info->page_h = 842;
	}
}

/* End of the header: the first line that is not a %% comment, %%EndComments */
static int header_complete(const struct at_buf *h)
{
	size_t i = 0;
	int first = 1;
	while (i < h->len) {
		size_t s = i;
		while (i < h->len && h->p[i] != '\r' && h->p[i] != '\n') i++;
		if (i >= h->len) return 0;	/* line not complete yet */
		size_t n = i - s;
		while (i < h->len && (h->p[i] == '\r' || h->p[i] == '\n')) i++;
		if (first) { first = 0; continue; }
		if (n == 0) continue;
		if (n < 2 || h->p[s] != '%' || h->p[s + 1] != '%') return 1;
		if (n >= 13 && memcmp(h->p + s, "%%EndComments", 13) == 0) return 1;
	}
	return 0;
}

static void job_write(struct conn *c, const uint8_t *p, size_t n)
{
	if (!n || c->job_failed || !c->job) return;
	if (ops->job_data(c->job, p, n) < 0) {
		LOG("PAP: print job for \"%s\" failed while sending", c->pname);
		ops->job_abort(c->job);
		c->job = NULL;
		c->job_failed = 1;
	}
	c->bytes += n;
}

static void job_start(struct at_link *l, struct conn *c)
{
	struct at_jobinfo info;
	memset(&info, 0, sizeof info);
	info.printer = c->printer;
	memcpy(info.printer_name, c->pname, sizeof info.printer_name);
	memcpy(info.target, c->target, sizeof info.target);
	parse_header(&c->hdr, &info);
	c->hdr_done = 1;
	c->job = ops->job_open(l->ctx, &info);
	if (!c->job) {
		c->job_failed = 1;
		LOG("PAP: cannot start a print job for \"%s\"", c->pname);
	} else
		LOG("PAP: print job \"%s\" (%s) for \"%s\"", info.title, info.app, c->pname);
	job_write(c, c->hdr.p, c->hdr.len);
	at_buf_free(&c->hdr);
}

static void spool_error(struct conn *c, const char *msg)
{
	/* LaserWriter 8 shows %%[ Error: ... ]%% from the printer to the user */
	buf_str(&c->out, "%%[ Error: ");
	buf_str(&c->out, msg);
	buf_str(&c->out, "; OffendingCommand: spooler ]%%\r");
}

static void conn_data(struct at_link *l, struct conn *c, const uint8_t *p, size_t n, int eof)
{
	if (c->mode == 0) {
		at_buf_add(&c->hdr, p, n);
		size_t i = 0;
		while (i < c->hdr.len && c->hdr.p[i] != '\r' && c->hdr.p[i] != '\n') i++;
		if (i == c->hdr.len && !eof && c->hdr.len < 4096) return;	/* first line incomplete */
		/* "%!PS-Adobe-3.0 Query": LaserWriter 8 asking, nothing to print */
		const char *magic = "%!PS-Adobe-";
		int query = 0;
		if (i >= strlen(magic) && memcmp(c->hdr.p, magic, strlen(magic)) == 0) {
			size_t k = strlen(magic);
			while (k < i && c->hdr.p[k] != ' ' && c->hdr.p[k] != '\t') k++;
			while (k < i && (c->hdr.p[k] == ' ' || c->hdr.p[k] == '\t')) k++;
			query = i - k >= 5 && memcmp(c->hdr.p + k, "Query", 5) == 0;
		}
		if (!c->hdr.len) query = 1;	/* an empty job: nothing to print */
		c->mode = query ? 1 : 2;
		struct at_buf h = c->hdr;
		memset(&c->hdr, 0, sizeof c->hdr);
		if (query) {
			at_query_feed(&c->q, h.p, h.len, &c->out);
			at_buf_free(&h);
		} else {
			c->hdr = h;
			if (header_complete(&c->hdr) || c->hdr.len >= 4096) job_start(l, c);
		}
	} else if (c->mode == 1)
		at_query_feed(&c->q, p, n, &c->out);
	else if (!c->hdr_done) {
		at_buf_add(&c->hdr, p, n);
		if (header_complete(&c->hdr) || c->hdr.len >= 4096) job_start(l, c);
	} else
		job_write(c, p, n);

	if (!eof) return;
	c->in_eof = 1;
	if (c->mode == 1)
		at_query_end(&c->q, &c->out);
	else if (c->mode == 2) {
		if (!c->hdr_done) job_start(l, c);
		char msg[128] = "";
		if (c->job) {
			void *j = c->job;
			c->job = NULL;
			if (ops->job_end(j, msg, sizeof msg) < 0) {
				LOG("PAP: print job for \"%s\" refused: %s", c->pname, msg);
				spool_error(c, msg[0] ? msg : "the print service refused the job");
			} else
				LOG("PAP: print job for \"%s\" queued (%lu bytes) %s", c->pname, c->bytes, msg);
		} else
			spool_error(c, "the print service is not available");
	}
	c->out_eof = 1;
}

static struct conn *conn_find(struct at_link *l, uint16_t net, uint8_t node, uint8_t connid, uint8_t sock, int *idx)
{
	for (int i = 0; i < AT_MAX_CONNS; i++) {
		struct conn *c = l->conns[i];
		if (c && c->cnode == node && (c->cnet == net || net == 0) && c->connid == connid && c->sock == sock) {
			if (idx) *idx = i;
			return c;
		}
	}
	return NULL;
}

static void pap_treq(struct at_link *l, uint16_t snet, uint8_t snode, uint8_t ssock, uint8_t dsock,
                     uint8_t ctrl, uint8_t bitmap, uint16_t tid, const uint8_t *user, const uint8_t *d, int n,
                     uint32_t now)
{
	int xo = ctrl & ATP_XO;
	int printer = dsock - AT_SOCK_BASE;
	uint8_t connid = user[0];
	int idx = -1;
	struct conn *c = conn_find(l, snet, snode, connid, dsock, &idx);
	if (c) c->heard = now;

	switch (user[1]) {
	case PAP_OPEN: {
		if (n < 2) return;
		struct resp *r = resp_new(snet, snode, ssock, dsock, tid);
		if (!r) return;
		if (c && c->open_tid == tid) {
			/* a retried OpenConn (at-least-once): same answer again */
		} else {
			if (c) conn_free(l, idx);	/* the Mac reuses the id: the old one is dead */
			c = NULL;
			for (int i = 0; i < AT_MAX_CONNS && !c; i++)
				if (!l->conns[i]) {
					c = l->conns[i] = calloc(1, sizeof *c);
					idx = i;
				}
		}
		r->npkt = 1;
		r->user[0][0] = connid;
		r->user[0][1] = PAP_OPENREPLY;
		r->data[0][0] = dsock;
		r->data[0][1] = PAP_QUANTUM;
		if (!c) {		/* all connections busy */
			r->data[0][2] = r->data[0][3] = 0xff;
			r->dlen[0] = (uint16_t)(4 + pstr(r->data[0] + 4, "status: busy"));
			respond(l, r, bitmap, xo, ctrl, now);
			return;
		}
		int fresh = c->open_tid != tid || !c->sock;
		if (fresh) {
			c->printer = printer;
			memcpy(c->pname, printers[printer].name, sizeof c->pname);
			memcpy(c->target, printers[printer].target, sizeof c->target);
			c->cnet = snet;
			c->cnode = snode;
			c->csock = d[0];
			c->cquantum = d[1];
			c->connid = connid;
			c->sock = dsock;
			c->open_tid = tid;
			c->heard = c->sent = now;
			c->rseq = 1;
			LOG("PAP: %u.%u opened \"%s\" (connection %u, flow quantum %u)", snet, snode, c->pname, connid,
			    c->cquantum);
		}
		r->dlen[0] = (uint16_t)(4 + pstr(r->data[0] + 4, printer_status(printer)));
		respond(l, r, bitmap, xo, ctrl, now);
		if (fresh) start_read(l, c, now);
		return;
	}
	case PAP_SENDSTATUS: {
		struct resp *r = resp_new(snet, snode, ssock, dsock, tid);
		if (!r) return;
		r->npkt = 1;
		r->user[0][1] = PAP_STATUS;
		r->dlen[0] = (uint16_t)(4 + pstr(r->data[0] + 4, printer_status(printer)));
		respond(l, r, bitmap, xo, ctrl, now);
		return;
	}
	case PAP_READ: {
		if (!c) return;
		if (c->cread && c->cread_tid == tid) {	/* retry of the one we hold */
			c->cread_bitmap = bitmap;
			return;
		}
		uint16_t seq = user[2] << 8 | user[3];
		if (seq != 0) {
			if (seq != c->rseq) return;	/* old */
			if (++c->rseq == 0) c->rseq = 1;
		}
		c->cread = 1;
		c->cread_tid = tid;
		c->cread_sock = ssock;
		c->cread_bitmap = bitmap;
		c->cread_xo = (uint8_t)xo;
		c->cread_trel = ctrl;
		flush_output(l, c, now);
		return;
	}
	case PAP_TICKLE:
		return;
	case PAP_CLOSE: {
		struct resp *r = resp_new(snet, snode, ssock, dsock, tid);
		if (!r) return;
		r->npkt = 1;
		r->user[0][0] = connid;
		r->user[0][1] = PAP_CLOSEREPLY;
		respond(l, r, bitmap, xo, ctrl, now);
		if (c) {
			if (c->job) LOG("PAP: \"%s\" closed before the end of the job: cancelled", c->pname);
			LOG("PAP: %u.%u closed \"%s\"", snet, snode, c->pname);
			conn_free(l, idx);
		}
		return;
	}
	}
}

static void pap_tresp(struct at_link *l, uint8_t snode, uint8_t ssock, uint8_t dsock, uint8_t ctrl, uint8_t seq,
                      uint16_t tid, const uint8_t *user, const uint8_t *d, int n, uint32_t now)
{
	struct conn *c = NULL;
	for (int i = 0; i < AT_MAX_CONNS; i++)
		if (l->conns[i] && l->conns[i]->req_active && l->conns[i]->req_tid == tid &&
		    l->conns[i]->cnode == snode && l->conns[i]->sock == dsock && l->conns[i]->csock == ssock)
			c = l->conns[i];
	if (!c || seq > 7) return;
	c->heard = now;
	if (user[0] != c->connid || user[1] != PAP_DATA) return;
	if (c->req_pending & (1 << seq)) {
		if (n > 512) n = 512;
		memcpy(c->rbuf[seq], d, n);
		c->rlen[seq] = (uint16_t)n;
		if (user[2]) c->reof = 1;
		c->req_pending &= (uint8_t)~(1 << seq);
	}
	if (ctrl & ATP_EOM)	/* the last packet: nothing above it comes */
		c->req_pending &= (uint8_t)((1u << (seq + 1)) - 1);
	if (c->req_pending) return;

	/* all there: release the Mac's copy, take the data, ask for more */
	c->req_active = 0;
	uint8_t a[8] = { ATP_TREL, 0, (uint8_t)(tid >> 8), (uint8_t)tid, 0, 0, 0, 0 };
	send_ddp(l, c->cnet, c->cnode, c->csock, c->sock, 3, a, 8);
	int eof = c->reof;
	for (int i = 0; i < 8; i++)
		if (c->rlen[i]) conn_data(l, c, c->rbuf[i], c->rlen[i], 0);
	if (eof)
		conn_data(l, c, NULL, 0, 1);
	else
		start_read(l, c, now);
	flush_output(l, c, now);
}

static void atp_input(struct at_link *l, uint16_t snet, uint8_t snode, uint8_t ssock, uint8_t dsock,
                      const uint8_t *d, int n, uint32_t now)
{
	if (n < 8) return;
	int printer = dsock - AT_SOCK_BASE;
	if (printer < 0 || printer >= AT_MAX_PRINTERS) return;
	uint8_t ctrl = d[0];
	uint16_t tid = d[2] << 8 | d[3];
	switch (ctrl & 0xc0) {
	case ATP_TREQ: {
		struct resp *r = resp_find(l, snet, snode, ssock, tid);
		if (r) {	/* duplicate of an answered XO request */
			r->expires = now + trel_ms[ctrl & 7];
			send_resp_pkts(l, r, d[1]);
			return;
		}
		/* a new connection needs a printer that is still published */
		if (d[5] == PAP_OPEN && printer >= nprinters) return;
		pap_treq(l, snet, snode, ssock, dsock, ctrl, d[1], tid, d + 4, d + 8, n - 8, now);
		return;
	}
	case ATP_TRESP:
		pap_tresp(l, snode, ssock, dsock, ctrl, d[1], tid, d + 4, d + 8, n - 8, now);
		return;
	case ATP_TREL: {
		struct resp *r = resp_find(l, snet, snode, ssock, tid);
		if (r) resp_drop(l, r);
		return;
	}
	}
}

/* ---------------------------------------------------------------- input */

void at_input(struct at_link *l, const uint8_t *f, int len, uint32_t now)
{
	const uint8_t *p;
	int n;
	int kind = at_frame_kind(f, len, &p, &n);
	if (kind == AT_FRAME_AARP) {
		aarp_input(l, f + 6, p, n);
		return;
	}
	if (kind != AT_FRAME_DDP || n < 13) return;
	int dlen = (p[0] & 3) << 8 | p[1];
	if (dlen < 13 || dlen > n) return;
	if ((p[2] || p[3]) && at_ddp_checksum(p + 4, dlen - 4) != (p[2] << 8 | p[3])) return;
	uint16_t dnet = p[4] << 8 | p[5], snet = p[6] << 8 | p[7];
	uint8_t dnode = p[8], snode = p[9], dsock = p[10], ssock = p[11], type = p[12];
	learn(l, snet, snode, f + 6);
	if (dnode == 255) {
		if (dsock == AT_SOCK_NIS && type == 2) nbp_input(l, snet, snode, p + 13, dlen - 13);
		return;
	}
	if (dnode != AT_NODE || (dnet != AT_NET && dnet != 0)) return;
	if (dsock == AT_SOCK_NIS && type == 2)
		nbp_input(l, snet, snode, p + 13, dlen - 13);
	else if (type == 3)
		atp_input(l, snet, snode, ssock, dsock, p + 13, dlen - 13, now);
}

/* ---------------------------------------------------------------- timers */

static uint32_t until(uint32_t now, uint32_t when) { return (int32_t)(when - now) > 0 ? when - now : 0; }

uint32_t at_tick(struct at_link *l, uint32_t now)
{
	uint32_t next = 0xffffffff;
	for (struct resp *r = l->resps, *nx; r; r = nx) {
		nx = r->next;
		if ((int32_t)(now - r->expires) >= 0)
			resp_drop(l, r);
		else if (until(now, r->expires) < next)
			next = until(now, r->expires);
	}
	for (int i = 0; i < AT_MAX_CONNS; i++) {
		struct conn *c = l->conns[i];
		if (!c) continue;
		if (now - c->heard >= CONN_TIMEOUT_MS) {
			LOG("PAP: %u.%u silent for %u s: connection to \"%s\" dropped%s", c->cnet, c->cnode,
			    CONN_TIMEOUT_MS / 1000, c->pname, c->job ? ", print job cancelled" : "");
			conn_free(l, i);
			continue;
		}
		if (c->req_active && now - c->req_time >= READ_RETRY_MS) {
			uint8_t u[4] = { c->connid, PAP_READ, (uint8_t)(c->seq >> 8), (uint8_t)c->seq };
			send_treq(l, c->cnet, c->cnode, c->csock, c->sock, 1, c->req_pending, c->req_tid, u);
			c->req_time = c->sent = now;
		}
		if (now - c->sent >= TICKLE_MS) {
			uint8_t u[4] = { c->connid, PAP_TICKLE, 0, 0 };
			send_treq(l, c->cnet, c->cnode, c->csock, c->sock, 0, 0, l->tid++, u);
			c->sent = now;
		}
		uint32_t t = until(now, c->heard + CONN_TIMEOUT_MS);
		if (c->req_active && until(now, c->req_time + READ_RETRY_MS) < t) t = until(now, c->req_time + READ_RETRY_MS);
		if (until(now, c->sent + TICKLE_MS) < t) t = until(now, c->sent + TICKLE_MS);
		if (t < next) next = t;
	}
	return next;
}

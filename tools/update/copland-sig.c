// SPDX-License-Identifier: GPL-2.0-or-later
/* copland-sig: Ed25519 keys and signatures for the Copland update
 * repository (docs/update-repo.md). The same program runs on the build
 * machine, which signs, and on the Mac, which checks.
 *
 *   copland-sig keygen SECRET PUBLIC [--days N] [--name NAME]
 *   copland-sig pubkey SECRET
 *   copland-sig sign SECRET FILE              prints "sig KEYID HEX"
 *   copland-sig verify KEYRING SIGS FILE      any trusted signature, no state
 *   copland-sig accept --keys FILE [--keys FILE...] --channel NAME
 *                      [--state FILE] [--now EPOCH] [--no-write] INDEX SIGS
 *
 * "accept" is the one the Mac uses. It checks a signed channel index
 * against the pinned keys, the keys and revocations earlier indexes
 * carried, the serial and date of the last index it accepted, and the
 * index's expiry. On success it records the new state (atomically) and
 * prints one line, "ok serial=N date=D expires=E key=KEYID".
 *
 * Monocypher (third_party/monocypher, BSD-2-Clause or CC0) does the
 * Ed25519 arithmetic. Everything else here is parsing, kept strict: an
 * index is plain lines of printable text, with no NUL and no CR. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "monocypher.h"
#include "monocypher-ed25519.h"

#define MAX_INDEX (4L << 20)     /* 4 MiB: a channel with many packages */
#define MAX_SMALL (64L << 10)    /* key, signature and state files */
#define MAX_KEYS  64
#define MAX_SIGS  16
#define KEYID_LEN 16             /* hex digits: the first 8 bytes of the key */

typedef long long i64;

static const char *prog = "copland-sig";

static void die(const char *fmt, const char *arg)
{
	fprintf(stderr, "%s: ", prog);
	fprintf(stderr, fmt, arg ? arg : "");
	fputc('\n', stderr);
	exit(1);
}

/* Reads a whole file; returns NULL if it cannot be read or is larger than
 * max. *len gets the length; a NUL is appended. */
static char *slurp(const char *path, long max, size_t *len)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) return NULL;
	size_t cap = 4096, n = 0;
	char *buf = malloc(cap + 1);
	for (;;) {
		if (!buf) { close(fd); return NULL; }
		if (n == cap) {
			if ((long)cap >= max) { free(buf); close(fd); errno = EFBIG; return NULL; }
			cap = cap * 2 > (size_t)max ? (size_t)max : cap * 2;
			char *b = realloc(buf, cap + 1);
			if (!b) { free(buf); close(fd); return NULL; }
			buf = b;
		}
		ssize_t r = read(fd, buf + n, cap - n);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) { free(buf); close(fd); return NULL; }
		if (r == 0) break;
		n += (size_t)r;
	}
	close(fd);
	buf[n] = 0;
	*len = n;
	return buf;
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;               /* lower case only: one spelling per key */
}

static int unhex(uint8_t *out, size_t n, const char *s, size_t slen)
{
	if (slen != 2 * n) return 0;
	for (size_t i = 0; i < n; i++) {
		int a = hexval(s[2*i]), b = hexval(s[2*i+1]);
		if (a < 0 || b < 0) return 0;
		out[i] = (uint8_t)(a << 4 | b);
	}
	return 1;
}

static void tohex(char *out, const uint8_t *in, size_t n)
{
	static const char d[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[2*i] = d[in[i] >> 4];
		out[2*i+1] = d[in[i] & 15];
	}
	out[2*n] = 0;
}

/* A decimal number of at most 18 digits, no sign. */
static int number(const char *s, size_t len, i64 *v)
{
	if (len == 0 || len > 18) return 0;
	i64 x = 0;
	for (size_t i = 0; i < len; i++) {
		if (s[i] < '0' || s[i] > '9') return 0;
		x = x * 10 + (s[i] - '0');
	}
	*v = x;
	return 1;
}

/* Splits text into lines in place. Rejects NUL, CR, other control
 * characters and a missing final newline. Returns the line count, or -1. */
static int split_lines(char *text, size_t len, char ***lines)
{
	if (len == 0 || text[len-1] != '\n') return -1;
	int count = 0;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)text[i];
		if (c == '\n') count++;
		else if (c < 0x20 && c != '\t') return -1;
		else if (c == 0x7f) return -1;
	}
	char **v = calloc((size_t)count + 1, sizeof *v);
	if (!v) return -1;
	int k = 0;
	char *p = text;
	for (size_t i = 0; i < len; i++)
		if (text[i] == '\n') { text[i] = 0; v[k++] = p; p = text + i + 1; }
	*lines = v;
	return count;
}

/* The n-th space-separated word of a line (0-based); *wl gets its length. */
static const char *word(const char *line, int n, size_t *wl)
{
	const char *p = line;
	for (int i = 0; ; i++) {
		while (*p == ' ') p++;
		if (!*p) return NULL;
		const char *e = p;
		while (*e && *e != ' ') e++;
		if (i == n) { *wl = (size_t)(e - p); return p; }
		p = e;
	}
}

static int is(const char *w, size_t wl, const char *lit)
{
	return w && wl == strlen(lit) && !memcmp(w, lit, wl);
}

/* ------------------------------------------------------------ keyrings */

typedef struct {
	uint8_t pub[32];
	char id[KEYID_LEN + 1];
	i64 expires;
} Key;

typedef struct {
	Key keys[MAX_KEYS];
	int nkeys;
	char revoked[MAX_KEYS][KEYID_LEN + 1];
	int nrevoked;
} Ring;

static void key_id(char *id, const uint8_t pub[32])
{
	char full[65];
	tohex(full, pub, 32);
	memcpy(id, full, KEYID_LEN);
	id[KEYID_LEN] = 0;
}

static int revoked(const Ring *r, const char *id)
{
	for (int i = 0; i < r->nrevoked; i++)
		if (!strcmp(r->revoked[i], id)) return 1;
	return 0;
}

static void add_revoke(Ring *r, const char *id)
{
	if (revoked(r, id)) return;
	if (r->nrevoked == MAX_KEYS) die("too many revoked keys%s", "");
	strcpy(r->revoked[r->nrevoked++], id);
}

/* Adds or replaces a key. A later statement about the same key (an
 * endorsement in a newer index) sets its expiry. */
static void add_key(Ring *r, const uint8_t pub[32], i64 expires)
{
	for (int i = 0; i < r->nkeys; i++)
		if (!memcmp(r->keys[i].pub, pub, 32)) { r->keys[i].expires = expires; return; }
	if (r->nkeys == MAX_KEYS) die("too many keys%s", "");
	Key *k = &r->keys[r->nkeys++];
	memcpy(k->pub, pub, 32);
	key_id(k->id, pub);
	k->expires = expires;
}

/* "key PUBHEX EXPIRES [NAME...]" or "revoke KEYID". Returns 1 if the line
 * is one of them and well formed, 0 if it is something else, -1 if it is
 * a key or revoke line that is malformed. */
static int ring_line(Ring *r, const char *line)
{
	size_t l0, l1, l2;
	const char *w0 = word(line, 0, &l0);
	if (is(w0, l0, "key")) {
		const char *w1 = word(line, 1, &l1), *w2 = word(line, 2, &l2);
		uint8_t pub[32];
		i64 exp;
		if (!w1 || !w2 || !unhex(pub, 32, w1, l1) || !number(w2, l2, &exp)) return -1;
		add_key(r, pub, exp);
		return 1;
	}
	if (is(w0, l0, "revoke")) {
		const char *w1 = word(line, 1, &l1);
		char id[KEYID_LEN + 1];
		if (!w1 || l1 != KEYID_LEN || word(line, 2, &l2)) return -1;
		for (size_t i = 0; i < l1; i++) if (hexval(w1[i]) < 0) return -1;
		memcpy(id, w1, KEYID_LEN);
		id[KEYID_LEN] = 0;
		add_revoke(r, id);
		return 1;
	}
	return 0;
}

static void load_ring(Ring *r, const char *path, int must_exist)
{
	size_t len;
	char *text = slurp(path, MAX_SMALL, &len), **lines;
	if (!text) {
		if (!must_exist && errno == ENOENT) return;
		die("cannot read %s", path);
	}
	if (len == 0) { free(text); return; }
	int n = split_lines(text, len, &lines);
	if (n < 0) die("%s: not a text file of lines", path);
	for (int i = 0; i < n; i++) {
		if (!lines[i][0] || lines[i][0] == '#') continue;
		if (ring_line(r, lines[i]) < 0) die("%s: bad key or revoke line", path);
	}
	free(lines);
	free(text);
}

/* --------------------------------------------------------------- state */

typedef struct {
	i64 serial, date;
	char index[65];          /* BLAKE2b-256 of the accepted index, hex */
	Ring ring;               /* keys and revocations carried by indexes */
} State;

static void load_state(State *s, const char *path)
{
	memset(s, 0, sizeof *s);
	if (!path) return;
	size_t len;
	char *text = slurp(path, MAX_SMALL, &len), **lines;
	if (!text) {
		if (errno == ENOENT) return;
		die("cannot read %s", path);
	}
	if (len == 0) die("%s is empty: remove it to start from the pinned keys", path);
	int n = split_lines(text, len, &lines);
	if (n < 1 || strcmp(lines[0], "copland-trust 1")) die("%s: not a trust state file", path);
	for (int i = 1; i < n; i++) {
		size_t l0, l1;
		const char *w0 = word(lines[i], 0, &l0), *w1 = word(lines[i], 1, &l1);
		if (is(w0, l0, "serial") && w1 && number(w1, l1, &s->serial)) continue;
		if (is(w0, l0, "date") && w1 && number(w1, l1, &s->date)) continue;
		if (is(w0, l0, "index") && w1 && l1 == 64) { memcpy(s->index, w1, 64); continue; }
		if (ring_line(&s->ring, lines[i]) == 1) continue;
		die("%s: bad line", path);
	}
	free(lines);
	free(text);
}

static void write_state(const State *s, const char *path)
{
	char tmp[4096];
	if (snprintf(tmp, sizeof tmp, "%s.new", path) >= (int)sizeof tmp) die("path too long%s", "");
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) die("cannot write %s", tmp);
	FILE *f = fdopen(fd, "w");
	if (!f) die("cannot write %s", tmp);
	fprintf(f, "copland-trust 1\nserial %lld\ndate %lld\nindex %s\n", s->serial, s->date, s->index);
	for (int i = 0; i < s->ring.nkeys; i++) {
		char hex[65];
		tohex(hex, s->ring.keys[i].pub, 32);
		fprintf(f, "key %s %lld\n", hex, s->ring.keys[i].expires);
	}
	for (int i = 0; i < s->ring.nrevoked; i++)
		fprintf(f, "revoke %s\n", s->ring.revoked[i]);
	if (fflush(f) || fsync(fd) || fclose(f)) die("cannot write %s", tmp);
	if (rename(tmp, path)) die("cannot rename to %s", path);
	/* the rename itself must reach the disk: ext2 has no journal */
	char dir[4096];
	strcpy(dir, path);
	char *slash = strrchr(dir, '/');
	if (slash == dir) dir[1] = 0;
	else if (slash) *slash = 0;
	else strcpy(dir, ".");
	int d = open(dir, O_RDONLY);
	if (d >= 0) { fsync(d); close(d); }
}

/* ---------------------------------------------------------- signatures */

typedef struct {
	char id[KEYID_LEN + 1];
	uint8_t sig[64];
} Sig;

static int load_sigs(Sig *out, const char *path)
{
	size_t len;
	char *text = slurp(path, MAX_SMALL, &len), **lines;
	if (!text) die("cannot read %s", path);
	int n = split_lines(text, len, &lines), count = 0;
	if (n < 0) die("%s: not a signature file", path);
	for (int i = 0; i < n; i++) {
		size_t l0, l1, l2, l3;
		const char *w0 = word(lines[i], 0, &l0), *w1 = word(lines[i], 1, &l1),
		           *w2 = word(lines[i], 2, &l2);
		if (!lines[i][0] || lines[i][0] == '#') continue;
		if (!is(w0, l0, "sig") || !w1 || l1 != KEYID_LEN || !w2 || word(lines[i], 3, &l3))
			die("%s: bad signature line", path);
		if (count == MAX_SIGS) die("%s: too many signatures", path);
		memcpy(out[count].id, w1, KEYID_LEN);
		out[count].id[KEYID_LEN] = 0;
		if (!unhex(out[count].sig, 64, w2, l2)) die("%s: bad signature line", path);
		count++;
	}
	free(lines);
	free(text);
	return count;
}

/* The keys that count: the pinned ones and those earlier indexes carried
 * (whose expiry, being the later statement, wins for a key in both),
 * less every revoked key. */
static void effective(Ring *out, const Ring *pinned, const Ring *carried)
{
	memset(out, 0, sizeof *out);
	for (int i = 0; i < pinned->nkeys; i++) add_key(out, pinned->keys[i].pub, pinned->keys[i].expires);
	for (int i = 0; i < carried->nkeys; i++) add_key(out, carried->keys[i].pub, carried->keys[i].expires);
	int w = 0;
	for (int i = 0; i < out->nkeys; i++)
		if (!revoked(pinned, out->keys[i].id) && !revoked(carried, out->keys[i].id))
			out->keys[w++] = out->keys[i];
	out->nkeys = w;
}

/* Returns the key that made a valid signature, or NULL. A key that has
 * expired at time `now` does not count; *expired_only says whether such a
 * key was the only one with a valid signature. */
static const Key *trusted_signature(const Ring *ring, const Sig *sigs, int nsigs,
                                    const uint8_t *msg, size_t len, i64 now,
                                    int *expired_only)
{
	*expired_only = 0;
	for (int s = 0; s < nsigs; s++)
		for (int k = 0; k < ring->nkeys; k++) {
			const Key *key = &ring->keys[k];
			if (strcmp(key->id, sigs[s].id)) continue;
			if (crypto_ed25519_check(sigs[s].sig, key->pub, msg, len)) continue;
			if (key->expires <= now) { *expired_only = 1; continue; }
			return key;
		}
	return NULL;
}

/* -------------------------------------------------------------- keygen */

static void read_secret(const char *path, uint8_t sk[64], uint8_t pk[32])
{
	size_t len;
	char *text = slurp(path, MAX_SMALL, &len), **lines;
	if (!text) die("cannot read %s", path);
	uint8_t seed[32];
	int n = split_lines(text, len, &lines);
	size_t l0, l1;
	const char *w0, *w1;
	if (n < 2 || strcmp(lines[0], "copland-update-secret 1") ||
	    !(w0 = word(lines[1], 0, &l0)) || !is(w0, l0, "seed") ||
	    !(w1 = word(lines[1], 1, &l1)) || !unhex(seed, 32, w1, l1))
		die("%s: not a Copland update secret key", path);
	crypto_wipe(text, len);
	free(lines);
	free(text);
	crypto_ed25519_key_pair(sk, pk, seed);    /* wipes seed */
}

static int cmd_keygen(int argc, char **argv)
{
	if (argc < 2) die("usage: keygen SECRET PUBLIC [--days N] [--name NAME]%s", "");
	const char *secret = argv[0], *public = argv[1], *name = "update-key";
	i64 days = 730;
	for (int i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "--days") && i + 1 < argc) {
			if (!number(argv[i+1], strlen(argv[i+1]), &days) || !days) die("bad --days%s", "");
			i++;
		} else if (!strcmp(argv[i], "--name") && i + 1 < argc) {
			name = argv[++i];
			for (const char *p = name; *p; p++)
				if (*p <= ' ' || *p == 0x7f) die("--name: no spaces or control characters%s", "");
		} else die("unknown option %s", argv[i]);
	}
	uint8_t seed[32], sk[64], pk[32];
	int r = open("/dev/urandom", O_RDONLY);
	if (r < 0 || read(r, seed, 32) != 32) die("cannot read /dev/urandom%s", "");
	close(r);
	char seedhex[65], pubhex[65];
	tohex(seedhex, seed, 32);
	crypto_ed25519_key_pair(sk, pk, seed);
	tohex(pubhex, pk, 32);
	int fd = open(secret, O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0) die("cannot create %s (it must not exist yet)", secret);
	FILE *f = fdopen(fd, "w");
	fprintf(f, "copland-update-secret 1\nseed %s\n", seedhex);
	if (fflush(f) || fsync(fd) || fclose(f)) die("cannot write %s", secret);
	crypto_wipe(seedhex, sizeof seedhex);
	crypto_wipe(sk, sizeof sk);
	fd = open(public, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0) die("cannot create %s (it must not exist yet)", public);
	f = fdopen(fd, "w");
	fprintf(f, "key %s %lld %s\n", pubhex, (i64)time(NULL) + days * 86400, name);
	if (fclose(f)) die("cannot write %s", public);
	char id[KEYID_LEN + 1];
	key_id(id, pk);
	printf("%s\n", id);
	return 0;
}

static int cmd_pubkey(int argc, char **argv)
{
	if (argc != 1) die("usage: pubkey SECRET%s", "");
	uint8_t sk[64], pk[32];
	read_secret(argv[0], sk, pk);
	crypto_wipe(sk, sizeof sk);
	char hex[65];
	tohex(hex, pk, 32);
	printf("%s\n", hex);
	return 0;
}

static int cmd_sign(int argc, char **argv)
{
	if (argc != 2) die("usage: sign SECRET FILE%s", "");
	uint8_t sk[64], pk[32], sig[64];
	read_secret(argv[0], sk, pk);
	size_t len;
	char *msg = slurp(argv[1], MAX_INDEX, &len);
	if (!msg) die("cannot read %s", argv[1]);
	crypto_ed25519_sign(sig, sk, (const uint8_t *)msg, len);
	crypto_wipe(sk, sizeof sk);
	/* check what was made with the public half before handing it out */
	if (crypto_ed25519_check(sig, pk, (const uint8_t *)msg, len)) die("signature check failed%s", "");
	char id[KEYID_LEN + 1], hex[129];
	key_id(id, pk);
	tohex(hex, sig, 64);
	printf("sig %s %s\n", id, hex);
	free(msg);
	return 0;
}

static int cmd_verify(int argc, char **argv)
{
	if (argc != 3) die("usage: verify KEYRING SIGS FILE%s", "");
	Ring ring = {0}, none = {0};
	load_ring(&ring, argv[0], 1);
	Sig sigs[MAX_SIGS];
	int n = load_sigs(sigs, argv[1]), expired;
	size_t len;
	char *msg = slurp(argv[2], MAX_INDEX, &len);
	if (!msg) die("cannot read %s", argv[2]);
	Ring eff;
	effective(&eff, &ring, &none);
	const Key *k = trusted_signature(&eff, sigs, n, (const uint8_t *)msg, len,
	                                 (i64)time(NULL), &expired);
	if (!k) die(expired ? "%s: signed only by an expired key" : "%s: no valid signature by a trusted key", argv[2]);
	printf("ok key=%s\n", k->id);
	return 0;
}

/* -------------------------------------------------------------- accept */

typedef struct {
	char channel[65];
	i64 serial, date, expires;
} IndexHead;

/* The header fields that the trust decision needs. Lines it does not know
 * are left to the shell, which reads the index only after this accepted
 * it. Key and revoke lines go into `carried`. */
static void parse_index(char *text, size_t len, IndexHead *h, Ring *carried)
{
	char **lines;
	int n = split_lines(text, len, &lines);
	if (n < 1 || strcmp(lines[0], "copland-index 1")) die("not a Copland index%s", "");
	int seen[4] = {0};
	memset(h, 0, sizeof *h);
	for (int i = 1; i < n; i++) {
		size_t l0, l1, l2;
		const char *w0 = word(lines[i], 0, &l0), *w1 = word(lines[i], 1, &l1);
		int two = w1 && !word(lines[i], 2, &l2);
		if (is(w0, l0, "channel")) {
			if (!two || l1 >= sizeof h->channel || seen[0]++) die("index: bad channel line%s", "");
			memcpy(h->channel, w1, l1);
		} else if (is(w0, l0, "serial")) {
			if (!two || !number(w1, l1, &h->serial) || seen[1]++) die("index: bad serial line%s", "");
		} else if (is(w0, l0, "date")) {
			if (!two || !number(w1, l1, &h->date) || seen[2]++) die("index: bad date line%s", "");
		} else if (is(w0, l0, "expires")) {
			if (!two || !number(w1, l1, &h->expires) || seen[3]++) die("index: bad expires line%s", "");
		} else if (ring_line(carried, lines[i]) < 0) {
			die("index: bad key or revoke line%s", "");
		}
	}
	if (!seen[0] || !seen[1] || !seen[2] || !seen[3] || !h->serial || h->expires <= h->date)
		die("index: needs one channel, serial, date and expires line%s", "");
	free(lines);
}

static int cmd_accept(int argc, char **argv)
{
	const char *keys[8], *channel = NULL, *state_path = NULL, *index = NULL, *sigpath = NULL;
	int nkeys = 0, nowrite = 0;
	i64 now = (i64)time(NULL);
	for (int i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--keys") && i + 1 < argc) {
			if (nkeys == 8) die("too many --keys%s", "");
			keys[nkeys++] = argv[++i];
		} else if (!strcmp(argv[i], "--channel") && i + 1 < argc) channel = argv[++i];
		else if (!strcmp(argv[i], "--state") && i + 1 < argc) state_path = argv[++i];
		else if (!strcmp(argv[i], "--now") && i + 1 < argc) {
			if (!number(argv[i+1], strlen(argv[i+1]), &now)) die("bad --now%s", "");
			i++;
		} else if (!strcmp(argv[i], "--no-write")) nowrite = 1;
		else if (argv[i][0] == '-') die("unknown option %s", argv[i]);
		else if (!index) index = argv[i];
		else if (!sigpath) sigpath = argv[i];
		else die("too many arguments%s", "");
	}
	if (!nkeys || !channel || !index || !sigpath)
		die("usage: accept --keys FILE --channel NAME [--state FILE] [--now EPOCH] [--no-write] INDEX SIGS%s", "");

	Ring pinned = {0};
	for (int i = 0; i < nkeys; i++) load_ring(&pinned, keys[i], 1);
	State st;
	load_state(&st, state_path);
	/* A Mac's clock may be decades behind (a flat PRAM battery). Time
	 * never goes back below the date of an index already accepted. */
	i64 t = now > st.date ? now : st.date;

	size_t len;
	char *raw = slurp(index, MAX_INDEX, &len);
	if (!raw) die("cannot read %s", index);
	char *text = malloc(len + 1);
	if (!text) die("out of memory%s", "");
	memcpy(text, raw, len + 1);
	uint8_t digest[32];
	char dhex[65];
	crypto_blake2b(digest, 32, (const uint8_t *)raw, len);
	tohex(dhex, digest, 32);

	/* The signature first: nothing in an unsigned file is believed, not
	 * even its key lines. The carried ring of the state decides. */
	Sig sigs[MAX_SIGS];
	int nsigs = load_sigs(sigs, sigpath), expired;
	static Ring eff;
	effective(&eff, &pinned, &st.ring);
	const Key *k = trusted_signature(&eff, sigs, nsigs, (const uint8_t *)raw, len, t, &expired);
	if (!k) die(expired ? "%s: signed only by an expired key (is the clock right?)"
	                    : "%s: no valid signature by a trusted key", index);

	IndexHead h;
	Ring carried = {0};
	parse_index(text, len, &h, &carried);
	if (strcmp(h.channel, channel)) die("index is for another channel (%s)", h.channel);
	if (h.serial < st.serial) die("index serial is older than the last one accepted: a replay%s", "");
	if (h.serial == st.serial && strcmp(st.index, dhex))
		die("index reuses the serial of a different index accepted earlier%s", "");
	if (h.date < st.date) die("index is dated before the last one accepted%s", "");
	if (h.expires <= t) die("index has expired (is the clock right?)%s", "");

	if (!nowrite && state_path) {
		State next = st;
		next.serial = h.serial;
		next.date = h.date > st.date ? h.date : st.date;
		memcpy(next.index, dhex, 65);
		for (int i = 0; i < carried.nrevoked; i++) add_revoke(&next.ring, carried.revoked[i]);
		for (int i = 0; i < carried.nkeys; i++)
			if (!revoked(&next.ring, carried.keys[i].id) && !revoked(&pinned, carried.keys[i].id))
				add_key(&next.ring, carried.keys[i].pub, carried.keys[i].expires);
		/* drop carried keys that are now revoked */
		int w = 0;
		for (int i = 0; i < next.ring.nkeys; i++)
			if (!revoked(&next.ring, next.ring.keys[i].id)) next.ring.keys[w++] = next.ring.keys[i];
		next.ring.nkeys = w;
		write_state(&next, state_path);
	}
	printf("ok serial=%lld date=%lld expires=%lld key=%s\n", h.serial, h.date, h.expires, k->id);
	free(text);
	free(raw);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s keygen|pubkey|sign|verify|accept ...\n", prog);
		return 2;
	}
	const char *c = argv[1];
	if (!strcmp(c, "keygen")) return cmd_keygen(argc - 2, argv + 2);
	if (!strcmp(c, "pubkey")) return cmd_pubkey(argc - 2, argv + 2);
	if (!strcmp(c, "sign")) return cmd_sign(argc - 2, argv + 2);
	if (!strcmp(c, "verify")) return cmd_verify(argc - 2, argv + 2);
	if (!strcmp(c, "accept")) return cmd_accept(argc - 2, argv + 2);
	fprintf(stderr, "%s: unknown command %s\n", prog, c);
	return 2;
}

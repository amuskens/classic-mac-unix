/*
 * clip.c - the session clipboard (docs/desktop.md, "Clipboard").
 *
 * One clipboard for the session, like Mac OS X's general pasteboard: what a
 * Mac or a Linux program copies, every other one can paste. The server keeps
 * it as one DESK_CLIP message (at most 64 KB) and hands it out as it is.
 *
 * The rules (a Mac is untrusted: Mac code can send anything macbox can):
 *   - a Mac never reads the clipboard; it is sent the clipboard only when its
 *     window comes to the front by the user's action (clip_activate), so a
 *     Mac in the background never sees what the user copies elsewhere;
 *   - a Mac sets it only while one of its windows is in front and the user
 *     has pressed a key or a mouse button in it since it came there (a Mac
 *     that brings its own window forward, DESK_SELECT or a new window, does
 *     not get to set it by that), or for CLIP_GRACE_MS after such a window
 *     lost the front, as long as nobody set the clipboard since (a copy just
 *     before a click on another window arrives a little late, but never
 *     over a newer one);
 *   - every client: at most CLIP_RATE sets a second, DESK_CLIP_MSG_MAX
 *     bytes, the flavour types TEXT, styl and PICT, each once;
 *   - a client that restricted its connection (DESK_RESTRICT, restrict.h:
 *     Expedition, which a web page may have taken over) sets it under the
 *     Mac's rule, and only as plain text, so that nothing it puts there is
 *     parsed as a picture or as styles by whoever pastes next; and it reads
 *     it (DESK_CLIP_GET) only while its window is in front and the user has
 *     pressed a key or a button there, which Command-V is. It is never
 *     shown what the user copies while it is in the background;
 *   - the user's other Linux programs (not in a Mac's box) read and set it
 *     freely.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"

struct desk_clip *clip_text_packet(const char *text, size_t n)
{
	size_t header = sizeof(struct desk_clip) + sizeof(struct desk_flavor);
	if (n > DESK_CLIP_MSG_MAX - header) { errno = EMSGSIZE; return NULL; }
	size_t len = header + ((n + 3) & ~(size_t)3);
	struct desk_clip *m = calloc(1, len);
	if (!m) return NULL;
	m->h.type = DESK_CLIP_SET;
	m->h.len = len;
	m->count = 1;
	struct desk_flavor *f = (void *)(m + 1);
	f->type = DESK_CLIP_TEXT;
	f->len = n;
	if (n) memcpy(f + 1, text, n);
	return m;
}

static union {
	struct desk_clip m;
	uint8_t raw[DESK_CLIP_MSG_MAX];
} store = { .m = { .h = { DESK_CLIP, sizeof(struct desk_clip), 0 } } };
static uint32_t gen;

int clip_check(const void *msg, size_t n)
{
	const struct desk_clip *m = msg;
	if (n > DESK_CLIP_MSG_MAX)
		return EMSGSIZE;
	if (n < sizeof *m || m->h.len != n || (n & 3))
		return EINVAL;
	if (m->count > DESK_CLIP_FLAVORS || m->flags)
		return EINVAL;
	size_t off = sizeof *m;
	uint32_t seen[DESK_CLIP_FLAVORS];
	for (int i = 0; i < m->count; i++) {
		struct desk_flavor f;
		if (n - off < sizeof f)
			return EINVAL;
		memcpy(&f, (const uint8_t *)msg + off, sizeof f);
		off += sizeof f;
		if (f.type != DESK_CLIP_TEXT && f.type != DESK_CLIP_STYL && f.type != DESK_CLIP_PICT)
			return EPROTONOSUPPORT;
		for (int k = 0; k < i; k++)
			if (seen[k] == f.type)
				return EINVAL;
		seen[i] = f.type;
		size_t padded = ((size_t)f.len + 3) & ~(size_t)3;
		if (f.len > DESK_CLIP_MSG_MAX || padded > n - off)
			return EINVAL;
		off += padded;
	}
	return off == n ? 0 : EINVAL;
}

int clip_set(ClipPeer *p, const void *msg, size_t n, int front, uint32_t now)
{
	int err = clip_check(msg, n);
	if (!err && (p->is_mac || p->confined) && !(front && p->used) &&
	    !(p->deactivated && (uint32_t)(now - p->deact_ms) < CLIP_GRACE_MS && p->deact_gen == gen))
		err = EPERM;
	if (!err && p->confined) {
		const struct desk_clip *m = msg;
		struct desk_flavor f = { 0, 0 };
		if (m->count) memcpy(&f, (const uint8_t *)msg + sizeof *m, sizeof f);
		if (m->count != 1 || f.type != DESK_CLIP_TEXT)
			err = EPROTONOSUPPORT;
	}
	if (!err) {
		if (p->rate_n == 0 || (uint32_t)(now - p->rate_ms) >= 1000) {
			p->rate_ms = now;
			p->rate_n = 0;
		}
		if (p->rate_n >= CLIP_RATE)
			err = EBUSY;
		else
			p->rate_n++;
	}
	if (err) {
		p->refused++;
		return err;
	}
	p->sets++;
	/* the same flavours again (a Mac exporting what it was given): keep
	 * the generation, so nobody is sent it twice */
	if (gen && n == store.m.h.len && n >= sizeof store.m &&
	    !memcmp(store.raw + sizeof store.m, (const uint8_t *)msg + sizeof store.m, n - sizeof store.m) &&
	    store.m.count == ((const struct desk_clip *)msg)->count) {
		p->got_gen = gen;
		return 0;
	}
	memcpy(store.raw, msg, n);
	store.m.h.type = DESK_CLIP;
	store.m.h.win = 0;
	store.m.gen = ++gen;
	p->got_gen = gen;
	return 0;
}

int clip_may_read(const ClipPeer *p, int front)
{
	if (p->is_mac) return 0;
	return !p->confined || (front && p->used);
}

int clip_activate(ClipPeer *p)
{
	p->deactivated = 0;
	p->used = 0;
	if (!p->want || gen == 0 || p->got_gen == gen)
		return 0;
	p->got_gen = gen;
	return 1;
}

void clip_unsent(ClipPeer *p)
{
	p->got_gen = 0;
}

void clip_used(ClipPeer *p)
{
	p->used = 1;
}

void clip_deactivate(ClipPeer *p, uint32_t now)
{
	p->deactivated = p->used;
	p->used = 0;
	p->deact_ms = now;
	p->deact_gen = gen;
}

const struct desk_clip *clip_message(size_t *len)
{
	*len = store.m.h.len;
	return &store.m;
}

uint32_t clip_generation(void)
{
	return gen;
}

const uint8_t *clip_flavor(uint32_t type, size_t *len)
{
	size_t off = sizeof store.m;
	for (int i = 0; i < store.m.count; i++) {
		struct desk_flavor f;
		memcpy(&f, store.raw + off, sizeof f);
		off += sizeof f;
		if (f.type == type) {
			*len = f.len;
			return store.raw + off;
		}
		off += (f.len + 3) & ~3u;
	}
	return NULL;
}

size_t clip_bytes(void)
{
	return store.m.h.len - sizeof store.m;
}

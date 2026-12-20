/*
 * test_clip.c - host test of the session clipboard's rules (clip.c):
 * malformed and oversized messages, unknown types, a Mac in the background,
 * the grace period, the rate limit, who may read it, and who is sent it.
 *   make -C desktop test
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"

static int fails, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { fails++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

static uint8_t msg[DESK_CLIP_MSG_MAX + 64];

/* build a DESK_CLIP_SET with flavours (type, len) filled with a pattern */
static size_t build(int count, const uint32_t *types, const uint32_t *lens)
{
	struct desk_clip *m = (struct desk_clip *)msg;
	memset(msg, 0, sizeof msg);
	m->h.type = DESK_CLIP_SET;
	m->count = count;
	size_t off = sizeof *m;
	for (int i = 0; i < count; i++) {
		struct desk_flavor f = { types[i], lens[i] };
		memcpy(msg + off, &f, sizeof f);
		off += sizeof f;
		for (uint32_t k = 0; k < lens[i] && off + k < sizeof msg; k++)
			msg[off + k] = 'a' + (i + k) % 26;
		off += (lens[i] + 3) & ~3u;
	}
	m->h.len = off > 0xffff ? 0xffff : off;
	return off;
}

int main(void)
{
	ClipPeer mac1 = { .is_mac = 1, .want = 1 }, mac2 = { .is_mac = 1, .want = 1 };
	ClipPeer lin = { 0 };
	uint32_t t[4], l[4];
	size_t n, len;
	uint32_t now = 100000;

	struct desk_clip *text = clip_text_packet("12\r", 3);
	CHECK(text && text->count == 1 && text->h.type == DESK_CLIP_SET &&
	      clip_check(text, text->h.len) == 0, "native text packet");
	if (text) {
		struct desk_flavor *flavor = (void *)(text + 1);
		CHECK(flavor->type == DESK_CLIP_TEXT && flavor->len == 3 &&
		      !memcmp(flavor + 1, "12\r", 4), "Mac text bytes and zero padding");
		free(text);
	}
	size_t capacity = DESK_CLIP_MSG_MAX - sizeof(struct desk_clip) - sizeof(struct desk_flavor);
	text = clip_text_packet((const char *)msg, capacity);
	CHECK(text && text->h.len == DESK_CLIP_MSG_MAX && !clip_check(text, text->h.len),
	      "largest native text message fits");
	free(text);
	CHECK(!clip_text_packet("", capacity + 1) && errno == EMSGSIZE, "oversize refused before copy");
	CHECK(!clip_text_packet("", SIZE_MAX) && errno == EMSGSIZE, "overflowing size refused");

	/* well-formed: TEXT + styl */
	t[0] = DESK_CLIP_TEXT; l[0] = 5; t[1] = DESK_CLIP_STYL; l[1] = 22;
	n = build(2, t, l);
	CHECK(clip_check(msg, n) == 0, "TEXT+styl accepted");
	/* the generation starts at 0 and nobody is sent an empty clipboard */
	CHECK(clip_generation() == 0, "generation 0 at start");
	CHECK(!clip_activate(&mac2), "nothing sent before the first set");

	/* malformed */
	CHECK(clip_check(msg, n - 4) == EINVAL, "length mismatch refused");
	((struct desk_clip *)msg)->count = 3;
	CHECK(clip_check(msg, n) == EINVAL, "count beyond the data refused");
	((struct desk_clip *)msg)->count = 2;
	((struct desk_flavor *)(msg + sizeof(struct desk_clip)))->len = 0x7fffffff;
	CHECK(clip_check(msg, n) == EINVAL, "huge flavour length refused");
	t[1] = DESK_CLIP_TEXT;
	n = build(2, t, l);
	CHECK(clip_check(msg, n) == EINVAL, "duplicate type refused");
	t[1] = DESK_FOURCC('s', 'n', 'd', ' ');
	n = build(2, t, l);
	CHECK(clip_check(msg, n) == EPROTONOSUPPORT, "unknown type refused");
	n = build(0, t, l);
	((struct desk_clip *)msg)->count = 5;
	CHECK(clip_check(msg, n) == EINVAL, "more than 4 flavours refused");
	n = build(0, t, l);
	((struct desk_clip *)msg)->flags = 1;
	CHECK(clip_check(msg, n) == EINVAL, "flags must be 0");
	CHECK(clip_check(msg, 4) == EINVAL, "short message refused");

	/* size: the largest message fits, one more word does not */
	t[0] = DESK_CLIP_TEXT;
	l[0] = DESK_CLIP_MSG_MAX - sizeof(struct desk_clip) - sizeof(struct desk_flavor);
	n = build(1, t, l);
	CHECK(n == DESK_CLIP_MSG_MAX && clip_check(msg, n) == 0, "64 KB message accepted");
	l[0] += 4;
	n = build(1, t, l);
	CHECK(clip_check(msg, n) == EMSGSIZE, "oversized message refused");

	/* a Mac sets the clipboard only from the front */
	t[0] = DESK_CLIP_TEXT; l[0] = 11;
	n = build(1, t, l);
	CHECK(clip_set(&mac2, msg, n, 0, now) == EPERM, "background Mac refused");
	CHECK(clip_generation() == 0, "refused set changes nothing");
	/* in front, but the user has not pressed a key or button in it since
	 * it came there (it brought its own window forward) */
	CHECK(clip_set(&mac1, msg, n, 1, now) == EPERM, "front Mac without user input refused");
	clip_used(&mac1);
	CHECK(clip_set(&mac1, msg, n, 1, now) == 0, "front Mac accepted after user input");
	CHECK(clip_generation() == 1, "generation 1");
	const uint8_t *d = clip_flavor(DESK_CLIP_TEXT, &len);
	CHECK(d && len == 11 && !memcmp(d, "abcdefghijk", 11), "TEXT stored");
	CHECK(clip_flavor(DESK_CLIP_PICT, &len) == NULL, "no PICT");

	/* the source is not sent its own clipboard back */
	CHECK(!clip_activate(&mac1), "source not sent its own clipboard");
	/* a Mac in the background reads nothing: it is sent the clipboard only
	 * when it comes to the front, once per generation */
	CHECK(!clip_may_read(&mac2), "a Mac may not read");
	CHECK(clip_may_read(&lin), "a Linux client may read");
	CHECK(clip_activate(&mac2), "Mac 2 sent the clipboard on activation");
	CHECK(!clip_activate(&mac2), "not twice");
	clip_unsent(&mac2);
	CHECK(clip_activate(&mac2), "again after a failed send");
	CHECK(!clip_activate(&lin), "a client that did not ask is not sent it");

	/* grace: Mac 1 lost the front a while ago (its copy arrives late) */
	clip_deactivate(&mac1, now);
	CHECK(clip_set(&mac1, msg, n, 0, now + 100) == EPERM, "no grace without user input");
	clip_activate(&mac1);
	clip_used(&mac1);
	clip_deactivate(&mac1, now);
	CHECK(clip_set(&mac1, msg, n, 0, now + CLIP_GRACE_MS - 500) == 0, "late set within the grace period");
	CHECK(clip_set(&mac1, msg, n, 0, now + CLIP_GRACE_MS + 500) == EPERM, "set after the grace period refused");
	clip_activate(&mac1);
	clip_used(&mac1);
	clip_deactivate(&mac1, now);
	clip_activate(&mac1);	/* front again: no grace needed, none left over */
	clip_deactivate(&mac1, now + 3000);
	clip_activate(&mac1);
	CHECK(clip_set(&mac1, msg, n, 0, now + 3100) == EPERM, "activation ends the grace period");
	/* grace ends when somebody else sets the clipboard */
	clip_used(&mac1);
	clip_deactivate(&mac1, now + 4000);
	l[0] = 13;
	n = build(1, t, l);
	CHECK(clip_set(&lin, msg, n, 0, now + 4100) == 0, "Linux sets after Mac 1 left");
	l[0] = 11;
	n = build(1, t, l);
	CHECK(clip_set(&mac1, msg, n, 0, now + 4200) == EPERM, "late Mac copy does not replace a newer one");

	/* rate: at most CLIP_RATE sets a second */
	now += 10000;
	int ok = 0;
	for (int i = 0; i < 25; i++)
		ok += clip_set(&lin, msg, n, 0, now + i) == 0;
	CHECK(ok == CLIP_RATE, "rate limit");
	CHECK(clip_set(&lin, msg, n, 0, now + 1001) == 0, "next second allowed again");

	/* a Linux client sets it from the background */
	uint32_t g = clip_generation();
	l[0] = 12;
	n = build(1, t, l);
	CHECK(clip_set(&lin, msg, n, 0, now + 1002) == 0 && clip_generation() == g + 1,
	      "Linux client sets from the background");

	/* the same content again keeps the generation (nobody is sent it twice) */
	g = clip_generation();
	CHECK(clip_set(&lin, msg, n, 0, now + 1003) == 0 && clip_generation() == g,
	      "same content: same generation");

	/* empty clipboard */
	n = build(0, t, l);
	now += 5000;
	CHECK(clip_set(&lin, msg, n, 0, now) == 0, "empty clipboard accepted");
	clip_message(&len);
	CHECK(len == sizeof(struct desk_clip) && clip_bytes() == 0, "empty clipboard stored");

	printf("test_clip: %d checks, %d failures\n", checks, fails);
	return fails != 0;
}

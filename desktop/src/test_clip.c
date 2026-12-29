/*
 * test_clip.c - host test of the session clipboard's rules (clip.c):
 * malformed and oversized messages, unknown types, a Mac in the background,
 * the grace period, the rate limit, who may read it, and who is sent it;
 * and what a client that restricted its connection may still ask
 * (restrict.h).
 *   make -C desktop test
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"
#include "restrict.h"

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
	CHECK(!clip_may_read(&mac2, 0) && !clip_may_read(&mac2, 1), "a Mac may not read");
	CHECK(clip_may_read(&lin, 0), "a Linux client may read");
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

	/* A client that restricted its connection (Expedition). In the
	 * background it neither reads nor sets: */
	ClipPeer web = { .confined = 1 };
	now += 5000;
	t[0] = DESK_CLIP_TEXT; l[0] = 9;
	n = build(1, t, l);
	g = clip_generation();
	CHECK(!clip_may_read(&web, 0), "a confined client in the background may not read");
	CHECK(clip_set(&web, msg, n, 0, now) == EPERM && clip_generation() == g, "nor set");
	/* in front, but the user has done nothing in it (it opened the window itself) */
	CHECK(!clip_may_read(&web, 1), "in front without the user's key or click it may not read");
	CHECK(clip_set(&web, msg, n, 1, now) == EPERM, "nor set");
	/* the user presses Command-V or Command-C there */
	clip_used(&web);
	CHECK(clip_may_read(&web, 1), "in front and used, it may read");
	CHECK(!clip_may_read(&web, 0), "used, but another client's window is in front: it may not");
	CHECK(clip_set(&web, msg, n, 1, now) == 0 && clip_generation() == g + 1, "in front and used, it sets plain text");
	/* plain text only: nothing of its making is read as a picture or as styles */
	t[0] = DESK_CLIP_PICT; l[0] = 40;
	n = build(1, t, l);
	CHECK(clip_set(&web, msg, n, 1, now + 1) == EPROTONOSUPPORT, "a picture from a confined client is refused");
	t[0] = DESK_CLIP_TEXT; l[0] = 5; t[1] = DESK_CLIP_STYL; l[1] = 22;
	n = build(2, t, l);
	CHECK(clip_set(&web, msg, n, 1, now + 2) == EPROTONOSUPPORT, "text with styles from a confined client is refused");
	n = build(0, t, l);
	CHECK(clip_set(&web, msg, n, 1, now + 3) == EPROTONOSUPPORT, "it may not empty the clipboard either");
	CHECK(clip_generation() == g + 1, "the refused sets changed nothing");
	/* its window loses the front: no more reading, at once */
	clip_deactivate(&web, now + 10);
	CHECK(!clip_may_read(&web, 0) && !clip_may_read(&web, 1), "after losing the front it may not read");
	/* the user comes back to it: not before a key or a click */
	clip_activate(&web);
	CHECK(!clip_may_read(&web, 1), "back in front, not yet used: it may not read");
	CHECK(!clip_activate(&web), "it is not sent the clipboard: it cannot ask for that");

	/* What a restricted connection may send at all. */
	static const unsigned may[] = { DESK_NEW_WINDOW, DESK_DAMAGE, DESK_TITLE, DESK_DESTROY, DESK_EDIT,
					DESK_MENU, DESK_CLIP_SET, DESK_CLIP_GET, DESK_RESTRICT };
	int allowed = 0;
	for (unsigned type = 0; type < 256; type++) {
		int listed = 0;
		for (unsigned i = 0; i < sizeof may / sizeof may[0]; i++) listed |= may[i] == type;
		allowed += desk_restrict_may(type) != 0;
		if (!listed) CHECK(!desk_restrict_may(type), "a message that is not listed is refused");
	}
	CHECK(allowed == sizeof may / sizeof may[0], "the listed messages are allowed");
	CHECK(desk_restrict_may(DESK_MENU), "its window's own menus are allowed (Expedition's File menu)");
	CHECK(!desk_restrict_may(DESK_OPEN) && !desk_restrict_may(DESK_SHAPE) && !desk_restrict_may(DESK_PREVIEW) &&
	      !desk_restrict_may(DESK_SELECT) && !desk_restrict_may(DESK_HELLO) && !desk_restrict_may(DESK_PALETTE) &&
	      !desk_restrict_may(DESK_CLIP_WANT) && !desk_restrict_may(DESK_BOX_SETTINGS) && !desk_restrict_may(DESK_BOX_ROUTE) &&
	      !desk_restrict_may(DESK_PANEL_OPEN) && !desk_restrict_may(DESK_PANEL_ITEM) && !desk_restrict_may(DESK_DOCK_ITEM) &&
	      !desk_restrict_may(DESK_DOCK_PIN) && !desk_restrict_may(DESK_RECENT_ITEM) && !desk_restrict_may(DESK_FILE_ASK) &&
	      !desk_restrict_may(DESK_FILE_CANCEL) && !desk_restrict_may(DESK_FILE_LAYOUT) && !desk_restrict_may(DESK_SYNC_WANT) &&
	      !desk_restrict_may(DESK_DIRECT_STATE) && !desk_restrict_may(DESK_PCM) && !desk_restrict_may(DESK_BUSY) &&
	      !desk_restrict_may(DESK_CONTEXT) && !desk_restrict_may(DESK_DRAG_IMAGE),
	      "opening documents, shapes, panels, the Dock, dialogs and direct drawing are refused");
	/* its one window: framed, drawn by damage messages */
	CHECK(desk_restrict_window(DESK_WF_ZOOM | DESK_WF_GROW, 0), "a zoomable window is allowed");
	CHECK(desk_restrict_window(DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER, 0),
	      "Expedition's window, which belongs to its Dock tile, is allowed");
	CHECK(DESK_RESTRICT_FLAGS == (DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_TERMINAL | DESK_WF_BROWSER),
	      "and no flag beyond those four");
	CHECK(!desk_restrict_window(DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER | DESK_WF_FINDER, 0) &&
	      !desk_restrict_window(DESK_WF_BROWSER | DESK_WF_RAW, 0) && !desk_restrict_window(DESK_WF_BROWSER | DESK_WF_POLL, 0) &&
	      !desk_restrict_window(DESK_WF_BROWSER | DESK_WF_NOCLOSE, 0) && !desk_restrict_window(DESK_WF_BROWSER | DESK_WF_APP, 0) &&
	      !desk_restrict_window(DESK_WF_ZOOM | DESK_WF_BROWSER | DESK_WF_SPACE, 0),
	      "the browser role brings no other flag with it");
	CHECK(!desk_restrict_window(DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER, 1), "a second browser window is not allowed");
	CHECK(desk_restrict_window(0, 0) && desk_restrict_window(DESK_WF_ZOOM | DESK_WF_TERMINAL, 0), "a plain and a terminal window too");
	CHECK(!desk_restrict_window(DESK_WF_ZOOM | DESK_WF_GROW, 1), "a second window is not");
	CHECK(!desk_restrict_window(DESK_WF_APP | DESK_WF_POLL | DESK_WF_RAW, 0), "an app Mac's frameless window is not");
	CHECK(!desk_restrict_window(DESK_WF_RAW, 0) && !desk_restrict_window(DESK_WF_POLL, 0) &&
	      !desk_restrict_window(DESK_WF_NOCLOSE, 0), "raw input, polling and a window without a close box are not");
	CHECK(!desk_restrict_window(DESK_WF_FINDER | DESK_WF_DESKTOP | DESK_WF_NOCLOSE, 0) &&
	      !desk_restrict_window(DESK_WF_ZOOM | DESK_WF_FINDER, 0), "the desktop and Finder's windows are not");
	CHECK(!desk_restrict_window(DESK_WF_SPACE | DESK_WF_RAW | DESK_WF_POLL, 0) &&
	      !desk_restrict_window(DESK_WF_ZOOM | DESK_WF_FBSTRIDE, 0) && !desk_restrict_window(0x80000000u, 0),
	      "a Space of its own, the frame buffer's rows and unknown flags are not");
	/* Refused once too often, the connection is closed: the log of the
	 * refusals has an end. */
	CHECK(!desk_restrict_drop(0) && !desk_restrict_drop(1) && !desk_restrict_drop(DESK_RESTRICT_REFUSALS - 1),
	      "a few refused messages do not close the connection");
	CHECK(desk_restrict_drop(DESK_RESTRICT_REFUSALS) && desk_restrict_drop(DESK_RESTRICT_REFUSALS + 1) &&
	      desk_restrict_drop(0xffffffffu), "the next one does, and every one after");
	CHECK(DESK_RESTRICT_REFUSALS >= 2 && DESK_RESTRICT_REFUSALS <= 16, "the log gets a handful of lines from one client");
	/* The clipboard's refusals do not close it; their log thins out. */
	unsigned lines = 0, last = 0;
	for (unsigned k = 1; k <= 2000000; k++)
		if (desk_restrict_logs(k)) lines++, last = k;
	CHECK(lines == 10 && last == 1000000, "two million refusals of the clipboard are ten lines, the last at the millionth");
	CHECK(desk_restrict_logs(1) && desk_restrict_logs(5) && !desk_restrict_logs(6) && !desk_restrict_logs(99) &&
	      desk_restrict_logs(100) && !desk_restrict_logs(101) && !desk_restrict_logs(200) && desk_restrict_logs(1000) &&
	      !desk_restrict_logs(0xffffffffu) && desk_restrict_logs(1000000000u) && !desk_restrict_logs(4000000000u),
	      "the first five, then each power of ten from the hundredth");

	printf("test_clip: %d checks, %d failures\n", checks, fails);
	return fails != 0;
}

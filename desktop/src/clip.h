/*
 * clip.h - the session clipboard (docs/desktop.md, "Clipboard"): its store
 * and the rules for who may set and read it. Platform-free: server.c does
 * the sockets, test_clip.c tests the rules on the host.
 */
#ifndef DESK_CLIP_H
#define DESK_CLIP_H

#include <stddef.h>
#include <stdint.h>
#include "deskproto.h"

#define CLIP_GRACE_MS	5000	/* a Mac may still set it this long after losing the front */
#define CLIP_RATE	10	/* sets per second and client, more are refused */

typedef struct ClipPeer {
	int is_mac;		/* a Mac: never reads; sets only while in front */
	int confined;		/* sent DESK_RESTRICT: reads and sets only while in front and used */
	int want;		/* sent DESK_CLIP_WANT */
	uint32_t got_gen;	/* the generation it has (it set it, or was sent it) */
	int used;		/* the user pressed a key or button in its front window */
	int deactivated;	/* its window lost the front at deact_ms, after use */
	uint32_t deact_ms;
	uint32_t deact_gen;	/* the clipboard's generation then */
	uint32_t rate_ms;	/* start of the current second, and sets in it */
	int rate_n;
	uint32_t sets, refused;	/* totals, for the log */
} ClipPeer;

/* Check a DESK_CLIP_SET message: 0, or EINVAL (malformed), EMSGSIZE (too
 * large), EPROTONOSUPPORT (a flavour type other than TEXT, styl, PICT). */
int clip_check(const void *msg, size_t n);
/* Build a TEXT packet from MacRoman bytes, with zero padding. Caller frees. */
struct desk_clip *clip_text_packet(const char *text, size_t n);

/* A client sets the clipboard. front: one of its windows is the front
 * window. 0, or EPERM (a Mac or a confined client in the background, or in
 * front without the user's key or click since it came there), EBUSY
 * (rate), EPROTONOSUPPORT (a confined client with more than plain text),
 * or what clip_check says. On success the clipboard's generation goes up. */
int clip_set(ClipPeer *p, const void *msg, size_t n, int front, uint32_t now_ms);

/* May this client read the clipboard (DESK_CLIP_GET)? Macs may not. A
 * confined client may while one of its windows is in front and the user
 * has pressed a key or a button there since it came to the front. */
int clip_may_read(const ClipPeer *p, int front);

/* Its window came to the front by the user's action: should it be sent the
 * clipboard now? (it asked for it, does not have this generation, and the
 * clipboard was set at least once). Marks it as sent: call clip_unsent()
 * if the send failed. */
int clip_activate(ClipPeer *p);
void clip_unsent(ClipPeer *p);
/* The user pressed a key or a mouse button in its (front) window */
void clip_used(ClipPeer *p);
/* Its window lost the front */
void clip_deactivate(ClipPeer *p, uint32_t now_ms);

/* The clipboard as a DESK_CLIP message (h.win 0); *len its size. */
const struct desk_clip *clip_message(size_t *len);
uint32_t clip_generation(void);
/* A flavour's data, or NULL */
const uint8_t *clip_flavor(uint32_t type, size_t *len);
size_t clip_bytes(void);

#endif

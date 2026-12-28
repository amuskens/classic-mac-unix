/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef QUIET_HINT_H
#define QUIET_HINT_H
#include <stdint.h>
/* When desk shows its quiet hint, /run/desk/quiet (server.c,
 * update_quiet_hint; docs/quadra-speed.md, "Quiet host"). Free of system
 * calls for the host test test_quiet_hint.c.
 *
 * The first version followed wm_active_mac() alone: the file went the
 * moment the front window was not an active Mac, and came back when it
 * was again. On the Quadra the hint set by desk gave much less than the
 * same file made by hand (Speedometer CPU 0.490 against 0.584 visible,
 * ESP interrupts 19-25/s against 15/s), and a minimised Mac, still
 * computing, got no hint at all. So the hint now:
 *
 *  - holds for `hold_ms` after its reason goes while nobody else is in
 *    front: an overview, a server panel, a window animation or a shaded
 *    Mac do not clear it at once, and a short flip costs no restart of
 *    the slow polls in bluescsi-wifi and the Finder;
 *  - is also shown while a Mac runs and only the desktop is in front
 *    (the Mac minimised or on another Space, nothing else open), unless
 *    `background` is off;
 *  - goes at once when another application's window comes to the front,
 *    so the Finder and Wi-Fi are quick again for the person using them.
 *
 * desk also puts the file back if something removed it while the hint
 * is shown (a test script that cleaned up its own copy did). */

enum quiet_front {
	QF_NONE,	/* no window in front, or only the desktop */
	QF_MAC,		/* a Mac is the active window */
	QF_MAC_IDLE,	/* a Mac is in front but not active: overview, panel, shaded */
	QF_OTHER,	/* another application's window is in front */
};

enum quiet_reason {
	QR_OFF,		/* clear the hint now */
	QR_HOLD,	/* no reason, but none against: clear it after the hold */
	QR_FRONT,	/* a Mac is the active window */
	QR_BACKGROUND,	/* a Mac runs with only the desktop in front */
};

static inline enum quiet_reason quiet_hint_reason(enum quiet_front front, int any_mac, int background)
{
	switch (front) {
	case QF_MAC: return QR_FRONT;
	case QF_OTHER: return QR_OFF;
	case QF_MAC_IDLE: return QR_HOLD;
	case QF_NONE: break;
	}
	if (!any_mac) return QR_OFF;
	return background ? QR_BACKGROUND : QR_HOLD;
}

struct quiet_hint {
	int shown;		/* desk made the file */
	int losing;		/* its reason went at lost_at */
	uint32_t lost_at;
	uint32_t checked;	/* when desk last looked for the file */
};

/* Whether the hint should be shown now. hold_ms 0 gives the first
 * version's behaviour (with the background reason still counted). */
static inline int quiet_hint_want(struct quiet_hint *q, enum quiet_reason r, uint32_t now, int hold_ms)
{
	if (r == QR_FRONT || r == QR_BACKGROUND) {
		q->losing = 0;
		return 1;
	}
	if (!q->shown || r == QR_OFF || hold_ms <= 0) {
		q->losing = 0;
		return 0;
	}
	if (!q->losing) {
		q->losing = 1;
		q->lost_at = now;
	}
	if ((int32_t)(now - q->lost_at) < hold_ms) return 1;
	q->losing = 0;
	return 0;
}

/* The poll timeout that ends a hold on time. */
static inline int quiet_hint_timeout(const struct quiet_hint *q, uint32_t now, int hold_ms, int timeout)
{
	if (!q->shown || !q->losing) return timeout;
	int left = hold_ms - (int32_t)(now - q->lost_at);
	if (left < 0) left = 0;
	return timeout < 0 || left < timeout ? left : timeout;
}

/* While shown, look for the file at most once a second. */
static inline int quiet_hint_recheck(struct quiet_hint *q, uint32_t now)
{
	if (!q->shown || (uint32_t)(now - q->checked) < 1000) return 0;
	q->checked = now;
	return 1;
}
#endif

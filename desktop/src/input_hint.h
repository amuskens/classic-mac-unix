/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef INPUT_HINT_H
#define INPUT_HINT_H
#include <stdint.h>
/* desk's input hint, /run/desk/input (server.c, input_hint_*;
 * docs/desktop.md, "Input hint"): the file exists from the first
 * keyboard or mouse event until `hold_ms` after the last one. Background
 * work that the kernel cannot hold back on its own reads it and waits:
 * deskindex reads no folders and bluescsi-wifi polls at its quiet rate.
 *
 * Why a file: on a 68030 Mac with an NCR 5380 (IIcx, SE/30, Duo) every
 * SCSI command is driven by the CPU in a kernel worker at normal
 * priority, and the kernel has no preemption and no I/O scheduler. An
 * idle-priority indexer still fills the bus with reads that desk's own
 * page faults queue behind, and their polling runs at normal priority.
 * Only the program that issues the commands can hold them back.
 *
 * desk makes the file once per burst of input and removes it once, so
 * a moving pointer costs no extra system calls. Free of system calls
 * for the host test test_input_hint.c. */

#define INPUT_HINT_HOLD 2000	/* ms after the last event, DESK_INPUT_HOLD_MS */

struct input_hint {
	int shown;	/* desk made the file */
	uint32_t last;	/* time of the last event */
};

/* An input event at `now`. Returns 1 if the file must be made now. */
static inline int input_hint_event(struct input_hint *h, uint32_t now)
{
	h->last = now;
	if (h->shown) return 0;
	h->shown = 1;
	return 1;
}

/* Returns 1 if the file must be removed now: `hold_ms` without input. */
static inline int input_hint_expired(struct input_hint *h, uint32_t now, int hold_ms)
{
	if (!h->shown || (int32_t)(now - h->last) < hold_ms) return 0;
	h->shown = 0;
	return 1;
}

/* The poll timeout that removes the file on time. */
static inline int input_hint_timeout(const struct input_hint *h, uint32_t now, int hold_ms, int timeout)
{
	if (!h->shown) return timeout;
	int left = hold_ms - (int32_t)(now - h->last);
	if (left < 0) left = 0;
	return timeout < 0 || left < timeout ? left : timeout;
}
#endif

/*
 * power_screen.h - the screen that says the computer is shutting down or
 * restarting (docs/desktop.md, "Shut Down and Restart").
 *
 * desk shows it the moment Shut Down or Restart is chosen, before it asks
 * init to stop the system, and keeps it up as a full-screen private panel
 * until init stops desk; a desk stopped by init without it (a shutdown
 * from a shell) draws it then. Black and white only, so it reads on a
 * 512x342 1-bit screen. The barber pole under the text moves at most
 * 4 times a second and stops with desk.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef POWER_SCREEN_H
#define POWER_SCREEN_H

#include "gfx.h"
#include "wm.h"

enum {
	POWER_POLE_MS = 250,	/* at most 4 pole steps a second */
	POWER_BAR_W = 160,
	POWER_BAR_H = 12,
};

static inline const char *power_text(int restart)
{
	return restart ? "Please wait while Copland restarts..." : "Please wait while Copland shuts down...";
}

/* The pole's frame, on a W x H screen */
static inline Rect power_bar(int w, int h)
{
	return rect_make((w - POWER_BAR_W) / 2, h / 2 + 24, POWER_BAR_W, POWER_BAR_H);
}

static inline int power_pole_step(uint32_t now) { return (int)(now / POWER_POLE_MS) % 4; }

/* The inside of the pole: 45-degree stripes that move right, as in the
 * Opening dialog (launch_progress.h). */
static inline void power_draw_pole(Surface *s, int step)
{
	Rect bar = power_bar(s->w, s->h), in = rect_inset(bar, 1);
	Rect clip = s->clip;
	int h = in.y1 - in.y0;
	gfx_set_clip(s, rect_isect(clip, in));
	gfx_fill(s, in, C_WHITE);
	for (int x = in.x0 - 2 * h - 16 + step * 4; x < in.x1; x += 16)
		for (int j = 0; j < h; j++)
			gfx_hline(s, x + h - j, x + h - j + 8, in.y0 + j, C_BLACK);
	s->clip = clip;
}

/* The whole screen, within the surface's clip (a private panel's update
 * draws one part into a buffer of that size). STEP < 0: no pole (desk is
 * stopping and could not move it). */
static inline void power_draw(Surface *s, int restart, int step)
{
	Rect full = rect_make(0, 0, s->w, s->h);
	const char *text = power_text(restart);
	gfx_set_clip(s, rect_isect(s->clip, full));
	gfx_fill(s, full, C_WHITE);
	about_emblem(s, (s->w - 64) / 2, s->h / 2 - 112);
	gfx_text(s, (s->w - gfx_text_width(text, 1)) / 2, s->h / 2 + 4, text, C_BLACK, 1);
	if (step < 0) return;
	Rect bar = power_bar(s->w, s->h);
	gfx_frame(s, bar, C_BLACK);
	power_draw_pole(s, step);
}

#endif

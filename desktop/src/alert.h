/*
 * alert.h - a desktop alert box: an icon, a message in bold, a detail, and
 * OK (with Show Log when there is a log to show). deskalert (clients.c)
 * puts one in a window of its own; desk-app uses it when an application's
 * Mac ends unexpectedly (docs/crash-handling.md "Crash messages").
 * Drawn in black and white with the desktop's buttons, so it reads the
 * same on 1-bit screens; the stop sign is red on colour screens.
 */
#ifndef DESK_ALERT_H
#define DESK_ALERT_H
#include "controls.h"

enum { ALERT_OK = 1, ALERT_LOG };
enum { ALERT_W = 360 };

typedef struct {
	const char *message, *detail;	/* UTF-8; detail may be NULL */
	int has_log;			/* show the Show Log button */
	int W, H;			/* alert_layout sets H */
	UiState ui;
} Alert;

/* Measure the text for width W (ALERT_W if 0) and set a->H. */
void alert_layout(Alert *a, int W);
int alert_controls(const Alert *a, UiControl *c);	/* at most 2 */
void alert_draw(Surface *s, const Alert *a);
/* ALERT_OK (OK, Return, Enter or Escape), ALERT_LOG (Show Log), -1 when
 * it needs drawing again, or 0. */
int alert_event(Alert *a, const struct desk_event *e);
/* Wrapped text from (x, y) (top), WIDTH wide; returns the y under it.
 * With S NULL it only measures. */
int alert_text(Surface *s, int x, int y, int width, const char *text, int bold);
#endif

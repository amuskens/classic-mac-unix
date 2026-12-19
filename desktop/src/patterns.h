#ifndef DESK_PATTERNS_H
#define DESK_PATTERNS_H
#include "deskc.h"
void patterns_init(DeskConn *c, const char *home);
void patterns_paint(Surface *s);
enum { PATTERNS_HANDLED = 1, PATTERNS_CHANGED };
int patterns_event(const struct desk_event *e);
#endif

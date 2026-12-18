#ifndef DESK_PATTERNS_H
#define DESK_PATTERNS_H
#include "deskc.h"
void patterns_init(DeskConn *c, const char *home);
void patterns_paint(Surface *s);
int patterns_event(const struct desk_event *e);
#endif

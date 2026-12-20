#ifndef DESK_MISSION_H
#define DESK_MISSION_H
#include "wm.h"

void mission_init(unsigned uid);
void mission_open(void);
void mission_event(Win *w, const struct desk_event *event);
#endif

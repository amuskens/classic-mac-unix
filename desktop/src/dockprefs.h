#ifndef DESK_DOCKPREFS_H
#define DESK_DOCKPREFS_H
#include "wm.h"

void dock_prefs_init(unsigned uid);
void dock_prefs_open(void);
void dock_prefs_event(Win *w, const struct desk_event *event);
#endif

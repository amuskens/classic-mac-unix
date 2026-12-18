#ifndef BOXSETTINGS_H
#define BOXSETTINGS_H
#include "wm.h"
int box_request(int argc, char **argv);
int box_resolve(int argc, char **argv);
int box_depth(int fallback);
int box_set_depth(int depth);
void box_open(unsigned uid, const struct desk_box_settings *request, int admin);
void box_event(Win *w, struct desk_event *e);
int box_shared(unsigned uid, const char *key);
void box_publish_depth(unsigned depth);
#endif

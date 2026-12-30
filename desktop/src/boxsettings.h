#ifndef BOXSETTINGS_H
#define BOXSETTINGS_H
#include "wm.h"
enum { BOX_AUTO, BOX_BALANCED, BOX_FOREGROUND };
int box_priority(unsigned uid, const char *instance);
void box_priority_changed(void);
int box_request(int argc, char **argv);
int box_resolve(int argc, char **argv);
int box_finder(int argc, char **argv);
int box_scanner(int argc, char **argv);	/* desk box-scanner UID KEY */
int box_screen_depth(void);
int box_depth(void);
int box_set_depth(int depth);
void box_open(unsigned uid, const struct desk_box_settings *request, int admin);
void box_event(Win *w, struct desk_event *e);
int box_shared(unsigned uid, const char *key, int saved_only);
void box_publish_depth(unsigned depth);
#endif

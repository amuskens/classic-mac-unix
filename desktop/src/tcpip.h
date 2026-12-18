#ifndef DESK_TCPIP_H
#define DESK_TCPIP_H
#include "wm.h"
#include <sys/types.h>

void tcp_open(int admin);
void tcp_event(Win *w, const struct desk_event *event);
void tcp_reaped(pid_t pid, int status);
int tcp_timeout(uint32_t now, int timeout);
void tcp_tick(uint32_t now);
#endif

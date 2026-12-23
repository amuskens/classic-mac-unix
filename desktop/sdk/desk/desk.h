/*
 * desk.h - everything a Copland OS desktop application needs
 * (docs/sdk.md). Link with libdesk.a.
 *
 *   gfx.h        drawing into a window's 8-bit indexed buffer
 *   deskc.h      the connection to the desktop: windows, events, clipboard
 *   deskproto.h  events, window flags and the wire format
 *   controls.h   buttons, checkboxes, radio buttons, popups, lists
 *   prefs.h      the user's Control Panel settings (colours, date, time)
 *   alert.h      an alert box
 */
#ifndef DESK_SDK_H
#define DESK_SDK_H
#include "gfx.h"
#include "deskproto.h"
#include "deskc.h"
#include "controls.h"
#include "prefs.h"
#include "alert.h"
#endif

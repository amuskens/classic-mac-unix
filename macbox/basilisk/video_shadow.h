/*
 *  video_shadow.h - screen depths below the surface's own, for both video
 *  drivers (video_desk.cpp, video_fbdev.cpp; docs/desktop.md "Lower screen
 *  depths")
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#ifndef MACBOX_VIDEO_SHADOW_H
#define MACBOX_VIDEO_SHADOW_H

#include "video.h"

// The real screen: a desktop window's buffer, the frame buffer or the
// offscreen buffer. bpp is 8 (indexed), 16 (RGB555) or 32 (xRGB).
struct shadow_surface {
	uint8 *base;
	uint32 stride, width, height, bpp;
};

// Add the indexed modes below native (the surface's own mode, already in
// modes) at the same resolution, and set up the shadow buffer and its
// thread. background (may be NULL): true while nobody is looking, for a
// slower refresh. Returns false, leaving modes alone, if the surface cannot
// take lower depths; the Mac then has its one mode as before.
// page_offset: where in its page the shadow screen starts (< 4096), to
// match a frame buffer the Mac may later draw into directly.
bool ShadowInit(const shadow_surface &s, const video_mode &native, vector<video_mode> &modes,
                bool (*background)(void), unsigned page_offset = 0);

// monitor_desc::switch_to_current_mode(): start or stop the shadow for this
// mode. Returns the Mac frame base (the shadow, or the surface at native);
// 0 without ShadowInit, when there is only the native mode to switch to.
uint32 ShadowSwitch(const video_mode &mode);

// monitor_desc::set_palette(): true if the shadow took the colours (a shadow
// depth on a direct-colour surface). Otherwise the caller loads them into
// the surface's own palette as usual.
bool ShadowPalette(const uint8 *pal, int num);

// A key or the mouse: the Mac is about to draw, look again soon (any thread)
void ShadowPoke(void);

// Around another process's drawing on the real screen (the Mac thread, which
// waits in between): true brings the screen up to date and stops the copying,
// false starts it again with the whole screen. Nothing at the native depth.
void ShadowHold(bool on);

// Bits per pixel of the shadow depth the Mac is in; 0 at the native depth
int ShadowDepth(void);

void ShadowExit(void);

#endif

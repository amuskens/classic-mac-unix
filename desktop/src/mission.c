/* Native Mission Control preferences. Changes apply on the next F9. */
#define _GNU_SOURCE
#include <stdlib.h>
#include "mission.h"
#include "controls.h"
#include "settings.h"

enum { W = 344, H = 224 };
enum { STYLE = 1, SPEED, CACHE, RESET, CANCEL, SAVE };
static const char *const styles[] = {"Automatic", "Window images", "Bounding boxes", "Instant"};
static const char *const speeds[] = {"Fast", "Normal", "Slow"};
static const int frame_ms[] = {16, 26, 50};
static const char *const limits[] = {"Off", "128 KB", "256 KB", "512 KB", "1 MB", "2 MB"};
static const int cache_kib[] = {0, 128, 256, 512, 1024, 2048};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static Win *panel;
static UiState ui;
static MissionSettings edit;
static char file[40];
static int failed;

static int index_of(const int *values, int n, int value)
{
	for (int i = 0; i < n; i++)
		if (values[i] == value) return i;
	return -1;
}

void mission_init(unsigned uid)
{
	wm_mission = MISSION_DEFAULTS;
	snprintf(file, sizeof file, "%u-mission", uid);
	int dir = settings_directory();
	if (dir < 0) return;
	int fd = openat(dir, file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	close(dir);
	if (fd < 0) return;
	FILE *f = fdopen(fd, "r");
	if (!f) { close(fd); return; }
	MissionSettings m;
	char extra;
	if (fscanf(f, "%4d %4d %4d %c", &m.style, &m.frame_ms, &m.cache_kib, &extra) == 3 &&
	    m.style >= MISSION_AUTO && m.style < COUNT(styles) &&
	    index_of(frame_ms, COUNT(frame_ms), m.frame_ms) >= 0 &&
	    index_of(cache_kib, COUNT(cache_kib), m.cache_kib) >= 0)
		wm_mission = m;
	fclose(f);
}

static void controls(UiControl *c)
{
	int instant = edit.style == MISSION_INSTANT ||
	              (edit.style == MISSION_AUTO && !wm_effects && !wm_space_outline);
	c[0] = (UiControl){STYLE, UI_POPUP, rect_make(126,12,202,24),
	                   .items=styles, .count=COUNT(styles), .value=edit.style};
	c[1] = (UiControl){SPEED, UI_POPUP, rect_make(126,44,202,24),
	                   .items=speeds, .count=COUNT(speeds), .flags=instant ? UI_DISABLED : 0,
	                   .value=index_of(frame_ms,COUNT(frame_ms),edit.frame_ms)};
	c[2] = (UiControl){CACHE, UI_POPUP, rect_make(126,106,202,24),
	                   .items=limits, .count=COUNT(limits),
	                   .value=index_of(cache_kib,COUNT(cache_kib),edit.cache_kib)};
	c[3] = (UiControl){RESET, UI_BUTTON, rect_make(16,186,98,24), "Defaults"};
	c[4] = (UiControl){CANCEL, UI_BUTTON, rect_make(160,186,78,24), "Cancel"};
	c[5] = (UiControl){SAVE, UI_BUTTON, rect_make(250,186,78,24), "Save", .flags=UI_DEFAULT};
}

static void draw(void)
{
	Surface s;
	surface_init(&s,panel->buf,W,H,W);
	gfx_fill(&s,s.clip,C_WHITE);
	gfx_text(&s,16,29,"Animation",C_BLACK,1);
	gfx_text(&s,16,61,"Speed",C_BLACK,0);
	const char *hint = "Window images resize as they move.";
	if (edit.style == MISSION_AUTO)
		hint = wm_space_outline ? "This Mac uses bounding boxes." :
		       wm_effects ? "This Mac animates window images." : "This Mac switches instantly.";
	else if (edit.style == MISSION_BOXES) hint = "Only window outlines move.";
	else if (edit.style == MISSION_INSTANT) hint = "Switch without an animation.";
	gfx_text(&s,16,86,hint,C_BLACK,0);
	gfx_hline(&s,16,W-16,96,C_GRAY3);
	gfx_text(&s,16,123,"Preview cache",C_BLACK,1);
	gfx_text(&s,16,148,edit.cache_kib ? "Reserves up to this much RAM while open." :
	         "Redraw previews without caching them.",C_BLACK,0);
	gfx_text(&s,16,168,failed ? "Could not save. Check the disk and retry." :
	         "Press F9 after saving to try your settings.",C_BLACK,failed);
	UiControl c[SAVE];
	controls(c);
	ui_draw(&s,&ui,c,SAVE);
	wm_damage(panel,s.clip);
}

void mission_open(void)
{
	if (panel) { wm_select(panel); return; }
	uint8_t *buf = calloc(W,H);
	if (!buf) return;
	int y = (wm_screen->h-H)/2;
	panel = wm_create(W,H,(wm_screen->w-W)/2,y < 42 ? 42 : y,
	                  "Mission Control",0,buf,W,NULL,WK_MISSION);
	if (!panel) { free(buf); return; }
	edit = wm_mission;
	failed = 0;
	ui = (UiState){0};
	draw();
}

void mission_event(Win *w, const struct desk_event *event)
{
	if (w != panel) return;
	if (event->kind == DESK_EV_CLOSE) { panel = NULL; return; }
	UiControl c[SAVE];
	controls(c);
	UiState before = ui;
	int hit = ui_event(&ui,c,SAVE,rect_make(0,0,W,H),event);
	if (!hit && event->kind == DESK_EV_KEY && event->value == 1 && event->code == 1)
		hit = CANCEL;
	if (!hit) return;
	if (hit < 0 && ui.popup && ui.popup == before.popup) {
		Surface s;
		surface_init(&s,w->buf,W,H,W);
		Rect dirty = ui_update_popup(&s,&before,&ui,c,SAVE);
		if (!rect_empty(dirty)) wm_damage(w,dirty);
		return;
	}
	if (hit > 0) failed = 0;
	switch (hit) {
	case STYLE: edit.style = ui.value; break;
	case SPEED: edit.frame_ms = frame_ms[ui.value]; break;
	case CACHE: edit.cache_kib = cache_kib[ui.value]; break;
	case RESET: edit = MISSION_DEFAULTS; break;
	case SAVE: {
		char text[40];
		snprintf(text,sizeof text,"%d %d %d\n",edit.style,edit.frame_ms,edit.cache_kib);
		if (settings_save(file,text)) { failed = 1; break; }
		wm_mission = edit;
		/* fall through */
	}
	case CANCEL:
		panel = NULL;
		wm_free_server_window(w);
		return;
	}
	draw();
}

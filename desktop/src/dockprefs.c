/* Dock visibility is a per-user preference. The keyboard and Dock menu
 * shortcuts can still override it for the current session. */
#define _GNU_SOURCE
#include <stdlib.h>
#include "dockprefs.h"
#include "controls.h"
#include "settings.h"

enum { W = 350, H = 218 };
enum { OVERLAP = 1, WINDOWS, ALWAYS, OFF, CANCEL, SAVE };
static const int modes[] = {DOCK_OVERLAP, DOCK_WINDOWS, DOCK_ALWAYS, DOCK_OFF};
static const char *const labels[] = {
	"Hide only when a window overlaps the Dock",
	"Hide when any window is open",
	"Always show the Dock",
	"Turn off the Dock"
};
static Win *panel;
static UiState ui;
static char file[40];
static int edit, failed;

void dock_prefs_init(unsigned uid)
{
	snprintf(file,sizeof file,"%u-dock",uid);
	int mode = DOCK_OVERLAP;	/* the default: hide when a window overlaps it */
	int dir = settings_directory();
	if (dir >= 0) {
		int fd = openat(dir,file,O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		close(dir);
		if (fd >= 0) {
			char text[3];
			if (read(fd,text,sizeof text) == 2 && text[1] == '\n' &&
			    text[0] >= '0'+DOCK_ALWAYS && text[0] <= '0'+DOCK_OFF)
				mode = text[0]-'0';
			close(fd);
		}
	}
	wm_set_dock_mode(mode);
}

static void controls(UiControl *c)
{
	for (int i = 0; i < 4; i++)
		c[i] = (UiControl){OVERLAP+i,UI_RADIO,rect_make(16,30+24*i,W-32,21),
		                   labels[i],edit == modes[i],.group=1};
	c[4] = (UiControl){CANCEL,UI_BUTTON,rect_make(166,180,78,24),"Cancel"};
	c[5] = (UiControl){SAVE,UI_BUTTON,rect_make(256,180,78,24),"Save",.flags=UI_DEFAULT};
}

static void draw(void)
{
	Surface s;
	surface_init(&s,panel->buf,W,H,W);
	gfx_fill(&s,s.clip,C_WHITE);
	gfx_text(&s,16,20,"Dock visibility",C_BLACK,1);
	gfx_hline(&s,16,W-16,132,C_GRAY3);
	gfx_text(&s,16,150,edit == DOCK_ALWAYS ? "The Dock stays visible on the desktop." :
	         edit == DOCK_OFF ? "Open applications from the Finder or Apple menu." :
	         "Move to the bottom edge to reveal the Dock.",C_BLACK,0);
	gfx_text(&s,16,166,failed ? "Could not save. Check the disk and retry." :
	         edit == DOCK_OFF ? "Windows use the whole screen; less to draw." :
	         "F12 toggles hiding for this session.",C_BLACK,failed);
	UiControl c[SAVE];
	controls(c);
	ui_draw(&s,&ui,c,SAVE);
	wm_damage(panel,s.clip);
}

void dock_prefs_open(void)
{
	if (panel) { wm_select(panel); return; }
	uint8_t *buf = calloc(W,H);
	if (!buf) return;
	int y = (wm_screen->h-H)/2;
	panel = wm_create(W,H,(wm_screen->w-W)/2,y < 42 ? 42 : y,"Dock",0,buf,W,NULL,WK_DOCK);
	if (!panel) { free(buf); return; }
	edit = wm_dock_mode();
	ui = (UiState){0};
	failed = 0;
	draw();
}

void dock_prefs_event(Win *w, const struct desk_event *event)
{
	if (w != panel) return;
	if (event->kind == DESK_EV_CLOSE) { panel = NULL; return; }
	UiControl c[SAVE];
	controls(c);
	int hit = ui_event(&ui,c,SAVE,rect_make(0,0,W,H),event);
	if (!hit && event->kind == DESK_EV_KEY && event->value == 1 && event->code == 1)
		hit = CANCEL;
	if (!hit) return;
	if (hit >= OVERLAP && hit <= OFF) {
		edit = modes[hit-OVERLAP];
		failed = 0;
	} else if (hit == SAVE || hit == CANCEL) {
		if (hit == SAVE) {
			char text[] = {(char)('0'+edit),'\n',0};
			if (settings_save(file,text)) {
				failed = 1;
				draw();
				return;
			}
			wm_set_dock_mode(edit);
		}
		panel = NULL;
		wm_free_server_window(w);
		return;
	}
	draw();
}

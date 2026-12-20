/* The session user's Startup Disk panel. Only the backend reads or writes
 * the physical Mac's startup setting. Keep its scan off the server loop. */
#include "startup_disk.h"
#include "controls.h"
#include "deskc.h"
#include "wm.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { W = 448, H = 250, ROWS = 7, SCSI_X = 312, STATUS_X = 394 };
enum { DISKS = 1, REFRESH, CHOOSE, SAVE, CANCEL };
enum { BROWSE, REVIEW, SAVED };
static StartupList disks;
static const char *names[ROWS], *error;
static int selected, mode;
static UiState ui;

static void center(Surface *s, int x, int y, const char *text, int ink, int bold)
{
	gfx_text(s, x - gfx_text_width(text, bold)/2, y, text, ink, bold);
}

static void disk_icon(Surface *s, int x, int y, int ink)
{
	static const char *const drive[] = {
		"   kkkkkkkk   ",
		"  kwwwwwwwwk  ",
		"  kwppppppwk  ",
		" kwppppppppwk ",
		" kppppppppppk ",
		"kkkkkkkkkkkkkk",
		"kwrwwwwwwwwwpk",
		"kpppppppppppgk",
		" kkkkkkkkkkkk "};
	int paper = ink == C_WHITE ? C_BLACK : C_WHITE;
	const uint8_t mono[] = {ink, paper, paper, paper, ink};
	const uint8_t color[] = {ink, C_WHITE, C_GRAY1, C_GRAY3, C_RED};
	gfx_picture(s, x, y, drive, 9, "kwpgr", gfx_screen_bits == 1 ? mono : color);
}

static void row(Surface *s, Rect r, int i, int highlight)
{
	const StartupTarget *disk = &disks.targets[i];
	int ink = highlight ? C_WHITE : C_BLACK;
	int y = r.y0 + 14;
	disk_icon(s, 22, r.y0+5, ink);
	int x = 44;
	if (gfx_text_width(names[i], 0) > 270-x)
		x = gfx_text(s, x, y, "...", ink, 0);
	gfx_text(s, x, y, gfx_text_tail(names[i], 270-x, 0), ink, 0);
	char id[] = {'0' + disk->id, 0};
	center(s, SCSI_X, y, id, ink, 0);
	if (disk->id == disks.current)
		center(s, STATUS_X, y, "Saved", ink, 1);
}

static int can_save(void)
{
	return selected >= 0 && selected < disks.count && disks.targets[selected].id != disks.current;
}

static int controls(UiControl *c)
{
	Rect right = rect_make(W-150, H-34, 136, 22);
	if (mode == REVIEW) {
		/* A second click on Choose or a repeated Return must never save. */
		c[0] = (UiControl){SAVE, UI_BUTTON, rect_make(W-262, H-34, 96, 22), "Save"};
		c[1] = (UiControl){CANCEL, UI_BUTTON, right, "Cancel", .flags=UI_DEFAULT};
		return 2;
	}
	c[0] = (UiControl){DISKS, UI_LIST, rect_make(14, 26, W-28, ROWS*20+2),
	                   .value=selected, .items=names, .count=disks.count, .row=row};
	c[1] = (UiControl){REFRESH, UI_BUTTON, rect_make(14, H-34, 96, 22), "Refresh"};
	c[2] = (UiControl){CHOOSE, UI_BUTTON, right, "Set Startup Disk...",
	                   .flags=can_save() ? UI_DEFAULT : UI_DISABLED};
	return 3;
}

static void review(Surface *s)
{
	char label[48];
	snprintf(label, sizeof label, "SCSI ID %d", disks.targets[selected].id);
	center(s, W/2, 31, "Change the startup disk for this Macintosh?", C_BLACK, 1);
	gfx_frame(s, rect_make(18, 49, W-36, 57), C_GRAY4);
	center(s, W/2, 73, names[selected], C_BLACK, gfx_text_width(names[selected], 1) <= W-52);
	center(s, W/2, 92, label, C_BLACK, 0);
	gfx_text(s, 20, 132, "The physical Mac will start from this disk until you", C_BLACK, 0);
	gfx_text(s, 20, 149, "choose another. MacBox settings stay the same.", C_BLACK, 0);
	gfx_text(s, 20, 183, "You can restart later.", C_BLACK, 0);
}

static void status(Surface *s)
{
	char line[80];
	const char *detail = "MacBox startup settings stay the same.";
	if (error) {
		int n = strlen(error);
		while (n > 0 && gfx_text_width_n(error, n, 0) > W-28) n--;
		if (error[n]) {
			int cut = n;
			while (cut > 0 && error[cut] != ' ') cut--;
			if (cut) n = cut;
		}
		gfx_text_n(s, 14, 186, error, n, C_BLACK, 0);
		detail = error[n] ? error+n+(error[n] == ' ') : "Try again or click Refresh to rescan.";
	} else {
		if (mode == SAVED) {
			snprintf(line, sizeof line, "Saved SCSI ID %d as this Mac's startup disk.", disks.current);
			detail = "When ready, choose Special > Restart in Finder.";
		} else if (disks.current < 0)
			snprintf(line, sizeof line, "The current setting does not identify a SCSI disk.");
		else
			snprintf(line, sizeof line, "This Mac's saved startup disk is SCSI ID %d.", disks.current);
		gfx_text(s, 14, 186, line, C_BLACK, mode == SAVED);
	}
	gfx_text(s, 14, 203, detail, C_GRAY5, 0);
}

static void draw(DeskWin *w)
{
	Surface *s = &w->s;
	gfx_fill(s, s->clip, C_WHITE);
	if (mode == REVIEW) review(s);
	else {
		gfx_text(s, 22, 18, "Disk name", C_BLACK, 1);
		center(s, SCSI_X, 18, "SCSI ID", C_BLACK, 1);
		center(s, STATUS_X, 18, "Startup", C_BLACK, 1);
		status(s);
	}
	UiControl c[3];
	int n = controls(c);
	ui_draw(s, &ui, c, n);
	if (!disks.count)
		center(s, W/2, 101, error ? "Cannot list startup disks." : "No startup disks found.", C_BLACK, 1);
	desk_damage(w, s->clip);
}

static void busy(DeskWin *w, const char *message)
{
	Surface *s = &w->s;
	gfx_fill(s, s->clip, C_WHITE);
	center(s, W/2, H/2+4, message, C_BLACK, 1);
	desk_damage(w, s->clip);
}

static void refresh(DeskWin *w)
{
	busy(w, "Scanning for startup disks...");
	mode = BROWSE;
	selected = -1;
	disks = (StartupList){.current=-1};
	error = startup_scan(&disks);
	if (!error && (unsigned)disks.count > ROWS) error = "Unexpected number of startup disks.";
	if (error) disks.count = 0;
	for (int i = 0; i < disks.count; i++) {
		StartupTarget *disk = &disks.targets[i];
		disk->name[sizeof disk->name - 1] = 0;
		names[i] = disk->name[0] ? disk->name : "Untitled";
		if (disk->id == disks.current) selected = i;
	}
	ui = (UiState){.focus = disks.count ? DISKS : REFRESH};
}

static int event(DeskWin *w, const struct desk_event *e)
{
	UiControl c[3];
	int n = controls(c);
	int id = ui_event(&ui, c, n, w->s.clip, e);
	if (e->kind == DESK_EV_DEACTIVATE && mode == REVIEW) {
		mode = BROWSE;
		return 1;
	}
	if (e->kind == DESK_EV_ACTIVATE && !ui.focus) {
		ui.focus = disks.count ? DISKS : REFRESH;
		return 1;
	}
	if (!id && e->kind == DESK_EV_KEY && e->code == 1 && e->value == 1) {
		if (mode != REVIEW) return -1;
		id = CANCEL;
	}
	switch (id) {
	case DISKS:
		if (ui.value != selected) {
			selected = ui.value;
			error = NULL;
			mode = BROWSE;
		}
		if (e->kind != DESK_EV_KEY || (e->code != 28 && e->code != 96)) break;
		/* Return on the selected row opens the confirmation. */
		/* fall through */
	case CHOOSE:
		if (can_save()) {
			mode = REVIEW;
			ui = (UiState){.focus = CANCEL};
		}
		break;
	case CANCEL:
		mode = BROWSE;
		ui = (UiState){.focus = DISKS};
		break;
	case SAVE:
		if (mode != REVIEW || !can_save()) break;
		busy(w, "Saving the startup disk...");
		error = startup_save(&disks, selected);
		mode = error ? BROWSE : SAVED;
		ui = (UiState){.focus = DISKS};
		break;
	case REFRESH: refresh(w); break;
	}
	return id != 0;
}

int startup_disk_main(int argc, char **argv)
{
	(void)argv;
	if (argc != 1 || !getuid() || getuid() != geteuid()) return 1;
	DeskConn conn;
	palette_init();
	if (desk_connect(&conn, "Startup Disk")) return 1;
	int top = conn.menubar_h + TITLE_H;
	int y = top + (conn.screen_h - top - H - 50) / 2;
	DeskWin *w = desk_window(&conn, W, H, (conn.screen_w-W)/2, y, "Startup Disk", 0);
	if (!w) return 1;
	refresh(w);
	draw(w);
	struct desk_event e;
	while (desk_next_event(&conn, &e, -1) > 0 && e.kind != DESK_EV_CLOSE) {
		int result = event(w, &e);
		if (result < 0) break;
		if (result) draw(w);
	}
	return 0;
}

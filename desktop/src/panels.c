/* Native control panels in the System 7.5 set: Appearance, General
 * Controls, Date & Time, Keyboard, Mouse, Labels, Views, Memory, Energy
 * Saver, Region, Apple Menu Options, Sharing and Printers.
 * Each panel is a table of fields bound to desk_prefs slots. Save merges
 * only the panel's own groups, writes UID-prefs and applies the change.
 * Sharing and Printers add their own controls (panel_printers.h). */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "panels.h"
#include "controls.h"
#include "settings.h"
#include "printconf.h"

enum { FK_POPUP, FK_CHECK, FK_TEXT, FK_RULE, FK_LABEL, FK_DATE, FK_TIME };
typedef struct {
	uint8_t kind, slot;
	int16_t x, y, w;
	const char *label;		/* caption left of a popup, or check/text */
	const char *const *items;
	uint8_t count;
	int8_t if_slot, if_value;	/* show only when v[if_slot] == if_value (if_slot >= 0) */
} Field;
typedef struct Open Open;
/* Panels with controls of their own. Their control IDs start at CUSTOM. */
typedef struct {
	void (*open)(Open *o);
	int (*controls)(Open *o, UiControl *c);	/* appends, returns the count */
	void (*draw)(Open *o, Surface *s);
	void (*hit)(Open *o, int id, int value);
	int (*key)(Open *o, int id, const struct desk_event *e);	/* 1 if consumed */
	int (*save)(Open *o);			/* 0, or -1 with o->note set */
	void (*close)(Open *o);
} Custom;
typedef struct {
	const char *title;
	int w, h;
	unsigned groups;
	const Field *fields;
	int n;
	void (*extra)(Surface *s, const struct desk_prefs *edit);
	const Custom *custom;
} Panel;

#define NONE -1, 0
#define COUNT(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

/* ------------------------------------------------------------ tables */
static const char *highlight_names[PREFS_HIGHLIGHTS], *accent_names[PREFS_ACCENTS],
	*label_color_names[PREFS_LABEL_COLORS];
static const char *const levels[] = {"0%", "20%", "40%", "60%", "80%", "100%"};
static const char *const styles[] = {"Automatic", "System 7", "Platinum"};
static const char *const arrows[] = {"At top and bottom", "Together at bottom"};
static const char *const blinks[] = {"Off", "1 time", "2 times", "3 times"};
static const char *const rates[] = {"Slowest", "Slow", "Medium", "Fast", "Fastest"};
static const char *const delays[] = {"Off", "Long", "Medium", "Short", "Shortest"};
static const char *const tracking[] = {"Very slow (tablet)", "Slow", "Normal", "Accelerated",
				       "Fast", "Faster", "Fastest"};
static const char *const clicks[] = {"Slow", "Standard", "Fast"};
static const char *const sizes[] = {"Small", "Standard", "Large"};
static const char *const arrange[] = {"Don't stay arranged", "Always snap to grid"};
static const char *const grids[] = {"Straight grid", "Staggered grid"};
static const char *const dims[] = {"Never", "2 minutes", "5 minutes", "10 minutes", "20 minutes", "1 hour"};
static const char *const blanks[] = {"Never", "5 minutes", "10 minutes", "20 minutes", "30 minutes", "1 hour"};
static const char *const decimals[] = {"Period (1.5)", "Comma (1,5)"};
static const char *const thousands[] = {"Comma (1,000)", "Period (1.000)", "Space (1 000)",
					"Apostrophe (1'000)", "None (1000)"};
static const char *const recent_counts[] = {"Off", "5", "10", "15", "20", "30"};

static const Field appearance[] = {
	{FK_POPUP, P_HIGHLIGHT, 150, 12, 194, "Highlight color", highlight_names, PREFS_HIGHLIGHTS, NONE},
	{FK_POPUP, P_OTHER_R, 150, 42, 62, "Red, green, blue", levels, COUNT(levels), P_HIGHLIGHT, PREFS_HIGHLIGHTS-1},
	{FK_POPUP, P_OTHER_G, 216, 42, 62, NULL, levels, COUNT(levels), P_HIGHLIGHT, PREFS_HIGHLIGHTS-1},
	{FK_POPUP, P_OTHER_B, 282, 42, 62, NULL, levels, COUNT(levels), P_HIGHLIGHT, PREFS_HIGHLIGHTS-1},
	{FK_POPUP, P_ACCENT, 150, 74, 194, "Accent color", accent_names, PREFS_ACCENTS, NONE},
	{FK_POPUP, P_STYLE, 150, 106, 194, "Window style", styles, COUNT(styles), NONE},
	{FK_POPUP, P_ARROWS, 150, 138, 194, "Scroll arrows", arrows, COUNT(arrows), NONE},
	{FK_CHECK, P_SHADE, 16, 172, 328, "Double-click a title bar to collapse", NULL, 0, NONE},
	{FK_RULE, 0, 16, 202, 328, NULL, NULL, 0, NONE},
};
static const Field general[] = {
	{FK_POPUP, P_MENU_BLINKS, 150, 12, 194, "Menu blinking", blinks, COUNT(blinks), NONE},
	{FK_CHECK, P_WARN_TRASH, 16, 48, 328, "Warn before emptying the Trash", NULL, 0, NONE},
	{FK_CHECK, P_PROTECT, 16, 74, 328, "Protect System and Applications folders", NULL, 0, NONE},
	{FK_TEXT, 0, 16, 120, 0, "Finder asks before changing protected items.", NULL, 0, NONE},
};
static const Field datetime[] = {
	{FK_DATE, 0, 150, 12, 110, "Date (YYYY-MM-DD)", NULL, 0, NONE},
	{FK_TIME, 0, 150, 42, 110, "Time (HH:MM:SS)", NULL, 0, NONE},
	{FK_POPUP, P_ZONE, 150, 76, 194, "Time zone", prefs_zone_names, PREFS_ZONES, NONE},
	{FK_CHECK, P_CLOCK24, 16, 110, 328, "24-hour clock", NULL, 0, NONE},
	{FK_CHECK, P_CLOCK, 16, 136, 328, "Show the clock in the menu bar", NULL, 0, NONE},
	{FK_RULE, 0, 16, 166, 328, NULL, NULL, 0, NONE},
};
static const Field keyboard[] = {
	{FK_POPUP, P_REPEAT_RATE, 150, 12, 194, "Key repeat rate", rates, COUNT(rates), NONE},
	{FK_POPUP, P_REPEAT_DELAY, 150, 44, 194, "Delay until repeat", delays, COUNT(delays), NONE},
	{FK_TEXT, 0, 16, 96, 0, "Applies to native windows and every MacBox.", NULL, 0, NONE},
};
static const Field mouse[] = {
	{FK_POPUP, P_TRACKING, 150, 12, 194, "Tracking speed", tracking, COUNT(tracking), NONE},
	{FK_POPUP, P_DOUBLE_CLICK, 150, 44, 194, "Double-click speed", clicks, COUNT(clicks), NONE},
	{FK_TEXT, 0, 16, 96, 0, "Normal moves the pointer one pixel per count.", NULL, 0, NONE},
};
#define LABEL_ROW(i) \
	{FK_POPUP, P_LABEL_COLOR + i, 16, 12 + 28*(i), 104, NULL, label_color_names, PREFS_LABEL_COLORS, NONE}, \
	{FK_LABEL, i, 128, 12 + 28*(i), 216, NULL, NULL, 0, NONE}
static const Field labels[] = {
	LABEL_ROW(0), LABEL_ROW(1), LABEL_ROW(2), LABEL_ROW(3), LABEL_ROW(4), LABEL_ROW(5), LABEL_ROW(6),
};
static const Field views[] = {
	{FK_POPUP, P_VIEW_SIZE, 150, 12, 194, "Text size", sizes, COUNT(sizes), NONE},
	{FK_POPUP, P_ARRANGE, 150, 44, 194, "Icon views", arrange, COUNT(arrange), NONE},
	{FK_POPUP, P_GRID, 150, 76, 194, "Grid", grids, COUNT(grids), NONE},
	{FK_RULE, 0, 16, 110, 328, NULL, NULL, 0, NONE},
	{FK_TEXT, 0, 16, 130, 0, "List views show", NULL, 0, NONE},
	{FK_CHECK, P_COL_SIZE, 24, 138, 150, "Size", NULL, 0, NONE},
	{FK_CHECK, P_COL_KIND, 24, 162, 150, "Kind", NULL, 0, NONE},
	{FK_CHECK, P_COL_LABEL, 24, 186, 150, "Label", NULL, 0, NONE},
	{FK_CHECK, P_COL_DATE, 190, 138, 150, "Date", NULL, 0, NONE},
	{FK_CHECK, P_COL_COMMENTS, 190, 162, 150, "Comments", NULL, 0, NONE},
	{FK_CHECK, P_COL_VERSION, 190, 186, 150, "Version", NULL, 0, NONE},
	{FK_CHECK, P_FOLDER_SIZES, 16, 216, 328, "Calculate folder sizes", NULL, 0, NONE},
	{FK_CHECK, P_DISK_INFO, 16, 240, 328, "Show disk info in header", NULL, 0, NONE},
};
static const Field energy[] = {
	{FK_POPUP, P_DIM, 180, 12, 164, "Dim the screen after", dims, COUNT(dims), NONE},
	{FK_POPUP, P_BLANK, 180, 44, 164, "Turn the screen off after", blanks, COUNT(blanks), NONE},
	{FK_RULE, 0, 16, 80, 328, NULL, NULL, 0, NONE},
	{FK_TEXT, 0, 16, 100, 0, "Any key or the mouse wakes the screen. A click", NULL, 0, NONE},
	{FK_TEXT, 0, 16, 116, 0, "or key that wakes it does nothing else.", NULL, 0, NONE},
	{FK_TEXT, 0, 16, 136, 0, "Mac windows are not refreshed while it is off.", NULL, 0, NONE},
	{FK_TEXT, 0, 16, 152, 0, "Screens without a colour table only turn off.", NULL, 0, NONE},
};
static const Field region[] = {
	{FK_POPUP, P_DATE_FORMAT, 150, 12, 194, "Date format", prefs_date_names, PREFS_DATE_FORMATS, NONE},
	{FK_CHECK, P_CLOCK24, 16, 46, 328, "24-hour clock", NULL, 0, NONE},
	{FK_POPUP, P_DECIMAL, 150, 76, 194, "Decimal separator", decimals, COUNT(decimals), NONE},
	{FK_POPUP, P_THOUSANDS, 150, 108, 194, "Thousands", thousands, COUNT(thousands), NONE},
	{FK_RULE, 0, 16, 142, 328, NULL, NULL, 0, NONE},
};
static const Field apple_menu[] = {
	{FK_CHECK, P_SUBMENUS, 16, 12, 328, "Show Recent Items submenus", NULL, 0, NONE},
	{FK_TEXT, 0, 16, 56, 0, "Remember recently used items:", NULL, 0, NONE},
	{FK_POPUP, P_RECENT_DOCS, 150, 64, 100, "Documents", recent_counts, COUNT(recent_counts), NONE},
	{FK_POPUP, P_RECENT_APPS, 150, 96, 100, "Applications", recent_counts, COUNT(recent_counts), NONE},
	{FK_TEXT, 0, 16, 144, 0, "The Finder keeps them in the Recents folder.", NULL, 0, NONE},
};

static void appearance_sample(Surface *s, const struct desk_prefs *e);
static void region_sample(Surface *s, const struct desk_prefs *e);
static void datetime_note(Surface *s, const struct desk_prefs *e);
static void memory_info(Surface *s, const struct desk_prefs *e);

extern const Custom sharing_panel, printers_panel;
#define TABLE(f) f, COUNT(f)
static const Panel panels[PANEL_COUNT] = {
	[PANEL_APPEARANCE] = {"Appearance", 360, 288, DESK_PREFS_APPEARANCE, TABLE(appearance), appearance_sample},
	[PANEL_GENERAL] = {"General Controls", 360, 184, DESK_PREFS_GENERAL, TABLE(general), NULL},
	[PANEL_DATETIME] = {"Date & Time", 360, 236, DESK_PREFS_CLOCK, TABLE(datetime), datetime_note},
	[PANEL_KEYBOARD] = {"Keyboard", 360, 156, DESK_PREFS_KEYBOARD, TABLE(keyboard), NULL},
	[PANEL_MOUSE] = {"Mouse", 360, 156, DESK_PREFS_MOUSE, TABLE(mouse), NULL},
	[PANEL_LABELS] = {"Labels", 360, 254, DESK_PREFS_LABELS, TABLE(labels), NULL},
	[PANEL_VIEWS] = {"Views", 360, 312, DESK_PREFS_VIEWS, TABLE(views), NULL},
	[PANEL_MEMORY] = {"Memory", 300, 172, 0, NULL, 0, memory_info},
	[PANEL_ENERGY] = {"Energy Saver", 360, 220, DESK_PREFS_ENERGY, TABLE(energy), NULL},
	[PANEL_REGION] = {"Region", 360, 232, DESK_PREFS_REGION, TABLE(region), region_sample},
	[PANEL_APPLE_MENU] = {"Apple Menu Options", 360, 210, DESK_PREFS_APPLE_MENU, TABLE(apple_menu), NULL},
	[PANEL_SHARING] = {"Sharing", 380, 262, 0, NULL, 0, NULL, &sharing_panel},
	[PANEL_PRINTERS] = {"Printers", 420, 332, 0, NULL, 0, NULL, &printers_panel},
};
const char *const panels_names[PANEL_COUNT] = {
	"Appearance", "General Controls", "Date & Time", "Keyboard", "Mouse", "Labels", "Views", "Memory",
	"Energy Saver", "Region", "Apple Menu Options", "Sharing", "Printers"
};

/* ------------------------------------------------------------- state */
enum { DEFAULTS = 100, CANCEL, SAVE, CUSTOM = 200, MAX_CONTROLS = 48 };
struct Open {
	Win *win;
	UiState ui;
	struct desk_prefs edit;
	char date[16], time[16], date0[16], time0[16];
	const char *note;
	int k;
};
static Open open_panels[PANEL_COUNT];
static PanelHooks hooks;
static char file[40];
static int admin(void) { return hooks.admin && hooks.admin(); }
static void draw(int k);

static int shown(const Field *f, const struct desk_prefs *e)
{
	return f->if_slot < 0 || e->v[f->if_slot] == f->if_value;
}
static int editable(const Field *f)
{
	return f->kind == FK_LABEL || ((f->kind == FK_DATE || f->kind == FK_TIME) && hooks.admin && hooks.admin());
}
static int buttons_y(const Panel *p) { return p->h - 36; }

static int controls(int k, UiControl *c)
{
	const Panel *p = &panels[k];
	Open *o = &open_panels[k];
	int n = 0;
	for (int i = 0; i < p->n; i++) {
		const Field *f = &p->fields[i];
		if (!shown(f, &o->edit)) continue;
		Rect r = rect_make(f->x, f->y, f->w, f->kind == FK_CHECK ? 21 : 24);
		if (f->kind == FK_POPUP)
			c[n++] = (UiControl){i+1, UI_POPUP, r, .items=f->items, .count=f->count, .value=o->edit.v[f->slot]};
		else if (f->kind == FK_CHECK)
			c[n++] = (UiControl){i+1, UI_CHECK, r, f->label, o->edit.v[f->slot]};
		else if (f->kind == FK_LABEL || f->kind == FK_DATE || f->kind == FK_TIME)
			c[n++] = (UiControl){i+1, UI_FIELD, r, .flags=editable(f) ? 0 : UI_DISABLED};
	}
	if (p->custom) n += p->custom->controls(o, c + n);
	int y = buttons_y(p);
	if (p->custom) {
		c[n++] = (UiControl){CANCEL, UI_BUTTON, rect_make(p->w-184, y, 78, 24), "Cancel"};
		c[n++] = (UiControl){SAVE, UI_BUTTON, rect_make(p->w-94, y, 78, 24), "Save", .flags=UI_DEFAULT};
	} else if (p->groups) {
		c[n++] = (UiControl){DEFAULTS, UI_BUTTON, rect_make(16, y, 90, 24), "Defaults"};
		c[n++] = (UiControl){CANCEL, UI_BUTTON, rect_make(p->w-184, y, 78, 24), "Cancel"};
		c[n++] = (UiControl){SAVE, UI_BUTTON, rect_make(p->w-94, y, 78, 24), "Save", .flags=UI_DEFAULT};
	} else
		c[n++] = (UiControl){SAVE, UI_BUTTON, rect_make(p->w-94, y, 78, 24), "OK", .flags=UI_DEFAULT};
	return n;
}

static char *field_text(Open *o, const Field *f)
{
	return f->kind == FK_LABEL ? o->edit.label[f->slot] : f->kind == FK_DATE ? o->date : o->time;
}
static size_t field_size(const Field *f)
{
	return f->kind == FK_LABEL ? DESK_LABEL_LEN : f->kind == FK_DATE ? 11 : 9;
}

static void draw(int k)
{
	const Panel *p = &panels[k];
	Open *o = &open_panels[k];
	Surface s;
	surface_init(&s, o->win->buf, p->w, p->h, p->w);
	gfx_fill(&s, s.clip, C_WHITE);
	for (int i = 0; i < p->n; i++) {
		const Field *f = &p->fields[i];
		if (!shown(f, &o->edit)) continue;
		if (f->kind == FK_RULE) gfx_hline(&s, f->x, f->x + f->w, f->y, C_GRAY3);
		else if (f->kind == FK_TEXT) gfx_text(&s, f->x, f->y, f->label, C_BLACK, 0);
		else if (f->kind != FK_CHECK && f->label) gfx_text(&s, 16, f->y + 17, f->label, C_BLACK, 0);
		if (f->kind == FK_LABEL || f->kind == FK_DATE || f->kind == FK_TIME) {
			Rect box = rect_make(f->x, f->y, f->w, 24);
			int on = editable(f), focus = on && o->ui.focus == i+1;
			uint8_t ink = on ? C_BLACK : C_GRAY4;
			gfx_frame(&s, box, ink);
			if (focus) gfx_frame(&s, rect_inset(box, 1), C_BLUE);
			if (f->kind == FK_LABEL) {
				/* A swatch of the label's colour, as in the Finder. */
				const uint8_t *rgb = prefs_label_colors[o->edit.v[P_LABEL_COLOR + f->slot]].rgb;
				Rect sw = rect_make(f->x + 5, f->y + 6, 12, 12);
				gfx_fill(&s, sw, gfx_screen_bits == 1 ? C_WHITE : palette_nearest(rgb[0], rgb[1], rgb[2]));
				gfx_frame(&s, sw, C_BLACK);
			}
			int x0 = f->x + (f->kind == FK_LABEL ? 24 : 6);
			int end = gfx_text(&s, x0, f->y + 17, gfx_text_tail(field_text(o, f), f->w - 34, 0), ink, 0);
			if (focus) gfx_vline(&s, end + 1, f->y + 5, f->y + 19, C_BLACK);
		}
	}
	if (p->extra) p->extra(&s, &o->edit);
	if (p->custom) p->custom->draw(o, &s);
	if (o->note) gfx_text(&s, 16, buttons_y(p) - 10, o->note, C_BLACK, 1);
	UiControl c[MAX_CONTROLS];
	int n = controls(k, c);
	ui_draw(&s, &o->ui, c, n);
	wm_damage(o->win, s.clip);
}

/* ----------------------------------------------------- panel extras */
static void appearance_sample(Surface *s, const struct desk_prefs *e)
{
	uint8_t rgb[3];
	prefs_highlight_rgb(e, rgb);
	int mono = gfx_screen_bits == 1, dark = rgb[0] + rgb[1] + rgb[2] < 0x180;
	uint8_t sel = mono || dark ? C_BLACK : palette_nearest(rgb[0], rgb[1], rgb[2]);
	const uint8_t *a = prefs_accents[e->v[P_ACCENT]].rgb;
	uint8_t acc = mono ? C_BLACK : palette_nearest(a[0], a[1], a[2]);
	gfx_text(s, 16, 226, "Sample", C_BLACK, 1);
	Rect t = rect_make(80, 212, 104, 20);
	gfx_fill(s, t, sel);
	gfx_text(s, t.x0 + 6, t.y0 + 14, "Selected text", sel == C_BLACK ? C_WHITE : C_BLACK, 0);
	Rect m = rect_make(196, 212, 148, 20);
	gfx_fill(s, m, acc);
	gfx_text(s, m.x0 + 6, m.y0 + 14, "Highlighted item", C_WHITE, 0);
}

static void datetime_note(Surface *s, const struct desk_prefs *e)
{
	(void)e;
	int admin = hooks.admin && hooks.admin();
	gfx_text(s, 16, 186, admin ? "Save sets the Linux clock and the RTC." :
	         "An administrator can set the date and time.", C_BLACK, 0);
}

/* The formats as they will look, using the panel's unsaved choices. */
static void region_sample(Surface *s, const struct desk_prefs *e)
{
	struct desk_prefs saved = desk_prefs;
	desk_prefs = *e;
	desk_prefs.h.type = DESK_PREFS;
	time_t now = time(NULL);
	struct tm tm;
	if (!localtime_r(&now, &tm)) memset(&tm, 0, sizeof tm);
	char date[32], clock[24], number[32], line[96];
	prefs_format_date(&tm, date, sizeof date);
	prefs_format_time(&tm, 0, clock, sizeof clock);
	prefs_format_number(1234567, number, sizeof number);
	desk_prefs = saved;
	gfx_text(s, 16, 162, "Sample", C_BLACK, 1);
	snprintf(line, sizeof line, "%s   %s", date, clock);
	gfx_text(s, 80, 162, line, C_BLACK, 0);
	snprintf(line, sizeof line, "%s%c89", number, prefs_decimals[e->v[P_DECIMAL] & 1]);
	gfx_text(s, 80, 180, line, C_BLACK, 0);
}

static long meminfo(const char *text, const char *key)
{
	const char *p = strstr(text, key);
	return p ? atol(p + strlen(key)) : -1;
}
static void memory_info(Surface *s, const struct desk_prefs *e)
{
	(void)e;
	char text[2048] = "";
	FILE *f = fopen("/proc/meminfo", "re");
	if (f) {
		size_t n = fread(text, 1, sizeof text - 1, f);
		text[n] = 0;
		fclose(f);
	}
	static const struct { const char *label, *key; } rows[] = {
		{"Built-in memory", "MemTotal:"}, {"Available", "MemAvailable:"},
		{"Disk cache", "Cached:"}, {"Swap space", "SwapTotal:"}, {"Swap free", "SwapFree:"},
	};
	for (int i = 0; i < 5; i++) {
		long kb = meminfo(text, rows[i].key);
		char v[32];
		if (kb < 0) snprintf(v, sizeof v, "Unknown");
		else if (kb >= 10240) snprintf(v, sizeof v, "%ld MB", kb / 1024);
		else snprintf(v, sizeof v, "%ld KB", kb);
		gfx_text(s, 16, 24 + 20*i, rows[i].label, C_BLACK, i == 0);
		gfx_text(s, 170, 24 + 20*i, v, C_BLACK, i == 0);
	}
}

/* ------------------------------------------------------ load and save */
static void load(void)
{
	prefs_defaults(&desk_prefs);
	int dir = settings_directory();
	if (dir < 0) return;
	int fd = openat(dir, file, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	close(dir);
	if (fd < 0) return;
	char text[2048];
	ssize_t n = read(fd, text, sizeof text - 1);
	close(fd);
	if (n > 0) {
		text[n] = 0;
		prefs_parse(&desk_prefs, text);
	}
}

void panels_init(unsigned uid, const PanelHooks *h)
{
	for (int i = 0; i < PREFS_HIGHLIGHTS; i++) highlight_names[i] = prefs_highlights[i].name;
	for (int i = 0; i < PREFS_ACCENTS; i++) accent_names[i] = prefs_accents[i].name;
	for (int i = 0; i < PREFS_LABEL_COLORS; i++) label_color_names[i] = prefs_label_colors[i].name;
	if (h) hooks = *h;
	snprintf(file, sizeof file, "%u-prefs", uid);
	load();
	prefs_apply_gfx();
	wm_prefs_changed(~0u);
	if (hooks.changed) hooks.changed(~0u);
}

static void clock_text(Open *o)
{
	time_t now = time(NULL);
	struct tm tm;
	if (!localtime_r(&now, &tm)) memset(&tm, 0, sizeof tm);
	snprintf(o->date, sizeof o->date, "%04u-%02u-%02u", (unsigned)(tm.tm_year + 1900) % 10000,
	         (unsigned)(tm.tm_mon + 1) % 13, (unsigned)tm.tm_mday % 32);
	snprintf(o->time, sizeof o->time, "%02u:%02u:%02u", (unsigned)tm.tm_hour % 24,
	         (unsigned)tm.tm_min % 60, (unsigned)tm.tm_sec % 61);
	memcpy(o->date0, o->date, sizeof o->date);
	memcpy(o->time0, o->time, sizeof o->time);
}

/* Returns -1 if the text is malformed, 0 if unchanged, 1 after setting. */
static int set_clock(Open *o)
{
	if (!strcmp(o->date, o->date0) && !strcmp(o->time, o->time0)) return 0;
	struct tm tm = {0};
	char extra;
	if (sscanf(o->date, "%4d-%2d-%2d%c", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &extra) != 3 ||
	    sscanf(o->time, "%2d:%2d:%2d%c", &tm.tm_hour, &tm.tm_min, &tm.tm_sec, &extra) != 3 ||
	    tm.tm_year < 1970 || tm.tm_year > 2099 || tm.tm_mon < 1 || tm.tm_mon > 12 ||
	    tm.tm_mday < 1 || tm.tm_mday > 31 || tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 59)
		return -1;
	tm.tm_year -= 1900;
	tm.tm_mon--;
	tm.tm_isdst = -1;
	time_t when = mktime(&tm);
	if (when == (time_t)-1 || !hooks.set_time || hooks.set_time(when)) return -1;
	return 1;
}

static int commit(const struct desk_prefs *next_in, int k);
static int save(int k)
{
	const Panel *p = &panels[k];
	Open *o = &open_panels[k];
	if (p->groups & DESK_PREFS_CLOCK && hooks.admin && hooks.admin()) {
		int r = set_clock(o);
		if (r < 0) {
			o->note = "Check the date and time.";
			return -1;
		}
	}
	if (p->custom && p->custom->save(o)) return -1;
	struct desk_prefs next = desk_prefs;
	prefs_merge(&next, &o->edit, p->groups);
	/* A setting shown in two panels (the 24-hour clock in Date & Time
	 * and Region) is saved by either. */
	for (int i = 0; i < p->n; i++)
		if (p->fields[i].kind == FK_POPUP || p->fields[i].kind == FK_CHECK)
			next.v[p->fields[i].slot] = o->edit.v[p->fields[i].slot];
	if (commit(&next, k)) {
		o->note = "Could not save. Check the disk and retry.";
		return -1;
	}
	return 0;
}

int panels_set_pref(int slot, int value)
{
	if (slot < 0 || slot >= P_COUNT || value < 0 || value > prefs_info[slot].max) return -1;
	struct desk_prefs next = desk_prefs;
	next.v[slot] = value;
	return commit(&next, -1);
}

/* Write UID-prefs and apply what changed. k is the saving panel or -1. */
static int commit(const struct desk_prefs *next_in, int k)
{
	struct desk_prefs next = *next_in;
	char text[2048];
	if (prefs_format(&next, text, sizeof text) < 0 || settings_save(file, text))
		return -1;
	unsigned changed = prefs_diff(&desk_prefs, &next);
	desk_prefs = next;
	if (changed) {
		prefs_apply_gfx();
		wm_prefs_changed(changed);
		if (hooks.changed) hooks.changed(changed);
		/* Other open panels show samples and colours: repaint them. */
		for (int j = 0; j < PANEL_COUNT; j++)
			if (j != k && open_panels[j].win) draw(j);
	}
	return 0;
}

int panels_hostname_ok(const char *name)
{
	size_t n = strlen(name);
	if (!n || n > 63 || name[0] == '-' || name[n-1] == '-') return 0;
	for (size_t i = 0; i < n; i++)
		if (!((name[i] >= 'a' && name[i] <= 'z') || (name[i] >= 'A' && name[i] <= 'Z') ||
		      (name[i] >= '0' && name[i] <= '9') || name[i] == '-'))
			return 0;
	return 1;
}

/* A text field of a custom panel: printable ASCII up to size - 1. */
static int edit_text(char *v, size_t size, const struct desk_event *e, const char *reject)
{
	if (e->value == 0) return 0;
	size_t n = strlen(v);
	if (e->ch == 8) {
		if (n) v[n-1] = 0;
		return 1;
	}
	if (e->ch < 32 || e->ch >= 127) return 0;
	if (n + 1 < size && !strchr(reject, e->ch)) {
		v[n] = e->ch;
		v[n+1] = 0;
	}
	return 1;
}
static void field_box(Surface *s, Open *o, int id, Rect box, const char *text, int enabled)
{
	int focus = enabled && o->ui.focus == id;
	uint8_t ink = enabled ? C_BLACK : C_GRAY4;
	gfx_frame(s, box, ink);
	if (focus) gfx_frame(s, rect_inset(box, 1), C_BLUE);
	int end = gfx_text(s, box.x0 + 6, box.y0 + 17, gfx_text_tail(text, box.x1 - box.x0 - 14, 0), ink, 0);
	if (focus) gfx_vline(s, end + 1, box.y0 + 5, box.y0 + 19, C_BLACK);
}

#include "panel_printers.h"

/* ------------------------------------------------------------ windows */
Win *panels_window(int k) { return k >= 0 && k < PANEL_COUNT ? open_panels[k].win : NULL; }

void panels_open(int k)
{
	if (k < 0 || k >= PANEL_COUNT) return;
	Open *o = &open_panels[k];
	if (o->win) { wm_select(o->win); return; }
	const Panel *p = &panels[k];
	uint8_t *buf = calloc(p->w, p->h);
	if (!buf) return;
	int y = (wm_screen->h - p->h) / 2;
	o->win = wm_create(p->w, p->h, (wm_screen->w - p->w) / 2, y < 42 ? 42 : y, p->title, 0, buf, p->w, NULL, WK_PREFS);
	if (!o->win) { free(buf); return; }
	o->ui = (UiState){0};
	o->edit = desk_prefs;
	o->note = NULL;
	o->k = k;
	clock_text(o);
	if (p->custom) p->custom->open(o);
	draw(k);
}

static void close_panel(Open *o)
{
	const Panel *p = &panels[o->k];
	if (p->custom && p->custom->close) p->custom->close(o);
	o->win = NULL;
}

static int field_key(Open *o, const Field *f, const struct desk_event *e)
{
	if (e->value == 0 || !editable(f)) return 0;
	char *v = field_text(o, f);
	size_t n = strlen(v);
	if (e->ch == 8) {
		if (n) v[n-1] = 0;
	} else if (e->ch >= 32 && e->ch < 127) {
		if (f->kind != FK_LABEL && !strchr(f->kind == FK_DATE ? "0123456789-" : "0123456789:", e->ch))
			return 1;
		if (n + 1 >= field_size(f) || (f->kind == FK_LABEL && !n && e->ch == ' ')) return 1;
		v[n] = e->ch;
		v[n+1] = 0;
	} else
		return 0;
	return 1;
}

void panels_event(Win *w, const struct desk_event *e)
{
	int k = 0;
	while (k < PANEL_COUNT && open_panels[k].win != w) k++;
	if (k == PANEL_COUNT) return;
	Open *o = &open_panels[k];
	const Panel *p = &panels[k];
	if (e->kind == DESK_EV_CLOSE) { close_panel(o); return; }
	UiControl c[MAX_CONTROLS];
	int n = controls(k, c);
	UiState before = o->ui;
	int hit = ui_event(&o->ui, c, n, rect_make(0, 0, p->w, p->h), e);
	if (!hit && e->kind == DESK_EV_KEY && o->ui.focus >= CUSTOM && p->custom && p->custom->key(o, o->ui.focus, e)) {
		o->note = NULL;
		draw(k);
		return;
	}
	if (!hit && e->kind == DESK_EV_KEY && o->ui.focus > 0 && o->ui.focus <= p->n &&
	    field_key(o, &p->fields[o->ui.focus-1], e)) {
		/* Label names must not be empty: the Finder shows them in menus. */
		o->note = NULL;
		draw(k);
		return;
	}
	if (!hit && e->kind == DESK_EV_KEY && e->value == 1 && e->code == 1) hit = CANCEL;
	if (!hit) return;
	if (hit < 0 && o->ui.popup && o->ui.popup == before.popup) {
		Surface s;
		surface_init(&s, w->buf, p->w, p->h, p->w);
		Rect dirty = ui_update_popup(&s, &before, &o->ui, c, n);
		if (!rect_empty(dirty)) wm_damage(w, dirty);
		return;
	}
	if (hit > 0) o->note = NULL;
	if (hit >= CUSTOM && p->custom) {
		p->custom->hit(o, hit, o->ui.value);
		if (!o->win) return;	/* it closed itself */
	} else if (hit > 0 && hit <= p->n) {
		const Field *f = &p->fields[hit-1];
		if (f->kind == FK_POPUP || f->kind == FK_CHECK) o->edit.v[f->slot] = o->ui.value;
	} else if (hit == DEFAULTS) {
		struct desk_prefs d;
		prefs_defaults(&d);
		prefs_merge(&o->edit, &d, p->groups);
	} else if (hit == SAVE || hit == CANCEL) {
		if (hit == SAVE && (p->groups || p->custom)) {
			for (int i = 0; i < DESK_LABELS; i++)
				if (!o->edit.label[i][0]) {
					o->note = "Every label needs a name.";
					draw(k);
					return;
				}
			if (save(k)) { draw(k); return; }
		}
		close_panel(o);
		wm_free_server_window(w);
		return;
	}
	draw(k);
}

/*
 * prefs.h - session preferences set by the native Control Panels
 * (docs/control-panels.md). Shared by the server and every client: the
 * server loads and saves them, clients receive a copy in DESK_PREFS and
 * read it through desk_prefs (deskc.c keeps it current).
 *
 * Storage: /var/lib/macbox-settings/UID-prefs, one "key=value" per line,
 * written by the desktop. Unknown keys are ignored and missing keys take
 * their default, so the file stays readable across versions. Values are
 * small integers (indices into the tables below) except "label.N", the
 * name of Finder label N (1-7), at most 15 bytes.
 *
 * Example:
 *   highlight=3
 *   accent=2
 *   clock24=1
 *   zone=4
 *   label.1=Urgent
 *   label.color.1=0
 *   view.size=1
 */
#ifndef DESK_PREFS_H
#define DESK_PREFS_H
#include <stdint.h>
#include <time.h>
#include "deskproto.h"

/* Slots of desk_prefs.v[]. Append only; never renumber. */
enum {
	/* Appearance */
	P_HIGHLIGHT,		/* prefs_highlights[]; last entry = Other (P_OTHER_R/G/B) */
	P_OTHER_R, P_OTHER_G, P_OTHER_B, /* 0-5: steps of the colour cube */
	P_ACCENT,		/* prefs_accents[] */
	P_STYLE,		/* 0 automatic (DESK_PLATINUM), 1 System 7, 2 Platinum */
	P_ARROWS,		/* scroll arrows: 0 apart (top and bottom), 1 together (bottom) */
	P_SHADE,		/* 1: double-click a title bar collapses the window */
	/* General Controls */
	P_MENU_BLINKS,		/* 0-3 flashes of a chosen menu item */
	P_WARN_TRASH,		/* 1: confirm Empty Trash */
	P_PROTECT,		/* 1: refuse renaming or moving items in System folders */
	/* Date & Time */
	P_CLOCK,		/* 1: menu bar clock */
	P_CLOCK24,		/* 1: 24-hour clock */
	P_ZONE,			/* prefs_zones[]; 0 keeps the system time zone */
	/* Keyboard */
	P_REPEAT_RATE,		/* prefs_repeat_ms[] */
	P_REPEAT_DELAY,		/* prefs_delay_ms[]; 0 = repeat off */
	/* Mouse */
	P_TRACKING,		/* 0 (tablet) - 6 (fast); 2 = unaccelerated 1:1 */
	P_DOUBLE_CLICK,		/* 0 slow, 1 standard, 2 fast */
	/* Labels: colours of labels 1-7, prefs_label_colors[] */
	P_LABEL_COLOR,
	/* Views (Finder) */
	P_VIEW_SIZE = P_LABEL_COLOR + DESK_LABELS, /* icon and list text: 0 small, 1 standard, 2 large */
	P_ARRANGE,		/* 0 free, 1 always snap to grid */
	P_GRID,			/* 0 straight grid, 1 staggered grid */
	P_COL_SIZE, P_COL_KIND, P_COL_LABEL, P_COL_DATE, P_COL_COMMENTS, P_COL_VERSION,
	P_FOLDER_SIZES,		/* 1: list views calculate folder sizes */
	P_DISK_INFO,		/* 1: show disk information in window headers */
	/* Energy Saver */
	P_DIM,			/* prefs_dim_minutes[]; 0 = never */
	P_BLANK,		/* prefs_blank_minutes[]; 0 = never: turn the display off */
	/* Region */
	P_DECIMAL,		/* prefs_decimals[]: decimal separator */
	P_THOUSANDS,		/* prefs_thousands[]: digit group separator */
	P_DATE_FORMAT,		/* prefs_date_names[] */
	/* Apple Menu Options */
	P_SUBMENUS,		/* 1: Recent Applications and Documents submenus */
	P_RECENT_DOCS,		/* prefs_recent_counts[]: documents to remember */
	P_RECENT_APPS,		/* prefs_recent_counts[]: applications to remember */
	/* Sound */
	P_ALERT,		/* prefs_alert_names[] */
	P_COUNT
};

typedef struct {
	const char *key;
	uint8_t def, max;	/* valid values 0..max */
	uint16_t group;		/* DESK_PREFS_* */
} PrefInfo;
extern const PrefInfo prefs_info[P_COUNT];

typedef struct { const char *name; uint8_t rgb[3]; } PrefColor;
#define PREFS_HIGHLIGHTS 11	/* the last one is Other */
#define PREFS_ACCENTS 9
#define PREFS_LABEL_COLORS 10
#define PREFS_ZONES 16
extern const PrefColor prefs_highlights[PREFS_HIGHLIGHTS];
extern const PrefColor prefs_accents[PREFS_ACCENTS];	/* menu and focus highlight */
extern const PrefColor prefs_label_colors[PREFS_LABEL_COLORS];
extern const char *const prefs_zone_names[PREFS_ZONES];
extern const char *const prefs_zone_tz[PREFS_ZONES];	/* POSIX TZ, NULL = system */
extern const uint16_t prefs_repeat_ms[5], prefs_delay_ms[5], prefs_dim_minutes[6], prefs_blank_minutes[6];
#define PREFS_DATE_FORMATS 6
#define PREFS_ALERTS 5
extern const char prefs_decimals[2], prefs_thousands[5];
extern const char *const prefs_date_names[PREFS_DATE_FORMATS];	/* samples, for the Region panel */
extern const uint8_t prefs_recent_counts[6];
extern const char *const prefs_alert_names[PREFS_ALERTS];
extern const char *const prefs_default_labels[DESK_LABELS];

/* The live session copy. Servers fill it with prefs_parse(); clients get it
 * from DESK_PREFS. Zeroed before the first message: call prefs_defaults(). */
extern struct desk_prefs desk_prefs;

void prefs_defaults(struct desk_prefs *p);
/* Merge "key=value" lines into p. Invalid values keep the current value. */
void prefs_parse(struct desk_prefs *p, const char *text);
/* Write every setting. Returns the length or -1 if size is too small. */
int prefs_format(const struct desk_prefs *p, char *out, int size);
/* DESK_PREFS_* groups whose settings differ. */
unsigned prefs_diff(const struct desk_prefs *a, const struct desk_prefs *b);
/* Copy the settings of the given groups from src to dst. */
void prefs_merge(struct desk_prefs *dst, const struct desk_prefs *src, unsigned groups);

/* Accessors for consumers (Finder, wm.c, server). All read desk_prefs. */
void prefs_highlight_rgb(const struct desk_prefs *p, uint8_t rgb[3]);
void prefs_label_rgb(int label, uint8_t rgb[3]);	/* label 1-7 */
const char *prefs_label_name(int label);		/* label 1-7 */
/* Recolour C_SELECT, C_HILITE, C_TITLE_LINE and set gfx_platinum. Call
 * after palette_init(). One-bit screens keep black and white. */
void prefs_apply_gfx(void);
/* Double-click interval for a caller's standard value. */
unsigned prefs_click_ms(unsigned normal);
/* Pointer acceleration: scale one axis' delta. *rem keeps the fraction. */
int prefs_accel(int delta, int *rem);
/* Menu bar clock text ("" when the clock is off), at most 5 characters. */
void prefs_clock_label(const struct tm *tm, char out[6]);
/* Region: a date ("21 Dec 2026", "12/21/2026", ...), a time ("13:05",
 * "1:05 PM", with seconds if asked) and whole numbers with the digit
 * group separator ("1,234,567"). out is always terminated. */
void prefs_format_date(const struct tm *tm, char *out, int size);
void prefs_format_time(const struct tm *tm, int seconds, char *out, int size);
void prefs_format_number(unsigned long long n, char *out, int size);
char prefs_decimal(void);			/* '.' or ',' */
/* Apple Menu Options: how many recent items of a kind to keep (0 = off). */
int prefs_recent_limit(int apps);
/* Sound: sample i (22,050 Hz, unsigned 8-bit) of alert sound k, or -1
 * past its end. Integer only, no tables of samples. */
int prefs_alert_sample(int k, unsigned i);
#endif

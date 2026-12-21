/* Session preferences: tables, the text format and helpers (prefs.h).
 * No I/O: the server reads and writes the file, clients get DESK_PREFS. */
#define _GNU_SOURCE
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "prefs.h"
#include "gfx.h"

struct desk_prefs desk_prefs;

#define A DESK_PREFS_APPEARANCE
#define G DESK_PREFS_GENERAL
#define C DESK_PREFS_CLOCK
#define K DESK_PREFS_KEYBOARD
#define M DESK_PREFS_MOUSE
#define L DESK_PREFS_LABELS
#define V DESK_PREFS_VIEWS
#define E DESK_PREFS_ENERGY
#define R DESK_PREFS_REGION
#define AM DESK_PREFS_APPLE_MENU
#define S DESK_PREFS_SOUND
const PrefInfo prefs_info[P_COUNT] = {
	[P_HIGHLIGHT] = {"highlight", 0, PREFS_HIGHLIGHTS-1, A},
	[P_OTHER_R] = {"highlight.red", 4, 5, A},
	[P_OTHER_G] = {"highlight.green", 4, 5, A},
	[P_OTHER_B] = {"highlight.blue", 5, 5, A},
	[P_ACCENT] = {"accent", 0, PREFS_ACCENTS-1, A},
	[P_STYLE] = {"style", 0, 2, A},
	[P_ARROWS] = {"arrows", 0, 1, A},
	[P_SHADE] = {"shade", 1, 1, A},
	[P_MENU_BLINKS] = {"menu.blinks", 2, 3, G},
	[P_WARN_TRASH] = {"warn.trash", 1, 1, G},
	[P_PROTECT] = {"protect", 0, 1, G},
	[P_CLOCK] = {"clock", 1, 1, C},
	[P_CLOCK24] = {"clock24", 1, 1, C},
	[P_ZONE] = {"zone", 0, PREFS_ZONES-1, C},
	[P_REPEAT_RATE] = {"repeat.rate", 4, 4, K},
	[P_REPEAT_DELAY] = {"repeat.delay", 4, 4, K},
	[P_TRACKING] = {"tracking", 2, 6, M},
	[P_DOUBLE_CLICK] = {"double.click", 1, 2, M},
	[P_LABEL_COLOR+0] = {"label.color.1", 0, PREFS_LABEL_COLORS-1, L},
	[P_LABEL_COLOR+1] = {"label.color.2", 1, PREFS_LABEL_COLORS-1, L},
	[P_LABEL_COLOR+2] = {"label.color.3", 2, PREFS_LABEL_COLORS-1, L},
	[P_LABEL_COLOR+3] = {"label.color.4", 3, PREFS_LABEL_COLORS-1, L},
	[P_LABEL_COLOR+4] = {"label.color.5", 4, PREFS_LABEL_COLORS-1, L},
	[P_LABEL_COLOR+5] = {"label.color.6", 5, PREFS_LABEL_COLORS-1, L},
	[P_LABEL_COLOR+6] = {"label.color.7", 6, PREFS_LABEL_COLORS-1, L},
	[P_VIEW_SIZE] = {"view.size", 1, 2, V},
	[P_ARRANGE] = {"view.snap", 0, 1, V},
	[P_GRID] = {"view.staggered", 0, 1, V},
	[P_COL_SIZE] = {"column.size", 1, 1, V},
	[P_COL_KIND] = {"column.kind", 1, 1, V},
	[P_COL_LABEL] = {"column.label", 1, 1, V},
	[P_COL_DATE] = {"column.date", 1, 1, V},
	[P_COL_COMMENTS] = {"column.comments", 0, 1, V},
	[P_COL_VERSION] = {"column.version", 0, 1, V},
	[P_FOLDER_SIZES] = {"folder.sizes", 0, 1, V},
	[P_DISK_INFO] = {"disk.info", 0, 1, V},
	[P_DIM] = {"dim", 0, 5, E},
	[P_BLANK] = {"display.off", 0, 5, E},
	[P_DECIMAL] = {"decimal", 0, 1, R},
	[P_THOUSANDS] = {"thousands", 0, 4, R},
	[P_DATE_FORMAT] = {"date.format", 0, PREFS_DATE_FORMATS-1, R},
	[P_SUBMENUS] = {"apple.submenus", 1, 1, AM},
	[P_RECENT_DOCS] = {"recent.documents", 3, 5, AM},
	[P_RECENT_APPS] = {"recent.applications", 3, 5, AM},
	[P_ALERT] = {"alert", 0, PREFS_ALERTS-1, S},
};
#undef A
#undef G
#undef C
#undef K
#undef M
#undef L
#undef V
#undef E
#undef R
#undef AM
#undef S

/* System 7.5 Color: text highlight colours (black text on them). */
const PrefColor prefs_highlights[PREFS_HIGHLIGHTS] = {
	{"Black & White", {0x00, 0x00, 0x00}}, {"Blue", {0xcc, 0xcc, 0xff}},
	{"Gold", {0xff, 0xee, 0x99}}, {"Green", {0xcc, 0xff, 0xcc}},
	{"Lavender", {0xdd, 0xcc, 0xff}}, {"Orange", {0xff, 0xcc, 0x99}},
	{"Purple", {0xee, 0xbb, 0xff}}, {"Red", {0xff, 0xcc, 0xcc}},
	{"Silver", {0xdd, 0xdd, 0xdd}}, {"Yellow", {0xff, 0xff, 0x99}},
	{"Other", {0, 0, 0}},
};
/* Accents colour the Platinum menu highlight, focus frames and title-bar
 * stripes. White text sits on them, so they stay dark. */
const PrefColor prefs_accents[PREFS_ACCENTS] = {
	{"Standard", {0x33, 0x33, 0x66}}, {"Blue", {0x33, 0x66, 0x99}},
	{"Graphite", {0x55, 0x55, 0x55}}, {"Green", {0x33, 0x66, 0x33}},
	{"Lavender", {0x66, 0x55, 0x99}}, {"Gold", {0x99, 0x77, 0x22}},
	{"Rose", {0x99, 0x33, 0x55}}, {"Teal", {0x22, 0x66, 0x66}},
	{"Purple", {0x55, 0x33, 0x77}},
};
const PrefColor prefs_label_colors[PREFS_LABEL_COLORS] = {
	{"Red", {255, 130, 130}}, {"Orange", {255, 184, 99}}, {"Yellow", {255, 244, 120}},
	{"Green", {136, 222, 140}}, {"Blue", {130, 202, 255}}, {"Purple", {191, 157, 254}},
	{"Gray", {200, 200, 200}}, {"Pink", {255, 170, 220}}, {"Brown", {200, 160, 110}},
	{"Cyan", {140, 235, 235}},
};
const char *const prefs_default_labels[DESK_LABELS] = {
	"Essential", "Hot", "In Progress", "Cool", "Personal", "Project 1", "Project 2"
};
/* POSIX TZ rules: the 68k root has no zoneinfo database. */
const char *const prefs_zone_names[PREFS_ZONES] = {
	"System setting", "UTC", "Hawaii", "Alaska", "Pacific", "Mountain", "Central",
	"Eastern", "Atlantic", "London", "Central Europe", "Eastern Europe", "Moscow",
	"India", "Japan", "Sydney"
};
const char *const prefs_zone_tz[PREFS_ZONES] = {
	NULL, "UTC0", "HST10", "AKST9AKDT,M3.2.0,M11.1.0", "PST8PDT,M3.2.0,M11.1.0",
	"MST7MDT,M3.2.0,M11.1.0", "CST6CDT,M3.2.0,M11.1.0", "EST5EDT,M3.2.0,M11.1.0",
	"AST4ADT,M3.2.0,M11.1.0", "GMT0BST,M3.5.0/1,M10.5.0", "CET-1CEST,M3.5.0,M10.5.0/3",
	"EET-2EEST,M3.5.0/3,M10.5.0/4", "MSK-3", "IST-5:30", "JST-9", "AEST-10AEDT,M10.1.0,M4.1.0/3"
};
/* Kernel defaults are a 250 ms delay and a 33 ms period. */
const uint16_t prefs_repeat_ms[5] = {250, 150, 90, 50, 33};
const uint16_t prefs_delay_ms[5] = {0, 900, 600, 400, 250};
const uint16_t prefs_dim_minutes[6] = {0, 2, 5, 10, 20, 60};
const uint16_t prefs_blank_minutes[6] = {0, 5, 10, 20, 30, 60};
const char prefs_decimals[2] = {'.', ','};
const char prefs_thousands[5] = {',', '.', ' ', '\'', 0};
const char *const prefs_date_names[PREFS_DATE_FORMATS] = {
	"21 Dec 2026", "Dec 21, 2026", "2026-12-21", "12/21/2026", "21/12/2026", "21.12.2026"
};
/* System 7.5 remembered 10 of each; the Finder kept 30 in all before. */
const uint8_t prefs_recent_counts[6] = {0, 5, 10, 15, 20, 30};
const char *const prefs_alert_names[PREFS_ALERTS] = {"Simple Beep", "Chime", "Click", "Droplet", "Two Tone"};

void prefs_defaults(struct desk_prefs *p)
{
	memset(p, 0, sizeof *p);
	p->h.type = DESK_PREFS;
	p->h.len = sizeof *p;
	for (int i = 0; i < P_COUNT; i++) p->v[i] = prefs_info[i].def;
	for (int i = 0; i < DESK_LABELS; i++)
		snprintf(p->label[i], DESK_LABEL_LEN, "%s", prefs_default_labels[i]);
}

/* Label names are shown in menus: printable, not empty, no leading space. */
static int label_ok(const char *s, size_t n)
{
	if (!n || n >= DESK_LABEL_LEN || *s == ' ') return 0;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)s[i] < 32 || s[i] == 127) return 0;
	return 1;
}

void prefs_parse(struct desk_prefs *p, const char *text)
{
	while (text && *text) {
		const char *end = strchr(text, '\n');
		size_t n = end ? (size_t)(end - text) : strlen(text);
		const char *eq = memchr(text, '=', n);
		if (eq) {
			size_t klen = eq - text;
			const char *val = eq + 1;
			size_t vlen = n - klen - 1;
			if (klen == 7 && !strncmp(text, "label.", 6) && text[6] >= '1' && text[6] <= '7') {
				if (label_ok(val, vlen)) {
					memcpy(p->label[text[6]-'1'], val, vlen);
					p->label[text[6]-'1'][vlen] = 0;
				}
			} else
				for (int i = 0; i < P_COUNT; i++) {
					if (strlen(prefs_info[i].key) != klen || strncmp(prefs_info[i].key, text, klen))
						continue;
					if (vlen >= 1 && vlen <= 3 && strspn(val, "0123456789") >= vlen) {
						int x = atoi(val);
						if (x <= prefs_info[i].max) p->v[i] = x;
					}
					break;
				}
		}
		text = end ? end + 1 : NULL;
	}
}

int prefs_format(const struct desk_prefs *p, char *out, int size)
{
	int used = 0;
	for (int i = 0; i < P_COUNT; i++) {
		int n = snprintf(out + used, size - used, "%s=%u\n", prefs_info[i].key, p->v[i]);
		if (n < 0 || n >= size - used) return -1;
		used += n;
	}
	for (int i = 0; i < DESK_LABELS; i++) {
		int n = snprintf(out + used, size - used, "label.%d=%s\n", i + 1, p->label[i]);
		if (n < 0 || n >= size - used) return -1;
		used += n;
	}
	return used;
}

unsigned prefs_diff(const struct desk_prefs *a, const struct desk_prefs *b)
{
	unsigned groups = 0;
	for (int i = 0; i < P_COUNT; i++)
		if (a->v[i] != b->v[i]) groups |= prefs_info[i].group;
	if (memcmp(a->label, b->label, sizeof a->label)) groups |= DESK_PREFS_LABELS;
	return groups;
}

void prefs_merge(struct desk_prefs *dst, const struct desk_prefs *src, unsigned groups)
{
	for (int i = 0; i < P_COUNT; i++)
		if (prefs_info[i].group & groups) dst->v[i] = src->v[i];
	if (groups & DESK_PREFS_LABELS) memcpy(dst->label, src->label, sizeof dst->label);
}

void prefs_highlight_rgb(const struct desk_prefs *p, uint8_t rgb[3])
{
	int h = p->v[P_HIGHLIGHT];
	if (h == PREFS_HIGHLIGHTS - 1) {
		for (int i = 0; i < 3; i++) rgb[i] = 0x33 * (p->v[P_OTHER_R + i] > 5 ? 5 : p->v[P_OTHER_R + i]);
		return;
	}
	memcpy(rgb, prefs_highlights[h < PREFS_HIGHLIGHTS ? h : 0].rgb, 3);
}

void prefs_label_rgb(int label, uint8_t rgb[3])
{
	if (label < 1 || label > DESK_LABELS) { rgb[0] = rgb[1] = rgb[2] = 0xff; return; }
	int c = desk_prefs.h.type ? desk_prefs.v[P_LABEL_COLOR + label - 1] : label - 1;
	memcpy(rgb, prefs_label_colors[c < PREFS_LABEL_COLORS ? c : 0].rgb, 3);
}

const char *prefs_label_name(int label)
{
	if (label < 1 || label > DESK_LABELS) return "None";
	const char *s = desk_prefs.label[label - 1];
	return desk_prefs.h.type && *s ? s : prefs_default_labels[label - 1];
}

void prefs_apply_gfx(void)
{
	static int platinum = -1;
	if (platinum < 0) platinum = gfx_platinum;	/* DESK_PLATINUM, from palette_init() */
	const struct desk_prefs *p = &desk_prefs;
	if (!p->h.type) return;
	int style = p->v[P_STYLE];
	gfx_platinum = style == 2 || (style == 0 && platinum);
	if (gfx_screen_bits == 1) {
		C_SELECT = C_BLACK;
		return;
	}
	uint8_t rgb[3];
	prefs_highlight_rgb(p, rgb);
	/* Black & White keeps inverse video; very dark choices would too. */
	C_SELECT = rgb[0] + rgb[1] + rgb[2] < 0x180 ? C_BLACK : palette_nearest(rgb[0], rgb[1], rgb[2]);
	const uint8_t *a = prefs_accents[p->v[P_ACCENT] < PREFS_ACCENTS ? p->v[P_ACCENT] : 0].rgb;
	C_HILITE = palette_nearest(a[0], a[1], a[2]);
	/* Title-bar stripes: standard gray, else a light tint of the accent. */
	C_TITLE_LINE = p->v[P_ACCENT] ? palette_nearest((2*a[0]+0xff)/3, (2*a[1]+0xff)/3, (2*a[2]+0xff)/3)
	                              : palette_nearest(0x88, 0x88, 0x88);
}

unsigned prefs_click_ms(unsigned normal)
{
	if (!desk_prefs.h.type) return normal;
	switch (desk_prefs.v[P_DOUBLE_CLICK]) {
	case 0: return normal * 3 / 2;
	case 2: return normal * 2 / 3;
	default: return normal;
	}
}

/* Sixteenths: slow motion scale, and the scale above 3 counts per report. */
static const uint8_t accel[7][2] = {
	{8, 8}, {12, 12}, {16, 16}, {16, 24}, {16, 32}, {20, 40}, {24, 48}
};
int prefs_accel(int delta, int *rem)
{
	int level = desk_prefs.h.type ? desk_prefs.v[P_TRACKING] : 2;
	if (level == 2 || level > 6 || !delta) return delta;
	int mag = delta < 0 ? -delta : delta;
	int scaled = delta * accel[level][mag >= 3] + *rem;
	int out = scaled / 16;	/* truncates toward zero; keep the remainder */
	*rem = scaled - out * 16;
	return out;
}

void prefs_clock_label(const struct tm *tm, char out[6])
{
	if (desk_prefs.h.type && !desk_prefs.v[P_CLOCK]) { out[0] = 0; return; }
	int h = tm->tm_hour;
	if (desk_prefs.h.type && !desk_prefs.v[P_CLOCK24]) h = h % 12 ? h % 12 : 12;
	char text[16];
	snprintf(text, sizeof text, "%02u:%02u", (unsigned)h % 24, (unsigned)tm->tm_min % 60);
	int skip = desk_prefs.h.type && !desk_prefs.v[P_CLOCK24] && text[0] == '0';
	memcpy(out, text + skip, 6 - skip);
	out[5] = 0;
}

static int slot(int k)
{
	return desk_prefs.h.type && k < P_COUNT ? desk_prefs.v[k] : prefs_info[k].def;
}

void prefs_format_date(const struct tm *tm, char *out, int size)
{
	static const char months[12][4] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
					   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	unsigned d = (unsigned)tm->tm_mday % 32, m = (unsigned)tm->tm_mon % 12, y = (unsigned)(tm->tm_year + 1900) % 10000;
	switch (slot(P_DATE_FORMAT)) {
	case 1: snprintf(out, size, "%s %u, %u", months[m], d, y); break;
	case 2: snprintf(out, size, "%04u-%02u-%02u", y, m + 1, d); break;
	case 3: snprintf(out, size, "%02u/%02u/%04u", m + 1, d, y); break;
	case 4: snprintf(out, size, "%02u/%02u/%04u", d, m + 1, y); break;
	case 5: snprintf(out, size, "%02u.%02u.%04u", d, m + 1, y); break;
	default: snprintf(out, size, "%02u %s %u", d, months[m], y); break;
	}
}

void prefs_format_time(const struct tm *tm, int seconds, char *out, int size)
{
	unsigned h = (unsigned)tm->tm_hour % 24, m = (unsigned)tm->tm_min % 60, s = (unsigned)tm->tm_sec % 61;
	char sec[8] = "";
	if (seconds) snprintf(sec, sizeof sec, ":%02u", s);
	if (slot(P_CLOCK24)) snprintf(out, size, "%02u:%02u%s", h, m, sec);
	else snprintf(out, size, "%u:%02u%s %s", h % 12 ? h % 12 : 12, m, sec, h < 12 ? "AM" : "PM");
}

void prefs_format_number(unsigned long long n, char *out, int size)
{
	char digits[24], text[40];
	int len = snprintf(digits, sizeof digits, "%llu", n), k = 0;
	char sep = prefs_thousands[slot(P_THOUSANDS) % 5];
	for (int i = 0; i < len; i++) {
		if (sep && i && (len - i) % 3 == 0) text[k++] = sep;
		text[k++] = digits[i];
	}
	text[k] = 0;
	snprintf(out, size, "%s", text);
}

char prefs_decimal(void) { return prefs_decimals[slot(P_DECIMAL) & 1]; }

int prefs_recent_limit(int apps)
{
	int k = slot(apps ? P_RECENT_APPS : P_RECENT_DOCS);
	return prefs_recent_counts[k < 6 ? k : 3];
}

/* Triangle and square waves at 22,050 Hz with a linear decay: cheap on a
 * 68030 and recognisable on the Quadra speaker. */
static int tri(unsigned i, unsigned hz, int amp)
{
	unsigned p = i * hz % 22050;			/* phase in 1/22050 cycles */
	int t = (int)(p < 11025 ? p : 22050 - p) - 5512;	/* -5512..5513 */
	return t * amp / 5513;
}
int prefs_alert_sample(int k, unsigned i)
{
	static const uint16_t length[PREFS_ALERTS] = {3300, 8800, 330, 3300, 6600};
	if (k < 0 || k >= PREFS_ALERTS || i >= length[k]) return -1;
	int left = length[k] - i, amp = 90 * left / length[k], v;
	switch (k) {
	case 1:	/* Chime: two notes, a fifth apart */
		v = tri(i, i < 4400 ? 1047 : 1568, amp);
		break;
	case 2:	/* Click: a few cycles of a square wave */
		v = (i / 11) & 1 ? amp : -amp;
		break;
	case 3:	/* Droplet: a falling pitch */
		v = tri(i, 1800 - i * 1200 / 3300, amp);
		break;
	case 4:	/* Two Tone */
		v = tri(i, i < 3300 ? 880 : 660, amp);
		break;
	default:	/* Simple Beep: a short square wave near 1 kHz */
		v = (i * 1000 / 11025) & 1 ? amp / 2 : -amp / 2;
		break;
	}
	return 128 + v;
}
_Static_assert(P_COUNT <= DESK_PREF_SLOTS, "desk_prefs has room for every slot");

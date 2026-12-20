/* Finder owns both the panel and the wallpaper. No file paths or pixels
 * cross the privilege boundary to the desktop server. */
#define _GNU_SOURCE
#include "patterns.h"
#include "controls.h"
#include "finder.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

enum { W = 408, H = 250, N = 12, COLORS = 8 };
static const uint8_t tiles[N][8] = {{128, 0, 8, 0, 128, 0, 8, 0},
				    {0},
				    {170, 85, 170, 85, 170, 85, 170, 85},
				    {17, 34, 68, 136, 17, 34, 68, 136},
				    {255, 0, 0, 0, 255, 0, 0, 0},
				    {17, 17, 17, 17, 17, 17, 17, 17},
				    {255, 128, 128, 128, 255, 8, 8, 8},
				    {24, 36, 66, 129, 129, 66, 36, 24},
				    {204, 204, 51, 51, 204, 204, 51, 51},
				    {129, 66, 36, 24, 24, 36, 66, 129},
				    {255, 136, 136, 136, 255, 136, 136, 136},
				    {32, 112, 32, 0, 2, 7, 2, 0}};
static const uint8_t pairs[COLORS][2] = {{85, 128}, {255, 0},  {0, 255},  {42, 84},
					 {55, 98},  {114, 157}, {87, 130}, {16, 59}};
typedef struct {
	int pattern, color;
	char image[256];
} Choice;
static Choice current, saved;
static DeskConn *conn;
static DeskWin *panel;
static char settings[FIND_PATH], pictures[FIND_PATH];
static uint8_t *wall;
static const char *error;

static unsigned le16(const uint8_t *p) { return p[0] + 256 * p[1]; }
static unsigned le32(const uint8_t *p) { return le16(p) + (le16(p + 2) << 16); }

/* The disk build includes pre-dithered rasters in native palette order.
 * Keep the small pattern on compact displays and on memory-only boots. */
#define RIDGE "Blue Ridge"
static const char *ridge_path(void)
{
	if (gfx_screen_bits < 8 || conn->menubar_h != 20) return NULL;
	if (conn->screen_w == 640 && conn->screen_h == 480) return "/usr/share/desktop/blue-ridge-640.idx";
	if (conn->screen_w == 800 && conn->screen_h == 600) return "/usr/share/desktop/blue-ridge-800.idx";
	return NULL;
}

static uint8_t *ridge(void)
{
	const char *path = ridge_path();
	if (!path) return NULL;
	FILE *f = fopen(path, "re");
	if (!f) return NULL;
	size_t size = (size_t)conn->screen_w * (conn->screen_h - conn->menubar_h);
	uint8_t *pixels = malloc(size);
	if (pixels && fread(pixels, 1, size, f) != size) {
		free(pixels);
		pixels = NULL;
	}
	fclose(f);
	return pixels;
}

/* Fit a 24-bit Windows bitmap directly into a single desktop-sized
 * indexed buffer. Read at most one source row at a time. */
static uint8_t *bitmap(const char *name)
{
	if (!strcmp(name, RIDGE)) return ridge();
	char path[FIND_PATH];
	if (!find_name_ok(name) || find_join(path, pictures, name))
		return NULL;
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	uint8_t header[54], *result = NULL, *row = NULL;
	struct stat st;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || read(fd, header, sizeof header) != sizeof header ||
	    memcmp(header, "BM", 2) || le32(header + 14) != 40 || le16(header + 26) != 1 ||
	    le16(header + 28) != 24 || le32(header + 30))
		goto out;
	unsigned width = le32(header + 18), offset = le32(header + 10);
	int height = (int32_t)le32(header + 22);
	if (!width || width > 4096 || !height || height > 4096 || height < -4096 || offset < 54)
		goto out;
	unsigned stride = (width * 3 + 3) & ~3;
	if ((uint64_t)offset + stride * abs(height) > (uint64_t)st.st_size)
		goto out;
	int w = conn->screen_w, h = conn->screen_h - conn->menubar_h;
	row = malloc(stride);
	if (!row || !(result = malloc((size_t)w * h)))
		goto out;
	for (int y = 0; y < h; y++) {
		int line = y * abs(height) / h;
		if (height > 0)
			line = height - 1 - line;
		if (pread(fd, row, stride, (off_t)offset + line * stride) != stride) {
			free(result);
			result = NULL;
			break;
		}
		for (int x = 0; x < w; x++) {
			uint8_t *p = row + 3 * (x * width / w);
			unsigned idx =
			    215 - 36 * ((p[2] + 25) / 51) - 6 * ((p[1] + 25) / 51) - (p[0] + 25) / 51;
			result[y * w + x] = idx == 215 ? 255 : idx;
		}
	}
out:
	free(row);
	close(fd);
	return result;
}

static Choice default_pattern(void)
{
	return gfx_screen_bits == 1 ? (Choice){ .pattern = 2, .color = 1 } : (Choice){0};
}

void patterns_init(DeskConn *c, const char *home)
{
	conn = c;
	current = default_pattern();
	if (find_join(settings, home, ".desktop-patterns") || find_join(pictures, home, "Pictures"))
		return;
	int fd = open(settings, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		if ((wall = ridge())) strcpy(current.image, RIDGE);
		return;
	}
	char text[288];
	struct stat st;
	ssize_t n = (!fstat(fd, &st) && S_ISREG(st.st_mode)) ? read(fd, text, sizeof text - 1) : -1;
	close(fd);
	if (n < 1)
		return;
	text[n] = 0;
	unsigned pat, col;
	char name[256] = {0};
	if (sscanf(text, "%2u %1u", &pat, &col) < 2 || pat >= N || col >= COLORS)
		return;
	char *image = strchr(text, '\n');
	if (image)
		sscanf(image+1, "%255[^\n]", name);
	current.pattern = pat;
	current.color = gfx_screen_bits == 1 && col != 2 ? 1 : col;
	if (*name && (wall = bitmap(name)))
		strcpy(current.image, name);
}

static int save(void)
{
	char tmp[FIND_PATH + 12];
	snprintf(tmp, sizeof tmp, "%s.XXXXXX", settings);
	int fd = mkstemp(tmp);
	if (fd < 0)
		return -1;
	int ok = dprintf(fd, "%d %d\n%s\n", current.pattern, current.color, current.image) > 0 && !fsync(fd);
	if (close(fd) || !ok || rename(tmp, settings)) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

static void tile(Surface *s, Rect r, int pat, int color)
{
	if (gfx_screen_bits == 1)
		color = color == 2 ? 2 : 1;
	if (gfx_screen_bits <= 4 && color == 0)
		gfx_pattern(s, r, tiles[pat], C_GRAY3, C_GRAY5);
	else
		gfx_pattern(s, r, tiles[pat], pairs[color][0], pairs[color][1]);
}

void patterns_paint(Surface *s)
{
	if (wall)
		gfx_blit(s, 0, 0, wall, s->w, s->w, s->h, NULL);
	else
		tile(s, rect_make(0, 0, s->w, s->h), current.pattern, current.color);
}

enum { PICTURE = 1, NEXT, RESET, BLUE_RIDGE, CANCEL, SAVE };
static UiState ui;
/* Hold names only while this panel is open. Next Picture can still cycle
 * through directories larger than the menu budget. */
static const char *images[128];
static int nimages, have_ridge;
static int picture_name(const char *name)
{
	const char *ext = strrchr(name, '.');
	return *name != '.' && ext && !strcasecmp(ext, ".bmp") && find_name_ok(name);
}
static int compare_image(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}
static void catalog(void)
{
	have_ridge = ridge_path() && !access(ridge_path(), R_OK);
	if (have_ridge) images[nimages++] = RIDGE;
	DIR *dir = opendir(pictures);
	if (!dir) return;
	struct dirent *e;
	while (nimages < sizeof images / sizeof images[0] && (e = readdir(dir))) {
		if (!picture_name(e->d_name)) continue;
		char *copy = strdup(e->d_name);
		if (!copy) break;
		images[nimages++] = copy;
	}
	closedir(dir);
	qsort(images+have_ridge, nimages-have_ridge, sizeof images[0], compare_image);
}
static int controls(UiControl *c)
{
	int choice = -1, n = 0;
	for (int i = 0; i < nimages; i++)
		if (!strcmp(current.image, images[i])) choice = i;
	c[n++] = (UiControl){PICTURE, UI_POPUP, rect_make(140,169,250,23),
	                     wall ? current.image : nimages ? "Choose picture" : "24-bit BMP files in ~/Pictures",
	                     choice, .items=images, .count=nimages};
	c[n++] = (UiControl){NEXT, UI_BUTTON, rect_make(16,169,114,23), "Next Picture"};
	c[n++] = (UiControl){RESET, UI_BUTTON, rect_make(16,216,114,23), "Restore Default"};
	if (have_ridge)
		c[n++] = (UiControl){BLUE_RIDGE, UI_BUTTON, rect_make(136,216,90,23), RIDGE};
	c[n++] = (UiControl){CANCEL, UI_BUTTON, rect_make(232,216,72,23), "Cancel"};
	c[n++] = (UiControl){SAVE, UI_BUTTON, rect_make(316,216,74,23), "Save", .flags=UI_DEFAULT};
	return n;
}

static void draw_panel(void)
{
	Surface *s = &panel->s;
	Rect all = rect_make(0, 0, W, H);
	gfx_fill(s, all, C_WHITE);
	gfx_text(s, 16, 20, "Pattern", C_BLACK, 1);
	gfx_text(s, 250, 20, "Preview", C_BLACK, 1);
	for (int j = 0; j < N; j++) {
		Rect b = rect_make(16 + j % 6 * 36, 30 + j / 6 * 36, 30, 30);
		tile(s, b, j, current.color);
		gfx_frame(s, b, C_BLACK);
		if (!wall && current.pattern == j)
			gfx_frame(s, rect_inset(b, -2), C_BLACK);
	}
	gfx_text(s, 16, 119, "Colors", C_BLACK, 1);
	for (int j = 0; j < (gfx_screen_bits == 1 ? 2 : COLORS); j++) {
		int col = gfx_screen_bits == 1 ? j + 1 : j;
		Rect b = rect_make(16 + j * 27, 127, 22, 22);
		tile(s, b, 0, col);
		gfx_frame(s, b, C_BLACK);
		if (!wall && current.color == col)
			gfx_frame(s, rect_inset(b, -2), C_BLACK);
	}
	Rect box = rect_make(250, 30, 140, 106);
	gfx_frame(s, rect_inset(box, -2), C_BLACK);
	if (wall) {
		for (int y = 0; y < 106; y++)
			for (int x = 0; x < 140; x++)
				s->pix[(30 + y) * s->stride + 250 + x] =
				    wall[(y * (conn->screen_h - conn->menubar_h) / 106) * conn->screen_w +
					 x * conn->screen_w / 140];
	} else
		tile(s, box, current.pattern, current.color);
	gfx_fill(s, rect_make(250, 30, 140, 6), C_WHITE);
	gfx_hline(s, 250, 390, 36, C_BLACK);
	gfx_frame(s, rect_make(374, 42, 11, 8), C_BLACK);
	gfx_fill(s, rect_make(375, 43, 9, 6), C_GRAY1);
	gfx_hline(s, 16, W - 16, 160, C_GRAY3);
	if (error)
		gfx_text(s, 16, 207, error, C_RED, 0);
	UiControl c[6];
	int n = controls(c);
	ui_draw(s, &ui, c, n);
	desk_damage(panel, all);
}

static void next_image(void)
{
	DIR *d = opendir(pictures);
	char first[256] = {0}, next[256] = {0};
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			const char *name = e->d_name;
			if (!picture_name(name))
				continue;
			if (!*first || strcmp(name, first) < 0)
				strcpy(first, name);
			if (strcmp(name, current.image) > 0 && (!*next || strcmp(name, next) < 0))
				strcpy(next, name);
		}
		closedir(d);
	}
	if (!*first) {
		error = "Add a 24-bit BMP file to Pictures first.";
		return;
	}
	strcpy(current.image, *next ? next : first);
	free(wall);
	wall = bitmap(current.image);
	if (!wall)
		error = "Cannot read picture. Use a 24-bit BMP up to 4096 x 4096.";
}

static void send_request(int type)
{
	struct desk_hdr hdr = {type, sizeof hdr, panel->id};
	send(conn->fd, &hdr, sizeof hdr, MSG_NOSIGNAL);
}

int patterns_event(const struct desk_event *e)
{
	if (e->kind == DESK_EV_MENU && e->code == F_PATTERNS) {
		if (panel) {
			send_request(DESK_SELECT);
			return PATTERNS_HANDLED;
		}
		panel =
		    desk_window(conn, W, H, (conn->screen_w - W) / 2, conn->screen_h < 365 ? 40 : 64, "Desktop Patterns", 0);
		if (panel) {
			ui = (UiState){0};
			catalog();
			saved = current;
			error = NULL;
			draw_panel();
		}
		return PATTERNS_HANDLED;
	}
	if (!panel || e->h.win != panel->id)
		return 0;
	UiControl c[6];
	int n = controls(c);
	UiState before = ui;
	int hit = ui_event(&ui, c, n, rect_make(0,0,W,H), e);
	if (hit < 0 && ui.popup && ui.popup == before.popup) {
		Rect dirty = ui_update_popup(&panel->s, &before, &ui, c, n);
		if (!rect_empty(dirty)) desk_damage(panel, dirty);
		return PATTERNS_HANDLED;
	}
	int cancel = e->kind == DESK_EV_CLOSE || hit == CANCEL, apply = hit == SAVE;
	if (hit < 0 && !cancel) {
		draw_panel();
		return PATTERNS_HANDLED;
	}
	if (!hit && e->kind == DESK_EV_KEY && e->value) {
		cancel = e->code == 1 || e->ch == 27 || ((e->mods & DESK_MOD_META) && e->ch == 'w');
		if (!cancel) return PATTERNS_HANDLED;
	} else if (!cancel && !apply) {
		error = NULL;
		if (hit == NEXT) next_image();
		else if (hit == RESET) current = default_pattern();
		else if (hit == PICTURE || hit == BLUE_RIDGE) {
			strcpy(current.image, hit == PICTURE ? images[ui.value] : RIDGE);
			free(wall);
			wall = bitmap(current.image);
			if (!wall) error = "Cannot read picture. Choose a 24-bit BMP.";
		} else if (e->kind == DESK_EV_MOUSE_DOWN && !e->code) {
			int x = e->x, y = e->y;
			if (rect_contains(rect_make(16,30,216,72), x, y))
				current.pattern = (x-16)/36 + (y-30)/36*6;
			else if (rect_contains(rect_make(16,127,gfx_screen_bits == 1 ? 54 : 216,22), x, y))
				current.color = (x-16)/27 + (gfx_screen_bits == 1);
			else return PATTERNS_HANDLED;
			ui.focus = 0;
			current.image[0] = 0;
		} else return PATTERNS_HANDLED;
		if (!*current.image) {
			free(wall);
			wall = NULL;
		}
	}
	if (apply && *current.image && !wall) {
		error = "Choose a valid picture or pattern.";
		apply = 0;
	}
	if (apply && save()) {
		error = "Could not save your desktop preferences.";
		apply = 0;
	}
	if (cancel || apply) {
		if (cancel) {
			current = saved;
			free(wall);
			wall = *saved.image ? bitmap(saved.image) : NULL;
		}
		for (int i = have_ridge; i < nimages; i++) free((void *)images[i]);
		nimages = 0;
		send_request(DESK_DESTROY);
		munmap(panel->s.pix, panel->size);
		free(panel);
		panel = NULL;
	} else
		draw_panel();
	return PATTERNS_CHANGED;
}

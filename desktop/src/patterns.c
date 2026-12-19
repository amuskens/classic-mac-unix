/* Finder owns both the panel and the wallpaper. No file paths or pixels
 * cross the privilege boundary to the desktop server. */
#define _GNU_SOURCE
#include "patterns.h"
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

static void button(int x, int y, int w, const char *name)
{
	gfx_button(&panel->s, rect_make(x, y, w, 23), name, 0);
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
	button(16, 169, 114, "Next Picture");
	gfx_set_clip(s, rect_make(140, 167, 251, 26));
	gfx_text(s, 140, 185, wall ? current.image : "24-bit BMP files in ~/Pictures", C_BLACK, 0);
	gfx_set_clip(s, all);
	if (error)
		gfx_text(s, 16, 207, error, C_RED, 0);
	button(16, 216, 114, "Restore Default");
	if (ridge_path() && !access(ridge_path(), R_OK)) button(136, 216, 90, RIDGE);
	button(232, 216, 72, "Cancel");
	gfx_button(s, rect_make(316, 216, 74, 23), "Save", BUTTON_DEFAULT);
	desk_damage(panel, all);
}

static void next_image(void)
{
	DIR *d = opendir(pictures);
	char first[256] = {0}, next[256] = {0};
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			const char *name = e->d_name, *ext = strrchr(name, '.');
			if (*name == '.' || !ext || strcasecmp(ext, ".bmp") || !find_name_ok(name))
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
			return 1;
		}
		panel =
		    desk_window(conn, W, H, (conn->screen_w - W) / 2, 64, "Desktop Patterns", DESK_WF_FINDER);
		if (panel) {
			saved = current;
			error = NULL;
			draw_panel();
		}
		return 1;
	}
	if (!panel || e->h.win != panel->id)
		return 0;
	int cancel = e->kind == DESK_EV_CLOSE, apply = 0;
	if (e->kind == DESK_EV_KEY && e->value) {
		cancel = e->code == 1 || e->ch == 27 || ((e->mods & DESK_MOD_META) && e->ch == 'w');
		apply = e->ch == '\n' || e->ch == '\r';
	} else if (e->kind == DESK_EV_MOUSE_DOWN) {
		int x = e->x, y = e->y;
		error = NULL;
		if (rect_contains(rect_make(16, 30, 216, 72), x, y)) {
			current.pattern = (x - 16) / 36 + (y - 30) / 36 * 6;
			current.image[0] = 0;
		} else if (rect_contains(rect_make(16, 127, gfx_screen_bits == 1 ? 54 : 216, 22), x, y)) {
			current.color = (x - 16) / 27 + (gfx_screen_bits == 1);
			current.image[0] = 0;
		} else if (rect_contains(rect_make(16, 169, 114, 23), x, y))
			next_image();
		else if (rect_contains(rect_make(16, 216, 114, 23), x, y))
			current = default_pattern();
		else if (rect_contains(rect_make(136, 216, 90, 23), x, y)) {
			uint8_t *pic = ridge();
			if (pic) {
				free(wall);
				wall = pic;
				strcpy(current.image, RIDGE);
			}
		} else if (rect_contains(rect_make(232, 216, 72, 23), x, y))
			cancel = 1;
		else if (rect_contains(rect_make(316, 216, 74, 23), x, y))
			apply = 1;
		if (!*current.image) {
			free(wall);
			wall = NULL;
		}
	} else if (!cancel)
		return 0;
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
		send_request(DESK_DESTROY);
		munmap(panel->s.pix, panel->size);
		free(panel);
		panel = NULL;
	} else
		draw_panel();
	return 1;
}

/*
 * preview_app.c - the Preview application: one window for one file.
 *
 *   deskpreview [-T TYPE] FILE     TYPE: the file's four-byte Mac type
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "deskc.h"
#include "finder.h"
#include "preview.h"
#include "wm.h"

/* A quarter of what is free, so that a Mac started next still fits. */
static long memory_budget(void)
{
	long kb = 0;
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	if (f) {
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "MemAvailable: %ld", &kb) == 1) break;
		fclose(f);
	}
	long bytes = kb ? kb * 256 : 2L << 20;
	return bytes < (512L << 10) ? 512L << 10 : bytes > (8L << 20) ? 8L << 20 : bytes;
}

int desk_preview_main(int argc, char **argv)
{
	const char *type = NULL;
	int opt;
	while ((opt = getopt(argc, argv, "T:")) != -1)
		if (opt == 'T' && strlen(optarg) == 4) type = optarg;
		else if (opt != 'T') optind = argc;
	if (optind >= argc) {
		fprintf(stderr, "usage: deskpreview [-T type] file\n");
		return 2;
	}
	const char *path = argv[optind], *leaf = strrchr(path, '/');
	leaf = leaf ? leaf + 1 : path;
	signal(SIGUSR1, SIG_IGN);
	size_t size = 0;
	const uint8_t *data = preview_map(path, &size);
	static Preview p;
	pv_init(&p, data, size, leaf, type, memory_budget());
	pv_probe(&p);
	DeskConn c;
	if (desk_connect(&c, "Preview") < 0) return 1;
	palette_init();
	int w, h;
	pv_best_size(&p, c.screen_w - 16, c.screen_h - c.menubar_h - TITLE_H - 50, &w, &h);
	char title[DESK_TITLE_LEN];
	snprintf(title, sizeof title, "%s", leaf);
	DeskWin *win = desk_window(&c, w, h, -1, -1, title, DESK_WF_ZOOM | DESK_WF_GROW);
	if (!win) return 1;
	Surface *s = &win->s;
	pv_resize(&p, w, h);
	unsigned edit = 0;
	desk_edit(win, 0);
	int reload = p.kind != PV_NONE && !p.message[0];
	for (;;) {
		if (reload) {
			/* A large picture takes a 68030 seconds: say so first. */
			pv_free(&p);
			if (p.kind == PV_PDF && p.pages > 1) snprintf(p.message, sizeof p.message, "Drawing page %d...", p.page + 1);
			else snprintf(p.message, sizeof p.message, "Opening \"%.100s\"...", leaf);
			pv_draw(&p, s);
			desk_damage(win, rect_make(0, 0, p.w, p.h));
			pv_load(&p);
			pv_resize(&p, p.w, p.h);
			reload = 0;
		}
		pv_draw(&p, s);
		desk_damage(win, rect_make(0, 0, p.w, p.h));
		for (;;) {
			struct desk_event ev;
			/* The Edit menu follows the selection. */
			if (pv_edit(&p) != edit) desk_edit(win, edit = pv_edit(&p));
			int e = desk_next_event(&c, &ev, -1);
			if (e < 0 || (e > 0 && ev.kind == DESK_EV_CLOSE)) return 0;
			if (ev.kind == DESK_EV_RESIZE) {
				surface_init(s, s->pix, ev.x, ev.y, s->stride);
				pv_resize(&p, ev.x, ev.y);
				reload |= pv_stale(&p);
				break;
			}
			if (ev.kind == DESK_EV_APPEARANCE) {
				/* The font may have changed, and the lines with it. */
				pv_resize(&p, p.w, p.h);
				break;
			}
			if (ev.kind == DESK_EV_MENU) {
				if (ev.code == F_ALL) {
					pv_select_all(&p);
					break;
				}
				size_t n;
				char *text = ev.code == F_COPY ? pv_copy(&p, &n) : NULL;
				if (text) desk_copy_mac(win, text, n);
				free(text);
				continue;
			}
			Rect damage;
			int flags = pv_event(&p, s, &ev, &damage);
			/* A PDF page is drawn again for each zoom. */
			if (flags & PV_RELOAD || pv_stale(&p)) reload = 1;
			if (!(flags & PV_REDRAW)) continue;
			if (rect_empty(damage) || reload) break;
			desk_damage(win, damage);
		}
	}
}

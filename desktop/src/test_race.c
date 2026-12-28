/* Host test: a client thread keeps rewriting one row of a polled window
 * (as the Mac does with its shared buffer) while the window manager polls
 * it. poll_row's scans used to be unbounded after row_equal() said "differs";
 * a row that changed back in between sent memcpy a negative length and
 * crashed the server (desktop review, round 3). Based on the reviewer's
 * harness. Passes if it finishes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/time.h>
#include "wm.h"
static Surface scr;
void plat_event(Win *w, struct desk_event *ev) { (void)w; (void)ev; }
void plat_command(int cmd) { (void)cmd; }
int plat_apps(char names[][32], int max) { (void)names; (void)max; return 0; }
int plat_app_pid(const Win *w) { (void)w; return 0; }
int plat_force_quit(const Win *w) { (void)w; return -1; }
const uint8_t *plat_paste_text(size_t *n) { *n = 0; return NULL; }
void plat_panel_open(const char *name) {}
int settings_directory(void) { return -1; }
int plat_startup_palette(const uint8_t (*rgb)[3]) { return 0; }
void plat_present(Rect r) { (void)r; }
int plat_direct_capable(const Win *w) { (void)w; return 0; }
int plat_direct_offer(Win *w) { (void)w; return -1; }
void plat_direct_revoke(Win *w) { (void)w; }
void plat_energy(int level) { (void)level; }
int plat_mouse_pending(void) { return 0; }
uint32_t plat_now_us(void) { struct timeval tv; gettimeofday(&tv, NULL); return tv.tv_sec * 1000000u + tv.tv_usec; }
uint32_t plat_now_ms(void) { return plat_now_us()/1000; }
int plat_pid_alive(uint32_t pid) { return 1; }
static volatile uint8_t *row;
static int rowlen;
static volatile int stop;
static void *flipper(void *a)
{
	(void)a;
	while (!stop) {
		for (int i = 0; i < rowlen; i++) row[i] = 0x11;
		for (int i = 0; i < rowlen; i++) row[i] = 0;
	}
	return NULL;
}
int main(int argc, char **argv)
{
	long polls = argc > 1 ? atol(argv[1]) : 2000000;
	int W = 800, H = 600, MW = 512, MH = 384;
	surface_init(&scr, calloc(W, H), W, H, W);
	palette_init();
	wm_init(&scr);
	uint8_t *buf = calloc(MW, MH + 8);
	Win *mac = wm_create(MW, MH, 100, 100, "Mac", DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE, buf, MW, NULL, WK_CLIENT);
	row = buf;
	rowlen = MW;	/* row 0 of the window */
	pthread_t th;
	pthread_create(&th, NULL, flipper, NULL);
	uint32_t t = 10000;
	for (long i = 0; i < polls; i++) {
		mac->next_poll = t;
		mac->polls = 0;		/* phase 0: row 0 is sampled every poll */
		wm_tick(t);
	}
	stop = 1;
	pthread_join(th, NULL);
	printf("test_race: %ld polls while a thread rewrote row 0, %u rows copied: ok\n", polls, mac->poll_rows);
	return 0;
}

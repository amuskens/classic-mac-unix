/* Exercise the desktop mixer with two clients and a local stand-in for QEMU. */
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "wm.h"

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#define SOCK_NONBLOCK 0
#endif
#define MAX_CLIENTS 2
typedef struct Client {
	pid_t pid;
	struct desk_pcm pcm[3];
	unsigned queued, next;
} Client;
static Client *clients[MAX_CLIENTS];
static Win front;
static Surface screen;
static int damages;
static Rect last_damage;
Win *wm_front(void) { return &front; }
void wm_damage(Win *w, Rect r)
{
	assert(w == &front);
	last_damage = r;
	damages++;
}
void wm_select(Win *w) {}
Win *wm_create(int w, int h, int x, int y, const char *title, int flags,
	       uint8_t *buf, int stride, Client *cl, int kind) { return NULL; }
static uint32_t now_ms(void) { return 1000; }
static int send_msg(Client *c, void *msg, int len, int fd) { return len; }
#include "desk_audio.h"

static void check_input(Client *c, int expected)
{
	struct desk_pcm p = {.capture = 1};
	sound_packet(c, &p);
	assert(p.frames == DESK_FRAMES);
	for (int i = 0; i < p.frames; i++) assert(p.samples[i] == expected);
}

static void check_damage(Rect expected)
{
	static uint8_t before[SOUND_W * SOUND_H];
	assert(damages == 1 && !memcmp(&last_damage, &expected, sizeof expected));
	memcpy(before, front.buf, sizeof before);
	sound_draw(1);
	assert(!memcmp(before, front.buf, sizeof before));
	damages = 0;
}

static void check_panel(void)
{
	static uint8_t panel[SOUND_W * SOUND_H];
	palette_init();
	sound_ui = (UiState){0};
	sound.panel = &front;
	front.buf = panel;
	sound.input_peak = sound.output_peak = 0;
	sound_draw(1);
	Rect all = rect_make(0, 0, SOUND_W, SOUND_H);
	check_damage(all);
	for (int i = 0; i < 50; i++) sound_tick(2000 + i * 100);
	assert(!damages);
	sound.output_peak = 128;
	sound_draw(0);
	check_damage(rect_make(268, 40, 106, 11));
	sound.output_peak = 111;
	sound_draw(0);
	assert(!damages); /* Still twelve bars. */
	sound.output_peak = 110;
	sound_draw(0);
	check_damage(rect_make(367, 40, 7, 11));
	sound.input_peak = 1;
	sound_draw(0);
	check_damage(rect_make(268, 147, 7, 11));
	sound.input_peak = 0;
	sound_draw(0);
	check_damage(rect_make(268, 147, 7, 11));

	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_DOWN, .x=100, .y=45});
	check_damage(rect_make(96, 37, 154, 17));
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_MOVE, .x=245, .y=45});
	check_damage(rect_make(96, 37, 154, 17));
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_UP, .x=245, .y=45});
	assert(!damages && !sound.drag && sound.volume == 100);
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_DOWN, .x=100, .y=152});
	check_damage(rect_make(96, 144, 154, 17));
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_UP, .x=245, .y=152, .value=DESK_CANCEL});
	assert(!damages && !sound.drag && sound.gain == 0);

	sound.ready = 1;
	sound.input = INPUT_MIC;
	sound_draw(0);
	check_damage(all);
	sound.permission = -1;
	sound_draw(0);
	check_damage(all);
	sound_disconnect(7000);
	sound_draw(0);
	check_damage(all);
	sound_event(&(struct desk_event){.kind=DESK_EV_CLOSE});
	assert(!sound.panel);
	puts("PASS: idle Sound panel, meter and slider damage, device and permission redraw");
}

static void check_silence(int fd, uint8_t *block, int kind)
{
	assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET);
	assert(block[0] == kind);
	for (int i = 1; i < PACKET; i++) assert(block[i] == 128);
}

int main(void)
{
	int fd[2];
	Client a = {.pid = 1}, b = {.pid = 2};
	clients[0] = &a;
	clients[1] = &b;
	(void)sound_init;
	(void)sound_open;
	assert(!sound_timeout(now_ms(), 50));
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
	sound.fd = fd[0];
	sound.ready = 1;
	sound.volume = 100;
	struct desk_pcm left = {.frames = 3, .samples = {198, 0, 255}};
	struct desk_pcm right = {.frames = 3, .samples = {100, 0, 255}};
	sound_packet(&a, &left);
	sound_packet(&b, &right);
	sound_tick(now_ms());
	uint8_t block[PACKET];
	assert(recv(fd[1], block, PACKET, MSG_DONTWAIT) == PACKET);
	assert(block[0] == 'P' && block[1] == 170 && !block[2] && block[3] == 255);
	for (int i = 4; i < PACKET; i++) assert(block[i] == 128);

	front.cl = &a;
	sound_event(&(struct desk_event){.kind = DESK_EV_MOUSE_DOWN, .x = 140, .y = 127});
	assert(sound.input == INPUT_OFF);
	sound_event(&(struct desk_event){.kind = DESK_EV_MOUSE_UP, .x = 140, .y = 127});
	assert(sound.input == INPUT_MIC);
	check_input(&a, 128);
	assert(!sound.owner);
	sound.next = 0;
	sound_tick(now_ms());
	check_silence(fd[1], block, 'A');
	sound.permission = 1;
	check_input(&a, 128);
	assert(sound.owner == a.pid);
	sound.next = 0;
	sound_tick(now_ms());
	check_silence(fd[1], block, 'M');
	memset(sound.mic, 177, sizeof sound.mic);
	sound.count = 2;
	check_input(&b, 128);
	front.shaded = 1;
	check_input(&a, 128);
	front.shaded = 0;
	check_input(&a, 177);
	assert(sound.count == 1);
	sound.gain = 200;
	check_input(&a, 226);
	assert(!sound.count);
	sound.count = 1;
	sound.gain = 100;
	front.cl = &b;
	check_input(&b, 128);
	assert(!sound.count && sound.owner == b.pid);
	sound_disconnect(now_ms());
	assert(!sound.owner && !sound.permission && sound.input == INPUT_OFF);
	close(fd[1]);

	assert(pipe(fd) == 0);
	quadra_pcm = fd[1];
	sound.next = 0;
	sound_packet(&a, &left);
	sound_tick(now_ms());
	assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	assert(block[0] == 198 && block[1] == 0 && block[2] == 255);
	sound.next = 0;
	sound.test = 1;
	sound_tick(now_ms());
	assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	assert(block[0] != 128);
	sound.next = 0;
	sound.test = sound.mute = 1;
	sound_tick(now_ms());
	assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	for (int i = 0; i < DESK_FRAMES; i++) assert(block[i] == 128);
	close(fd[0]);
	close(fd[1]);
	quadra_pcm = -1;
	check_panel();
	puts("PASS: audio mixing, clipping, consent and foreground capture");
	return 0;
}

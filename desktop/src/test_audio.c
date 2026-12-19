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
Win *wm_front(void) { return &front; }
void wm_damage(Win *w, Rect r) {}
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
	sound.permission = 1;
	check_input(&a, 128);
	assert(sound.owner == a.pid);
	memset(sound.mic, 177, sizeof sound.mic);
	sound.count = 2;
	check_input(&b, 128);
	front.shaded = 1;
	check_input(&a, 128);
	front.shaded = 0;
	check_input(&a, 177);
	assert(sound.count == 1);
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
	puts("PASS: audio mixing, clipping, consent and foreground capture");
	return 0;
}

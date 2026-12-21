/*
 * fakeprintd.c - a stand-in for the print service macprintd, for testing
 * the PDF Printer's path (docs/pdf-printer.md) before macprintd exists:
 * listens on the socket of docs/printing-spec.md 3.1 and stores what it
 * receives. Not installed anywhere; tools/pdfprinter/qemu-test.py copies it
 * into the guest.
 *
 *   fakeprintd [-s SOCKET] [-d DIR]     (defaults /run/macprint/socket, /tmp/fakeprint)
 *
 * Per job DIR/job-N/: job.txt (the JOB fields and the client's uid),
 * page-K.pict (each PICT, reassembled from its continuation packets, with
 * a 512-byte zero header so it opens as a PICT file). Logs one line per
 * packet to stdout. Answers END with "OK  " and the job number. Several
 * clients, one at a time per job; jobs one after another per connection.
 *
 * Build for the guest: m68k-linux-gnu-gcc -static -Os -o fakeprintd fakeprintd.c
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "../../macbox/macprint_client.h"

#define MAXC 8

struct client {
	int fd;
	uid_t uid;
	int job;				/* 0: none */
	int pages;
	unsigned char *page;
	uint32_t page_len, page_cap;
};

static const char *dir = "/tmp/fakeprint";
static int jobs;

static void save_page(struct client *c)
{
	char path[256];
	FILE *f;
	static const unsigned char zero[512];
	if (!c->page_len) return;
	c->pages++;
	snprintf(path, sizeof path, "%s/job-%d/page-%d.pict", dir, c->job, c->pages);
	f = fopen(path, "wb");
	if (f) {
		fwrite(zero, 1, sizeof zero, f);
		fwrite(c->page, 1, c->page_len, f);
		fclose(f);
	}
	printf("fakeprintd: job %d page %d: %u bytes -> %s\n", c->job, c->pages, (unsigned)c->page_len, path);
	c->page_len = 0;
}

static void reply(struct client *c, const char *type, const void *body, uint32_t len)
{
	uint8_t hdr[MP_HDR];
	mp_header(hdr, type, len, 0);
	mp_send(c->fd, hdr, body, len);
}

static void packet(struct client *c, const uint8_t *p, ssize_t n)
{
	uint32_t len, body;
	if (n < (ssize_t)MP_HDR) { printf("fakeprintd: short packet (%zd)\n", n); return; }
	len = mp_get32(p + 4);
	body = len & ~MP_CONT;
	if (body != (uint32_t)n - MP_HDR) {
		printf("fakeprintd: BAD length %u for %zd bytes\n", (unsigned)body, n);
		return;
	}
	if (!memcmp(p, "JOB ", 4)) {
		char path[256];
		FILE *f;
		const uint8_t *b = p + MP_HDR;
		if (c->job) printf("fakeprintd: JOB while job %d is open (abandoned)\n", c->job);
		if (body != MP_JOB_BODY) { printf("fakeprintd: BAD JOB body %u\n", (unsigned)body); return; }
		c->job = ++jobs;
		c->pages = 0;
		c->page_len = 0;
		snprintf(path, sizeof path, "%s/job-%d", dir, c->job);
		mkdir(path, 0755);
		snprintf(path, sizeof path, "%s/job-%d/job.txt", dir, c->job);
		f = fopen(path, "w");
		if (f) {
			fprintf(f, "uid %u\nkind %u\npages_hint %u\npage %d x %d\nname %.64s\napp %.32s\nprinter %.32s\n",
			        (unsigned)c->uid, (unsigned)mp_get32(b), (unsigned)mp_get32(b + 4),
			        (int)mp_get32(b + 8), (int)mp_get32(b + 12), b + 16, b + 80, b + 112);
			fclose(f);
		}
		printf("fakeprintd: JOB %d uid %u kind %u pages %u page %d x %d name \"%.64s\" app \"%.32s\" printer \"%.32s\"\n",
		       c->job, (unsigned)c->uid, (unsigned)mp_get32(b), (unsigned)mp_get32(b + 4),
		       (int)mp_get32(b + 8), (int)mp_get32(b + 12), b + 16, b + 80, b + 112);
	} else if (!memcmp(p, "PAGE", 4)) {
		if (!c->job) { printf("fakeprintd: PAGE without JOB\n"); return; }
		if (!(len & MP_CONT)) save_page(c);
		if (c->page_len + body > c->page_cap) {
			c->page_cap = (c->page_len + body) * 2;
			c->page = realloc(c->page, c->page_cap);
		}
		memcpy(c->page + c->page_len, p + MP_HDR, body);
		c->page_len += body;
		printf("fakeprintd: PAGE%s %u bytes\n", len & MP_CONT ? " (continued)" : "", (unsigned)body);
	} else if (!memcmp(p, "END ", 4)) {
		uint32_t id = c->job;
		save_page(c);
		printf("fakeprintd: END job %d, %d pages\n", c->job, c->pages);
		if (c->job) reply(c, "OK  ", &id, 4);
		else reply(c, "ERR ", "no job", 6);
		c->job = 0;
	} else if (!memcmp(p, "ABRT", 4)) {
		printf("fakeprintd: ABRT job %d\n", c->job);
		c->job = 0;
		c->page_len = 0;
	} else
		printf("fakeprintd: unknown packet %.4s\n", p);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	const char *path = "/run/macprint/socket";
	struct sockaddr_un sa;
	struct client cl[MAXC];
	static uint8_t buf[MP_MAX_PACKET + 64];
	int lfd, i, opt;
	while ((opt = getopt(argc, argv, "s:d:")) != -1) {
		if (opt == 's') path = optarg;
		else if (opt == 'd') dir = optarg;
		else { fprintf(stderr, "usage: fakeprintd [-s SOCKET] [-d DIR]\n"); return 64; }
	}
	signal(SIGPIPE, SIG_IGN);
	mkdir(dir, 0755);
	{
		char d[sizeof sa.sun_path];
		char *s;
		snprintf(d, sizeof d, "%s", path);
		if ((s = strrchr(d, '/')) && s != d) { *s = 0; mkdir(d, 0755); }
	}
	unlink(path);
	lfd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
	if (lfd < 0 || bind(lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(lfd, 4) < 0) {
		perror(path);
		return 1;
	}
	chmod(path, 0666);
	printf("fakeprintd: listening on %s, storing in %s\n", path, dir);
	fflush(stdout);
	for (i = 0; i < MAXC; i++) { cl[i].fd = -1; cl[i].page = NULL; cl[i].page_cap = 0; }
	for (;;) {
		struct pollfd pf[MAXC + 1];
		int map[MAXC + 1], n = 0;
		pf[n].fd = lfd; pf[n].events = POLLIN; map[n++] = -1;
		for (i = 0; i < MAXC; i++)
			if (cl[i].fd >= 0) { pf[n].fd = cl[i].fd; pf[n].events = POLLIN; map[n++] = i; }
		if (poll(pf, n, -1) < 0) { if (errno == EINTR) continue; perror("poll"); return 1; }
		for (int k = 0; k < n; k++) {
			if (!pf[k].revents) continue;
			if (map[k] < 0) {
				int fd = accept(lfd, NULL, NULL);
				struct ucred cr;
				socklen_t cl_len = sizeof cr;
				if (fd < 0) continue;
				for (i = 0; i < MAXC && cl[i].fd >= 0; i++) ;
				if (i == MAXC) { close(fd); continue; }
				memset(&cr, 0, sizeof cr);
				getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl_len);
				cl[i].fd = fd;
				cl[i].uid = cr.uid;
				cl[i].job = 0;
				cl[i].page_len = 0;
				printf("fakeprintd: client %d connected, pid %d uid %u\n", i, (int)cr.pid, (unsigned)cr.uid);
				fflush(stdout);
				continue;
			}
			struct client *c = &cl[map[k]];
			ssize_t r = recv(c->fd, buf, sizeof buf, 0);
			if (r <= 0) {
				printf("fakeprintd: client %d closed%s\n", map[k], c->job ? " (job open: abandoned)" : "");
				fflush(stdout);
				close(c->fd);
				c->fd = -1;
				continue;
			}
			packet(c, buf, r);
		}
	}
}

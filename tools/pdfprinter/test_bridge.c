/*
 * test_bridge.c - host test of the PDF Printer bridge's packets
 * (macbox/macprint_client.h, docs/pdf-printer.md).
 *
 *   cc -Wall -O1 -o out/pdfprinter/test_bridge tools/pdfprinter/test_bridge.c
 *
 * Packet building and reply parsing run everywhere. On Linux it also sends
 * a whole job over a SOCK_SEQPACKET socket pair to a fake service thread
 * and checks every packet it receives (macOS has no seqpacket Unix sockets).
 */
#include <stdio.h>
#include <stdlib.h>
#include "../../macbox/macprint_client.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void test_job(void)
{
	uint8_t p[MP_HDR + MP_JOB_BODY];
	/* a long UTF-8 name: 30 x "é" (2 bytes each) = 60 bytes, then "ü" crosses byte 63 */
	char name[200] = "";
	for (int i = 0; i < 31; i++) strcat(name, "\xc3\xa9");
	strcat(name, "\xc3\xbc");
	size_t n = mp_build_job(p, MP_KIND_PICT, 3, 612, 792, name, "SimpleText", "");
	CHECK(n == 152);
	CHECK(!memcmp(p, "JOB ", 4));
	CHECK(mp_get32(p + 4) == 144);
	CHECK(mp_get32(p + 8) == 1);
	CHECK(mp_get32(p + 12) == 3);
	CHECK((int32_t)mp_get32(p + 16) == 612);
	CHECK((int32_t)mp_get32(p + 20) == 792);
	/* name cut at a character boundary: 62 bytes (31 characters), NUL-padded */
	CHECK(strlen((char *)p + 24) == 62);
	CHECK(p[24 + 63] == 0);
	CHECK(!strcmp((char *)p + 24 + 64, "SimpleText"));
	CHECK(p[24 + 96] == 0);
	/* an exact fit: 63 ASCII bytes stay */
	char fit[64];
	memset(fit, 'a', 63);
	fit[63] = 0;
	mp_build_job(p, 1, 0, 595, 842, fit, NULL, "PDF");
	CHECK(strlen((char *)p + 24) == 63);
	CHECK(p[24 + 64] == 0);
	CHECK(!strcmp((char *)p + 24 + 96, "PDF"));
}

static void test_reply(void)
{
	uint8_t b[64];
	uint32_t id = 0;
	char msg[16];
	mp_header(b, "OK  ", 4, 0);
	mp_put32(b + 8, 77);
	CHECK(mp_parse_reply(b, 12, &id, msg, sizeof msg) == 1 && id == 77);
	CHECK(mp_parse_reply(b, 11, &id, msg, sizeof msg) == -1);		/* shorter than its length */
	mp_header(b, "OK  ", 2, 0);
	CHECK(mp_parse_reply(b, 10, &id, msg, sizeof msg) == -1);		/* no id */
	mp_header(b, "ERR ", 25, 0);
	memcpy(b + 8, "Disk full\nin the folder.", 25);
	CHECK(mp_parse_reply(b, 33, &id, msg, sizeof msg) == 0);
	CHECK(!strcmp(msg, "Disk full in th"));		/* cut, control characters gone */
	mp_header(b, "ERR ", 400, 0);					/* longer than what arrived */
	CHECK(mp_parse_reply(b, 33, &id, msg, sizeof msg) == 0);
	mp_header(b, "PAGE", 0, 1);
	CHECK(mp_parse_reply(b, 8, &id, msg, sizeof msg) == -1);
	mp_header(b, "WHAT", 0, 0);
	CHECK(mp_parse_reply(b, 8, &id, msg, sizeof msg) == -1);
	CHECK(mp_parse_reply(b, 4, &id, msg, sizeof msg) == -1);
	CHECK(mp_page_packets(0) == 1);
	CHECK(mp_page_packets(MP_PAGE_CHUNK) == 1);
	CHECK(mp_page_packets(MP_PAGE_CHUNK + 1) == 2);
	CHECK(mp_page_packets(200000) == 4);
	CHECK(MP_HDR + MP_PAGE_CHUNK <= MP_MAX_PACKET);
}

#ifdef __linux__
#include <pthread.h>
#include <unistd.h>

static int srv_fd;
static uint8_t *srv_page;			/* the page as reassembled by the fake service */
static uint32_t srv_page_len, srv_packets, srv_conts;
static int srv_got_job, srv_got_end, srv_bad;

static void *fake_service(void *arg)
{
	static uint8_t pkt[MP_MAX_PACKET + 16];
	(void)arg;
	srv_page = malloc(1 << 20);
	for (;;) {
		ssize_t n = recv(srv_fd, pkt, sizeof pkt, 0);
		if (n <= 0) break;
		if (n < MP_HDR || n > MP_MAX_PACKET) { srv_bad++; continue; }
		uint32_t len = mp_get32(pkt + 4), body = len & ~MP_CONT;
		if (body != (uint32_t)n - MP_HDR) { srv_bad++; continue; }
		srv_packets++;
		if (!memcmp(pkt, "JOB ", 4)) srv_got_job = body == MP_JOB_BODY;
		else if (!memcmp(pkt, "PAGE", 4)) {
			if (len & MP_CONT) srv_conts++;
			else srv_page_len = 0;
			memcpy(srv_page + srv_page_len, pkt + MP_HDR, body);
			srv_page_len += body;
		} else if (!memcmp(pkt, "END ", 4)) {
			uint8_t r[12];
			srv_got_end = 1;
			mp_header(r, "OK  ", 4, 0);
			mp_put32(r + 8, 42);
			send(srv_fd, r, sizeof r, 0);
		} else if (!memcmp(pkt, "ABRT", 4)) {
			uint8_t r[8 + 10];
			mp_header(r, "ERR ", 10, 0);
			memcpy(r + 8, "aborted ok", 10);
			send(srv_fd, r, sizeof r, 0);
		} else srv_bad++;
	}
	return NULL;
}

static void test_socket(void)
{
	int sv[2];
	pthread_t t;
	uint8_t job[MP_HDR + MP_JOB_BODY];
	uint32_t len = 150000, id = 0;
	uint8_t *pict = malloc(len);
	char msg[64];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) < 0) { perror("socketpair"); failures++; return; }
	srv_fd = sv[1];
	pthread_create(&t, NULL, fake_service, NULL);
	for (uint32_t i = 0; i < len; i++) pict[i] = (uint8_t)(i * 7 + (i >> 8));
	mp_build_job(job, MP_KIND_PICT, 1, 612, 792, "Test", "test_bridge", "");
	CHECK(mp_send(sv[0], job, job + MP_HDR, MP_JOB_BODY) == 0);
	CHECK(mp_send_page(sv[0], pict, len) == 0);
	CHECK(mp_end(sv[0], 5000, &id, msg, sizeof msg) == 1 && id == 42);
	/* a second job on the same connection, with a tiny page */
	CHECK(mp_send(sv[0], job, job + MP_HDR, MP_JOB_BODY) == 0);
	CHECK(mp_send_page(sv[0], pict, 10) == 0);
	/* the fake answers ABRT with ERR: mp_end reads it as the refusal */
	CHECK(mp_send_simple(sv[0], "ABRT") == 0);
	uint8_t r[64];
	ssize_t n = recv(sv[0], r, sizeof r, 0);
	CHECK(n == 18 && mp_parse_reply(r, n, &id, msg, sizeof msg) == 0 && !strcmp(msg, "aborted ok"));
	close(sv[0]);
	pthread_join(t, NULL);
	CHECK(srv_bad == 0);
	CHECK(srv_got_job && srv_got_end);
	CHECK(srv_conts == 2);					/* 150000 bytes = 3 packets, 2 continuations */
	CHECK(srv_packets == 1 + 3 + 1 + 1 + 1 + 1);
	CHECK(srv_page_len == 10);
	CHECK(!memcmp(srv_page, pict, 10));
	/* the timeout: nobody answers END */
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0);
	CHECK(mp_end(sv[0], 200, &id, msg, sizeof msg) == -ETIMEDOUT);
	close(sv[1]);
	CHECK(mp_end(sv[0], 200, &id, msg, sizeof msg) < 0);		/* closed: EPIPE */
	close(sv[0]);
	free(pict);
}

/* the 150000-byte page is checked by a second run that keeps it */
static void test_big_page(void)
{
	int sv[2];
	pthread_t t;
	uint32_t len = 150000;
	uint8_t *pict = malloc(len);
	for (uint32_t i = 0; i < len; i++) pict[i] = (uint8_t)(i * 13 + 5);
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0);
	srv_fd = sv[1];
	srv_page_len = srv_conts = srv_packets = 0;
	pthread_create(&t, NULL, fake_service, NULL);
	CHECK(mp_send_page(sv[0], pict, len) == 0);
	close(sv[0]);
	pthread_join(t, NULL);
	CHECK(srv_page_len == len && !memcmp(srv_page, pict, len));
	CHECK(srv_conts == 2);
	free(pict);
}
#endif

int main(void)
{
	test_job();
	test_reply();
#ifdef __linux__
	test_socket();
	test_big_page();
	printf("test_bridge: packets and socket: %s\n", failures ? "FAILED" : "ok");
#else
	printf("test_bridge: packets: %s (socket part runs on Linux only)\n", failures ? "FAILED" : "ok");
#endif
	return failures != 0;
}

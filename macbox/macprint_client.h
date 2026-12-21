/*
 * macprint_client.h - the client side of the print service's socket
 * protocol (docs/printing-spec.md 3.1, docs/pdf-printer.md): packet
 * building and the sends of one job. Header-only, plain C. Used by macbox
 * (basilisk/print_macbox.cpp, the PDF Printer bridge) and by the host test
 * tools/pdfprinter/test_bridge.c, which runs it against a fake service.
 *
 * Packets: an 8-byte header, then the body.
 *   bytes 0-3  type, four ASCII characters in this order ("JOB ", "PAGE",
 *              ...). On m68k this is the same as the multi-character
 *              constant 'JOB ' as a native uint32_t.
 *   bytes 4-7  native uint32_t: the length of the body (not counting the
 *              header). Bit 31 set: this PAGE continues the previous one.
 * A packet is at most MP_MAX_PACKET bytes. A PICT larger than one packet
 * goes as several PAGE packets: the first with bit 31 clear, the rest set.
 */
#ifndef MACPRINT_CLIENT_H
#define MACPRINT_CLIENT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MP_FN static __attribute__((unused))

#define MP_HDR          8u
#define MP_MAX_PACKET   65536u          /* the spec's 64 KB */
#define MP_PAGE_CHUNK   61440u          /* body bytes per PAGE packet (60 KB) */
#define MP_CONT         0x80000000u     /* continuation flag in the length word */
#define MP_MAX_JOB      (64u << 20)     /* 64 MB per job */
#define MP_MAX_PAGES    500u

#define MP_KIND_PICT    1u
#define MP_KIND_PS      2u
#define MP_KIND_PDF     3u

/* JOB body: struct { uint32 kind; uint32 pages_hint; int32 page_w, page_h;
   char name[64]; char app[32]; char printer[32]; }, native order */
#define MP_JOB_BODY     144u
#define MP_JOB_NAME     64u
#define MP_JOB_APP      32u
#define MP_JOB_PRINTER  32u

MP_FN void mp_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
MP_FN uint32_t mp_get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* The header of a packet with BODY_LEN body bytes */
MP_FN void mp_header(uint8_t *out, const char type[4], uint32_t body_len, int cont)
{
	memcpy(out, type, 4);
	mp_put32(out + 4, body_len | (cont ? MP_CONT : 0));
}

/* Copies a NUL-terminated UTF-8 string into a fixed field of SIZE bytes,
   cut at a character boundary, always NUL-terminated, the rest zero. */
MP_FN void mp_put_name(uint8_t *field, size_t size, const char *s)
{
	size_t n = s ? strlen(s) : 0;
	memset(field, 0, size);
	if (n > size - 1) {
		n = size - 1;
		while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)	/* not inside a character */
			n--;
	}
	if (n) memcpy(field, s, n);
}

/* A whole JOB packet (MP_HDR + MP_JOB_BODY bytes) */
MP_FN size_t mp_build_job(uint8_t *out, uint32_t kind, uint32_t pages_hint, int32_t page_w, int32_t page_h,
                           const char *name, const char *app, const char *printer)
{
	uint8_t *b = out + MP_HDR;
	mp_header(out, "JOB ", MP_JOB_BODY, 0);
	mp_put32(b, kind);
	mp_put32(b + 4, pages_hint);
	mp_put32(b + 8, (uint32_t)page_w);
	mp_put32(b + 12, (uint32_t)page_h);
	mp_put_name(b + 16, MP_JOB_NAME, name);
	mp_put_name(b + 16 + MP_JOB_NAME, MP_JOB_APP, app);
	mp_put_name(b + 16 + MP_JOB_NAME + MP_JOB_APP, MP_JOB_PRINTER, printer);
	return MP_HDR + MP_JOB_BODY;
}

/* How many PAGE packets a picture of LEN bytes takes */
MP_FN uint32_t mp_page_packets(uint32_t len)
{
	return len == 0 ? 1 : (len + MP_PAGE_CHUNK - 1) / MP_PAGE_CHUNK;
}

/* The answer to END: 1 = "OK  " (*id set), 0 = "ERR " (msg set, NUL-terminated,
   cut to MSGSIZE - 1 bytes), -1 = anything else */
MP_FN int mp_parse_reply(const uint8_t *p, size_t n, uint32_t *id, char *msg, size_t msgsize)
{
	uint32_t len;
	if (msgsize) msg[0] = 0;
	if (n < MP_HDR) return -1;
	len = mp_get32(p + 4);
	if (len & MP_CONT || len < n - MP_HDR) return -1;
	if (len > n - MP_HDR) len = (uint32_t)(n - MP_HDR);	/* a long ERR cut by the receive buffer */
	if (!memcmp(p, "OK  ", 4)) {
		if (len < 4) return -1;
		*id = mp_get32(p + MP_HDR);
		return 1;
	}
	if (!memcmp(p, "ERR ", 4)) {
		size_t m = len, i;
		if (msgsize) {
			if (m > msgsize - 1) m = msgsize - 1;
			memcpy(msg, p + MP_HDR, m);
			msg[m] = 0;
			for (i = 0; i < m; i++)			/* stop at a NUL, drop control characters */
				if (!msg[i]) break;
				else if ((unsigned char)msg[i] < 0x20) msg[i] = ' ';
		}
		return 0;
	}
	return -1;
}

#ifdef __linux__
#include <errno.h>
#include <poll.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/uio.h>

/* Sends one packet (header + body from two buffers, no copy). Returns 0 or
   -errno. SOCK_SEQPACKET sends a whole record or nothing. */
MP_FN int mp_send(int fd, const uint8_t hdr[MP_HDR], const void *body, size_t len)
{
	struct iovec iov[2];
	struct msghdr m;
	ssize_t r;
	iov[0].iov_base = (void *)hdr;
	iov[0].iov_len = MP_HDR;
	iov[1].iov_base = (void *)body;
	iov[1].iov_len = len;
	memset(&m, 0, sizeof m);
	m.msg_iov = iov;
	m.msg_iovlen = len ? 2 : 1;
	do r = sendmsg(fd, &m, MSG_NOSIGNAL);
	while (r < 0 && errno == EINTR);
	if (r < 0) return -errno;
	return (size_t)r == MP_HDR + len ? 0 : -EIO;
}

/* One picture as PAGE packets (first one plain, the rest continuations) */
MP_FN int mp_send_page(int fd, const uint8_t *pict, uint32_t len)
{
	uint32_t off = 0;
	int first = 1;
	do {
		uint32_t n = len - off > MP_PAGE_CHUNK ? MP_PAGE_CHUNK : len - off;
		uint8_t hdr[MP_HDR];
		int e;
		mp_header(hdr, "PAGE", n, !first);
		if ((e = mp_send(fd, hdr, pict + off, n)) != 0)
			return e;
		off += n;
		first = 0;
	} while (off < len);
	return 0;
}

MP_FN int mp_send_simple(int fd, const char type[4])
{
	uint8_t hdr[MP_HDR];
	mp_header(hdr, type, 0, 0);
	return mp_send(fd, hdr, NULL, 0);
}

/* END, then wait up to TIMEOUT_MS for "OK  " or "ERR ". Returns 1 (OK, *id),
   0 (ERR, msg), or -errno (-ETIMEDOUT, -EPIPE when the service closed, -EPROTO) */
MP_FN int mp_end(int fd, int timeout_ms, uint32_t *id, char *msg, size_t msgsize)
{
	uint8_t buf[2048];
	struct timespec t0, t;
	int e = mp_send_simple(fd, "END ");
	if (e) return e;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		struct pollfd p;
		int left, r;
		ssize_t n;
		clock_gettime(CLOCK_MONOTONIC, &t);
		left = timeout_ms - (int)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
		if (left <= 0) return -ETIMEDOUT;
		p.fd = fd;
		p.events = POLLIN;
		r = poll(&p, 1, left);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) return -errno;
		if (r == 0) return -ETIMEDOUT;
		do n = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
		while (n < 0 && errno == EINTR);
		if (n < 0 && errno == EAGAIN) continue;
		if (n < 0) return -errno;
		if (n == 0) return -EPIPE;
		r = mp_parse_reply(buf, (size_t)n, id, msg, msgsize);
		return r < 0 ? -EPROTO : r;
	}
}
#endif /* __linux__ */

#endif

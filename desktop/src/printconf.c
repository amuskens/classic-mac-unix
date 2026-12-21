/* Printing configuration and the macprintd client protocol (printconf.h). */
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include "printconf.h"

const char *const printconf_kinds[PK_KINDS] = {"pdf", "ipp", "socket", "lpd"};

static int printable(const char *s, size_t max, const char *forbidden)
{
	size_t n = strlen(s);
	if (!n || n >= max || s[0] == ' ' || s[n-1] == ' ') return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = s[i];
		if (c < 32 || c > 126 || strchr("\"\\#", c) || strchr(forbidden, c)) return 0;
	}
	return 1;
}
int printconf_name_ok(const char *name) { return printable(name, PC_NAME, ""); }
/* NBP reserves ':' and '@' as separators and '=' and '~' as wildcards. */
int printconf_nbp_ok(const char *name) { return printable(name, PC_NBP, ":@=~"); }

/* A DNS name or an IPv4 address: letters, digits, '-' and '.'. */
static const char *host_end(const char *s)
{
	const char *p = s;
	while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
	       *p == '-' || *p == '.')
		p++;
	if (p == s || *s == '-' || *s == '.' || p[-1] == '-' || p - s > 253) return NULL;
	for (const char *q = s; q + 1 < p; q++)
		if (*q == '.' && q[1] == '.') return NULL;
	return p;
}
static const char *port_end(const char *s)
{
	if (*s != ':') return s;
	char *end;
	long port = strtol(s + 1, &end, 10);
	if (end == s + 1 || end - s > 6 || port < 1 || port > 65535 || s[1] == '0') return NULL;
	return end;
}
static int path_ok(const char *p, int need)
{
	if (*p != '/') return !need && !*p;
	if (strlen(p) < 2 && need) return 0;
	for (; *p; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
		      strchr("/._-~%", *p)))
			return 0;
	return 1;
}

int printconf_address_ok(int kind, const char *a)
{
	if (strlen(a) >= PC_ADDRESS) return 0;
	const char *p;
	switch (kind) {
	case PK_PDF:
		return !strcmp(a, "-");
	case PK_IPP:
		if (!strncmp(a, "ipp://", 6)) p = a + 6;
		else if (!strncmp(a, "ipps://", 7)) p = a + 7;
		else return 0;
		if (!(p = host_end(p)) || !(p = port_end(p))) return 0;
		return path_ok(p, 0);
	case PK_SOCKET:
		if (!(p = host_end(a)) || *p != ':' || !(p = port_end(p))) return 0;
		return !*p;
	case PK_LPD:
		if (strncmp(a, "lpd://", 6) || !(p = host_end(a + 6)) || !(p = port_end(p))) return 0;
		return path_ok(p, 1);
	}
	return 0;
}

int printconf_find(const PrintConf *c, const char *name)
{
	for (int i = 0; i < c->count; i++)
		if (!strcmp(c->printers[i].name, name)) return i;
	return -1;
}

void printconf_defaults(PrintConf *c)
{
	memset(c, 0, sizeof *c);
	strcpy(c->printers[0].name, "PDF");
	c->printers[0].kind = PK_PDF;
	strcpy(c->printers[0].address, "-");
	c->count = 1;
	strcpy(c->def, "PDF");
}

/* The next word, or a "quoted string". Returns 0 if there is none or it
 * does not fit. */
static int word(const char **s, char *out, size_t size)
{
	const char *p = *s;
	while (*p == ' ' || *p == '\t') p++;
	const char *start = p, *end;
	if (*p == '"') {
		start = ++p;
		end = strchr(p, '"');
		if (!end) return 0;
		p = end + 1;
		if (*p && *p != ' ' && *p != '\t') return 0;
	} else {
		while (*p && *p != ' ' && *p != '\t') p++;
		end = p;
	}
	size_t n = end - start;
	if (!n || n >= size) return 0;
	memcpy(out, start, n);
	out[n] = 0;
	*s = p;
	return 1;
}
static int at_end(const char *s)
{
	while (*s == ' ' || *s == '\t') s++;
	return !*s;
}

static int line(PrintConf *c, const char *s)
{
	char key[16], a[PC_ADDRESS], b[PC_ADDRESS], d[PC_ADDRESS];
	while (*s == ' ' || *s == '\t') s++;
	if (!*s || *s == '#') return 1;
	if (!word(&s, key, sizeof key)) return 0;
	if (!strcmp(key, "printer")) {
		if (!word(&s, a, sizeof a) || !word(&s, b, sizeof b) || !word(&s, d, sizeof d) || !at_end(s))
			return 0;
		int kind = 0;
		while (kind < PK_KINDS && strcmp(b, printconf_kinds[kind])) kind++;
		if (kind == PK_KINDS || !printconf_name_ok(a) || !printconf_address_ok(kind, d) ||
		    printconf_find(c, a) >= 0 || c->count == PC_PRINTERS)
			return 0;
		PrintPrinter *p = &c->printers[c->count++];
		strcpy(p->name, a);
		p->kind = kind;
		strcpy(p->address, d);
		return 1;
	}
	if (!strcmp(key, "default")) {
		if (!word(&s, a, sizeof a) || !at_end(s) || !printconf_name_ok(a) || *c->def) return 0;
		strcpy(c->def, a);
		return 1;
	}
	if (!strcmp(key, "appletalk")) {
		if (!word(&s, a, sizeof a) || !word(&s, b, sizeof b) || !at_end(s) ||
		    !printconf_nbp_ok(a) || !printconf_name_ok(b) || c->nappletalk == PC_APPLETALK)
			return 0;
		for (int i = 0; i < c->nappletalk; i++)
			if (!strcasecmp(c->appletalk[i].name, a)) return 0;
		strcpy(c->appletalk[c->nappletalk].name, a);
		strcpy(c->appletalk[c->nappletalk++].printer, b);
		return 1;
	}
	return 0;
}

int printconf_parse(PrintConf *c, const char *text)
{
	memset(c, 0, sizeof *c);
	int number = 0;
	while (text && *text) {
		const char *end = strchr(text, '\n');
		size_t n = end ? (size_t)(end - text) : strlen(text);
		char buf[512];
		number++;
		if (n >= sizeof buf) return number;
		memcpy(buf, text, n);
		buf[n] = 0;
		if (n && buf[n-1] == '\r') buf[n-1] = 0;
		if (!line(c, buf)) return number;
		text = end ? end + 1 : NULL;
	}
	/* References: checked once every printer is known. */
	if (*c->def && printconf_find(c, c->def) < 0) return number ? number : 1;
	for (int i = 0; i < c->nappletalk; i++)
		if (printconf_find(c, c->appletalk[i].printer) < 0) return number ? number : 1;
	return 0;
}

static int quoted(char *out, size_t size, const char *s)
{
	return snprintf(out, size, strchr(s, ' ') ? "\"%s\"" : "%s", s);
}

int printconf_format(const PrintConf *c, char *out, int size)
{
	int used = 0;
#define PUT(...) do { \
		int n_ = snprintf(out + used, size - used, __VA_ARGS__); \
		if (n_ < 0 || n_ >= size - used) return -1; \
		used += n_; \
	} while (0)
	PUT("# Written by the Printers control panel (docs/printing-spec.md).\n");
	PUT("# name        kind     address\n");
	for (int i = 0; i < c->count; i++) {
		char name[PC_NAME + 2];
		quoted(name, sizeof name, c->printers[i].name);
		PUT("printer %-13s %-8s %s\n", name, printconf_kinds[c->printers[i].kind], c->printers[i].address);
	}
	if (*c->def) {
		char name[PC_NAME + 2];
		quoted(name, sizeof name, c->def);
		PUT("default %s\n", name);
	}
	for (int i = 0; i < c->nappletalk; i++) {
		char nbp[PC_NBP + 2], name[PC_NAME + 2];
		snprintf(nbp, sizeof nbp, "\"%s\"", c->appletalk[i].name);
		quoted(name, sizeof name, c->appletalk[i].printer);
		PUT("appletalk %s %s\n", nbp, name);
	}
#undef PUT
	return used;
}

int printconf_add(PrintConf *c, const char *name, int kind, const char *address)
{
	if (kind <= PK_PDF || kind >= PK_KINDS || !printconf_name_ok(name) || !printconf_address_ok(kind, address))
		return -1;
	int i = printconf_find(c, name);
	if (i >= 0 && c->printers[i].kind == PK_PDF) return -1;
	if (i < 0) {
		if (c->count == PC_PRINTERS) return -1;
		i = c->count++;
	}
	PrintPrinter *p = &c->printers[i];
	snprintf(p->name, sizeof p->name, "%s", name);
	p->kind = kind;
	snprintf(p->address, sizeof p->address, "%s", address);
	if (!*c->def) strcpy(c->def, p->name);
	return 0;
}

int printconf_remove(PrintConf *c, const char *name)
{
	int i = printconf_find(c, name);
	if (i < 0 || c->printers[i].kind == PK_PDF) return -1;
	memmove(&c->printers[i], &c->printers[i+1], (c->count - i - 1) * sizeof c->printers[0]);
	c->count--;
	for (int k = 0; k < c->nappletalk;)
		if (!strcmp(c->appletalk[k].printer, name)) {
			memmove(&c->appletalk[k], &c->appletalk[k+1], (c->nappletalk - k - 1) * sizeof c->appletalk[0]);
			c->nappletalk--;
		} else k++;
	if (!strcmp(c->def, name)) {
		c->def[0] = 0;
		for (int k = 0; k < c->count; k++)
			if (c->printers[k].kind == PK_PDF) { strcpy(c->def, c->printers[k].name); break; }
	}
	return 0;
}

const char *printconf_appletalk(const PrintConf *c, const char *printer)
{
	for (int i = 0; i < c->nappletalk; i++)
		if (!strcmp(c->appletalk[i].printer, printer)) return c->appletalk[i].name;
	return "";
}

/* One name per printer in the panel; the file may hold more. Setting a
 * name replaces the printer's first and keeps the others. */
int printconf_set_appletalk(PrintConf *c, const char *printer, const char *nbp)
{
	if (printconf_find(c, printer) < 0 || (*nbp && !printconf_nbp_ok(nbp))) return -1;
	int mine = -1;
	for (int i = 0; i < c->nappletalk; i++) {
		if (!strcmp(c->appletalk[i].printer, printer) && mine < 0) mine = i;
		else if (*nbp && !strcasecmp(c->appletalk[i].name, nbp)) return -1;	/* taken */
	}
	if (!*nbp) {
		if (mine >= 0) {
			memmove(&c->appletalk[mine], &c->appletalk[mine+1],
			        (c->nappletalk - mine - 1) * sizeof c->appletalk[0]);
			c->nappletalk--;
		}
		return 0;
	}
	if (mine < 0) {
		if (c->nappletalk == PC_APPLETALK) return -1;
		mine = c->nappletalk++;
		strcpy(c->appletalk[mine].printer, printer);
	}
	strcpy(c->appletalk[mine].name, nbp);
	return 0;
}

/* ------------------------------------------------------------ ~/.macprint */
int printconf_folder_ok(const char *p)
{
	size_t n = strlen(p);
	if (n < 2 || n >= PC_PATH || *p != '/') return 0;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)p[i] < 32 || p[i] == 127) return 0;
	/* No empty, "." or ".." components: the service gets a plain path. */
	for (const char *c = p + 1; ; ) {
		const char *e = strchr(c, '/');
		size_t len = e ? (size_t)(e - c) : strlen(c);
		if (!len ? e != NULL : (len == 1 && *c == '.') || (len == 2 && c[0] == '.' && c[1] == '.'))
			return 0;
		if (!e) break;
		c = e + 1;
	}
	return 1;
}

void printconf_user_defaults(PrintUser *u, const char *home)
{
	memset(u, 0, sizeof *u);
	snprintf(u->folder, sizeof u->folder, "%s/Documents/Printed", home && *home == '/' ? home : "");
	u->open_pdf = 1;
}

void printconf_user_parse(PrintUser *u, const char *text)
{
	size_t other = strlen(u->other);
	while (text && *text) {
		const char *end = strchr(text, '\n');
		size_t n = end ? (size_t)(end - text) : strlen(text);
		char buf[PC_PATH + 16];
		if (n < sizeof buf) {
			memcpy(buf, text, n);
			buf[n] = 0;
			if (!strncmp(buf, "pdf_folder ", 11)) {
				if (printconf_folder_ok(buf + 11)) strcpy(u->folder, buf + 11);
			} else if (!strcmp(buf, "open_pdf 0") || !strcmp(buf, "open_pdf 1")) {
				u->open_pdf = buf[9] == '1';
			} else if (n && other + n + 1 < sizeof u->other) {
				memcpy(u->other + other, buf, n);
				other += n;
				u->other[other++] = '\n';
				u->other[other] = 0;
			}
		}
		text = end ? end + 1 : NULL;
	}
}

int printconf_user_format(const PrintUser *u, char *out, int size)
{
	int n = snprintf(out, size, "pdf_folder %s\nopen_pdf %d\n%s", u->folder, !!u->open_pdf, u->other);
	return n < 0 || n >= size ? -1 : n;
}

/* ------------------------------------------------------- the protocol */
static const char *const states[] = {"Sending", "Waiting", "Printing", "Failed"};
const char *printconf_state(uint32_t s) { return s < 4 ? states[s] : "Busy"; }

static int put(int fd, const char *type, const void *body, uint32_t len)
{
	uint8_t packet[sizeof(MpHeader) + 16];
	MpHeader h;
	memcpy(h.type, type, 4);
	h.len = len;
	memcpy(packet, &h, sizeof h);
	if (len) memcpy(packet + sizeof h, body, len);
	ssize_t n;
	do n = send(fd, packet, sizeof h + len, MSG_NOSIGNAL); while (n < 0 && errno == EINTR);
	return n == (ssize_t)(sizeof h + len) ? 0 : -1;
}
/* One packet: its type, and the body copied into body (up to max). */
static int get(int fd, char type[4], void *body, size_t max)
{
	uint8_t packet[sizeof(MpHeader) + 512];
	ssize_t n;
	do n = recv(fd, packet, sizeof packet, 0); while (n < 0 && errno == EINTR);
	if (n < (ssize_t)sizeof(MpHeader)) return -1;
	MpHeader h;
	memcpy(&h, packet, sizeof h);
	memcpy(type, h.type, 4);
	size_t len = n - sizeof h;
	if (len > max) len = max;
	memset(body, 0, max);
	memcpy(body, packet + sizeof h, len);
	return (int)len;
}

int printconf_list(int fd, MpItem *jobs, int max)
{
	if (put(fd, "LIST", NULL, 0)) return -1;
	int count = 0;
	for (int guard = 0; guard < 1000; guard++) {
		char type[4];
		MpItem item;
		int n = get(fd, type, &item, sizeof item);
		if (n < 0) return -1;
		if (!memcmp(type, "END ", 4)) return count;
		if (memcmp(type, "ITEM", 4)) return -1;
		if (n < (int)offsetof(MpItem, name)) continue;
		item.name[sizeof item.name - 1] = item.printer[sizeof item.printer - 1] = 0;
		/* Shown in the panel's font: printable ASCII only. */
		for (char *p = item.name; *p; p++) if ((unsigned char)*p < 32 || *p == 127) *p = '?';
		for (char *p = item.printer; *p; p++) if ((unsigned char)*p < 32 || *p == 127) *p = '?';
		if (count < max) jobs[count++] = item;
	}
	return -1;
}

int printconf_cancel(int fd, uint32_t id)
{
	if (put(fd, "CNCL", &id, sizeof id)) return -1;
	char type[4], message[128];
	if (get(fd, type, message, sizeof message) < 0) return 0;
	return memcmp(type, "ERR ", 4) ? 0 : -1;
}

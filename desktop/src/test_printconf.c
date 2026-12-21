/* Host test of printconf.c: printers.conf, ~/.macprint and the LIST and
 * CNCL client side of the macprintd protocol (docs/printing-spec.md). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include "printconf.h"

static int checks, fails;
#define CHECK(c, ...) do { checks++; if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static const char sample[] =
	"# name        kind     address\n"
	"printer PDF   pdf      -\n"
	"printer Office ipp     ipp://192.168.0.50/ipp/print\n"
	"printer Laser  socket  192.168.0.51:9100\n"
	"printer Lab    lpd     lpd://server/queue\n"
	"default Office\n"
	"appletalk \"Linux Printer\" Office\n";

static void test_conf(void)
{
	PrintConf c, d;
	CHECK(printconf_parse(&c, sample) == 0, "the specification's example parses");
	CHECK(c.count == 4 && c.printers[1].kind == PK_IPP && !strcmp(c.printers[2].address, "192.168.0.51:9100") &&
	      !strcmp(c.def, "Office") && c.nappletalk == 1 && !strcmp(c.appletalk[0].name, "Linux Printer"),
	      "fields of the example");
	char text[4096];
	CHECK(printconf_format(&c, text, sizeof text) > 0 && printconf_parse(&d, text) == 0 &&
	      !memcmp(&c, &d, sizeof c), "format round-trips");
	CHECK(printconf_format(&c, text, 60) < 0, "short buffer is refused");

	/* Each bad line is reported by number. */
	static const struct { const char *text; int line; } bad[] = {
		{"printer A ipp\n", 1},
		{"printer A fax 1.2.3.4\n", 1},
		{"printer A ipp http://x/\n", 1},
		{"printer A socket host\n", 1},
		{"printer A socket host:0\n", 1},
		{"printer A socket host:70000\n", 1},
		{"printer A socket -host:9100\n", 1},
		{"printer A socket a..b:9100\n", 1},
		{"printer A lpd lpd://server\n", 1},
		{"printer A ipp ipp://h/x;rm\n", 1},
		{"printer A ipp ipp://h/$(reboot)\n", 1},
		{"printer A pdf /tmp\n", 1},
		{"printer \"A\\\" pdf -\n", 1},
		{"printer A pdf -\nprinter A pdf -\n", 2},
		{"printer A pdf - extra\n", 1},
		{"printer A pdf -\ndefault B\n", 2},
		{"printer A pdf -\ndefault A\ndefault A\n", 3},
		{"printer A pdf -\nappletalk \"x:y\" A\n", 2},
		{"printer A pdf -\nappletalk \"x\" B\n", 2},
		{"printer A pdf -\nappletalk \"x\" A\nappletalk \"X\" A\n", 3},
		{"printer A pdf -\nappletalk \"1234567890123456789012345678901234\" A\n", 2},
		{"printer A pdf -\nsomething else\n", 2},
		{"printer \"unterminated pdf -\n", 1},
		{"printer A\001 pdf -\n", 1},
	};
	for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
		CHECK(printconf_parse(&d, bad[i].text) == bad[i].line, "bad line %d in %s", bad[i].line, bad[i].text);
	CHECK(printconf_parse(&d, "# only a comment\n\n   \nprinter \"My PDF\" pdf -\r\n") == 0 &&
	      !strcmp(d.printers[0].name, "My PDF"), "comments, blank lines, quotes and CRLF");
	CHECK(printconf_parse(&d, "") == 0 && d.count == 0, "an empty file is valid");

	static const struct { int kind; const char *a; int ok; } addresses[] = {
		{PK_IPP, "ipp://printer.local/ipp/print", 1}, {PK_IPP, "ipps://10.0.0.1:631/printers/x", 1},
		{PK_IPP, "ipp://h", 1}, {PK_IPP, "ipp://h:631", 1}, {PK_IPP, "ipp://", 0},
		{PK_IPP, "ipp://h /x", 0}, {PK_IPP, "ipp://h:/x", 0}, {PK_SOCKET, "10.0.2.2:9100", 1},
		{PK_SOCKET, "h:9100/x", 0}, {PK_LPD, "lpd://server:515/queue", 1}, {PK_LPD, "lpd://server/", 0},
		{PK_PDF, "-", 1}, {PK_SOCKET, "-", 0},
	};
	for (unsigned i = 0; i < sizeof addresses / sizeof addresses[0]; i++)
		CHECK(printconf_address_ok(addresses[i].kind, addresses[i].a) == addresses[i].ok,
		      "address %s", addresses[i].a);

	/* Editing as the panel does. */
	printconf_defaults(&d);
	CHECK(d.count == 1 && d.printers[0].kind == PK_PDF && !strcmp(d.def, "PDF"), "defaults: the PDF printer");
	CHECK(printconf_add(&d, "Office", PK_IPP, "ipp://h/ipp/print") == 0 && d.count == 2, "add a printer");
	CHECK(printconf_add(&d, "Office", PK_SOCKET, "h:9100") == 0 && d.count == 2 && d.printers[1].kind == PK_SOCKET,
	      "adding an existing name replaces it");
	CHECK(printconf_add(&d, "PDF", PK_IPP, "ipp://h/") < 0, "the PDF printer cannot be replaced");
	CHECK(printconf_add(&d, "Bad", PK_IPP, "h:9100") < 0, "address must suit the kind");
	CHECK(printconf_add(&d, "Bad", PK_PDF, "-") < 0, "only network printers are added");
	CHECK(printconf_set_appletalk(&d, "Office", "Linux Printer") == 0 &&
	      !strcmp(printconf_appletalk(&d, "Office"), "Linux Printer"), "publish on AppleTalk");
	CHECK(printconf_set_appletalk(&d, "PDF", "linux printer") < 0, "AppleTalk names are unique");
	CHECK(printconf_set_appletalk(&d, "Office", "Front Desk") == 0 && d.nappletalk == 1 &&
	      !strcmp(printconf_appletalk(&d, "Office"), "Front Desk"), "rename on AppleTalk");
	strcpy(d.def, "Office");
	CHECK(printconf_remove(&d, "PDF") < 0, "the PDF printer stays");
	CHECK(printconf_remove(&d, "Office") == 0 && d.count == 1 && !d.nappletalk && !strcmp(d.def, "PDF"),
	      "removing a printer removes its AppleTalk name and the default falls back to PDF");
	for (int i = 0; i < PC_PRINTERS; i++) {
		char name[8];
		snprintf(name, sizeof name, "P%d", i);
		printconf_add(&d, name, PK_SOCKET, "h:9100");
	}
	CHECK(d.count == PC_PRINTERS && printconf_add(&d, "More", PK_SOCKET, "h:9100") < 0, "the list is bounded");
}

static void test_user(void)
{
	PrintUser u;
	printconf_user_defaults(&u, "/home/mac");
	CHECK(!strcmp(u.folder, "/home/mac/Documents/Printed") && u.open_pdf == 1, "user defaults");
	printconf_user_parse(&u, "open_pdf 0\nfuture_key 3\npdf_folder /home/mac/PDFs\n");
	CHECK(!strcmp(u.folder, "/home/mac/PDFs") && !u.open_pdf && !strcmp(u.other, "future_key 3\n"), "parse");
	printconf_user_parse(&u, "pdf_folder relative\npdf_folder /a/../etc\npdf_folder /a//b\npdf_folder /a/\001\n");
	CHECK(!strcmp(u.folder, "/home/mac/PDFs"), "unsafe folders are ignored");
	CHECK(printconf_folder_ok("/home/mac/My PDFs") && printconf_folder_ok("/a/b/") &&
	      !printconf_folder_ok("/a/./b") && !printconf_folder_ok("/a/..") && !printconf_folder_ok("/"), "folder rules");
	char text[1024];
	PrintUser v;
	printconf_user_defaults(&v, "/x");
	CHECK(printconf_user_format(&u, text, sizeof text) > 0, "format");
	printconf_user_parse(&v, text);
	CHECK(!strcmp(v.folder, u.folder) && v.open_pdf == u.open_pdf && !strcmp(v.other, u.other), "round trip");
}

/* A fake macprintd on the other end of a socket pair. SOCK_SEQPACKET is
 * Linux only; SOCK_DGRAM keeps packet boundaries on macOS too. */
static void fake_service(int fd)
{
	uint8_t in[256];
	for (;;) {
		ssize_t n = recv(fd, in, sizeof in, 0);
		if (n < (ssize_t)sizeof(MpHeader)) _exit(0);
		MpHeader h;
		memcpy(&h, in, sizeof h);
		if (h.len != n - sizeof h) _exit(3);
		uint8_t out[sizeof(MpHeader) + sizeof(MpItem)];
		if (!memcmp(h.type, "LIST", 4)) {
			for (int i = 0; i < 3; i++) {
				MpItem item = {.id = 10 + i, .uid = 501, .state = i, .pages = 2 * i};
				snprintf(item.name, sizeof item.name, i == 1 ? "Bad\x01name" : "Job %d", i);
				strcpy(item.printer, "PDF");
				MpHeader r = {{'I', 'T', 'E', 'M'}, sizeof item};
				memcpy(out, &r, sizeof r);
				memcpy(out + sizeof r, &item, sizeof item);
				send(fd, out, sizeof r + sizeof item, 0);
			}
			MpHeader end = {{'E', 'N', 'D', ' '}, 0};
			send(fd, &end, sizeof end, 0);
		} else if (!memcmp(h.type, "CNCL", 4)) {
			uint32_t id;
			memcpy(&id, in + sizeof h, sizeof id);
			MpHeader r = {{'O', 'K', ' ', ' '}, 0};
			if (id != 11) memcpy(r.type, "ERR ", 4);
			send(fd, &r, sizeof r, 0);
		} else _exit(2);
	}
}

static void test_protocol(void)
{
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv)) { CHECK(0, "socketpair"); return; }
	struct timeval tv = {2, 0};
	setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	pid_t pid = fork();
	if (!pid) { close(sv[0]); fake_service(sv[1]); }
	close(sv[1]);
	MpItem jobs[MP_JOBS];
	int n = printconf_list(sv[0], jobs, MP_JOBS);
	CHECK(n == 3 && jobs[0].id == 10 && !strcmp(jobs[0].name, "Job 0") && !strcmp(jobs[1].name, "Bad?name") &&
	      !strcmp(printconf_state(jobs[1].state), "Waiting") &&
	      !strcmp(printconf_state(jobs[2].state), "Printing") && jobs[2].pages == 4, "LIST collects ITEMs until END");
	CHECK(printconf_list(sv[0], jobs, 2) == 2, "LIST keeps at most max jobs");
	CHECK(printconf_cancel(sv[0], 11) == 0, "CNCL answered OK");
	CHECK(printconf_cancel(sv[0], 12) < 0, "CNCL answered ERR");
	/* A short packet ends the fake service (a closed DGRAM peer may not wake it). */
	send(sv[0], "", 1, 0);
	close(sv[0]);
	int status;
	waitpid(pid, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the service saw well-formed packets");
	CHECK(!strcmp(printconf_state(9), "Busy"), "unknown states");
}

int main(void)
{
	test_conf();
	test_user();
	test_protocol();
	printf("test_printconf: %d checks, %d failures\n", checks, fails);
	return fails != 0;
}

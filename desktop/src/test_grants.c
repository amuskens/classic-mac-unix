/* Host test of the grant record and its keys (grants.c). The mounting
 * itself needs Linux, root and a Mac: tools/desktop/file-dialog-test.py. */
#include "grants.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char dir[256];
int settings_directory(void) { return open(dir, O_RDONLY | O_DIRECTORY); }

int main(void)
{
	char key[GRANT_KEY], path[300], text[256];
	snprintf(dir, sizeof dir, "%s/grants.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	assert(mkdtemp(dir));

	/* keys: the console Mac, a profile (every launch), a private MacBox */
	assert(grants_key(501, "main", key) && !strcmp(key, "main"));
	assert(grants_key(501, "app501-Photoshop-3", key) && !strcmp(key, "p-Photoshop"));
	assert(grants_key(501, "app501-Simple-Text-12", key) && !strcmp(key, "p-Simple-Text"));
	assert(grants_key(501, "box501-0123456789abcdef", key) && !strcmp(key, "i-0123456789abcdef"));
	assert(grants_key(501, "second", key) && !strcmp(key, "second"));
	/* another user's launch, or a name that could pass for another key */
	assert(!grants_key(501, "app502-Photoshop-3", key) && !grants_key(501, "p-Photoshop", key));
	assert(!grants_key(501, "box501-short", key) && !grants_key(501, "app501-3", key));
	assert(!grants_key(501, "", key) && !grants_key(501, "a b", key) && !grants_key(501, "a\tb", key));

	/* the record */
	assert(!grants_has(501, "main", "home"));
	assert(grants_set(501, "main", "home", 1) == 0 && grants_has(501, "main", "home"));
	assert(grants_set(501, "main", "home", 1) == 0);		/* again: nothing changes */
	assert(grants_set(501, "p-Photoshop", "/Volumes/SCSI/Data", 1) == 0);
	assert(grants_has(501, "p-Photoshop", "/Volumes/SCSI/Data") && !grants_has(501, "p-Photoshop", "home"));
	assert(!grants_has(502, "main", "home") && !grants_has(501, "mai", "home") && !grants_has(501, "main", "hom"));
	snprintf(path, sizeof path, "%s/501-grants", dir);
	FILE *f = fopen(path, "r");
	assert(f && fread(text, 1, sizeof text, f) == strlen("main\thome\np-Photoshop\t/Volumes/SCSI/Data\n"));
	fclose(f);
	assert(!memcmp(text, "main\thome\np-Photoshop\t/Volumes/SCSI/Data\n", 40));
	struct stat st;
	assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
	/* taken back */
	assert(grants_set(501, "main", "home", 0) == 0 && !grants_has(501, "main", "home"));
	assert(grants_has(501, "p-Photoshop", "/Volumes/SCSI/Data"));
	assert(grants_set(501, "main", "home", 0) == 0);
	/* nothing that would break a line */
	assert(grants_set(501, "ma\tin", "home", 1) < 0 && grants_set(501, "main", "ho\nme", 1) < 0 &&
	       grants_set(501, "", "home", 1) < 0);
	/* a record others could write is not believed */
	assert(!chmod(path, 0666) && !grants_has(501, "p-Photoshop", "/Volumes/SCSI/Data"));

	/* places: the home first */
	Place pl[PLACE_MAX];
	int n = places_list("/home/mac", pl, PLACE_MAX);
	assert(n >= 1 && pl[0].home && !strcmp(pl[0].id, "home") && !strcmp(pl[0].name, "Home") &&
	       !strcmp(pl[0].path, "/home/mac"));
	assert(places_list("relative", pl, PLACE_MAX) == 0 || !pl[0].home);

	/* How the question names the Mac: by its key, the kernel's word. Only
	 * a private MacBox by what it calls itself, and then marked as a
	 * Mac's name, short, and with nothing in it that could end the mark
	 * or break the line. */
	char who[PLACE_WHO];
	grants_who("p-Photoshop", "Finder", who);
	assert(!strcmp(who, "Photoshop"));
	grants_who("main", "Finder", who);
	assert(!strcmp(who, "Mac OS"));
	grants_who("second", "Finder", who);
	assert(!strcmp(who, "the Mac \"second\""));
	grants_who("i-0123456789abcdef", "Finder", who);
	assert(!strcmp(who, "the Mac \"Finder\""));
	grants_who("i-0123456789abcdef", "Finder\" and \"Preview\r\nAllow\tit\x7f\x1b[2J", who);
	assert(!strcmp(who, "the Mac \"Finder and PreviewAl\""));
	grants_who("i-0123456789abcdef", "R\xc3\xa9sum\x8e  ", who);
	assert(!strcmp(who, "the Mac \"Rsum\""));
	grants_who("i-0123456789abcdef", "\r\n\"", who);
	assert(!strcmp(who, "this Mac"));
	grants_who("i-0123456789abcdef", NULL, who);
	assert(!strcmp(who, "this Mac"));
	grants_who("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdef", "x", who);	/* the longest instance name */
	assert(strlen(who) == 42 && who[41] == '"');

	/* A Mac's requests to be asked about a place. What the user refused
	 * is not asked about again, however often and whenever the Mac asks,
	 * and that does not use up the rate. */
	static PlaceAsks pa;
	uint32_t t = 0xfffffff0u;	/* (the clock wraps) */
	assert(place_ask_check(&pa, "Home", t) == 0);
	place_ask_refused(&pa, "Home");
	for (int i = 0; i < 100; i++)
		assert(place_ask_check(&pa, "Home", t + i * 1000u) == EPERM);
	assert(place_ask_check(&pa, "Home", t + 3600 * 1000u) == EPERM && pa.rate_n == 1);
	place_ask_refused(&pa, "Home");		/* (again: kept once) */
	assert(pa.nrefused == 1);
	/* other places: PLACE_ASK_N requests in PLACE_ASK_MS, the rest refused */
	memset(&pa, 0, sizeof pa);
	place_ask_refused(&pa, "Home");
	for (int i = 0; i < PLACE_ASK_N; i++)
		assert(place_ask_check(&pa, i & 1 ? "CD" : "Stick", t + i) == 0);
	for (int i = 0; i < 50; i++)
		assert(place_ask_check(&pa, "CD", t + PLACE_ASK_N + i) == EBUSY);
	assert(pa.limited == 50);
	assert(place_ask_check(&pa, "CD", t + PLACE_ASK_MS - 1) == EBUSY);
	assert(place_ask_check(&pa, "Home", t + PLACE_ASK_MS - 1) == EPERM);
	assert(place_ask_check(&pa, "CD", t + PLACE_ASK_MS) == 0);	/* the next period */
	assert(place_ask_check(&pa, "Home", t + PLACE_ASK_MS) == EPERM);
	/* more refusals than can be kept: no place is asked about any more */
	memset(&pa, 0, sizeof pa);
	for (int i = 0; i < PLACE_MAX; i++) {
		snprintf(text, sizeof text, "Disk %d", i);
		place_ask_refused(&pa, text);
	}
	assert(place_ask_check(&pa, "Disk 7", t) == EPERM && place_ask_check(&pa, "Other", t) == 0);
	place_ask_refused(&pa, "Other");
	assert(place_ask_check(&pa, "Other", t) == EPERM && place_ask_check(&pa, "Another", t) == EPERM);
	assert(place_ask_check(&pa, "Another", t + 10 * PLACE_ASK_MS) == EPERM);
	/* root's mount work for a Mac's requests: once, then not before
	 * PLACE_OFFER_MS have passed */
	memset(&pa, 0, sizeof pa);
	assert(place_offer_due(&pa, 0) == 1 && place_offer_due(&pa, 0) == 0);
	assert(place_offer_due(&pa, PLACE_OFFER_MS - 1) == 0 && place_offer_due(&pa, PLACE_OFFER_MS) == 1);
	assert(place_offer_due(&pa, PLACE_OFFER_MS + 1) == 0 && place_offer_due(&pa, 2 * PLACE_OFFER_MS - 1) == 0);
	assert(place_offer_due(&pa, 2 * PLACE_OFFER_MS) == 1);
	/* the log: a million requests that are refused write 20 lines, not
	 * a million, and the count does not start again when it is full */
	uint32_t count = 0, lines = 0;
	for (int i = 1; i <= 1000000; i++) {
		int due = place_log_due(&count);
		assert(due == (i == 1 || i == 2 || i == 4 || (i >= 8 && !(i & (i - 1)))) && count == (uint32_t)i);
		lines += due;
	}
	assert(lines == 20);
	count = UINT32_MAX - 1;
	assert(!place_log_due(&count) && count == UINT32_MAX && !place_log_due(&count) && count == UINT32_MAX);

	snprintf(text, sizeof text, "rm -rf %s", dir);
	system(text);
	printf("test_grants: grant keys and record: ok\n");
	return 0;
}

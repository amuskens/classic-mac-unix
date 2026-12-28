/* Exercise Finder's real filesystem operations in a private temporary home. */
#include "finder.h"
#include "finder_mac.h"
#include "finder_types.h"
#include "appreg.h"
#include "gfx.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void put(const char *path, int value)
{
	FILE *file = fopen(path, "wx");
	assert(file && fputc(value, file) == value && !fclose(file));
}

static int get(const char *path)
{
	FILE *file = fopen(path, "r");
	assert(file);
	int value = fgetc(file);
	assert(!fclose(file));
	return value;
}

static void test_associations(const char *home)
{
	FindType movie, other;
	char id[264];
	assert(find_type(&movie, "Clip", "MooV"));
	assert(find_type(&other, "Clip.MOV", "????") && !strcmp(other.key, movie.key));
	assert(find_type(&other, "test.Qt", "    ") && !strcmp(other.key, movie.key));
	assert(find_type(&other, "test.mov", "TEXT") && strcmp(other.key, movie.key));
	assert(find_type(&other, "test.WAV", "WAVE") && strcmp(other.key, movie.key));
	assert(!find_type(&other, "no extension", "????"));
	assert(!find_type(&other, ".MOV", "????"));
	assert(find_type(&other, "read.Me", "????") && !strcmp(other.label, ".me"));
	assert(find_movie_player("MoviePlayer", "abcd") && find_movie_player("QuickTime Player", "TVOD"));
	assert(find_movie_player("Renamed", "TVOD") && !find_movie_player("SimpleText", "ttxt"));

	assert(!find_handler_read(home, &movie, id) && !id[0]);
	assert(!find_handler_write(home, &movie, "app/QuickTime Player.macapp"));
	assert(!find_handler_read(home, &movie, id) && !strcmp(id, "app/QuickTime Player.macapp"));
	assert(!find_handler_read(home, &other, id) && !id[0]);
	assert(!find_handler_write(home, &other, "profile/SimpleText"));
	assert(!find_handler_write(home, &other, "viewer"));
	assert(find_type(&other, "file.ME", "????") && !find_handler_read(home, &other, id) && !strcmp(id, "viewer"));
	assert(find_handler_write(home, &other, "app/../bin/sh") < 0);
	assert(find_handler_write(home, &other, "profile/a/b") < 0);
	assert(find_handler_write(home, &other, "app/foo\nbar") < 0);
	assert(!find_handler_write(home, &other, "") && !find_handler_read(home, &other, id) && !id[0]);
	assert(!symlink("/dev/null", ".finder-open/ext-6d65"));
	assert(find_handler_read(home, &other, id) < 0);
	assert(!find_handler_write(home, &other, "viewer"));
	assert(!find_handler_read(home, &other, id) && !strcmp(id, "viewer"));
	/* Preview is the other built-in handler. */
	assert(!find_handler_write(home, &other, "preview"));
	assert(!find_handler_read(home, &other, id) && !strcmp(id, "preview"));
	assert(find_handler_write(home, &other, "previewer") && errno == EINVAL);
	/* Web pages go to Expedition, by their name; .htm and .html keep
	 * separate Open with choices. A Mac TEXT file is text whatever its
	 * name (MacRoman, CR line ends), so it keeps TEXT's default. */
	FindType page, text;
	assert(find_type(&page, "index.HTML", "????") && page.kind == FIND_HTML && !strcmp(page.label, ".html"));
	assert(find_type(&other, "old.htm", "") && other.kind == FIND_HTML && strcmp(other.key, page.key));
	assert(find_type(&text, "notes", "TEXT") && text.kind == FIND_TEXT);
	assert(find_type(&other, "Home Page.html", "TEXT") && other.kind == FIND_TEXT && !strcmp(other.key, text.key));
	assert(find_type(&other, "old.HTM", "TEXT") && other.kind == FIND_TEXT);
	assert(find_type(&other, "page.html.txt", "????") && other.kind == FIND_TEXT);
	assert(find_type(&other, "style.css", "????") && other.kind == FIND_OTHER);
	assert(!find_type(&other, ".html", "????"));
	assert(!find_handler_read(home, &page, id) && !id[0]);	/* Automatic: Expedition */
	assert(!find_handler_write(home, &page, "web"));
	assert(!find_handler_read(home, &page, id) && !strcmp(id, "web"));
	assert(!find_handler_write(home, &page, "viewer"));
	assert(!find_handler_read(home, &page, id) && !strcmp(id, "viewer"));
	assert(find_handler_write(home, &page, "webby") && errno == EINVAL);
	/* Open with lists exactly Finder's own handlers before the
	 * applications, and each of them can be saved. */
	static const char *const own[] = {"viewer", "preview", "web"};
	assert(FIND_BUILTIN_HANDLERS == sizeof own / sizeof *own);
	for (int k = 0; k < FIND_BUILTIN_HANDLERS; k++) {
		assert(!strcmp(find_builtin_handlers[k][0], own[k]) && *find_builtin_handlers[k][1]);
		assert(!find_handler_write(home, &page, own[k]));
		assert(!find_handler_read(home, &page, id) && !strcmp(id, own[k]));
	}
	assert(!find_handler_write(home, &page, ""));

	assert(!mkdir("Applications", 0700));
	put("Applications/Game", 7);
	assert(!find_app_alias("Applications", "/Volumes/CD/Game"));
	assert(!find_app_alias("Applications", "/Volumes/CD/Game"));
	assert(get("Applications/Game") == 7);
	struct stat st;
	assert(!lstat("Applications/Game (2)", &st) && S_ISLNK(st.st_mode));
	assert(lstat("Applications/Game (3)", &st) < 0 && errno == ENOENT);
	assert(!find_app_alias("Applications", "/Volumes/HD/Game"));
	assert(!lstat("Applications/Game (3)", &st) && S_ISLNK(st.st_mode));
}

static void test_stage(void)
{
	/* Use the real path because /tmp itself is a symlink on macOS. */
	char dir[FIND_PATH], src[FIND_PATH], dst[FIND_PATH], path[FIND_PATH];
	assert(getcwd(dir, sizeof dir));
	assert(!mkdir("Launch", 0700) && !mkdir("My Game", 0700));
	assert(!mkdir("My Game/.finf", 0700) && !mkdir("My Game/.rsrc", 0700));
	assert(!mkdir("My Game/Data", 0700) && !mkdir("My Game/Data/.rsrc", 0700));
	put("My Game/Start", 1);
	put("My Game/.finf/Start", 2);
	put("My Game/.rsrc/Start", 3);
	put("My Game/Levels", 4);
	put("My Game/.finf/Levels", 5);
	put("My Game/Data/Intro", 6);
	put("My Game/Data/.rsrc/Intro", 7);
	assert(!find_join(src, dir, "My Game/Start") && !find_join(dst, dir, "Launch/Game"));
	assert(!find_stage(src, dst, 1));
	assert(get("Launch/Game/Start") == 1 && get("Launch/Game/.finf/Start") == 2 &&
	       get("Launch/Game/.rsrc/Start") == 3 && get("Launch/Game/Levels") == 4 &&
	       get("Launch/Game/.finf/Levels") == 5 && get("Launch/Game/Data/Intro") == 6 &&
	       get("Launch/Game/Data/.rsrc/Intro") == 7);
	assert(find_stage(src, dst, 1) < 0 && errno == EEXIST && get("Launch/Game/Start") == 1);
	assert(!find_join(path, dir, "My Game/recursive") && find_stage(src, path, 1) < 0);
	assert(!find_empty("Launch"));

	/* Preserve the old single-file operation, including a renamed destination. */
	assert(!find_stage(src, dst, 0));
	assert(get(dst) == 1 && get("Launch/.finf/Game") == 2 && get("Launch/.rsrc/Game") == 3 &&
	       access("Launch/Levels", F_OK) < 0 && !find_empty("Launch"));

	/* An unsafe or oversized sibling must abort and remove the whole copy. */
	assert(!symlink("../..", "My Game/Data/link"));
	assert(find_stage(src, dst, 1) < 0 && errno == ELOOP && access(dst, F_OK) < 0);
	assert(!unlink("My Game/Data/link") && !mkfifo("My Game/Fifo", 0600));
	assert(find_stage(src, dst, 1) < 0 && errno == EINVAL && access(dst, F_OK) < 0);
	assert(!unlink("My Game/Fifo") && !symlink("My Game", "Alias"));
	assert(!find_join(path, dir, "Alias/Start") && find_stage(path, dst, 1) < 0);
	assert(!symlink("Launch", "Output") && !find_join(path, dir, "Output/Game"));
	assert(find_stage(src, path, 1) < 0 && access(dst, F_OK) < 0);
	put("My Game/Data/Huge", 0);
	assert(!truncate("My Game/Data/Huge", FIND_STAGE_MIB * 1024 * 1024 + 1));
	assert(find_stage(src, dst, 1) < 0 && errno == EFBIG && access(dst, F_OK) < 0);
	assert(!unlink("My Game/Data/Huge") && get("My Game/Start") == 1);
	strcpy(path, "My Game");
	for (int k = 0; k <= FIND_STAGE_DEPTH; k++) {
		strcat(path, "/D");
		assert(!mkdir(path, 0700));
	}
	assert(find_stage(src, dst, 1) < 0 && errno == ELOOP && access(dst, F_OK) < 0);
	assert(!find_empty("My Game/D"));
	for (int k = 0; k < FIND_STAGE_ENTRIES; k++) {
		snprintf(path, sizeof path, "My Game/D/%d", k);
		assert(!link("My Game/Start", path));
	}
	assert(find_stage(src, dst, 1) < 0 && errno == E2BIG && access(dst, F_OK) < 0);
	assert(!find_empty("My Game/D") && !rmdir("My Game/D"));

	/* A loose application must not share the rest of the user's files. */
	assert(!setenv("HOME", dir, 1) && !find_join(src, dir, "App"));
	assert(!find_stage(src, dst, 1) && get("Launch/Game/App") == 0 &&
	       access("Launch/Game/My Game", F_OK) < 0 && !find_empty("Launch"));
	assert(!rename("My Game", "Downloads") && !find_join(src, dir, "Downloads/Start"));
	assert(!find_stage(src, dst, 1));
	assert(get("Launch/Game/Start") == 1 && get("Launch/Game/.finf/Start") == 2 &&
	       get("Launch/Game/.rsrc/Start") == 3 && access("Launch/Game/Levels", F_OK) < 0 &&
	       access("Launch/Game/.finf/Levels", F_OK) < 0 && access("Launch/Game/Data", F_OK) < 0);
	assert(!find_empty("Launch") && !unlink("Downloads/.rsrc/Start"));
	assert(!symlink("../Levels", "Downloads/.rsrc/Start"));
	assert(find_stage(src, dst, 1) < 0 && access(dst, F_OK) < 0);
	assert(find_stage(src, dst, 0) < 0 && access(dst, F_OK) < 0 && access("Launch/.finf/Game", F_OK) < 0);
}

/* One 16x16 monochrome resource with a single visible pixel. The
 * 32x32 fallback must scale the mask as well as the image. */
static void test_icon(const char *dir)
{
	char path[FIND_PATH];
	assert(!find_join(path, dir, "App"));
	put(path, 0);
	struct stat st;
	assert(!stat(path, &st));
	FILE *f = fopen(".finf/App", "wb");
	assert(f && fwrite("APPLTEST12345678", 1, 16, f) == 16 && !fclose(f));
	Byte b[144] = {0};
	b[3] = 16;
	b[7] = 84;
	b[11] = 68;
	b[15] = 60;
	b[19] = 64;
	b[20] = 128;
	b[52] = 128;
	Byte *map = b + 84;
	map[25] = 28;
	memcpy(map + 30, "ics#", 4);
	map[37] = 10;
	map[39] = 128;
	for (int malformed = 0; malformed < 2; malformed++) {
		if (malformed)
			map[36] = 255;
		f = fopen(".rsrc/App", "wb");
		assert(f && fwrite(b, 1, sizeof b, f) == sizeof b && !fclose(f));
		struct MacIcon *stock = mac_stock_icon(".rsrc/App", 128);
		assert(!mac_stock_icon(".rsrc/App", -3996));
		if (malformed) assert(!stock);
		else assert(stock && stock->mask[0] == 192 && stock->smask[0] == 128);
		free(stock);
		MacInfo m = {0};
		mac_info(path, &st, &m);
		assert(!strcmp(m.type, "APPL") && !strcmp(m.creator, "TEST"));
		if (malformed)
			assert(!m.icon && !m.resources);
		else
			assert(m.resources == 1 && m.icon && m.icon->small[0] == 255 &&
			       m.icon->smask[0] == 128 && m.icon->mask[0] == 192 && m.icon->mask[4] == 192 &&
			       !m.icon->mask[8]);
		free(m.icon);
	}

	/* Add a 4-bit variant with a yellow first pixel alongside the black
	 * ics# pixel. Both variants must keep the original mask. */
	Byte family[286] = {0};
	memcpy(family, b, 84);
	family[7] = 216;
	family[11] = 200;
	family[15] = 70;
	family[87] = 128;
	family[88] = 0x10;
	map = family + 216;
	map[25] = 28;
	map[29] = 1;
	memcpy(map + 30, "ics#", 4);
	memcpy(map + 38, "ics4", 4);
	map[37] = 18;
	map[45] = 30;
	map[47] = map[59] = 128;
	map[65] = 68;
	f = fopen(".rsrc/App", "wb");
	assert(f && fwrite(family, 1, sizeof family, f) == sizeof family && !fclose(f));
	for (int bits = 1; bits <= 8; bits *= 2) {
		gfx_screen_bits = bits;
		MacInfo m = {0};
		mac_info(path, &st, &m);
		assert(m.icon && m.icon->small[0] == (bits == 1 ? 255 : 12));
		assert(m.icon->smask[0] == 128);
		struct MacIcon *stock = mac_stock_icon(".rsrc/App", 128);
		assert(stock && !memcmp(stock, m.icon, sizeof *stock));
		free(stock);
		free(m.icon);
	}
}

/* Each SIZE record is a length, flags, preferred bytes and minimum bytes.
 * Override records deliberately disagree in the field Finder ignores. */
static void test_partition(const char *dir)
{
	char path[FIND_PATH];
	struct stat st;
	assert(!find_join(path, dir, "App") && !stat(path, &st));
	Byte b[132] = {0}, *map = b + 58;
	b[3] = 16;
	b[7] = 58;
	b[11] = 42;
	b[15] = 74;
	map[25] = 28;
	memcpy(map + 30, "SIZE", 4);
	map[37] = 10;
	map[38] = map[39] = 255;
	map[57] = 14;
	map[63] = 1;
	map[69] = 28;
	b[19] = b[33] = b[47] = 10;
	b[23] = 0x80; /* 8 MiB */
	b[27] = 0x40;
	b[37] = 0x60; /* 6 MiB */
	b[41] = 0x10;
	b[51] = 0x20;
	b[55] = 0x50; /* 5 MiB */
	for (int k = 0; k < 5; k++) {
		map[35] = k ? 2 : 0;
		if (k == 2) b[33] = 9; /* incomplete preferred override */
		if (k == 3) b[55] = 0x90; /* minimum exceeds preferred */
		if (k == 4) map[37] = 255; /* malformed resource map */
		FILE *f = fopen(".rsrc/App", "wb");
		assert(f && fwrite(b, 1, sizeof b, f) == sizeof b && !fclose(f));
		MacInfo m = {0};
		mac_info(path, &st, &m);
		assert(m.preferred == (k >= 3 ? 0 : k == 1 ? 6 : 8) * 1048576u);
		assert(m.minimum == (k >= 3 ? 0 : k == 0 ? 4 : 5) * 1048576u);
		free(m.icon);
	}
}

static void drain_catalogs(void)
{
	for (int n = 0; mac_progress(); n++) {
		assert(n < 5000);
		usleep(1000);
	}
}

/* A raw volume and a two-part optical image. Require a byte-exact
 * stream including both forks, and no bytes at all on refusal. */
static void check_boot(const Byte *image, size_t size, const Byte *expected)
{
	FILE *fp = fopen("boot.dsk", "wb");
	assert(fp && fwrite(image, 1, size, fp) == size && !fclose(fp));
	FILE *out = tmpfile();
	assert(out && mac_boot_source("boot.dsk", MAC_BOOT_DEVICE, out) && !ftell(out));
	assert((mac_boot_source("boot.dsk", MAC_BOOT_SIZE, out) == 0) == (expected != NULL));
	if (expected) {
		rewind(out);
		unsigned bytes;
		assert(fscanf(out, "%u", &bytes) == 1 && bytes == 6144);
		rewind(out);
	} else assert(!ftell(out));
	assert((mac_boot_source("boot.dsk", MAC_BOOT_SOURCE, out) == 0) == (expected != NULL));
	assert(ftell(out) == (expected ? 6144 : 0));
	if (expected) {
		Byte b[6144];
		rewind(out);
		assert(fread(b, 1, sizeof b, out) == sizeof b && !memcmp(b, expected, sizeof b));
	}
	assert(!fclose(out));
}

static void test_boot(void)
{
	Byte image[6144] = {0}, *mdb = image + 1024, *leaf = image + 6 * 512;
	memcpy(image, "LK", 2);
	memcpy(image + 10, "\006System", 7);
	memcpy(image + 26, "\006Finder", 7);
	memcpy(mdb, "BD", 2);
	mdb[19] = 5; mdb[22] = 2; mdb[29] = 4; mdb[95] = 19;
	mdb[132] = 2; mdb[137] = 1;
	mdb[148] = 4; mdb[151] = 1; mdb[153] = 2;
	for (int k = 4; k <= 5; k++) {
		image[k * 512 + 8] = 1;
		image[k * 512 + 32] = 2;
	}
	image[5 * 512 + 27] = 1;
	leaf[8] = 255; leaf[11] = 3;
	leaf[511] = 14; leaf[509] = 100; leaf[507] = 232; leaf[504] = 1; leaf[505] = 108;
	/* A folder called X, identified solely by the blessing. */
	Byte *p = leaf + 14;
	p[0] = 7; p[5] = 2; p[6] = 1; p[7] = 'X'; p[8] = 1; p[17] = 19;
	for (int i = 0; i < 2; i++) {
		p = leaf + 100 + 132 * i;
		p[0] = 12; p[5] = 19; p[6] = 6;
		memcpy(p + 7, i ? "System" : "Finder", 6);
		Byte *r = p + 14;
		r[0] = 2;
		memcpy(r + 4, i ? "zsysMACS" : "FNDRMACS", 8);
		r[23] = 60 + i; r[39] = 74; r[87] = 3 + i; r[89] = 1;
		Byte *fork = image + (7 + i) * 512, *map = fork + 24;
		fork[3] = 16; fork[7] = 24; fork[11] = 8; fork[15] = 50; fork[19] = 4;
		map[25] = 28; map[37] = 10;
		memcpy(map + 30, i ? "boot" : "CODE", 4);
	}
	check_boot(image, sizeof image, image);
	Byte *bad[] = {image, image + 27, mdb, mdb + 95, leaf + 31, leaf + 105,
	               leaf + 250, leaf + 152, image + 7 * 512 + 49, image + 8 * 512 + 49};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
		*bad[i] ^= 0x80;
		check_boot(image, sizeof image, NULL);
		*bad[i] ^= 0x80;
	}
	check_boot(image, sizeof image - 1024, NULL);
	Byte apm[9 * 2048] = {0};
	memcpy(apm, "ER", 2);
	apm[2] = 8;
	for (int i = 1; i <= 2; i++) {
		Byte *part = apm + i * 2048;
		memcpy(part, "PM", 2);
		part[7] = 2; part[11] = 3 * i; part[15] = 3;
		memcpy(part + 48, "Apple_HFS", 9);
	}
	memcpy(apm + 6144 * 2, image, sizeof image);
	check_boot(apm, sizeof apm, image);
	check_boot(apm, sizeof apm - 512, NULL);
	memcpy(apm + 6144, image, sizeof image);
	check_boot(apm, sizeof apm, NULL);
	assert(!symlink("boot.dsk", "linked.dsk"));
	assert(mac_boot_source("linked.dsk", MAC_BOOT_SOURCE, stdout));
	assert(mac_boot_source(".", MAC_BOOT_DEVICE, stdout));
	assert(!unlink("linked.dsk") && !unlink("boot.dsk"));
}

static void test_catalogs(void)
{
	struct stat st;
	put("busy", 1);
	assert(!stat("busy", &st));
	mac_queue("/dev/null", st.st_dev);
	assert(mac_pending(st.st_dev));
	assert(find_transfer("busy", "lost", 1) < 0 && errno == EAGAIN);
	assert(access("lost", F_OK) && !unlink("busy"));
	drain_catalogs();
	assert(!mac_pending(st.st_dev) && !mac_volume(st.st_dev));
#ifndef __linux__
	/* The Linux reader deliberately refuses regular images. Build the
	 * smallest useful catalog here with three out-of-order CNIDs. */
	Byte image[7 * 512] = {0}, *mdb = image + 1024, *leaf = image + 6 * 512;
	mdb[0] = 0x42; mdb[1] = 0x44;
	mdb[19] = 4; mdb[22] = 2; mdb[29] = 4;
	mdb[132] = 2; mdb[137] = 1;
	mdb[148] = 4; mdb[151] = 1; mdb[153] = 2;
	for (int i = 4; i <= 5; i++) {
		image[i * 512 + 8] = 1;
		image[i * 512 + 32] = 2;
	}
	image[5 * 512 + 27] = 1;
	leaf[8] = 255; leaf[11] = 3;
	const Byte ids[] = {71, 16, 50};
	for (int i = 0; i <= 3; i++) {
		unsigned off = 14 + i * 112;
		leaf[510 - 2*i] = off >> 8;
		leaf[511 - 2*i] = off;
		if (i == 3) break;
		leaf[off] = 7;
		leaf[off + 8] = 2;
		leaf[off + 8 + 23] = ids[i];
		leaf[off + 8 + 39] = i + 1;
	}
	FILE *fp = fopen("catalog", "wb");
	assert(fp && fwrite(image, 1, sizeof image, fp) == sizeof image && !fclose(fp));
	assert(!mac_index("catalog", 101));
	for (int i = 102; i <= 109; i++) {
		mac_queue("catalog", i);
		mac_queue("/dev/null", i);
	}
	assert(mac_progress() == 7 && !mac_pending(109));
	assert(mac_index("catalog", 109) < 0);
	assert(mac_volume(101) && mac_fork(71)->size == 1);
	drain_catalogs();
	for (int i = 101; i <= 108; i++) {
		assert(mac_volume(i) && !mac_pending(i) && !mac_fork(49));
		for (unsigned k = 0; k < sizeof ids; k++)
			assert(mac_fork(ids[k]) && mac_fork(ids[k])->size == k + 1);
	}
	assert(!mac_volume(109) && !unlink("catalog"));
#endif
}

static int cancel_copy(long long bytes) { (void)bytes; return 1; }

static void test_ops(const char *tmp)
{
	/* Natural, case-insensitive order. */
	assert(find_name_cmp("Track 2", "track 10") < 0 && find_name_cmp("b", "A") > 0);
	assert(find_name_cmp("File 007", "file 7") == 0 && find_name_cmp("x1y", "x1z") < 0);
	assert(find_name_cmp("abc", "abcd") < 0 && find_name_cmp("10", "9") > 0);
	/* Keep Both and Duplicate names keep a short extension. */
	char leaf[300], dir[FIND_PATH], path[FIND_PATH];
	assert(!find_join(dir, tmp, "names") && !mkdir(dir, 0700));
	assert(!find_free_name(dir, "Report.txt", "copy", leaf) && !strcmp(leaf, "Report copy.txt"));
	assert(!find_join(path, dir, leaf));
	put(path, 1);
	assert(!find_free_name(dir, "Report.txt", "copy", leaf) && !strcmp(leaf, "Report copy 2.txt"));
	assert(!find_free_name(dir, "Folder", "copy", leaf) && !strcmp(leaf, "Folder copy"));
	assert(!find_free_name(dir, ".profile", "copy", leaf) && !strcmp(leaf, ".profile copy"));
	assert(!find_free_name(dir, "archive.backup-2024", "copy", leaf) && !strcmp(leaf, "archive.backup-2024 copy"));
	/* Type-to-select and Tab follow name order, whatever the view order. */
	const char *names[] = {"Zebra", "apple", "Banana", "apricot", "File 10", "File 9"};
	assert(find_type_select(names, 6, "ap") == 1);
	assert(find_type_select(names, 6, "APR") == 3);
	assert(find_type_select(names, 6, "c") == 5);	/* next after "c": File 9 */
	assert(find_type_select(names, 6, "zz") == 0);	/* past the end: the last name */
	assert(find_next_name(names, 6, 1, 1) == 3 && find_next_name(names, 6, 3, 1) == 2);
	assert(find_next_name(names, 6, 0, 1) == 1 && find_next_name(names, 6, 1, -1) == 0);
	assert(find_next_name(names, 6, -1, 1) == 1 && find_next_name(names, 6, -1, -1) == 0);
	assert(find_next_name(names, 6, 5, 1) == 4);
	/* History: visiting clears Forward, steps move between lists. */
	FindHistory h = {0};
	char out[FIND_PATH];
	assert(find_history_step(&h, -1, "/a", out) < 0);
	assert(!find_history_visit(&h, "/a") && !find_history_visit(&h, "/b"));
	assert(!find_history_step(&h, -1, "/c", out) && !strcmp(out, "/b"));
	assert(!find_history_step(&h, -1, "/b", out) && !strcmp(out, "/a"));
	assert(find_history_step(&h, -1, "/a", out) < 0);
	assert(!find_history_step(&h, 1, "/a", out) && !strcmp(out, "/b"));
	assert(h.nfwd == 1 && !find_history_visit(&h, "/b") && !h.nfwd);
	for (int k = 0; k < FIND_HISTORY + 5; k++) {
		char p[16];
		snprintf(p, sizeof p, "/%d", k);
		assert(!find_history_visit(&h, p));
	}
	assert(h.nback == FIND_HISTORY && !strcmp(h.back[0], "/5"));
	find_history_clear(&h);
	/* Undo reverses a move, a replace (trash + move) and a new folder. */
	char a[FIND_PATH], b[FIND_PATH], bin[FIND_PATH], sub[FIND_PATH];
	assert(!find_join(a, dir, "a") && !find_join(b, dir, "b") && !find_join(bin, dir, "Bin"));
	assert(!find_join(sub, dir, "sub") && !mkdir(sub, 0700));
	put(a, 5);
	assert(!find_undo_label());
	find_undo_begin("Move");
	assert(!find_transfer(a, b, 0));
	find_undo_add(FIND_UNDO_MOVE, a, b);
	find_undo_end();
	assert(!strcmp(find_undo_label(), "Move") && find_undo_count() == 1);
	assert(!find_undo_run(bin) && get(a) == 5 && access(b, F_OK) && !find_undo_label());
	put(b, 6);
	find_undo_begin("Replace");
	assert(!find_trash(b, bin) && access(b, F_OK));
	find_undo_add(FIND_UNDO_TRASH, b, find_trashed);
	assert(!find_transfer(a, b, 0));
	find_undo_add(FIND_UNDO_MOVE, a, b);
	find_undo_end();
	assert(!find_undo_run(bin) && get(a) == 5 && get(b) == 6);
	char made[FIND_PATH];
	assert(!find_join(made, sub, "untitled folder") && !mkdir(made, 0700));
	find_undo_begin("New Folder");
	find_undo_add(FIND_UNDO_CREATE, NULL, made);
	find_undo_end();
	assert(!find_undo_run(bin) && access(made, F_OK));
	assert(!find_join(path, bin, "untitled folder") && !access(path, F_OK));
	/* An overflowing batch is forgotten, never partly undone. */
	find_undo_begin("Big");
	for (int k = 0; k <= FIND_UNDO_STEPS; k++) find_undo_add(FIND_UNDO_MOVE, a, b);
	find_undo_end();
	assert(!find_undo_label());
	/* A cancelled copy removes its partial file. */
	assert(!find_join(path, dir, "partial"));
	find_progress = cancel_copy;
	assert(find_transfer(a, path, 1) < 0 && errno == ECANCELED && access(path, F_OK));
	find_progress = NULL;
}

static void text(const char *path, const char *body, mode_t mode)
{
	FILE *f = fopen(path, "w");
	assert(f && fputs(body, f) >= 0 && !fclose(f) && !chmod(path, mode));
}

/* The registry of native applications (appreg.h), owned by this user here
 * as it is by root on a Mac. */
static void test_registry(const char *home)
{
	char dir[FIND_PATH], prog[FIND_PATH], desc[FIND_PATH * 2], names[APPREG_MAX][APPREG_NAME];
	AppEntry a;
	snprintf(dir, sizeof dir, "%s/apps", home);
	snprintf(prog, sizeof prog, "%s/hello-bin", home);
	assert(!mkdir(dir, 0755));
	appreg_dir = dir;
	appreg_owner = getuid();
	text(prog, "#!/bin/sh\n", 0755);
	snprintf(desc, sizeof desc, "%s/Hello", dir);
	char body[FIND_PATH + 128];
	snprintf(body, sizeof body, "# the SDK example\nexec %s\nopen TEXT .md\n  open PICT\nfuture key ignored\n", prog);
	text(desc, body, 0644);
	assert(!appreg_get("Hello", &a) && !strcmp(a.name, "Hello") && !strcmp(a.exec, prog));
	assert(a.nopen == 3 && !strcmp(a.open[0], "TEXT") && !strcmp(a.open[1], ".md") && a.menu);
	/* Documents, as Finder groups them: a Mac type decides. */
	assert(appreg_opens(&a, "notes.txt", "????") && appreg_opens(&a, "Notes.TEXT", "\0\0\0\0"));
	assert(appreg_opens(&a, "Letter", "TEXT") && appreg_opens(&a, "README.MD", "    "));
	assert(!appreg_opens(&a, "picture.md", "JPEG") && appreg_opens(&a, "x.jpg", "PICT"));
	assert(!appreg_opens(&a, "movie.mov", "????") && !appreg_opens(&a, ".md", "????"));
	/* A helper kept out of the Apple menu, and the order case ignored. */
	snprintf(desc, sizeof desc, "%s/archiver", dir);
	snprintf(body, sizeof body, "exec %s\nmenu no\n", prog);
	text(desc, body, 0644);
	snprintf(desc, sizeof desc, "%s/Zebra Paint", dir);
	snprintf(body, sizeof body, "exec %s\n", prog);
	text(desc, body, 0644);
	assert(appreg_list(names, APPREG_MAX, 0) == 3 && !strcmp(names[0], "archiver") &&
	       !strcmp(names[1], "Hello") && !strcmp(names[2], "Zebra Paint"));
	assert(appreg_list(names, APPREG_MAX, 1) == 2 && !strcmp(names[0], "Hello"));
	assert(appreg_list(names, 1, 0) == 1);
	assert(!appreg_get("Zebra Paint", &a) && !a.nopen);
	/* What it does not trust or cannot read. */
	assert(!chmod(desc, 0664) && appreg_get("Zebra Paint", &a) < 0 && errno == EPERM);
	assert(appreg_list(names, APPREG_MAX, 0) == 2);
	assert(!unlink(desc) && !symlink("Hello", desc) && appreg_get("Zebra Paint", &a) < 0 && errno == EPERM);
	assert(!unlink(desc));
	static const char *const bad[] = {"exec bin/hello\n", "open TEX\n", "open .a/b\n", "menu maybe\n",
	                                  "open .md\n", "exec /a b\n", "exec \x01/x\n"};
	for (unsigned k = 0; k < sizeof bad / sizeof *bad; k++) {
		text(desc, bad[k], 0644);
		assert(appreg_get("Zebra Paint", &a) < 0 && errno == EINVAL);
		assert(!unlink(desc));
	}
	snprintf(body, sizeof body, "exec %s/missing\n", home);
	text(desc, body, 0644);
	assert(appreg_get("Zebra Paint", &a) < 0 && errno == ENOENT);
	assert(!chmod(prog, 0644) && appreg_get("Hello", &a) < 0 && errno == EPERM);
	assert(!chmod(prog, 0775) && appreg_get("Hello", &a) < 0 && errno == EPERM);
	assert(!chmod(prog, 0755) && !appreg_get("Hello", &a));
	assert(!chmod(dir, 0775) && appreg_get("Hello", &a) < 0 && errno == EPERM && !chmod(dir, 0755));
	appreg_owner = getuid() + 1;
	assert(appreg_get("Hello", &a) < 0 && errno == EPERM && !appreg_list(names, APPREG_MAX, 0));
	appreg_owner = getuid();
	static const char *const names_bad[] = {"", ".rsrc", "-x", " x", "x ", "a/b", "tab\there",
	                                        "0123456789012345678901234567890123", "caf\xc3\xa9"};
	for (unsigned k = 0; k < sizeof names_bad / sizeof *names_bad; k++)
		assert(!appreg_name_ok(names_bad[k]) && appreg_get(names_bad[k], &a) < 0);
	assert(appreg_name_ok("Sketch Pad 2.0"));
	/* Open with stores a native choice by name only. */
	FindType md;
	char id[264];
	assert(find_type(&md, "a.md", "????"));
	assert(!find_handler_write(home, &md, "native/Hello"));
	assert(!find_handler_read(home, &md, id) && !strcmp(id, "native/Hello"));
	assert(find_handler_write(home, &md, "native/../x") < 0 && find_handler_write(home, &md, "native/.x") < 0);
	assert(!find_handler_write(home, &md, ""));
	appreg_dir = APPREG_DIR;
	appreg_owner = 0;
}

int main(void)
{
	char tmp[] = "/tmp/deskfinder.XXXXXX";
	char src[FIND_PATH], dst[FIND_PATH], bin[FIND_PATH], entry[FIND_PATH];
	assert(mkdtemp(tmp) && !chdir(tmp));
	assert(!find_name_ok("..") && !find_name_ok("a/b") && !find_name_ok(".rsrc"));
	assert(!find_join(src, tmp, "Read Me") && !find_join(dst, tmp, "Copy"));
	assert(!find_join(bin, tmp, "Trash") && !find_join(entry, bin, "Read Me"));
	assert(!mkdir(".rsrc", 0700) && !mkdir(".finf", 0700));
	test_boot();
	test_catalogs();
	test_icon(tmp);
	test_partition(tmp);
	test_stage();
	test_associations(tmp);
	test_registry(tmp);
	test_ops(tmp);
	put(src, 1);
	put(".rsrc/Read Me", 2);
	put(".finf/Read Me", 3);
	put(".rsrc/Copy", 9);
	assert(find_transfer(src, dst, 0) < 0 && errno == EEXIST);
	assert(get(".finf/Read Me") == 3 && get(".rsrc/Copy") == 9 && !unlink(".rsrc/Copy"));
	assert(!find_transfer(src, dst, 1));
	assert(get(dst) == 1 && get(".rsrc/Copy") == 2 && get(".finf/Copy") == 3);
	assert(!find_trash(src, bin) && access(src, F_OK));
	put(src, 4);
	assert(find_restore(entry, bin) < 0 && get(src) == 4 && get(entry) == 1);
	assert(!find_trash(src, bin) && get("Trash/Read Me 1") == 4);
	assert(!find_restore(entry, bin) && get(src) == 1 && get(".rsrc/Read Me") == 2);
	assert(!mkdir("folder", 0700) && !symlink("..", "folder/link"));
	assert(!find_join(src, tmp, "folder") && !find_join(dst, src, "child"));
	assert(find_transfer(src, dst, 1) < 0 && errno == EINVAL);
	assert(!find_join(dst, tmp, "second") && !find_transfer(src, dst, 1));
	assert(!find_trash(dst, bin) && !find_empty(bin) && get("Read Me") == 1);
	/* Restore only inside the mount, even if a remote .origins entry
	 * references a directory which was replaced with a symlink. */
	assert(!mkdir("mount", 0700) && !mkdir("mount/files", 0700));
	assert(realpath("mount", dst) && !find_join(bin, dst, ".Trash-501"));
	assert(!find_join(src, dst, "files/item") && !find_join(entry, bin, "item"));
	put(src, 7);
	assert(!find_trash(src, bin) && !rmdir("mount/files") && !symlink("..", "mount/files"));
	assert(find_restore(entry, bin) < 0 && errno == EPERM && get(entry) == 7);
	assert(!unlink("mount/files") && !mkdir("mount/files", 0700));
	assert(!find_restore(entry, bin) && get(src) == 7);
	assert(!chdir("/") && !find_empty(tmp) && !rmdir(tmp));
	puts("test_finder: HFS boot sources, associations, aliases, icons, SIZE, malformed resources, forks, staging, collisions, copy, Trash, restore and symlink "
	     "safety passed");
	return 0;
}

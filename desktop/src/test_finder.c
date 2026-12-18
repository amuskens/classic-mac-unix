/* Exercise Finder's real filesystem operations in a private temporary home. */
#include "finder.h"
#include "finder_mac.h"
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
		free(m.icon);
	}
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
	test_icon(tmp);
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
	assert(!chdir("/") && !find_empty(tmp) && !rmdir(tmp));
	puts("test_finder: icons, malformed resources, forks, collisions, copy, Trash, restore and symlink "
	     "safety passed");
	return 0;
}

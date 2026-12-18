/* Exercise Finder's real filesystem operations in a private temporary home. */
#include "finder.h"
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

int main(void)
{
	char tmp[] = "/tmp/deskfinder.XXXXXX";
	char src[FIND_PATH], dst[FIND_PATH], bin[FIND_PATH], entry[FIND_PATH];
	assert(mkdtemp(tmp) && !chdir(tmp));
	assert(!find_name_ok("..") && !find_name_ok("a/b") && !find_name_ok(".rsrc"));
	assert(!find_join(src, tmp, "Read Me") && !find_join(dst, tmp, "Copy"));
	assert(!find_join(bin, tmp, "Trash") && !find_join(entry, bin, "Read Me"));
	assert(!mkdir(".rsrc", 0700) && !mkdir(".finf", 0700));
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
	puts("test_finder: forks, collisions, copy, Trash, restore and symlink safety passed");
	return 0;
}

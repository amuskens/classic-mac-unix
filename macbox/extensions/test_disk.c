// SPDX-License-Identifier: GPL-2.0-or-later
/* Host test helper for macbox-extensions (macbox/extensions/test.sh),
 * linked with libhfs and its os/unix.c:
 *   test_disk make IMAGE     a 4 MB volume with a blessed System Folder,
 *                            two extensions on and one off
 *   test_disk ls IMAGE PATH  one line per item: TYPE/CREATOR NAME (D for a folder)
 *   test_disk cat IMAGE PATH FORK   print a fork (0 data, 1 resource) */
#include <hfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "test_disk: %s: %s\n", what, hfs_error ? hfs_error : "?");
		exit(1);
	}
}

static void file(hfsvol *v, const char *path, const char *type, const char *data, const char *rsrc)
{
	hfsfile *f = hfs_create(v, path, type, "test");
	check(f != NULL, path);
	check(hfs_write(f, data, strlen(data)) == strlen(data), "data");
	check(hfs_setfork(f, 1) == 0 && hfs_write(f, rsrc, strlen(rsrc)) == strlen(rsrc), "rsrc");
	check(hfs_close(f) == 0, "close");
}

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "make")) {
		FILE *z = fopen(argv[2], "w");
		check(z && !fseek(z, 4 << 20, SEEK_SET) && fputc(0, z) != EOF && !fclose(z), "image");
		check(hfs_format(argv[2], 0, 0, "MacOS", 0, NULL) == 0, "format");
		hfsvol *v = hfs_mount(argv[2], 0, HFS_MODE_RDWR);
		check(v != NULL, "mount");
		check(hfs_mkdir(v, ":System Folder") == 0, "mkdir");
		check(hfs_mkdir(v, ":System Folder:Extensions") == 0, "mkdir");
		check(hfs_mkdir(v, ":System Folder:Extensions (Disabled)") == 0, "mkdir");
		file(v, ":System Folder:System", "zsys", "", "system");
		file(v, ":System Folder:Extensions:Alpha", "INIT", "alpha data", "alpha rsrc");
		file(v, ":System Folder:Extensions:Beta", "shlb", "beta data", "beta rsrc");
		file(v, ":System Folder:Extensions (Disabled):Gamma", "INIT", "gamma", "gamma rsrc");
		file(v, ":System Folder:Extensions (Disabled):Caf\x8e", "INIT", "cafe", "cafe rsrc");
		hfsdirent e;
		check(hfs_stat(v, ":System Folder", &e) == 0, "stat");
		hfsvolent ve;
		check(hfs_vstat(v, &ve) == 0, "vstat");
		ve.blessed = e.cnid;
		check(hfs_vsetattr(v, &ve) == 0, "bless");
		check(hfs_umount(v) == 0, "umount");
		return 0;
	}
	if (argc >= 4) {
		hfsvol *v = hfs_mount(argv[2], 0, HFS_MODE_RDONLY);
		check(v != NULL, "mount");
		if (!strcmp(argv[1], "ls")) {
			hfsdir *d = hfs_opendir(v, argv[3]);
			check(d != NULL, argv[3]);
			hfsdirent e;
			while (!hfs_readdir(d, &e))
				if (e.flags & HFS_ISDIR) printf("D %s\n", e.name);
				else printf("%s/%s %s\n", e.u.file.type, e.u.file.creator, e.name);
			hfs_closedir(d);
		} else if (!strcmp(argv[1], "cat") && argc == 5) {
			hfsfile *f = hfs_open(v, argv[3]);
			check(f && hfs_setfork(f, atoi(argv[4])) == 0, argv[3]);
			char buf[4096];
			unsigned long n;
			while ((n = hfs_read(f, buf, sizeof buf)) && n != (unsigned long)-1) fwrite(buf, 1, n, stdout);
			hfs_close(f);
		}
		hfs_umount(v);
		return 0;
	}
	return 64;
}

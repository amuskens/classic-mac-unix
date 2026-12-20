#ifndef DESK_SETTINGS_H
#define DESK_SETTINGS_H
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

/* The desktop owns the settings directory. Callers supply a fixed name
 * or one derived from a validated user ID and application key. */
int settings_directory(void);

static inline int settings_save(const char *name, const char *text)
{
	int dir = settings_directory();
	if (dir < 0) return -1;
	int fd = openat(dir, "new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	int ok = fd >= 0 && dprintf(fd, "%s", text) > 0 && !fsync(fd);
	if (fd >= 0 && close(fd)) ok = 0;
	if (ok) ok = !renameat(dir, "new", dir, name);
	if (!ok) unlinkat(dir, "new", 0);
	close(dir);
	return ok ? 0 : -1;
}
#endif

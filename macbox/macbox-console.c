/*
 * macbox-console: the console and keyboard while no Mac is running, for
 * macbox-supervise (docs/crash-handling.md).
 *
 *   macbox-console text
 *       Put the console back into text mode (KDSETMODE KD_TEXT on the
 *       current VT, unblank). macbox does this itself when it quits, but
 *       not when it is killed (SIGKILL, the OOM killer, SIGTERM): the
 *       screen would keep the frozen Mac picture and nothing printed to
 *       the console would show.
 *
 *   macbox-console waitkey [SECS]
 *       Wait until the restart keys (Control-Option-Command-Escape, or
 *       Control-Command-Power) are held for 1.5 s: exit 0. After SECS
 *       seconds (default: for ever): exit 1. With no keyboard to read it
 *       just waits (exit 2 after SECS). The keyboards are read without a grab, so the keys still
 *       reach the console (a login there keeps working).
 *
 * Part of macbox (GPL v2).
 */
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/tiocl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define HOLD_MS 1500
#define MAXFD 16

static long long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int text(void)
{
	static const char *ttys[] = { "/dev/tty0", "/dev/tty1", "/dev/console" };
	int ok = 0;
	for (unsigned i = 0; i < sizeof ttys / sizeof ttys[0] && !ok; i++) {
		int fd = open(ttys[i], O_RDWR | O_NOCTTY);
		if (fd < 0)
			continue;
		if (ioctl(fd, KDSETMODE, KD_TEXT) == 0)
			ok = 1;
		char unblank = TIOCL_UNBLANKSCREEN;
		ioctl(fd, TIOCLINUX, &unblank);
		close(fd);
	}
	if (!ok)
		fprintf(stderr, "macbox-console: could not set the console to text mode\n");
	return ok ? 0 : 1;
}

static int test_bit(const unsigned long *bits, int bit)
{
	return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1;
}

static int waitkey(int secs)
{
	struct pollfd pfd[MAXFD];
	int n = 0;
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	while (d && (de = readdir(d)) != NULL && n < MAXFD) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		char path[300];
		snprintf(path, sizeof path, "/dev/input/%s", de->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		unsigned long keys[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = { 0 };
		ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
		if (!test_bit(keys, KEY_ESC) && !test_bit(keys, KEY_POWER)) {
			close(fd);
			continue;
		}
		pfd[n].fd = fd;
		pfd[n].events = POLLIN;
		n++;
	}
	if (d)
		closedir(d);
	if (!n) {
		fprintf(stderr, "macbox-console: no keyboard in /dev/input\n");
		if (secs > 0)
			sleep(secs);
		else
			for (;;)
				pause();	/* the supervisor waits for a signal */
		return 2;
	}
	int ctrl[2] = { 0 }, opt[2] = { 0 }, cmd[2] = { 0 }, esc = 0, power = 0;
	long long end = secs > 0 ? now_ms() + secs * 1000LL : 0, down = 0;
	/* keys already held when we start (e.g. while the Mac was killed):
	   seed from the devices' current key state */
	for (int i = 0; i < n; i++) {
		unsigned long st[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = { 0 };
		if (ioctl(pfd[i].fd, EVIOCGKEY(sizeof st), st) < 0)
			continue;
		ctrl[0] |= test_bit(st, KEY_LEFTCTRL); ctrl[1] |= test_bit(st, KEY_RIGHTCTRL);
		opt[0] |= test_bit(st, KEY_LEFTALT); opt[1] |= test_bit(st, KEY_RIGHTALT);
		cmd[0] |= test_bit(st, KEY_LEFTMETA); cmd[1] |= test_bit(st, KEY_RIGHTMETA);
		esc |= test_bit(st, KEY_ESC); power |= test_bit(st, KEY_POWER);
	}
	{
		int c = ctrl[0] || ctrl[1], o = opt[0] || opt[1], m = cmd[0] || cmd[1];
		if (c && m && ((o && esc) || power))
			down = now_ms();
	}
	for (;;) {
		long long t = now_ms();
		if (down && t - down >= HOLD_MS)
			return 0;
		if (end && t >= end)
			return 1;
		int wait = 100;
		if (poll(pfd, n, wait) <= 0)
			continue;
		for (int i = 0; i < n; i++) {
			if ((pfd[i].revents & (POLLERR | POLLHUP | POLLNVAL)) && !(pfd[i].revents & POLLIN)) {
				/* the device went away (unplugged): drop it, or poll
				   returns at once for ever */
				close(pfd[i].fd);
				pfd[i--] = pfd[--n];
				if (!n) {
					fprintf(stderr, "macbox-console: no keyboard left\n");
					if (end) {
						long long left = end - now_ms();
						if (left > 0)
							sleep((unsigned)((left + 999) / 1000));
						return 1;
					}
					for (;;)
						pause();
				}
				continue;
			}
			if (!(pfd[i].revents & POLLIN))
				continue;
			struct input_event e;
			while (read(pfd[i].fd, &e, sizeof e) == sizeof e) {
				if (e.type != EV_KEY)
					continue;
				int v = e.value != 0;
				switch (e.code) {
				case KEY_LEFTCTRL: ctrl[0] = v; break;
				case KEY_RIGHTCTRL: ctrl[1] = v; break;
				case KEY_LEFTALT: opt[0] = v; break;
				case KEY_RIGHTALT: opt[1] = v; break;
				case KEY_LEFTMETA: cmd[0] = v; break;
				case KEY_RIGHTMETA: cmd[1] = v; break;
				case KEY_ESC: esc = v; break;
				case KEY_POWER: power = v; break;
				}
				int c = ctrl[0] || ctrl[1], o = opt[0] || opt[1], m = cmd[0] || cmd[1];
				int combo = c && m && ((o && esc) || power);
				if (combo && !down)
					down = now_ms();
				else if (!combo)
					down = 0;
			}
		}
	}
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "text"))
		return text();
	if (argc >= 2 && !strcmp(argv[1], "waitkey"))
		return waitkey(argc >= 3 ? atoi(argv[2]) : 0);
	fprintf(stderr, "usage: macbox-console text | waitkey [SECS]\n");
	return 2;
}

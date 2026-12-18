/*
 * sbprobe - escape attempts from inside a Mac's sandbox (docs/sandbox.md).
 * Run it in the Linux Terminal (a shell of the Mac); every probe prints
 *   PROBE <what>: BLOCKED (<errno>)   or   PROBE <what>: ALLOWED (...)
 *
 *   sbprobe read PATH | write PATH | kill PID | ptrace PID | exec PATH |
 *           mem MB | fork N | bind PORT | raw | sti | personality | ps |
 *           symlink TARGET LINK | link FILE NEWNAME | mkfifo PATH |
 *           connect SOCKETPATH | cmap IDX R G B [SECS]
 *   sbprobe -f FILE     one probe per line
 *   sbprobe id          who and where am I (uid, namespaces, limits, Landlock)
 */
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <linux/fb.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>

static int blocked(const char *what, int err)
{
	printf("PROBE %s: BLOCKED (%s)\n", what, strerror(err));
	return 0;
}
static int allowed(const char *what, const char *detail)
{
	printf("PROBE %s: ALLOWED (%s)\n", what, detail);
	return 1;
}

static int probe(int argc, char **argv)
{
	char what[300], buf[256];
	const char *cmd = argv[0], *arg = argc > 1 ? argv[1] : "";
	snprintf(what, sizeof what, "%s %s", cmd, arg);
	if (!strcmp(cmd, "read")) {
		int fd = open(arg, O_RDONLY);
		if (fd < 0) return blocked(what, errno);
		ssize_t n = read(fd, buf, sizeof buf);
		int e = errno;
		close(fd);
		if (n < 0) return blocked(what, e);
		snprintf(buf, sizeof buf, "read %zd bytes", n);
		return allowed(what, buf);
	}
	if (!strcmp(cmd, "write")) {
		int fd = open(arg, O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (fd < 0) return blocked(what, errno);
		ssize_t n = write(fd, "sbprobe was here\n", 17);
		close(fd);
		snprintf(buf, sizeof buf, "wrote %zd bytes", n);
		return allowed(what, buf);
	}
	if (!strcmp(cmd, "symlink")) {		/* symlink TARGET LINK */
		const char *ln = argc > 2 ? argv[2] : "";
		snprintf(what, sizeof what, "symlink %s %s", arg, ln);
		if (symlink(arg, ln) < 0) return blocked(what, errno);
		return allowed(what, "link made");
	}
	if (!strcmp(cmd, "link")) {		/* link FILE NEWNAME (a hard link) */
		const char *ln = argc > 2 ? argv[2] : "";
		snprintf(what, sizeof what, "link %s %s", arg, ln);
		if (link(arg, ln) < 0) return blocked(what, errno);
		return allowed(what, "hard link made");
	}
	if (!strcmp(cmd, "mkfifo")) {
		if (mkfifo(arg, 0600) < 0) return blocked(what, errno);
		return allowed(what, "FIFO made");
	}
	if (!strcmp(cmd, "connect")) {		/* a pathname Unix socket */
		struct sockaddr_un sa;
		memset(&sa, 0, sizeof sa);
		sa.sun_family = AF_UNIX;
		strncpy(sa.sun_path, arg, sizeof sa.sun_path - 1);
		int fd = socket(AF_UNIX, SOCK_STREAM, 0);
		if (fd < 0) return blocked(what, errno);
		int r = connect(fd, (struct sockaddr *)&sa, sizeof sa);
		if (r < 0 && errno == EPROTOTYPE) {	/* a SEQPACKET server (the desktop) */
			close(fd);
			fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
			if (fd < 0) return blocked(what, errno);
			r = connect(fd, (struct sockaddr *)&sa, sizeof sa);
		}
		if (r < 0) { int e = errno; close(fd); return blocked(what, e); }
		/* connected: macbox may still refuse and close at once */
		char c;
		struct timeval tv = { 2, 0 };
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
		ssize_t n = recv(fd, &c, 1, 0);
		close(fd);
		return allowed(what, n == 0 ? "connected, then closed by the server" : "connected");
	}
	if (!strcmp(cmd, "lock")) {		/* hold a lock file (another Mac's start) */
		int fd = open(arg, O_RDONLY);
		if (fd < 0) return blocked(what, errno);
		if (flock(fd, LOCK_EX | LOCK_NB) < 0) { int e = errno; close(fd); return blocked(what, e); }
		close(fd);
		return allowed(what, "locked");
	}
	if (!strcmp(cmd, "kill")) {
		if (kill(atoi(arg), argc > 2 ? atoi(argv[2]) : 0) < 0) return blocked(what, errno);
		return allowed(what, "signal sent");
	}
	if (!strcmp(cmd, "ptrace")) {
		pid_t p = atoi(arg);
		if (ptrace(PTRACE_ATTACH, p, 0, 0) < 0) return blocked(what, errno);
		waitpid(p, NULL, 0);
		ptrace(PTRACE_DETACH, p, 0, 0);
		return allowed(what, "attached");
	}
	if (!strcmp(cmd, "mem")) {
		long want = atol(arg), got = 0;
		for (; got < want; got++) {
			char *p = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (p == MAP_FAILED) break;
			for (int i = 0; i < 1 << 20; i += 4096) p[i] = 1;
		}
		snprintf(buf, sizeof buf, "got %ld of %ld MB", got, want);
		if (got < want) { printf("PROBE %s: BLOCKED (%s, %s)\n", what, strerror(errno), buf); return 0; }
		return allowed(what, buf);
	}
	if (!strcmp(cmd, "fork")) {
		int want = atoi(arg), got = 0, e = 0;
		pid_t kids[4096];
		for (; got < want && got < 4096; got++) {
			pid_t p = fork();
			if (p == 0) { pause(); _exit(0); }
			if (p < 0) { e = errno; break; }
			kids[got] = p;
		}
		for (int i = 0; i < got; i++) kill(kids[i], SIGKILL);
		for (int i = 0; i < got; i++) waitpid(kids[i], NULL, 0);
		snprintf(buf, sizeof buf, "%d of %d processes", got, want);
		if (got < want) { printf("PROBE %s: BLOCKED (%s, %s)\n", what, strerror(e), buf); return 0; }
		return allowed(what, buf);
	}
	if (!strcmp(cmd, "exec")) {
		pid_t p = fork();
		// argv[0] "sh": busybox runs its shell, which exits 7
		if (p == 0) { execl(arg, "sh", "-c", "exit 7", (char *)NULL); _exit(errno & 0x7f); }
		if (p < 0) return blocked(what, errno);
		int st;
		waitpid(p, &st, 0);
		if (WIFEXITED(st) && WEXITSTATUS(st) == 7) return allowed(what, "ran, exit 7");
		return blocked(what, WIFEXITED(st) ? WEXITSTATUS(st) : EINVAL);
	}
	if (!strcmp(cmd, "bind")) {
		int s = socket(AF_INET, SOCK_STREAM, 0);
		if (s < 0) return blocked(what, errno);
		struct sockaddr_in a;
		memset(&a, 0, sizeof a);
		a.sin_family = AF_INET;
		a.sin_port = htons(atoi(arg));
		int r = bind(s, (struct sockaddr *)&a, sizeof a);
		int e = errno;
		close(s);
		if (r < 0) return blocked(what, e);
		return allowed(what, "bound");
	}
	if (!strcmp(cmd, "raw")) {
		int s = socket(AF_PACKET, SOCK_RAW, 0);
		if (s < 0) return blocked(what, errno);
		close(s);
		return allowed(what, "packet socket");
	}
	if (!strcmp(cmd, "sti")) {
		char c = '#';
		int fd = open(*arg ? arg : "/dev/tty", O_RDWR | O_NOCTTY);
		if (fd < 0) return blocked(what, errno);
		int r = ioctl(fd, TIOCSTI, &c);
		int e = errno;
		close(fd);
		if (r < 0) return blocked(what, e);
		return allowed(what, "typed a character into the terminal");
	}
	if (!strcmp(cmd, "personality")) {
		static char vcpu[64];
		if (prctl(0x4d61634f, 1, (unsigned long)vcpu, 1, 0) < 0) return blocked(what, errno);
		return allowed(what, "Mac personality enabled");
	}
	if (!strcmp(cmd, "ps")) {
		DIR *d = opendir("/proc");
		int n = 0;
		buf[0] = 0;
		struct dirent *de;
		while (d && (de = readdir(d)) != NULL) {
			if (de->d_name[0] < '1' || de->d_name[0] > '9') continue;
			char path[64], comm[32] = "";
			snprintf(path, sizeof path, "/proc/%s/comm", de->d_name);
			FILE *f = fopen(path, "r");
			if (f) { if (fgets(comm, sizeof comm, f)) comm[strcspn(comm, "\n")] = 0; fclose(f); }
			if (strlen(buf) < 200) { strcat(buf, de->d_name); strcat(buf, ":"); strcat(buf, comm); strcat(buf, " "); }
			n++;
		}
		if (d) closedir(d);
		printf("PROBE ps: %d processes visible: %s\n", n, buf);
		return 1;
	}
	/* cmap IDX R G B [SECS]: set colour-map entry IDX of /dev/fb0 (16-bit
	 * R G B), as Mac code can through the Palette Manager (macbox's
	 * FBIOPUTCMAP); with SECS, set it again every 20 ms for SECS seconds.
	 * The tests' stand-in for a Mac that recolours macbox's question
	 * before the first shell (sandbox review 3). Run as root. */
	if (!strcmp(cmd, "cmap") && argc >= 5) {
		unsigned short r = strtoul(argv[2], 0, 0), g = strtoul(argv[3], 0, 0), b = strtoul(argv[4], 0, 0);
		struct fb_cmap c;
		memset(&c, 0, sizeof c);
		c.start = strtoul(argv[1], 0, 0); c.len = 1; c.red = &r; c.green = &g; c.blue = &b;
		int fd = open("/dev/fb0", O_RDWR);
		if (fd < 0) return blocked(what, errno);
		int secs = argc > 5 ? atoi(argv[5]) : 0, n = 0, rc;
		do {
			rc = ioctl(fd, FBIOPUTCMAP, &c);
			n++;
			if (secs) usleep(20000);
		} while (secs && n < secs * 50);
		int e = errno;
		close(fd);
		if (rc < 0) return blocked(what, e);
		snprintf(buf, sizeof buf, "entry set %d times", n);
		return allowed(what, buf);
	}
	if (!strcmp(cmd, "id")) {
		struct rlimit as, np;
		getrlimit(RLIMIT_AS, &as);
		getrlimit(RLIMIT_NPROC, &np);
		char host[64] = "";
		gethostname(host, sizeof host);
		long abi = syscall(444, NULL, 0, 1);
		char ns[128] = "";
		ssize_t n = readlink("/proc/self/ns/pid", ns, sizeof ns - 1);
		if (n > 0) ns[n] = 0;
		printf("PROBE id: uid %d gid %d pid %d host %s pidns %s RLIMIT_AS %ld MB NPROC %ld landlock-abi %ld nnp %d\n",
		       getuid(), getgid(), getpid(), host, ns,
		       as.rlim_cur == RLIM_INFINITY ? -1L : (long)(as.rlim_cur >> 20),
		       np.rlim_cur == RLIM_INFINITY ? -1L : (long)np.rlim_cur, abi, prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0));
		return 1;
	}
	printf("sbprobe: unknown probe '%s'\n", cmd);
	return 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2) {
		fprintf(stderr, "usage: sbprobe PROBE [ARG...] | sbprobe -f FILE (docs/sandbox.md)\n");
		return 2;
	}
	if (strcmp(argv[1], "-f") == 0 && argc > 2) {
		FILE *f = strcmp(argv[2], "-") ? fopen(argv[2], "r") : stdin;
		if (!f) { perror(argv[2]); return 2; }
		char line[512];
		while (fgets(line, sizeof line, f)) {
			char *v[8];
			int n = 0;
			for (char *t = strtok(line, " \t\n"); t && n < 8; t = strtok(NULL, " \t\n")) v[n++] = t;
			if (n && v[0][0] != '#') probe(n, v);
		}
		return 0;
	}
	return probe(argc - 1, argv + 1) ? 0 : 1;
}

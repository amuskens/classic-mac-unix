/*
 * mountgrant-probe - does a mount added under an allowed folder reach a
 * process that is already inside a Landlock domain? (docs/volume-grants.md)
 *
 * The Mac's sandbox is fixed when it starts: Landlock only narrows. To give
 * a running Mac a new place (the home folder, a CD), root mounts it under a
 * folder the Mac's domain already allows, in the Mac's private mount
 * namespace. This probe checks, on the running kernel, that this works and
 * that it can be taken back:
 *
 *   a child unshares its mount namespace, makes it private, allows only
 *   BASE/allowed and enters the Landlock domain, as macbox does. The parent
 *   (root, outside) then mounts BASE/src on BASE/allowed/Home in the
 *   child's namespace, read-write and read-only, and unmounts it; after
 *   each step the child says what it can open.
 *
 * Run as root: mountgrant-probe [BASE]   (default /tmp/mountgrant)
 * Prints one line per check and "PASS" or "FAIL"; exit status 0 or 1.
 *
 * (C) 2026 apple-linux project, GPL v2 or later.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/landlock.h>

#ifndef __NR_open_tree
#define __NR_open_tree 428
#endif
#ifndef __NR_move_mount
#define __NR_move_mount 429
#endif
#ifndef __NR_mount_setattr
#define __NR_mount_setattr 442
#endif
#ifndef OPEN_TREE_CLONE
#define OPEN_TREE_CLONE 1
#endif
#ifndef MOVE_MOUNT_F_EMPTY_PATH
#define MOVE_MOUNT_F_EMPTY_PATH 4
#endif
#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#ifndef AT_RECURSIVE
#define AT_RECURSIVE 0x8000
#endif
#define ATTR_RDONLY 0x00000001
#define ATTR_NOSUID 0x00000002
#define ATTR_NODEV  0x00000004
#define ATTR_NOEXEC 0x00000008
struct probe_mount_attr { unsigned long long attr_set, attr_clr, propagation, userns_fd; };

static char base[200];
static int failed;

static void check(const char *what, int ok, const char *detail)
{
	printf("%s: %s%s%s\n", ok ? "ok  " : "FAIL", what, detail && *detail ? " - " : "", detail ? detail : "");
	if (!ok) failed = 1;
}

static void path(char *out, const char *rel)
{
	snprintf(out, 300, "%s/%s", base, rel);
}

/* What the confined child finds: errno of each try, 0 for success */
struct seen {
	int via_mount;		/* open allowed/Home/hello for reading */
	int direct;		/* open src/hello by its own path */
	int create;		/* make allowed/Home/made */
	int own_mount;		/* the child mounting something itself */
	int own_umount;		/* the child unmounting allowed/Home */
};

static int try_open(const char *rel, int flags)
{
	char p[300];
	path(p, rel);
	int fd = open(p, flags | O_CLOEXEC, 0644);
	if (fd < 0)
		return errno;
	close(fd);
	return 0;
}

static void child(int cmd, int out)
{
	char allowed[300], p[300], q[300];
	path(allowed, "allowed");
	if (unshare(CLONE_NEWNS) < 0 || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
		_exit(10);
	struct landlock_ruleset_attr ra;
	memset(&ra, 0, sizeof ra);
	int abi = syscall(__NR_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
	if (abi < 1)
		_exit(11);
	ra.handled_access_fs = (1ULL << 13) - 1;		/* ABI 1 */
	if (abi >= 2) ra.handled_access_fs |= LANDLOCK_ACCESS_FS_REFER;
	if (abi >= 3) ra.handled_access_fs |= LANDLOCK_ACCESS_FS_TRUNCATE;
	int rs = syscall(__NR_landlock_create_ruleset, &ra, 8, 0);
	struct landlock_path_beneath_attr pb;
	pb.allowed_access = ra.handled_access_fs;
	pb.parent_fd = open(allowed, O_PATH | O_CLOEXEC);
	if (rs < 0 || pb.parent_fd < 0 || syscall(__NR_landlock_add_rule, rs, LANDLOCK_RULE_PATH_BENEATH, &pb, 0) < 0)
		_exit(12);
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0 || syscall(__NR_landlock_restrict_self, rs, 0) < 0)
		_exit(13);
	char c;
	while (read(cmd, &c, 1) == 1) {
		struct seen s;
		s.via_mount = try_open("allowed/Home/hello", O_RDONLY);
		s.direct = try_open("src/hello", O_RDONLY);
		s.create = try_open("allowed/Home/made", O_WRONLY | O_CREAT);
		path(p, "src");
		path(q, "allowed/Own");
		s.own_mount = mount(p, q, NULL, MS_BIND, NULL) < 0 ? errno : 0;
		path(q, "allowed/Home");
		s.own_umount = c == 'u' ? (umount2(q, MNT_DETACH) < 0 ? errno : 0) : -1;
		if (write(out, &s, sizeof s) != sizeof s)
			_exit(14);
	}
	_exit(0);
}

static int cmd_fd, out_fd;
static struct seen ask(char c)
{
	struct seen s;
	memset(&s, 0xff, sizeof s);
	if (write(cmd_fd, &c, 1) != 1 || read(out_fd, &s, sizeof s) != sizeof s)
		check("the confined child answers", 0, "");
	return s;
}

/* In a short-lived process that joins the child's mount namespace:
 * mount (the tree TREE, or SRC cloned there) on allowed/Home, or unmount it.
 * Returns the errno, 0 for success. */
static int in_namespace(pid_t pid, int tree, int clone_inside, int readonly, int unmount)
{
	pid_t h = fork();
	if (h == 0) {
		char ns[64], p[300], src[300];
		snprintf(ns, sizeof ns, "/proc/%d/ns/mnt", (int)pid);
		int fd = open(ns, O_RDONLY | O_CLOEXEC);
		if (fd < 0 || setns(fd, CLONE_NEWNS) < 0)
			_exit(errno ? errno : 99);
		path(p, "allowed/Home");
		if (unmount)
			_exit(umount2(p, MNT_DETACH) < 0 ? errno : 0);
		if (clone_inside) {
			path(src, "src");
			tree = syscall(__NR_open_tree, AT_FDCWD, src, OPEN_TREE_CLONE | O_CLOEXEC);
			if (tree < 0)
				_exit(errno);
		}
		struct probe_mount_attr a;
		memset(&a, 0, sizeof a);
		a.attr_set = ATTR_NOSUID | ATTR_NODEV | ATTR_NOEXEC | (readonly ? ATTR_RDONLY : 0);
		if (syscall(__NR_mount_setattr, tree, "", AT_EMPTY_PATH | AT_RECURSIVE, &a, sizeof a) < 0)
			_exit(errno);
		_exit(syscall(__NR_move_mount, tree, "", AT_FDCWD, p, MOVE_MOUNT_F_EMPTY_PATH) < 0 ? errno : 0);
	}
	int st = 0;
	waitpid(h, &st, 0);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 98;
}

static const char *err(int e)
{
	static char b[4][48];
	static int i;
	char *o = b[i++ & 3];
	snprintf(o, 48, "%s", e == 0 ? "allowed" : e == -1 ? "not tried" : strerror(e));
	return o;
}

int main(int argc, char **argv)
{
	char p[300], line[200];
	snprintf(base, sizeof base, "%s", argc > 1 ? argv[1] : "/tmp/mountgrant");
	mkdir(base, 0755);
	const char *dirs[] = { "allowed", "allowed/Home", "allowed/Own", "src" };
	for (int i = 0; i < 4; i++) {
		path(p, dirs[i]);
		mkdir(p, 0755);
	}
	path(p, "src/hello");
	int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || write(fd, "hello\n", 6) != 6) {
		perror(p);
		return 2;
	}
	close(fd);
	path(p, "src/made");
	unlink(p);

	int c2p[2], p2c[2];
	if (pipe(c2p) < 0 || pipe(p2c) < 0)
		return 2;
	pid_t pid = fork();
	if (pid == 0) {
		close(p2c[1]);
		close(c2p[0]);
		child(p2c[0], c2p[1]);
	}
	close(p2c[0]);
	close(c2p[1]);
	cmd_fd = p2c[1];
	out_fd = c2p[0];

	/* 1. nothing mounted: the child reaches nothing of src */
	struct seen s = ask('c');
	snprintf(line, sizeof line, "through the folder: %s; by its own path: %s", err(s.via_mount), err(s.direct));
	check("before the grant, src is out of reach", s.via_mount == ENOENT && s.direct == EACCES, line);
	check("the confined child cannot mount", s.own_mount != 0, err(s.own_mount));

	/* 2. granted from outside: a tree cloned in root's namespace, moved
	 *    into the child's */
	path(p, "src");
	int tree = syscall(__NR_open_tree, AT_FDCWD, p, OPEN_TREE_CLONE | O_CLOEXEC);
	int e = tree < 0 ? errno : in_namespace(pid, tree, 0, 0, 0);
	const char *how = "a tree cloned outside";
	if (e) {
		/* some kernels refuse a tree from another namespace: clone it inside */
		printf("note: moving a tree cloned outside: %s; cloning it inside the namespace\n", err(e));
		e = in_namespace(pid, -1, 1, 0, 0);
		how = "a tree cloned inside the namespace";
	}
	if (tree >= 0) close(tree);
	snprintf(line, sizeof line, "%s: %s", how, err(e));
	check("root mounts src under the allowed folder in the child's namespace", e == 0, line);
	s = ask('c');
	snprintf(line, sizeof line, "read: %s; create: %s; by its own path: %s", err(s.via_mount), err(s.create), err(s.direct));
	check("after the grant, the child reads and writes through the folder only",
	      s.via_mount == 0 && s.create == 0 && s.direct == EACCES, line);
	path(p, "allowed/Home/hello");
	check("root's own namespace does not see the mount", access(p, F_OK) < 0 && errno == ENOENT, "");

	/* 3. the child cannot take the mount away itself; root can */
	s = ask('u');
	check("the confined child cannot unmount it", s.own_umount != 0, err(s.own_umount));
	e = in_namespace(pid, -1, 0, 0, 1);
	check("root unmounts it", e == 0, err(e));
	s = ask('c');
	snprintf(line, sizeof line, "through the folder: %s; by its own path: %s", err(s.via_mount), err(s.direct));
	check("after the revocation, src is out of reach again", s.via_mount == ENOENT && s.direct == EACCES, line);

	/* 4. a read-only grant */
	path(p, "src/made");
	unlink(p);
	e = in_namespace(pid, -1, 1, 1, 0);
	check("root mounts src read-only", e == 0, err(e));
	s = ask('c');
	snprintf(line, sizeof line, "read: %s; create: %s", err(s.via_mount), err(s.create));
	check("a read-only grant can be read and not written", s.via_mount == 0 && s.create == EROFS, line);
	in_namespace(pid, -1, 0, 0, 1);

	close(cmd_fd);
	int st = 0;
	waitpid(pid, &st, 0);
	check("the confined child ran to the end", WIFEXITED(st) && WEXITSTATUS(st) == 0, "");
	printf("%s\n", failed ? "FAIL" : "PASS");
	return failed;
}

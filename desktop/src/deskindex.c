/* deskindex.c - the per-user file indexer behind Finder search
 * (docs/search.md). The session starts it as the user (etc/desk/session).
 *
 * It keeps a tree of Home, the MacBox application profiles and mounted
 * local volumes in memory, writes it to ~/.cache/finder/index (a
 * temporary file and a rename) and keeps it current with inotify. It
 * runs at idle CPU and I/O priority and sleeps in poll() with no timeout
 * when nothing changes. Finder notices a new index with inotify on the
 * folder, so neither side polls.
 *
 * The tree and its file are portable C (the host tests build an index
 * with fidx_build); the daemon loop is Linux only. */
#define _GNU_SOURCE
#include "findindex.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <mntent.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/vfs.h>
#include <sys/xattr.h>
#endif

#define PATH_MAX_IX 1024

typedef struct {
	uint32_t parent, child, next;	/* tree links, FIDX_NONE at the end */
	uint32_t name;			/* offset in pool */
	uint32_t size, mtime;
	int32_t wd;			/* folders: inotify watch or -1 */
	char type[4];
	uint8_t len, kind, flags;	/* len 0: a free node */
	uint8_t state;			/* N_* */
} Node;
enum { N_DIR = 1, N_NEW = 2, N_QUEUED = 4, N_DIRTY = 8, N_RANKED = 16 };
/* Queue entries: a node id and what to do with it. */
enum { Q_CRAWL = 0, Q_VERIFY = 1u << 30, Q_RESCAN = 2u << 30, Q_CHECK = 3u << 30, Q_MODE = 3u << 30 };

static Node *node;
static uint32_t nnodes, capnodes, freelist = FIDX_NONE, nlive, max_nodes = 1000000;
static uint32_t roots = FIDX_NONE;	/* list of root nodes through next */
static char *pool;
static uint32_t poolused, poolcap, garbage;
static uint32_t *queue, qhead, qtail, qcap;
static uint32_t *dirty, ndirty, capdirty;
static uint32_t *order, norder;		/* live nodes in Finder's name order */
static int changed, full;		/* the tree differs from the file; node limit hit */
static uint32_t verify_since;		/* VERIFY rescans folders changed at or after this */
static int ifd = -1;
static long watches, watch_budget;
static uint32_t *wdnode;
static int capwd;

/* ------------------------------------------------------------ nodes */

static int pool_add(const char *name, int len, uint32_t *off)
{
	if (poolused + len > poolcap) {
		uint32_t cap = poolcap ? poolcap : 65536;
		while (cap < poolused + len) cap += cap / 2;
		char *more = realloc(pool, cap);
		if (!more) return -1;
		pool = more;
		poolcap = cap;
	}
	memcpy(pool + poolused, name, len);
	*off = poolused;
	poolused += len;
	return 0;
}
/* Names of removed nodes stay in the pool until half of it is waste. */
static __attribute__((unused)) void pool_compact(void)
{
	if (garbage < 65536 || garbage < poolused / 2) return;
	char *fresh = malloc(poolused - garbage + 1);
	if (!fresh) return;
	uint32_t used = 0;
	for (uint32_t k = 0; k < nnodes; k++) {
		if (!node[k].len) continue;
		memcpy(fresh + used, pool + node[k].name, node[k].len);
		node[k].name = used;
		used += node[k].len;
	}
	free(pool);
	pool = fresh;
	poolused = poolcap = used;
	garbage = 0;
}
static uint32_t node_new(uint32_t parent, const char *name, int len)
{
	if (len < 1 || len > 255 || nlive >= max_nodes) {
		if (nlive >= max_nodes) full = 1;
		return FIDX_NONE;
	}
	uint32_t id;
	if (freelist != FIDX_NONE) {
		id = freelist;
		freelist = node[id].next;
	} else {
		if (nnodes == capnodes) {
			uint32_t cap = capnodes ? capnodes + capnodes / 2 : 1024;
			Node *more = realloc(node, cap * sizeof *more);
			if (!more) return FIDX_NONE;
			node = more;
			capnodes = cap;
		}
		id = nnodes++;
	}
	Node *n = node + id;
	memset(n, 0, sizeof *n);
	n->parent = parent;
	n->child = n->next = FIDX_NONE;
	n->wd = -1;
	n->state = N_NEW;
	if (pool_add(name, len, &n->name)) {
		n->next = freelist;
		freelist = id;
		return FIDX_NONE;
	}
	n->len = len;
	nlive++;
	changed = 1;
	return id;
}
static void unwatch(uint32_t id)
{
#ifdef __linux__
	Node *n = node + id;
	if (n->wd < 0) return;
	if (ifd >= 0) inotify_rm_watch(ifd, n->wd);
	if (n->wd < capwd) wdnode[n->wd] = FIDX_NONE;
	n->wd = -1;
	watches--;
#else
	(void)id;
#endif
}
/* Free a node and everything below it. The caller unlinks it. */
static void free_tree(uint32_t id)
{
	uint32_t *stack = NULL, depth = 0, cap = 0;
	uint32_t x = id;
	for (;;) {
		for (uint32_t c = node[x].child; c != FIDX_NONE; c = node[c].next) {
			if (depth == cap) {
				uint32_t *more = realloc(stack, (cap = cap ? cap * 2 : 64) * sizeof *more);
				if (!more) break;	/* leak the rest rather than crash */
				stack = more;
			}
			stack[depth++] = c;
		}
		unwatch(x);
		garbage += node[x].len;
		node[x].len = 0;
		node[x].state = 0;
		node[x].child = FIDX_NONE;
		node[x].next = freelist;
		freelist = x;
		nlive--;
		if (!depth) break;
		x = stack[--depth];
	}
	free(stack);
	changed = 1;
}
static int node_path(uint32_t id, char *out)
{
	uint32_t chain[64];
	int depth = 0;
	for (uint32_t k = id; k != FIDX_NONE; k = node[k].parent) {
		if (depth == 64) return -1;
		chain[depth++] = k;
	}
	size_t used = 0;
	while (depth--) {
		Node *n = node + chain[depth];
		int slash = used && out[used - 1] != '/';
		if (used + slash + n->len + 1 > PATH_MAX_IX) return -1;
		if (slash) out[used++] = '/';
		memcpy(out + used, pool + n->name, n->len);
		used += n->len;
	}
	out[used] = 0;
	return 0;
}

static int enqueue(uint32_t id, uint32_t mode)
{
	if (node[id].state & N_QUEUED) return 0;
	if (qtail == qcap) {
		if (qhead) {
			memmove(queue, queue + qhead, (qtail - qhead) * sizeof *queue);
			qtail -= qhead;
			qhead = 0;
		}
		if (qtail == qcap) {
			uint32_t cap = qcap ? qcap * 2 : 256;
			uint32_t *more = realloc(queue, cap * sizeof *more);
			if (!more) return -1;
			queue = more;
			qcap = cap;
		}
	}
	queue[qtail++] = id | mode;
	node[id].state |= N_QUEUED;
	return 0;
}

/* ------------------------------------------------------------ scanning */

static int watch(uint32_t id, const char *path)
{
#ifdef __linux__
	Node *n = node + id;
	if (ifd < 0 || n->wd >= 0 || watches >= watch_budget) return 0;
	int wd = inotify_add_watch(ifd, path, IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
	                           IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF |
	                           IN_ONLYDIR | IN_DONT_FOLLOW);
	if (wd < 0) {
		/* The kernel's per-user limit: keep what we have, freshen the
		 * rest when Finder asks (SIGUSR1). */
		if (errno == ENOSPC) watch_budget = watches;
		return -1;
	}
	if (wd >= capwd) {
		int cap = capwd ? capwd : 256;
		while (cap <= wd) cap *= 2;
		uint32_t *more = realloc(wdnode, cap * sizeof *more);
		if (!more) {
			inotify_rm_watch(ifd, wd);
			return -1;
		}
		for (int k = capwd; k < cap; k++) more[k] = FIDX_NONE;
		wdnode = more;
		capwd = cap;
	}
	wdnode[wd] = id;
	n->wd = wd;
	watches++;
#else
	(void)id;
	(void)path;
#endif
	return 0;
}

/* Mac volumes hide their bookkeeping files. */
static int skipped(const char *name)
{
	static const char *const hidden[] = {"Desktop DB", "Desktop DF", "TheVolumeSettingsFolder",
		"TheFindByContentFolder", "Temporary Items", "Network Trash Folder", "lost+found", NULL};
	if (name[0] == '.') return 1;
	for (const char *p = name; *p; p++)
		if ((unsigned char)*p < 32) return 1;
	for (int k = 0; hidden[k]; k++)
		if (!strcmp(name, hidden[k])) return 1;
	return 0;
}
static __attribute__((unused)) int remote_fs(long type)
{
	/* CIFS, SMB2, SMB, NFS, FUSE (sshfs and friends), CODA, AFS */
	return type == (long)0xFF534D42 || type == (long)0xFE534D42 || type == 0x517B || type == 0x6969 ||
	       type == 0x65735546 || type == 0x73757245 || type == 0x5346414F;
}

typedef struct {
	char *text;
	uint32_t *off;
	uint32_t n, cap, used, room;
	int finf, hfs;
	dev_t dev;
	const char *path;
} Listing;
static const char *sort_pool;
static int by_text(const void *a, const void *b)
{
	return strcmp(sort_pool + *(const uint32_t *)a, sort_pool + *(const uint32_t *)b);
}
static int node_cmp(uint32_t id, const char *name)
{
	Node *n = node + id;
	size_t l = strlen(name);
	int c = memcmp(pool + n->name, name, n->len < l ? n->len : l);
	return c ? c : (int)n->len - (int)l;
}
static int by_node(const void *a, const void *b)
{
	Node *x = node + *(const uint32_t *)a, *y = node + *(const uint32_t *)b;
	int c = memcmp(pool + x->name, pool + y->name, x->len < y->len ? x->len : y->len);
	return c ? c : (int)x->len - (int)y->len;
}
static int list_dir(int fd, Listing *l)
{
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return -1;
	}
	struct dirent *e;
	while ((e = readdir(d))) {
		const char *name = e->d_name;
		if (!strcmp(name, ".finf")) l->finf = 1;
		if (skipped(name)) continue;
		size_t len = strlen(name) + 1;
		if (l->used + len > l->room) {
			uint32_t room = l->room ? l->room * 2 : 4096;
			while (room < l->used + len) room *= 2;
			char *more = realloc(l->text, room);
			if (!more) break;
			l->text = more;
			l->room = room;
		}
		if (l->n == l->cap) {
			uint32_t cap = l->cap ? l->cap * 2 : 64;
			uint32_t *more = realloc(l->off, cap * sizeof *more);
			if (!more) break;
			l->off = more;
			l->cap = cap;
		}
		memcpy(l->text + l->used, name, len);
		l->off[l->n++] = l->used;
		l->used += len;
	}
	closedir(d);
	sort_pool = l->text;
	if (l->n > 1) qsort(l->off, l->n, sizeof *l->off, by_text);
	return 0;
}

static uint32_t sat32(long long v) { return v < 0 ? 0 : v > 0xffffffffLL ? 0xffffffffu : (uint32_t)v; }
/* Fill n from the item called name in dir. 0, or -1 to drop the item. */
static int describe(uint32_t id, int dir, const char *name, const Listing *l)
{
	Node *n = node + id;
	struct stat st;
	if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW)) return -1;
	int isdir = S_ISDIR(st.st_mode), islink = S_ISLNK(st.st_mode);
	if (!isdir && !islink && !S_ISREG(st.st_mode)) return -1;
#ifdef __linux__
	if (isdir && st.st_dev != l->dev) {
		/* Another filesystem inside Home: never walk into a server. */
		struct statfs fs;
		int sub = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		int remote = sub < 0 || fstatfs(sub, &fs) || remote_fs(fs.f_type);
		if (sub >= 0) close(sub);
		if (remote) return -1;
	}
#endif
	char type[4] = {0};
	int flags = 0;
	if (S_ISREG(st.st_mode) && l->finf) {
		/* Finder info beside Unix files (docs/filesystem.md): type at 0,
		 * flags at 8, Invisible is 0x4000. */
		char side[300];
		unsigned char fi[16];
		snprintf(side, sizeof side, ".finf/%s", name);
		int fd = openat(dir, side, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) {
			if (read(fd, fi, 16) == 16) {
				memcpy(type, fi, 4);
				if ((fi[8] << 8 | fi[9]) & 0x4000) flags |= FF_INVISIBLE;
			}
			close(fd);
		}
	}
#ifdef __linux__
	else if (S_ISREG(st.st_mode) && l->hfs) {
		/* Linux's HFS shows the type as an attribute. */
		char path[PATH_MAX_IX + 256];
		snprintf(path, sizeof path, "%s/%s", l->path, name);
		if (lgetxattr(path, "hfs.type", type, 4) != 4) memset(type, 0, 4);
	}
#endif
	if (!memcmp(type, "????", 4) || !memcmp(type, "    ", 4)) memset(type, 0, 4);
	int kind = fidx_kind(name, type, isdir, islink);
	if (islink) {
		/* An alias of an application counts as one: Applications holds them. */
		struct stat to;
		char target[PATH_MAX_IX];
		ssize_t k = readlinkat(dir, name, target, sizeof target - 1);
		target[k > 0 ? k : 0] = 0;
		if (!fstatat(dir, name, &to, 0) && S_ISREG(to.st_mode)) {
			const char *leaf = strrchr(target, '/');
			leaf = leaf ? leaf + 1 : target;
			if (!strncmp(target, "/etc/macbox/apps/", 17) || fidx_kind(leaf, NULL, 0, 0) == FK_APP ||
			    fidx_kind(name, NULL, 0, 0) == FK_APP) {
				kind = FK_APP;
				flags |= FF_LINK;
			}
		}
	}
	uint32_t size = isdir ? 0 : sat32(st.st_size), mtime = sat32(st.st_mtime);
	int wasdir = n->state & N_DIR;
	/* A folder's own time changes only when it is read (scan_dir): VERIFY
	 * compares it with the folder on disk. */
	if (isdir && wasdir) mtime = n->mtime;
	if (n->size != size || n->mtime != mtime || n->kind != kind || n->flags != flags || memcmp(n->type, type, 4) ||
	    !!wasdir != !!isdir)
		changed = 1;
	if (wasdir && !isdir) {
		/* A folder became a file: drop what was below it. */
		for (uint32_t c = node[id].child, next; c != FIDX_NONE; c = next) {
			next = node[c].next;
			free_tree(c);
		}
		n = node + id;
		n->child = FIDX_NONE;
		unwatch(id);
	}
	n = node + id;
	n->size = size;
	n->mtime = mtime;
	n->kind = kind;
	n->flags = flags;
	memcpy(n->type, type, 4);
	if (isdir) {
		if (!wasdir) n->state |= N_NEW;
		n->state |= N_DIR;
	} else n->state &= ~N_DIR;
	return 0;
}

/* Read one folder and bring its children up to date. 0, or -1 if the
 * folder cannot be read (its parent's next scan removes it). */
static int scan_dir(uint32_t id)
{
	char path[PATH_MAX_IX];
	if (node_path(id, path)) return -1;
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | (node[id].parent == FIDX_NONE ? 0 : O_NOFOLLOW));
	if (fd < 0) return -1;
	struct stat st;
	Listing l = {0};
	if (fstat(fd, &st)) {
		close(fd);
		return -1;
	}
	l.dev = st.st_dev;
	l.path = path;
#ifdef __linux__
	struct statfs fs;
	l.hfs = !fstatfs(fd, &fs) && fs.f_type == 0x4244;
#endif
	int dir = dup(fd);
	if (dir < 0 || list_dir(fd, &l)) {
		if (dir >= 0) close(dir);
		free(l.text);
		free(l.off);
		return -1;
	}
	if (node[id].mtime != (uint32_t)st.st_mtime) changed = 1;
	node[id].mtime = st.st_mtime;
	/* Merge the sorted listing with the sorted children. */
	uint32_t nold = 0, *old = NULL;
	for (uint32_t c = node[id].child; c != FIDX_NONE; c = node[c].next) nold++;
	if (nold && !(old = malloc(nold * sizeof *old))) {
		close(dir);
		free(l.text);
		free(l.off);
		return -1;
	}
	nold = 0;
	for (uint32_t c = node[id].child; c != FIDX_NONE; c = node[c].next) old[nold++] = c;
	if (nold > 1) qsort(old, nold, sizeof *old, by_node);
	uint32_t head = FIDX_NONE, i = 0, j = 0;
	while (i < l.n || j < nold) {
		const char *name = i < l.n ? l.text + l.off[i] : NULL;
		int c = !name ? -1 : j == nold ? 1 : node_cmp(old[j], name);
		uint32_t keep = FIDX_NONE;
		if (c < 0) {
			free_tree(old[j++]);
			continue;
		}
		if (!c) {
			keep = old[j++];
			if (describe(keep, dir, name, &l)) {
				free_tree(keep);
				keep = FIDX_NONE;
			}
		} else {
			keep = node_new(id, name, strlen(name));
			if (keep != FIDX_NONE && describe(keep, dir, name, &l)) {
				node[keep].child = FIDX_NONE;
				free_tree(keep);
				keep = FIDX_NONE;
			}
		}
		i++;
		if (keep != FIDX_NONE) {
			node[keep].parent = id;
			node[keep].next = head;
			head = keep;
		}
	}
	node[id].child = head;
	free(old);
	free(l.text);
	free(l.off);
	close(dir);
	watch(id, path);
	return 0;
}

/* One queued folder. CRAWL reads it and queues every folder in it;
 * VERIFY reads it only if its time changed and queues the folders in it
 * to verify; CHECK is VERIFY for this folder alone; RESCAN reads it.
 * New folders found on the way are always crawled. */
static void visit(uint32_t item)
{
	uint32_t id = item & ~Q_MODE, mode = item & Q_MODE;
	if (id >= nnodes || !node[id].len || !(node[id].state & N_DIR)) return;
	node[id].state &= ~N_QUEUED;
	if (mode == Q_VERIFY || mode == Q_CHECK) {
		char path[PATH_MAX_IX];
		struct stat st;
		if (node_path(id, path) || stat(path, &st)) {
			/* Gone: the parent's scan drops it. */
			if (node[id].parent != FIDX_NONE) enqueue(node[id].parent, Q_RESCAN);
			return;
		}
		if ((uint32_t)st.st_mtime != node[id].mtime || (uint32_t)st.st_mtime >= verify_since)
			scan_dir(id);
		else
			watch(id, path);
	} else
		scan_dir(id);
	node[id].state &= ~N_NEW;
	for (uint32_t c = node[id].child; c != FIDX_NONE; c = node[c].next) {
		if (!(node[c].state & N_DIR)) continue;
		if (node[c].state & N_NEW) enqueue(c, Q_CRAWL);
		else if (mode == Q_VERIFY) enqueue(c, Q_VERIFY);
	}
}
static int queue_step(void)
{
	if (qhead == qtail) return 0;
	visit(queue[qhead++]);
	if (qhead == qtail) qhead = qtail = 0;
	return 1;
}

/* ------------------------------------------------------------ roots */

static uint32_t root_find(const char *path)
{
	size_t n = strlen(path);
	for (uint32_t r = roots; r != FIDX_NONE; r = node[r].next)
		if (node[r].len == n && !memcmp(pool + node[r].name, path, n)) return r;
	return FIDX_NONE;
}
static uint32_t root_add(const char *path)
{
	uint32_t r = root_find(path);
	if (r != FIDX_NONE) return r;
	struct stat st;
	if (strlen(path) > 255 || stat(path, &st) || !S_ISDIR(st.st_mode)) return FIDX_NONE;
	r = node_new(FIDX_NONE, path, strlen(path));
	if (r == FIDX_NONE) return r;
	node[r].kind = FK_FOLDER;
	node[r].state |= N_DIR;
	node[r].next = roots;
	roots = r;
	enqueue(r, Q_CRAWL);
	return r;
}
static void root_drop(uint32_t r)
{
	uint32_t *link = &roots;
	while (*link != FIDX_NONE && *link != r) link = &node[*link].next;
	if (*link == FIDX_NONE) return;
	*link = node[r].next;
	node[r].next = FIDX_NONE;
	free_tree(r);
}

/* The roots now: Home, the profiles, and local volumes. Up to 32. */
static int current_roots(const char *home, char out[][256])
{
	int n = 0;
	snprintf(out[n++], 256, "%s", home);
	struct stat st;
	if (!stat("/etc/macbox/apps", &st) && S_ISDIR(st.st_mode)) snprintf(out[n++], 256, "/etc/macbox/apps");
#ifdef __linux__
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f) return n;
	struct mntent m;
	char buf[2048];
	size_t hl = strlen(home);
	while (n < 32 && getmntent_r(f, &m, buf, sizeof buf)) {
		const char *p = m.mnt_dir, *t = m.mnt_type;
		if (strncmp(p, "/Volumes/", 9) && strncmp(p, "/media/", 7) && strncmp(p, "/mnt/", 5)) continue;
		if (!strcmp(p, "/Volumes/SCSI") || strlen(p) > 255) continue;
		if (!strncmp(p, home, hl) && (p[hl] == '/' || !p[hl])) continue;
		if (!strcmp(t, "cifs") || !strcmp(t, "smb3") || !strcmp(t, "smbfs") || !strncmp(t, "nfs", 3) ||
		    !strncmp(t, "fuse", 4) || !strcmp(t, "autofs") || !strcmp(t, "afpfs")) continue;
		int dup = 0;
		for (int k = 0; k < n; k++) dup |= !strcmp(out[k], p);
		if (!dup) snprintf(out[n++], 256, "%s", p);
	}
	endmntent(f);
#endif
	return n;
}
static void sync_roots(const char *home)
{
	char want[32][256];
	int n = current_roots(home, want);
	for (uint32_t r = roots, next; r != FIDX_NONE; r = next) {
		next = node[r].next;
		int keep = 0;
		for (int k = 0; k < n && !keep; k++)
			keep = node[r].len == strlen(want[k]) && !memcmp(pool + node[r].name, want[k], node[r].len);
		if (!keep) root_drop(r);
	}
	/* Add in reverse so the list (and the file) keeps Home first. */
	for (int k = n - 1; k >= 0; k--) root_add(want[k]);
}

/* ------------------------------------------------------------ name order */

static int by_name_order(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	int c = fidx_name_cmp(pool + node[x].name, node[x].len, pool + node[y].name, node[y].len);
	return c ? c : x < y ? -1 : x > y;
}
/* Bring the name order up to date. The first time (or after many
 * changes) sort every name; later, binary-search a place for each new
 * name, so a change costs a few comparisons per new item. */
static int rank_update(void)
{
	uint32_t kept = 0, added = 0;
	for (uint32_t i = 0; i < norder; i++) {
		uint32_t id = order[i];
		if (id < nnodes && node[id].len && (node[id].state & N_RANKED)) order[kept++] = id;
	}
	norder = kept;
	for (uint32_t k = 0; k < nnodes; k++) added += node[k].len && !(node[k].state & N_RANKED);
	if (!added) return 0;
	uint32_t *fresh = malloc((norder + added) * sizeof *fresh);
	if (!fresh) return -1;
	if (!norder || added > norder / 4) {
		uint32_t n = 0;
		for (uint32_t k = 0; k < nnodes; k++)
			if (node[k].len) fresh[n++] = k;
		qsort(fresh, n, sizeof *fresh, by_name_order);
		norder = n;
	} else {
		uint32_t *add = fresh + norder, n = 0, lo = 0, out = 0;
		for (uint32_t k = 0; k < nnodes; k++)
			if (node[k].len && !(node[k].state & N_RANKED)) add[n++] = k;
		qsort(add, n, sizeof *add, by_name_order);
		/* Merge from the back would overwrite add; build in order instead. */
		uint32_t *merged = malloc((norder + n) * sizeof *merged);
		if (!merged) {
			free(fresh);
			return -1;
		}
		for (uint32_t j = 0; j < n; j++) {
			uint32_t a = lo, b = norder;
			while (a < b) {
				uint32_t mid = a + (b - a) / 2;
				if (by_name_order(order + mid, add + j) < 0) a = mid + 1;
				else b = mid;
			}
			memcpy(merged + out, order + lo, (a - lo) * sizeof *merged);
			out += a - lo;
			lo = a;
			merged[out++] = add[j];
		}
		memcpy(merged + out, order + lo, (norder - lo) * sizeof *merged);
		norder += n;
		free(fresh);
		fresh = merged;
	}
	free(order);
	order = fresh;
	for (uint32_t i = 0; i < norder; i++) node[order[i]].state |= N_RANKED;
	return 0;
}

/* ------------------------------------------------------------ the file */

static int write_index(const char *path, int complete)
{
	uint32_t n = nlive, k = 0, nroots = 0;
	uint32_t *out = malloc((n ? n : 1) * sizeof *out);
	uint32_t *newid = malloc((nnodes ? nnodes : 1) * sizeof *newid);
	if (!out || !newid) {
		free(out);
		free(newid);
		return -1;
	}
	/* Roots, then breadth first: every parent before its children. */
	for (uint32_t r = roots; r != FIDX_NONE && k < n; r = node[r].next) out[k++] = r;
	nroots = k;
	for (uint32_t i = 0; i < k; i++)
		for (uint32_t c = node[out[i]].child; c != FIDX_NONE && k < n; c = node[c].next) out[k++] = c;
	n = k;
	uint32_t names = 0, unwatched = 0;
	for (uint32_t i = 0; i < n; i++) {
		newid[out[i]] = i;
		names += node[out[i]].len;
		if ((node[out[i]].state & N_DIR) && node[out[i]].wd < 0) unwatched++;
	}
	/* Ranks only in a complete index: sorting while the first crawl
	 * grows would cost the most when it helps the least. */
	uint32_t *rankof = NULL;
	if (complete && !rank_update() && norder == n && (rankof = malloc((nnodes ? nnodes : 1) * sizeof *rankof)))
		for (uint32_t i = 0; i < norder; i++) rankof[order[i]] = i;
	char tmp[PATH_MAX_IX + 32];
	snprintf(tmp, sizeof tmp, "%s.%ld", path, (long)getpid());
	FILE *f = fopen(tmp, "wb");
	int rc = -1;
	if (f) {
		static char buf[16384];
		setvbuf(f, buf, _IOFBF, sizeof buf);
		FidxHeader h = {FIDX_MAGIC, FIDX_VERSION, 0, n, names, (uint32_t)time(NULL), nroots, 0};
		if (complete) h.flags |= FIDX_COMPLETE;
		if (rankof) h.flags |= FIDX_RANKED;
#ifdef __linux__
		if (unwatched && ifd >= 0) h.flags |= FIDX_UNWATCHED;
#else
		(void)unwatched;
#endif
		fwrite(&h, sizeof h, 1, f);
		for (uint32_t i = 0; i < n; i++) {
			FidxMask m;
			fidx_mask(pool + node[out[i]].name, node[out[i]].len, &m);
			fwrite(&m, sizeof m, 1, f);
		}
		uint32_t off = 0;
		for (uint32_t i = 0; i < n; i++) {
			Node *x = node + out[i];
			FidxEntry e = {x->parent == FIDX_NONE ? FIDX_NONE : newid[x->parent], off, x->size, x->mtime,
			               rankof ? rankof[out[i]] : 0, {0}, x->len, x->kind, x->flags, 0};
			memcpy(e.type, x->type, 4);
			if (x->state & N_DIR) e.size = 0;
			fwrite(&e, sizeof e, 1, f);
			off += x->len;
		}
		for (uint32_t i = 0; i < n; i++) fwrite(pool + node[out[i]].name, node[out[i]].len, 1, f);
		rc = ferror(f) | fclose(f) ? -1 : 0;
		if (!rc) rc = rename(tmp, path);
		if (rc) unlink(tmp);
	}
	free(out);
	free(newid);
	free(rankof);
	if (!rc) changed = 0;
	return rc;
}

/* Take up a previous index, so a restart reads only changed folders. */
static uint32_t load_index(const char *path)
{
	FidxIndex ix;
	if (fidx_open(&ix, path)) return 0;
	uint32_t n = ix.h->count, built = ix.h->built;
	uint32_t *map = malloc((n ? n : 1) * sizeof *map);
	int ranked = (ix.h->flags & FIDX_RANKED) && (order = calloc(n ? n : 1, sizeof *order));
	if (ranked)
		for (uint32_t k = 0; k < n; k++) order[k] = FIDX_NONE;
	if (!map) {
		fidx_close(&ix);
		return 0;
	}
	for (uint32_t k = 0; k < n; k++) {
		const FidxEntry *e = ix.e + k;
		uint32_t parent = e->parent == FIDX_NONE ? FIDX_NONE : map[e->parent];
		map[k] = FIDX_NONE;
		if (e->parent != FIDX_NONE && parent == FIDX_NONE) continue;
		uint32_t id = node_new(parent, fidx_name(&ix, k), e->len);
		if (id == FIDX_NONE) continue;
		Node *x = node + id;
		x->size = e->size;
		x->mtime = e->mtime;
		x->kind = e->kind;
		x->flags = e->flags;
		memcpy(x->type, e->type, 4);
		x->state = e->kind == FK_FOLDER && !(e->flags & FF_LINK) ? N_DIR : 0;
		if (parent == FIDX_NONE) {
			x->state = N_DIR;
			x->next = roots;
			roots = id;
		} else {
			x->next = node[parent].child;
			node[parent].child = id;
		}
		map[k] = id;
		if (ranked) {
			if (order[e->rank] != FIDX_NONE) ranked = 0;	/* not a permutation */
			else order[e->rank] = id;
		}
	}
	/* Keep the old order: the next write only places what is new. */
	norder = 0;
	if (ranked) {
		for (uint32_t k = 0; k < n; k++)
			if (order[k] != FIDX_NONE) order[norder++] = order[k];
		for (uint32_t k = 0; k < norder; k++) node[order[k]].state |= N_RANKED;
	}
	free(map);
	fidx_close(&ix);
	changed = 0;
	return built;
}

/* Build an index of the given folders in one pass (tests, benchmarks). */
int fidx_build(const char *out, const char *const *dirs, int n)
{
	for (int k = n - 1; k >= 0; k--) root_add(dirs[k]);
	while (queue_step()) {}
	return write_index(out, 1);
}

/* ------------------------------------------------------------ the daemon */

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static int query_main(const char *index, const char *text)
{
	FidxIndex ix;
	if (fidx_open(&ix, index)) {
		perror(index);
		return 1;
	}
	long long t0 = now_ms();
	FidxSearch s = {.scope = FIDX_NONE, .now = time(NULL)};
	fidx_search_start(&s, &ix, text, NULL);
	while (!fidx_search_step(&s, 4096)) {}
	long long t1 = now_ms();
	fidx_search_sort(&s, FO_RELEVANCE, 0);
	long long t2 = now_ms();
	printf("%u entries, \"%s\": %u hits, search %lld ms, sort %lld ms\n", ix.h->count, text, s.n, t1 - t0,
	       t2 - t1);
	for (uint32_t k = 0; k < s.n && k < 10; k++) {
		char p[PATH_MAX_IX];
		if (!fidx_path(&ix, s.hit[k].id, p, sizeof p)) printf("  %d %s\n", s.hit[k].cls, p);
	}
	fidx_search_free(&s);
	fidx_close(&ix);
	return 0;
}

#ifdef __linux__
static void lower_priority(void)
{
	/* Never compete with the desktop or a MacBox: idle CPU and disk. */
	struct sched_param sp = {0};
	if (sched_setscheduler(0, SCHED_IDLE, &sp)) setpriority(PRIO_PROCESS, 0, 19);
#ifdef SYS_ioprio_set
	syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0, 3 << 13 /* IOPRIO_CLASS_IDLE */);
#endif
}
/* desk's input hint (input_hint.h): someone is using the keyboard or
 * the mouse. SCHED_IDLE and the idle I/O class do not keep the crawl out
 * of the way on a 68030 Mac with an NCR 5380: the kernel has no
 * preemption and no I/O scheduler, the SCSI worker that polls for each
 * read runs at normal priority, and desk's page faults queue behind the
 * reads. So no folder is read while the file is there, and it is looked
 * for again every INPUT_RECHECK_MS. */
#define INPUT_HINT_FILE "/run/desk/input"
#define INPUT_RECHECK_MS 250
static int person_busy(void)
{
	return access(INPUT_HINT_FILE, F_OK) == 0;
}
static void budgets(void)
{
	/* Each watch pins an inode in memory: about 1 KB on a 68k kernel.
	 * Allow one watch per 16 KB of RAM and one node per 256 bytes. */
	struct sysinfo si;
	unsigned long long ram = !sysinfo(&si) ? (unsigned long long)si.totalram * si.mem_unit : 64ull << 20;
	watch_budget = ram / 16384;
	FILE *f = fopen("/proc/sys/fs/inotify/max_user_watches", "re");
	long kernel = 8192;
	if (f) {
		if (fscanf(f, "%ld", &kernel) != 1) kernel = 8192;
		fclose(f);
	}
	if (watch_budget > kernel - 64) watch_budget = kernel - 64;
	if (watch_budget < 16) watch_budget = 16;
	unsigned long long nodes = ram / 256;
	max_nodes = nodes < 20000 ? 20000 : nodes > 1000000 ? 1000000 : nodes;
}
static void mark_dirty(uint32_t id)
{
	if (id >= nnodes || !node[id].len || !(node[id].state & N_DIR) || (node[id].state & N_DIRTY)) return;
	if (ndirty == capdirty) {
		uint32_t cap = capdirty ? capdirty * 2 : 64;
		uint32_t *more = realloc(dirty, cap * sizeof *more);
		if (!more) return;
		dirty = more;
		capdirty = cap;
	}
	dirty[ndirty++] = id;
	node[id].state |= N_DIRTY;
}
/* Every folder again: after an event overflow or for Finder's freshen. */
static void verify_all(int unwatched_only)
{
	for (uint32_t k = 0; k < nnodes; k++)
		if (node[k].len && (node[k].state & N_DIR) && (!unwatched_only || node[k].wd < 0))
			enqueue(k, unwatched_only ? Q_CHECK : Q_VERIFY);
}
static int inotify_events(void)
{
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	int any = 0;
	for (;;) {
		ssize_t n = read(ifd, buf, sizeof buf);
		if (n <= 0) break;
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *ev = (void *)p;
			p += sizeof *ev + ev->len;
			if (ev->mask & IN_Q_OVERFLOW) {
				verify_since = time(NULL) - 2;
				verify_all(0);
				any = 1;
				continue;
			}
			if (ev->wd < 0 || ev->wd >= capwd) continue;
			uint32_t id = wdnode[ev->wd];
			if (id == FIDX_NONE) continue;
			if (ev->mask & IN_IGNORED) {
				wdnode[ev->wd] = FIDX_NONE;
				if (id < nnodes && node[id].wd == ev->wd) {
					node[id].wd = -1;
					watches--;
				}
				continue;
			}
			if (ev->len && skipped(ev->name)) continue;
			if (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF)) {
				if (node[id].parent != FIDX_NONE) mark_dirty(node[id].parent);
			} else
				mark_dirty(id);
			any = 1;
		}
	}
	return any;
}

static int daemon_main(const char *home)
{
	char dir[PATH_MAX_IX - 32], index[PATH_MAX_IX], lock[PATH_MAX_IX];
	snprintf(dir, sizeof dir, "%s/.cache", home);
	mkdir(dir, 0700);
	snprintf(dir, sizeof dir, "%s/.cache/finder", home);
	mkdir(dir, 0700);
	snprintf(index, sizeof index, "%s/index", dir);
	snprintf(lock, sizeof lock, "%s/indexer.pid", dir);
	int lfd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lfd < 0 || flock(lfd, LOCK_EX | LOCK_NB)) return 0;	/* one indexer per user */
	char pid[24];
	int len = snprintf(pid, sizeof pid, "%ld\n", (long)getpid());
	if (ftruncate(lfd, 0) || write(lfd, pid, len) != len) {}
	lower_priority();
	budgets();
	ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGUSR1);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGINT);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
	int mfd = open("/proc/self/mounts", O_RDONLY | O_CLOEXEC);

	uint32_t built = load_index(index);
	verify_since = built ? built - 1 : 0;
	sync_roots(home);
	for (uint32_t r = roots; r != FIDX_NONE; r = node[r].next)
		if (!(node[r].state & N_NEW)) enqueue(r, Q_VERIFY);
	int complete = 0, wrote_once = built != 0;
	long long last_write = now_ms(), debounce = 0, debounce_max = 0, write_at = 0;
	int failures = 0;	/* a full disk: wait longer before each retry */
	for (;;) {
		long long t = now_ms();
		int busy = qhead != qtail;
		int held = busy && person_busy();
		int timeout = -1;
		if (busy) timeout = held ? INPUT_RECHECK_MS : 0;
		else if (debounce) timeout = debounce > t ? debounce - t : 0;
		else if (write_at) timeout = write_at > t ? write_at - t : 0;
		struct pollfd pf[3] = {{ifd, POLLIN, 0}, {sfd, POLLIN, 0}, {mfd, POLLPRI, 0}};
		int r = poll(pf, 3, timeout);
		if (r < 0 && errno != EINTR) break;
		t = now_ms();
		/* Wait for 1.5 s without events, but no more than 6 s, before
		 * reading the folders that changed. */
		if ((pf[0].revents & POLLIN) && inotify_events() && ndirty) {
			if (!debounce_max) debounce_max = t + 6000;
			debounce = t + 1500 < debounce_max ? t + 1500 : debounce_max;
		}
		if (pf[1].revents & POLLIN) {
			struct signalfd_siginfo si;
			while (read(sfd, &si, sizeof si) == sizeof si) {
				if (si.ssi_signo != SIGUSR1) goto out;
				/* Finder opened a search: check folders without a watch. */
				verify_all(1);
			}
		}
		if (pf[2].revents & (POLLPRI | POLLERR)) {
			sync_roots(home);
			complete = 0;
		}
		if (debounce && t >= debounce) {
			for (uint32_t k = 0; k < ndirty; k++) {
				node[dirty[k]].state &= ~N_DIRTY;
				enqueue(dirty[k], Q_RESCAN);
			}
			ndirty = 0;
			debounce = debounce_max = 0;
		}
		/* Read a few folders between checks for events, none while
		 * someone types or moves the mouse. */
		for (int k = 0; k < 8 && !(held = person_busy()) && queue_step(); k++) {}
		t = now_ms();
		if (qhead != qtail) {
			/* Early results while the first index grows. */
			if (!held && changed && t - last_write >= (wrote_once ? 20000 : 3000)) {
				pool_compact();
				if (!write_index(index, 0)) wrote_once = 1;
				last_write = now_ms();
			}
			continue;
		}
		if (!complete) {
			complete = 1;
			changed = 1;
			write_at = t;
		}
		if (changed && !write_at) {
			long long gap = 5000LL << (failures < 6 ? failures : 6);
			write_at = last_write + gap > t ? last_write + gap : t;
		}
		if (write_at && t >= write_at && !debounce) {
			pool_compact();
			if (!changed || !write_index(index, 1)) {
				wrote_once = 1;
				failures = 0;
			} else
				failures++;
			last_write = now_ms();
			write_at = 0;
		}
	}
out:
	if (changed && qhead == qtail) write_index(index, 1);
	return 0;
}
#endif

int deskindex_main(int argc, char **argv)
{
	if (argc >= 4 && !strcmp(argv[1], "--build"))
		return fidx_build(argv[2], (const char *const *)argv + 3, argc - 3) ? 1 : 0;
	if (argc == 4 && !strcmp(argv[1], "--query")) return query_main(argv[2], argv[3]);
	if (argc == 3 && !strcmp(argv[1], "--status")) {
		FidxIndex ix;
		if (fidx_open(&ix, argv[2])) {
			perror(argv[2]);
			return 1;
		}
		printf("%u entries, %u roots, %u bytes, %s%s\n", ix.h->count, ix.h->roots, (unsigned)ix.size,
		       ix.h->flags & FIDX_COMPLETE ? "complete" : "indexing",
		       ix.h->flags & FIDX_UNWATCHED ? ", some folders unwatched" : "");
		fidx_close(&ix);
		return 0;
	}
#ifdef __linux__
	const char *home = getenv("HOME");
	if (argc == 1 && home && *home == '/' && strlen(home) < 200) return daemon_main(home);
#endif
	fprintf(stderr, "usage: deskindex | deskindex --build INDEX DIR... | --query INDEX TEXT | --status INDEX\n");
	return 2;
}

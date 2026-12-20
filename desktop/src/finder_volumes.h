/* Included by finder.c. Only advertise mounts, never probe a MacBox's
 * backing disk or mount a second writable copy of a live filesystem. */
#include <mntent.h>
#include <poll.h>

static void volume_item(View *v, const char *name, const char *path, int badge)
{
	char *target = strdup(path);
	int count = v->count;
	if (!target) return;
	if (add(v, name, target) || v->count == count) {
		free(target);
		return;
	}
	v->items[count].owned = target;
	v->items[count].badge = badge;
}

static int medium_present(const char *device)
{
	char path[80];
	snprintf(path, sizeof path, "/sys/block/%s/size", device);
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	unsigned long sectors;
	int present = fscanf(f, "%lu", &sectors) == 1 && sectors;
	fclose(f);
	return present;
}

static int media_state(void)
{
	return medium_present("sr0") | (medium_present("fd0") << 1);
}

static void add_volumes(View *v)
{
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f) return;
	struct mntent m;
	char buf[4096];
	int remaining = media_state();
	while (getmntent_r(f, &m, buf, sizeof buf)) {
		const char *p = m.mnt_dir, *dev = m.mnt_fsname;
		if (!strcmp(p, "/Volumes/SCSI")) continue;
		/* HFS optical media uses a read-only 512-byte loop device. */
		int optical = !strncmp(dev, "/dev/sr", 7) || !strncmp(p, "/Volumes/SCSI/sr", 16);
		if (!strcmp(dev, "/dev/sr0") || below(p, "/Volumes/SCSI/sr0")) remaining &= ~1;
		if (!strcmp(dev, "/dev/fd0")) remaining &= ~2;
		if (!strcmp(p, "/") || strlen(p) >= FIND_PATH) continue;
		int remote = below(p, NETWORK_DIR) || !strcmp(m.mnt_type, "cifs") ||
		             !strcmp(m.mnt_type, "smb3") || !strncmp(m.mnt_type, "nfs", 3);
		if (remote && v != views) continue;
		if (!remote && !below(p, "/Volumes") && !below(p, "/media") && !below(p, "/mnt") &&
		    !below(dev, "/dev")) continue;
		int badge = remote ? B_SERVER : !strncmp(dev, "/dev/fd", 7) ? B_FLOPPY :
		            optical || !strcmp(m.mnt_type, "iso9660") ? B_CD :
		            (!strncmp(dev, "/dev/sd", 7) || below(p, "/Volumes/SCSI")) ? B_SCSI : B_DISK;
		int before = v->count;
		volume_item(v, !strcmp(p, MAC_VOLUME) ? "Classic Mac HD" : base(p), p, badge);
		if (v->count > before && !strncmp(p, "/Volumes/SCSI/", 14) &&
		    !strcmp(m.mnt_type, "hfs") && hasmntopt(&m, "ro") &&
		    !strncmp(dev, "/dev/loop", 9))
			mac_queue(dev, v->items[before].st.st_dev);
	}
	endmntent(f);
	if (remaining & 1) volume_item(v, "CD-ROM", "/dev/sr0", B_CD);
	if (remaining & 2) volume_item(v, "Floppy", "/dev/fd0", B_FLOPPY);
}

/* Linux signals mount table changes via POLLPRI. No periodic network
 * stat calls or directory scans are needed for desktop shortcuts. */
static int volumes_changed(void)
{
	static int fd = -1, media = -1;
	if (fd < 0) fd = open("/proc/self/mounts", O_RDONLY | O_CLOEXEC);
	struct pollfd p = {fd, POLLPRI, 0};
	int next = media_state(), changed = next != media;
	media = next;
	return (poll(&p, 1, 0) > 0 && (p.revents & POLLPRI)) || changed;
}

/* Trash is a rename, never a copy followed by deletion of a host file.
 * Keep remote and removable items on their original writable volume. */
static void trash_leaf(char *leaf)
{
	snprintf(leaf, 40, ".Trash-%u", (unsigned)getuid());
}

static int trash_mount(const char *p)
{
	return below(p, NETWORK_DIR) || below(p, "/Volumes") || below(p, "/media") ||
	       below(p, "/mnt") || below(p, home);
}

static int trash_for(const char *path, char *dest)
{
	struct stat st, local;
	if (lstat(path, &st) || stat(trash, &local)) return -1;
	if (st.st_dev == local.st_dev) {
		strcpy(dest, trash);
		return 0;
	}
	char root[FIND_PATH] = "", leaf[40];
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f) return -1;
	struct mntent m;
	char buf[4096];
	while (getmntent_r(f, &m, buf, sizeof buf)) {
		const char *p = m.mnt_dir;
		if (trash_mount(p) && strlen(p) > strlen(root) && strlen(p) < sizeof root && below(path, p))
			strcpy(root, p);
	}
	endmntent(f);
	if (!*root || stat(root, &local) || local.st_dev != st.st_dev) { errno = EXDEV; return -1; }
	trash_leaf(leaf);
	if (find_join(dest, root, leaf)) return -1;
	if (!lstat(dest, &local) && (!S_ISDIR(local.st_mode) || local.st_uid != getuid() ||
	                             local.st_dev != st.st_dev)) { errno = EPERM; return -1; }
	return 0;
}

static void mounted_trash(View *v)
{
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f) return;
	struct mntent m;
	char buf[4096], leaf[40], dir[FIND_PATH];
	trash_leaf(leaf);
	while (getmntent_r(f, &m, buf, sizeof buf)) {
		const char *p = m.mnt_dir;
		if (!trash_mount(p)) continue;
		struct stat st;
		if (find_join(dir, p, leaf) || lstat(dir, &st) || !S_ISDIR(st.st_mode) ||
		    st.st_uid != getuid()) continue;
		int duplicate = 0;
		for (int k = 0; k < v->count; k++)
			if (v->items[k].st.st_dev == st.st_dev && v->items[k].st.st_ino == st.st_ino)
				duplicate = 1;
		if (!duplicate) volume_item(v, base(p), dir, B_NONE);
	}
	endmntent(f);
}

static int is_bin(const char *path)
{
	if (!strcmp(path, trash)) return 1;
	char leaf[40], expected[FIND_PATH];
	trash_leaf(leaf);
	return !strcmp(base(path), leaf) && !trash_for(path, expected) && !strcmp(path, expected);
}

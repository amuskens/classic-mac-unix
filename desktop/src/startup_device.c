/* One request per invocation. The desktop user never receives a device
 * handle or supplies a path, partition number, PRAM offset or write data. */
#define _GNU_SOURCE
#include "startup_media.h"
#include "finder_mac.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/fs.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
	StartupTarget target; /* id -1 requests a read only */
	Byte expected[4];
} Request;

typedef struct {
	int status;
	StartupList list;
} Reply;

static int exited_ok(pid_t pid)
{
	int status;
	if (pid <= 0) return 0;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR) return 0;
	return WIFEXITED(status) && !WEXITSTATUS(status);
}

static int open_block(const char *path, uint64_t *bytes)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return -1;
	struct stat st;
	if (fstat(fd, &st) || !S_ISBLK(st.st_mode) || ioctl(fd, BLKGETSIZE64, bytes)) {
		close(fd);
		return -1;
	}
	return fd;
}

/* Linux assigns drive letters in probe order. Only handle a single
 * built-in Macintosh SCSI bus, channel zero, LUN zero. */
static int scsi_id(char drive)
{
	char path[64];
	snprintf(path, sizeof path, "/sys/block/sd%c/device", drive);
	int id, lun;
	char tail;
	char *resolved = realpath(path, NULL);
	if (!resolved) return -1;
	const char *address = strrchr(resolved, '/');
	if ((!strstr(resolved, "/platform/mac_esp.0/host0/") &&
	     !strstr(resolved, "/platform/mac_scsi.0/host0/")) ||
	    !address || sscanf(address, "/0:0:%d:%d%c", &id, &lun, &tail) != 2 || lun) id = -1;
	free(resolved);
	return id >= 0 && id <= 6 ? id : -1;
}

/* Only an unprivileged child parses the HFS catalog and resource forks.
 * The whole-disk descriptor is already closed and PRAM is not open yet. */
static int check_slice(char drive, int part, StartupSlice slice, StartupTarget *target)
{
	char path[80];
	snprintf(path, sizeof path, "/sys/block/sd%c/sd%c%d/start", drive, drive, part);
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	unsigned long long start;
	int ok = fscanf(f, "%llu", &start) == 1 && start == slice.start;
	fclose(f);
	if (!ok) return 0;
	snprintf(path, sizeof path, "/dev/sd%c%d", drive, part);
	uint64_t bytes;
	int fd = open_block(path, &bytes);
	if (fd < 0) return 0;
	Byte mdb[512];
	if (bytes != (uint64_t)slice.sectors * 512 || bytes > INT32_MAX ||
	    pread(fd, mdb, sizeof mdb, 1024) != sizeof mdb || be16(mdb) != 0x4244 ||
	    !mdb[36] || mdb[36] > 27 || be32(mdb+92) < 16) {
		close(fd);
		return 0;
	}
	pid_t child = fork();
	if (!child) {
		close(0);
		close(1);
		close(2);
		if (setgroups(0, NULL) || setgid(65534) || setuid(65534)) _exit(1);
		_exit(!mac_boot_partition(fd, bytes));
	}
	close(fd);
	if (!exited_ok(child)) return 0;
	target->created = be32(mdb+2);
	target->start = slice.start;
	for (unsigned j = 0; j < mdb[36]; j++) {
		Byte c = mdb[37+j];
		target->name[j] = c < 32 || c == 127 ? '?' : c;
	}
	f = fopen("/etc/macbox/bootvol", "r");
	if (f) {
		char boot[32];
		if (fscanf(f, "%31s", boot) == 1 && !strcmp(boot, path))
			snprintf(target->name, sizeof target->name, "Copland (this Mac)");
		fclose(f);
	}
	return 1;
}

static int probe(char drive, StartupTarget *target)
{
	char path[] = "/dev/sda";
	path[7] = drive;
	uint64_t bytes;
	int fd = open_block(path, &bytes);
	if (fd < 0) return 0;
	StartupSlice parts[STARTUP_PARTS];
	int count = startup_map(fd, bytes, parts);
	close(fd);
	int found = 0;
	for (int i = 0; i < count; i++) {
		if (!parts[i].sectors) continue;
		/* PRAM selects a target. Do not promise a specific volume on
		 * a drive with more than one bootable System Folder. */
		if (check_slice(drive, i+1, parts[i], target) && ++found > 1) return 0;
	}
	return found;
}

static int perform(const Request *req, StartupList *list)
{
	if (!access("/sys/class/scsi_host/host1", F_OK)) return NO_BUS;
	char drives[7] = {0};
	int save = req->target.id != -1;
	for (char drive = 'a'; drive <= 'z'; drive++) {
		int id = scsi_id(drive);
		if (id < 0) continue;
		if (drives[id]) return NO_BUS;
		drives[id] = drive;
	}
	for (int id = 0; id < 7; id++) {
		if (!drives[id] || (save && id != req->target.id)) continue;
		StartupTarget disk = {.id=id};
		if (probe(drives[id], &disk) && scsi_id(drives[id]) == id)
			list->targets[list->count++] = disk;
	}
	if (!list->count) return save ? CHANGED_DISK : NO_DISK;
	int fd = open("/dev/nvram", (save ? O_RDWR : O_RDONLY) | O_EXCL | O_CLOEXEC | O_NOFOLLOW);
	int status = startup_pram(fd, list, save ? &req->target : NULL, req->expected);
	if (fd >= 0) close(fd);
	return status;
}

int startup_helper(void)
{
	const char *user = getenv("DOAS_USER");
	struct passwd *pw = user ? getpwnam(user) : NULL;
	struct stat st;
	Request req;
	Reply out = {0};
	if (geteuid() || !pw || !pw->pw_uid || lstat("/run/desk/socket", &st) ||
	    !S_ISSOCK(st.st_mode) || st.st_uid != pw->pw_uid ||
	    recv(0, &req, sizeof req, MSG_WAITALL) != sizeof req ||
	    req.target.id < -1 || req.target.id > 6) return 1;
	out.status = perform(&req, &out.list);
	return send(1, &out, sizeof out, MSG_NOSIGNAL) != sizeof out;
}

static const char *request(StartupList *list, Request *req)
{
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
		return "Cannot contact the startup disk service.";
	pid_t pid = fork();
	if (!pid) {
		if (dup2(pair[1], 0) < 0 || dup2(pair[1], 1) < 0) _exit(1);
		execl("/usr/bin/doas", "doas", "-n", "/usr/bin/desk", "startup-targets", (char *)NULL);
		_exit(1);
	}
	close(pair[1]);
	Reply out;
	int ok = pid > 0 && send(pair[0], req, sizeof *req, MSG_NOSIGNAL) == sizeof *req &&
	         recv(pair[0], &out, sizeof out, MSG_WAITALL) == sizeof out;
	close(pair[0]);
	if (!exited_ok(pid) || !ok) return "Startup Disk requires a local administrator session.";
	switch (out.status) {
	case OK_DISK:
		if (req->target.id == -1) *list = out.list;
		else {
			list->current = out.list.current;
			memcpy(list->record, out.list.record, 4);
		}
		return NULL;
	case NO_BUS: return "Startup Disk requires one built-in Macintosh SCSI bus.";
	case NO_DISK: return "No supported SCSI disk with a startup System Folder was found.";
	case NO_PRAM: return "Cannot access PRAM. Check the kernel or try again.";
	case BAD_PRAM: return "Macintosh PRAM is uninitialized or unreadable. Nothing changed.";
	case CHANGED_DISK: return "The disk or startup setting changed. Click Refresh and choose again.";
	case SAVE_FAILED: return "Could not save. The previous setting was restored.";
	default: return "Could not verify the startup setting. Check it before restarting.";
	}
}

const char *startup_scan(StartupList *list)
{
	Request req = {.target.id = -1};
	return request(list, &req);
}

const char *startup_save(StartupList *list, int index)
{
	if (index < 0 || index >= list->count) return "Select a startup disk first.";
	Request req = {.target = list->targets[index]};
	memcpy(req.expected, list->record, 4);
	return request(list, &req);
}

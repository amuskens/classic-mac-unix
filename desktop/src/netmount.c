/* Privileged, one request per invocation. Fixed mount root, no shell,
 * arbitrary mount flags, paths or credentials in command lines. */
#define _GNU_SOURCE
#include "netshare.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int smb(const char *path, const char *host, unsigned port, const char *share,
               struct net_request *r, uid_t uid, gid_t gid)
{
	struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *ai;
	if (getaddrinfo(host, NULL, &hint, &ai)) return EHOSTUNREACH;
	char ip[INET_ADDRSTRLEN], source[340], num[16];
	inet_ntop(AF_INET, &((struct sockaddr_in *)ai->ai_addr)->sin_addr, ip, sizeof ip);
	freeaddrinfo(ai);
	snprintf(source, sizeof source, "//%s/%s", host, share);
	int fd = fsopen("cifs", FSOPEN_CLOEXEC);
	if (fd < 0) return errno;
	/* Individual parameters keep commas in passwords and share names literal. */
#define SET(k,v) do { if (fsconfig(fd, FSCONFIG_SET_STRING, k, v, 0)) return errno; } while (0)
	SET("source", source);
	SET("ip", ip);
	snprintf(num, sizeof num, "%u", port);
	SET("port", num);
	SET("vers", "default");
	SET("iocharset", "utf8");
	SET("rsize", "65536");
	SET("wsize", "65536");
	/* 32-bit stat on m68k cannot represent arbitrary server inode IDs. */
	if (fsconfig(fd, FSCONFIG_SET_FLAG, "noserverino", NULL, 0)) return errno;
	SET("file_mode", "0600");
	SET("dir_mode", "0700");
	snprintf(num, sizeof num, "%u", uid);
	SET("uid", num);
	snprintf(num, sizeof num, "%u", gid);
	SET("gid", num);
	if (!*r->user) {
		if (*r->password) return EINVAL;
		SET("sec", "none");
	} else {
		SET("sec", "ntlmsspi");
		char *user = strchr(r->user, '\\');
		if (user) {
			*user++ = 0;
			SET("domain", r->user);
		} else user = r->user;
		SET("user", user);
		if (*r->password) SET("pass", r->password);
	}
#undef SET
	explicit_bzero(r->password, sizeof r->password);
	if (fsconfig(fd, FSCONFIG_CMD_CREATE, NULL, NULL, 0)) return errno;
	int m = fsmount(fd, FSMOUNT_CLOEXEC, MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV | MOUNT_ATTR_NOEXEC);
	if (m < 0) return errno;
	return move_mount(m, "", AT_FDCWD, path, MOVE_MOUNT_F_EMPTY_PATH) ? errno : 0;
}

static int connect_share(struct net_request *r, struct net_result *out, uid_t uid, gid_t gid)
{
	char *name = r->url, *host = NULL;
	int ddp = 0, cifs = 0;
	unsigned port = 0;
	if (!r->disconnect) {
		cifs = !strncmp(r->url, "smb://", 6);
		ddp = !strncmp(r->url, "atalk://", 8);
		if (!ddp && !cifs && strncmp(r->url, "afp://", 6)) return EINVAL;
		if (!cifs && (*r->user || *r->password)) return EOPNOTSUPP;
		host = r->url + (ddp ? 8 : 6);
		name = strchr(host, '/');
		if (!name) return EINVAL;
		*name++ = 0;
		port = cifs ? 445 : ddp ? 4 : 548;
		char *p = strchr(host, ':');
		if (p) {
			*p++ = 0;
			if (!*p || strlen(p) > 5 || strspn(p, "0123456789") != strlen(p)) return EINVAL;
			port = atoi(p);
			if (!port || port > (ddp ? 254 : 65535)) return EINVAL;
		}
		if (!*host || strlen(host) > 253) return EINVAL;
		for (p = host; *p; p++)
			if (!isalnum((unsigned char)*p) && !strchr(".-_", *p)) return EINVAL;
	}
	if (!*name || *name == '.' || strlen(name) > SHARE_MAX || strpbrk(name, "/\\:")) return EINVAL;
	for (char *p = name; *p; p++) if (iscntrl((unsigned char)*p)) return EINVAL;
	strcpy(out->name, name);
	char path[sizeof NETWORK_DIR + SHARE_MAX + 1];
	strcpy(path, NETWORK_DIR "/");
	strcat(path, out->name);
	struct stat st;
	if (lstat(NETWORK_DIR, &st) || !S_ISDIR(st.st_mode) || st.st_uid || (st.st_mode & 022)) return EPERM;
	if (r->disconnect) {
		if (umount2(path, UMOUNT_NOFOLLOW)) return errno;
		return rmdir(path) ? errno : 0;
	}
	if (mkdir(path, 0700)) return errno;
	int err = cifs ? smb(path, host, port, name, r, uid, gid)
	               : afp_mount(path, host, port, name, ddp, uid, gid);
	if (err) rmdir(path);
	return err;
}

int netmount_main(void)
{
	struct net_request r;
	struct net_result result = {0};
	struct stat st;
	const char *user = getenv("DOAS_USER");
	struct passwd *pw = user ? getpwnam(user) : NULL;
	if (geteuid() || !pw || !pw->pw_uid || lstat("/run/desk/socket", &st) ||
	    !S_ISSOCK(st.st_mode) || st.st_uid != pw->pw_uid) return 1;
	uid_t uid = pw->pw_uid;
	gid_t gid = pw->pw_gid;
	unsigned got = 0;
	while (got < sizeof r) {
		ssize_t n = read(0, (char *)&r + got, sizeof r - got);
		if (n <= 0) return 1;
		got += n;
	}
	r.url[sizeof r.url-1] = r.user[sizeof r.user-1] = r.password[sizeof r.password-1] = 0;
	result.error = connect_share(&r, &result, uid, gid);
	explicit_bzero(&r, sizeof r);
	return write(1, &result, sizeof result) != sizeof result;
}

/* Read-only AppleShare guest volumes. AFP 2.x over DSI/TCP or ASP/ATP
 * on Linux EtherTalk. Each mount has one unprivileged FUSE worker. */
#define _GNU_SOURCE
#include "netshare.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/atalk.h>
#include <linux/fuse.h>
#include <net/if.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef uint8_t byte;
static unsigned get16(const byte *p) { return p[0]*256u + p[1]; }
static uint32_t get32(const byte *p) { return get16(p)*65536u + get16(p+2); }
static void put16(byte *p, unsigned v) { p[0] = v >> 8; p[1] = v; }
static void put32(byte *p, uint32_t v) { put16(p, v >> 16); put16(p+2, v); }
static int sock, atalk;
static uint16_t tid, seq, volume_id;
static byte sid, listener;
static struct sockaddr_at server;
static byte answer[8192];
static int result;

static int transfer(void *buf, int n, int send_data)
{
	byte *p = buf;
	while (n) {
		ssize_t k = send_data ? write(sock, p, n) : read(sock, p, n);
		if (k <= 0) return -1;
		p += k;
		n -= k;
	}
	return 0;
}

static int dsi(int op, byte *data, int count)
{
	byte h[16] = {0, op};
	put16(h+2, ++tid);
	put32(h+8, count);
	if (transfer(h, 16, 1) || transfer(data, count, 1)) return -1;
	for (int i = 0; i < 16; i++) {
		if (transfer(h, 16, 0)) return -1;
		unsigned n = get32(h+8);
		if (n > sizeof answer || transfer(answer, n, 0)) return -1;
		if (h[0] == 1 && h[1] == 5 && !n) continue;
		if (!h[0] && h[1] == 5 && !n) {
			h[0] = 1;
			if (transfer(h, 16, 1)) return -1;
			continue;
		}
		if (h[0] != 1 || h[1] != op || get16(h+2) != tid) return -1;
		result = (int32_t)get32(h+4);
		return n;
	}
	return -1;
}

/* Linux SOCK_DGRAM supplies the DDP headers except the type byte. */
static int ddp_init(unsigned net, unsigned node, unsigned port)
{
	sock = socket(AF_APPLETALK, SOCK_DGRAM, 0);
	if (sock < 0) return errno;
	struct ifreq req = {.ifr_name = "eth0"};
	if (ioctl(sock, SIOCGIFADDR, &req)) {
		struct sockaddr_at a = {.sat_family = AF_APPLETALK};
		struct atalk_netrange range = {.nr_phase = 2, .nr_firstnet = htons(net), .nr_lastnet = htons(net)};
		a.sat_addr.s_net = htons(net);
		memcpy(a.sat_zero, &range, sizeof range);
		memcpy(&req.ifr_addr, &a, sizeof a);
		if (ioctl(sock, SIOCSIFADDR, &req)) return errno;
	}
	server.sat_family = AF_APPLETALK;
	server.sat_addr.s_net = htons(net);
	server.sat_addr.s_node = node;
	listener = server.sat_port = port;
	return 0;
}

static void tickle(void)
{
	struct sockaddr_at dst = server;
	dst.sat_port = listener;
	byte msg[9] = {3, 0x40, 0, 0, 0, 5, sid};
	put16(msg+3, ++tid);
	sendto(sock, msg, sizeof msg, 0, (void *)&dst, sizeof dst);
}

static int asp(int op, byte *data, int count)
{
	if (count < 0 || count > 578) return -1;
	byte msg[587] = {3, 0x60, 0xff, 0, 0, op, sid};
	put16(msg+3, ++tid);
	put16(msg+7, op == 4 ? 0x0100 : seq++);
	if (count) memcpy(msg+9, data, count);
	unsigned seen = 0, want = op == 4 ? 1 : 255;
	int len[8] = {0};
	for (int retry = 0; retry < 3; retry++) {
		msg[2] = want & ~seen;
		if (sendto(sock, msg, 9+count, 0, (void *)&server, sizeof server) < 0) return -1;
		for (int j = 0; j < 20; j++) {
			struct sockaddr_at from;
			socklen_t fl = sizeof from;
			byte b[588];
			int n = recvfrom(sock, b, sizeof b, 0, (void *)&from, &fl);
			if (n < 0) break;
			if (n < 9 || n > 587 || b[0] != 3 || (b[1]&192) != 128 ||
			    get16(b+3) != tid || b[2] > 7 || from.sat_port != server.sat_port ||
			    from.sat_addr.s_node != server.sat_addr.s_node ||
			    from.sat_addr.s_net != server.sat_addr.s_net) continue;
			int k = b[2];
			if (!k) result = (int32_t)get32(b+5);
			memcpy(answer + 578*k, b+9, n-9);
			len[k] = n-9;
			seen |= 1u << k;
			if (b[1] & 16) want = (2u << k)-1;
			if ((seen & want) != want) continue;
			msg[1] = 192;
			msg[2] = 0;
			memset(msg+5, 0, 4);
			sendto(sock, msg, 9, 0, (void *)&server, sizeof server);
			int total = 0;
			for (int i = 0; i < 8 && (want & (1u << i)); i++) {
				memmove(answer+total, answer+578*i, len[i]);
				total += len[i];
			}
			return total;
		}
	}
	return -1;
}

static int command(byte *b, int n)
{
	result = -1;
	return atalk ? asp(2, b, n) : dsi(2, b, n);
}

static int session(const char *host, unsigned port, const char *vol)
{
	struct timeval tv = {.tv_sec = atalk ? 2 : 8};
	if (atalk) {
		struct sockaddr_at local = {.sat_family = AF_APPLETALK};
		socklen_t size = sizeof local;
		if (bind(sock, (void *)&local, size) || getsockname(sock, (void *)&local, &size)) return errno;
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
		sid = local.sat_port;
		if (asp(4, NULL, 0) < 0 || (result & 65535) || !(result >> 24)) return ECONNREFUSED;
		server.sat_port = (uint32_t)result >> 24;
		sid = (uint32_t)result >> 16;
	} else {
		struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *ai;
		if (getaddrinfo(host, NULL, &hint, &ai)) return EHOSTUNREACH;
		((struct sockaddr_in *)ai->ai_addr)->sin_port = htons(port);
		sock = socket(AF_INET, SOCK_STREAM, 0);
		if (sock < 0) return errno;
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
		setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
		int rc = connect(sock, ai->ai_addr, ai->ai_addrlen);
		freeaddrinfo(ai);
		byte opts[6] = {1,4,0,0,4,0};
		if (rc || dsi(4, opts, 6) < 0 || result) return ECONNREFUSED;
	}
	byte login[] = "\022\006AFP2.2\017No User Authent";
	if (command(login, sizeof login-1) < 0) return EIO;
	if (result == -5003) {
		byte old[] = "\022\016AFPVersion 2.1\017No User Authent";
		if (command(old, sizeof old-1) < 0) return EIO;
	}
	if (result == -5003) {
		byte old[] = "\022\016AFPVersion 2.0\017No User Authent";
		if (command(old, sizeof old-1) < 0) return EIO;
	}
	if (result) return EACCES;
	byte b[80] = {24,0,0,32};
	b[4] = strlen(vol);
	memcpy(b+5, vol, b[4]);
	if (command(b, (6+b[4]) & ~1) < 4 || result || get16(answer) != 32) return ENOENT;
	volume_id = get16(answer+2);
	return 0;
}

/* Stable inode numbers for the life of a read-only mount. Limit the
 * cache and reject partial or malformed directory records. */
struct entry {
	uint32_t did, size;
	unsigned parent;
	int listed;
	char name[32];
};
static struct entry *files;
static unsigned used, capacity;
static uid_t owner;
static gid_t group;

static int add_entry(struct entry e)
{
	if (used == capacity) {
		if (capacity >= 4096) return EOVERFLOW;
		unsigned next = capacity ? capacity*2 : 32;
		struct entry *p = realloc(files, next*sizeof *p);
		if (!p) return ENOMEM;
		files = p;
		capacity = next;
	}
	files[used++] = e;
	return 0;
}

static int enumerate(unsigned parent)
{
	if (!files[parent].did) return ENOTDIR;
	if (files[parent].listed) return 0;
	byte b[20] = {9};
	put16(b+2, volume_id);
	put32(b+4, files[parent].did);
	put16(b+8, 0x240); /* long name and data length */
	put16(b+10, 0x140); /* long name and directory ID */
	put16(b+12, 64);
	put16(b+16, 4096);
	b[18] = 2;
	for (unsigned index = 1; index <= 4096;) {
		put16(b+14, index);
		int n = command(b, sizeof b);
		if (n < 0) return EIO;
		if (result == -5018) { files[parent].listed = 1; return 0; }
		if (result || n < 6 || memcmp(answer, b+8, 4)) return EIO;
		unsigned count = get16(answer+4);
		if (!count) { files[parent].listed = 1; return 0; }
		if (count > 64) return EIO;
		index += count;
		int pos = 6;
		for (unsigned i = 0; i < count; i++) {
			if (pos+8 > n) return EIO;
			byte *r = answer+pos;
			unsigned len = r[0], off = 2+get16(r+2);
			if (pos+len > n || off < 8 || off >= len || off+1+r[off] > len) return EIO;
			pos += len;
			struct entry e = {.parent = parent};
			if (r[1]&128) e.did = get32(r+4);
			else e.size = get32(r+4);
			unsigned size = r[off];
			if (!size || size >= sizeof e.name || memchr(r+off+1, 0, size)) return EIO;
			memcpy(e.name, r+off+1, size);
			if (strchr(e.name, '/') || !strcmp(e.name, ".") || !strcmp(e.name, "..")) continue;
			int err = add_entry(e);
			if (err) return err;
		}
	}
	return EOVERFLOW;
}

static int read_data(unsigned id, uint64_t offset, byte *dst, unsigned size)
{
	struct entry *e = files+id;
	if (offset >= e->size || !size) return 0;
	if (offset > INT32_MAX) return -EFBIG;
	if (size > e->size-offset) size = e->size-offset;
	byte b[48] = {26};
	put16(b+2, volume_id);
	put32(b+4, files[e->parent].did);
	b[11] = 1;
	b[12] = 2;
	b[13] = strlen(e->name);
	memcpy(b+14, e->name, b[13]);
	if (command(b, 14+b[13]) < 4 || result) return -EIO;
	byte read_req[14] = {27}, close_req[4] = {4};
	memcpy(read_req+2, answer+2, 2);
	memcpy(close_req+2, answer+2, 2);
	int total = 0;
	while (total < size) {
		unsigned chunk = size-total;
		if (chunk > 4096) chunk = 4096;
		put32(read_req+4, offset+total);
		put32(read_req+8, chunk);
		int n = command(read_req, sizeof read_req);
		if (n < 0 || n > chunk || (result && result != -5009)) { total = -EIO; break; }
		memcpy(dst+total, answer, n);
		total += n;
		if (!n || result) break;
	}
	command(close_req, 4);
	return total;
}

static void attributes(unsigned id, struct fuse_attr *a)
{
	a->ino = id;
	a->uid = owner;
	a->gid = group;
	a->mode = files[id].did ? S_IFDIR|0500 : S_IFREG|0400;
	a->nlink = files[id].did ? 2 : 1;
	a->size = files[id].size;
	a->blksize = 4096;
}

static int request(struct fuse_in_header *in, byte *out)
{
	if (in->opcode == FUSE_INIT) {
		struct fuse_init_out *v = (void *)out;
		v->major = 7;
		v->minor = 26;
		v->max_write = 4096;
		v->time_gran = 1;
		return sizeof *v;
	}
	if (!in->nodeid || in->nodeid >= used) return -ENOENT;
	unsigned id = in->nodeid;
	struct fuse_read_in *r = (void *)(in+1);
	if (in->opcode == FUSE_LOOKUP || in->opcode == FUSE_READDIR) {
		unsigned before = used;
		int err = enumerate(id);
		if (err) { used = before; return -err; }
	}
	switch (in->opcode) {
	case FUSE_LOOKUP:
		for (unsigned j = 2; j < used; j++)
			if (files[j].parent == id && !strcmp((char *)(in+1), files[j].name)) {
				struct fuse_entry_out *e = (void *)out;
				e->nodeid = j;
				e->attr_valid = e->entry_valid = 60;
				attributes(j, &e->attr);
				return sizeof *e;
			}
		return -ENOENT;
	case FUSE_GETATTR: {
		struct fuse_attr_out *e = (void *)out;
		e->attr_valid = 60;
		attributes(id, &e->attr);
		return sizeof *e;
	}
	case FUSE_READDIR: {
		unsigned len = 0;
		if (r->offset >= used) return 0;
		for (unsigned j = r->offset; j < used; j++) {
			if (j >= 2 && files[j].parent != id) continue;
			const char *name = !j ? "." : j == 1 ? ".." : files[j].name;
			unsigned size = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + strlen(name));
			if (len+size > r->size || len+size > 8192) break;
			struct fuse_dirent *d = (void *)(out+len);
			d->ino = !j ? id : j == 1 ? files[id].parent : j;
			d->off = j+1;
			d->type = files[d->ino].did ? 4 : 8;
			d->namelen = strlen(name);
			memcpy(d->name, name, d->namelen);
			len += size;
		}
		return len;
	}
	case FUSE_READ:
		return read_data(id, r->offset, out, r->size > 8192 ? 8192 : r->size);
	case FUSE_OPEN: case FUSE_OPENDIR:
		return sizeof(struct fuse_open_out);
	case FUSE_RELEASE: case FUSE_RELEASEDIR: case FUSE_FLUSH:
		return 0;
	case FUSE_STATFS: {
		struct fuse_statfs_out *v = (void *)out;
		v->st.bsize = v->st.frsize = 4096;
		v->st.namelen = 31;
		return sizeof *v;
	}
	default: return -ENOSYS;
	}
}

static void serve(int fd)
{
	struct { struct fuse_in_header h; byte data[8192]; } in;
	struct { struct fuse_out_header h; byte data[8192]; } out;
	struct pollfd p = {fd, POLLIN, 0};
	for (;;) {
		int rc = poll(&p, 1, 20000);
		if (rc < 0) break;
		if (!rc) {
			if (atalk) tickle();
			else {
				byte h[16] = {0, 5};
				put16(h+2, ++tid);
				if (transfer(h, 16, 1)) break;
			}
			continue;
		}
		if (read(fd, &in, sizeof in) < (ssize_t)sizeof in.h || in.h.opcode == FUSE_DESTROY) break;
		if (in.h.opcode == FUSE_FORGET || in.h.opcode == FUSE_BATCH_FORGET) continue;
		memset(&out, 0, sizeof out);
		int n = request(&in.h, out.data);
		out.h.unique = in.h.unique;
		out.h.error = n < 0 ? n : 0;
		out.h.len = sizeof out.h + (n < 0 ? 0 : n);
		if (write(fd, &out, out.h.len) < 0 && errno != ENOENT) break;
	}
	if (atalk) asp(1, NULL, 0);
}

int afp_mount(const char *path, const char *host, unsigned port, const char *vol,
              int ddp, uid_t uid, gid_t gid)
{
	if (strlen(vol) > 27) return ENAMETOOLONG;
	atalk = ddp;
	owner = uid;
	group = gid;
	if (atalk) {
		unsigned net, node;
		char extra;
		if (sscanf(host, "%5u.%3u%c", &net, &node, &extra) != 2 ||
		    !net || net >= 65535 || !node || node >= 254) return EINVAL;
		int err = ddp_init(net, node, port);
		if (err) return err;
	}
	int fd = open("/dev/fuse", O_RDWR);
	if (fd < 0) return errno;
	int sync[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sync)) return errno;
	pid_t child = fork();
	if (child < 0) return errno;
	if (!child) {
		close(sync[0]);
		close(0);
		close(1);
		close(2);
		if (setgroups(0, NULL) || setgid(gid) || setuid(uid)) _exit(1);
		signal(SIGPIPE, SIG_IGN);
		alarm(30);
		int err = session(host, port, vol);
		if (!err) err = add_entry((struct entry){0});
		if (!err) err = add_entry((struct entry){.did = 2, .parent = 1});
		if (!err) err = enumerate(1);
		if (write(sync[1], &err, sizeof err) != sizeof err || err ||
		    read(sync[1], &err, sizeof err) != sizeof err) _exit(1);
		alarm(0);
		close(sync[1]);
		serve(fd);
		_exit(0);
	}
	close(sync[1]);
	if (atalk) close(sock);
	int err;
	if (read(sync[0], &err, sizeof err) != sizeof err) return EIO;
	if (err) return err;
	char opts[144];
	snprintf(opts, sizeof opts, "fd=%d,rootmode=40000,user_id=%u,group_id=%u,default_permissions,max_read=8192",
	         fd, uid, gid);
	if (mount("AppleShare", path, "fuse", MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC, opts)) return errno;
	if (write(sync[0], &err, sizeof err) != sizeof err) {
		umount2(path, MNT_DETACH);
		return EIO;
	}
	return 0;
}

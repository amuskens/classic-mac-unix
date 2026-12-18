/* Unprivileged classic Mac archive decoder. Expand into a new private
 * folder. Never use an archive name as a command, link or absolute path. */
#define _GNU_SOURCE
#include "sit13_tables.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
typedef unsigned char B;
#define LIMIT (64u << 20)
static unsigned remaining = LIMIT;
static void fail(const char *s)
{
	fprintf(stderr, "Expand: %s\n", s);
	exit(1);
}
static void check(int ok)
{
	if (!ok)
		fail("Damaged archive or unsafe path.");
}
static unsigned u16(const B *p) { return p[0] * 256 + p[1]; }
static unsigned u32(const B *p) { return u16(p) * 65536u + u16(p + 2); }
static unsigned le16(const B *p) { return p[0] + 256 * p[1]; }
static unsigned le32(const B *p) { return le16(p) + 65536u * le16(p + 2); }
static B *space(unsigned n)
{
	check(n <= LIMIT);
	B *p = malloc(n ? n : 1);
	if (!p)
		fail("Not enough memory.");
	return p;
}
static void budget(unsigned n)
{
	check(n <= remaining);
	remaining -= n;
}
static void leaf(char *name, const B *p, unsigned n)
{
	check(n && n <= 255 && !memchr(p, 0, n));
	memcpy(name, p, n);
	name[n] = 0;
	check(!strpbrk(name, "/:\r\n\\") && strcmp(name, ".") && strcmp(name, "..") &&
	      strcmp(name, ".finf") && strcmp(name, ".rsrc"));
}
static int folder(int dir, const char *name, int reuse)
{
	check(!mkdirat(dir, name, 0700) || (reuse && errno == EEXIST));
	int fd = openat(dir, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	check(fd >= 0);
	return fd;
}
static void put(int dir, const char *side, const char *name, const B *p, unsigned n)
{
	int parent = side ? folder(dir, side, 1) : dir;
	int fd = openat(parent, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (fd < 0)
		fail("Duplicate name or file creation failed.");
	while (n) {
		ssize_t k = write(fd, p, n);
		if (k <= 0)
			fail("Write failed.");
		p += k;
		n -= k;
	}
	check(!close(fd));
	if (side)
		close(parent);
}
static unsigned crc(const B *p, unsigned n, int binhex)
{
	unsigned c = 0;
	while (n--) {
		if (binhex) {
			c ^= *p++ << 8;
			for (int i = 0; i < 8; i++)
				c = (c << 1) ^ ((c & 32768) ? 0x1021 : 0);
		} else {
			c ^= *p++;
			for (int i = 0; i < 8; i++)
				c = (c >> 1) ^ ((c & 1) ? 0xa001 : 0);
		}
	}
	return c & 65535;
}
/* Canonical prefix codes and the two literal contexts of StuffIt 13. */
typedef struct {
	short node[660][2];
	int used;
} Tree;
static const B *src, *end;
static unsigned bits, have;
static unsigned take(int n)
{
	while (have < n) {
		check(src < end);
		bits |= (unsigned)*src++ << have;
		have += 8;
	}
	unsigned v = bits & ((1u << n) - 1);
	bits >>= n;
	have -= n;
	return v;
}
static void insert(Tree *t, unsigned code, int len, int value, int rev)
{
	int a = 0;
	for (int i = 0; i < len; i++) {
		short *next = &t->node[a][(code >> (rev ? i : 31 - i)) & 1];
		if (i + 1 == len) {
			check(!*next);
			*next = -1 - value;
			return;
		}
		if (!*next) {
			check(t->used < 659);
			*next = ++t->used;
		}
		check(*next > 0);
		a = *next;
	}
}
static int sym(Tree *t)
{
	int a = 0;
	do {
		a = t->node[a][take(1)];
		check(a != 0);
	} while (a > 0);
	return -1 - a;
}
static void build(Tree *t, const B *lengths, int n, Tree *meta)
{
	B temp[321];
	if (!lengths) {
		int l = 0;
		for (int j = 0; j < n;) {
			int s = sym(meta), rep = 1;
			if (s <= 30)
				l = s + 1;
			else if (s == 31)
				l = -1;
			else if (s == 32)
				l++;
			else if (s == 33)
				l--;
			else if (s == 34)
				rep += take(1);
			else if (s == 35)
				rep += 2 + take(3);
			else
				rep += 10 + take(6);
			check(rep <= n - j && l >= -1 && l <= 32);
			while (rep--)
				temp[j++] = l > 0 ? l : 0;
		}
		lengths = temp;
	}
	uint64_t code = 0;
	for (int l = 1; l <= 32; l++)
		for (int j = 0; j < n; j++)
			if (lengths[j] == l) {
				check(code < ((uint64_t)1 << 32));
				insert(t, code, l, j, 0);
				code += 1u << (32 - l);
			}
}
#define TABLE(k) {FirstTreeLengths_##k, SecondTreeLengths_##k, OffsetTreeLengths_##k}
static void method13(B *out, unsigned n, const B *p, unsigned len)
{
	static const B *sets[][3] = {{NULL, NULL, NULL}, TABLE(1), TABLE(2), TABLE(3), TABLE(4), TABLE(5)};
	static const int sizes[] = {0, 11, 13, 14, 11, 11};
	Tree meta = {0}, lit = {0}, match = {0}, off = {0};
	src = p;
	end = p + len;
	bits = have = 0;
	int h = take(8), k = h >> 4;
	check(k <= 5);
	if (!k)
		for (int j = 0; j < 37; j++)
			insert(&meta, MetaCodes[j], MetaCodeLengths[j], j, 1);
	build(&lit, sets[k][0], 321, &meta);
	if (!k && (h & 8))
		match = lit;
	else
		build(&match, sets[k][1], 321, &meta);
	build(&off, sets[k][2], k ? sizes[k] : 10 + (h & 7), &meta);
	Tree *tree = &lit;
	for (unsigned i = 0; i < n;) {
		int s = sym(tree);
		if (s < 256) {
			out[i++] = s;
			tree = &lit;
			continue;
		}
		check(s < 320);
		unsigned count = s < 318 ? s - 253 : 65 + take(s == 318 ? 10 : 15);
		int bit = sym(&off);
		unsigned distance = 1 + (bit ? (1u << (bit - 1)) + take(bit - 1) : 0);
		check(distance <= i && count <= n - i);
		while (count--) {
			out[i] = out[i - distance];
			i++;
		}
		tree = &match;
	}
}
static unsigned rle(B *out, unsigned n, const B *p, unsigned len)
{
	unsigned i = 0;
	for (unsigned j = 0; j < len; j++) {
		if (p[j] != 144) {
			check(i < n);
			out[i++] = p[j];
			continue;
		}
		check(++j < len);
		if (!p[j]) {
			check(i < n);
			out[i++] = 144;
			continue;
		}
		unsigned rep = p[j] - 1;
		check(i && rep <= n - i);
		memset(out + i, out[i - 1], rep);
		i += rep;
	}
	return i;
}
static void sit(int dir, const B *p, unsigned n)
{
	check(n >= 22 && u32(p + 6) <= n && !memcmp(p + 10, "rLau", 4));
	unsigned pos = 22, size = u32(p + 6), count = 0;
	int stack[32] = {dir}, level = 0;
	while (pos < size) {
		check(size - pos >= 112 && ++count <= 4096);
		const B *h = p + pos;
		pos += 112;
		check(crc(h, 110, 0) == u16(h + 110));
		if (h[0] == 33) {
			check(level > 0);
			close(stack[level--]);
			continue;
		}
		char name[256];
		check(h[2] <= 63);
		leaf(name, h + 3, h[2]);
		if (h[0] == 32) {
			check(level < 31);
			stack[level + 1] = folder(stack[level], name, 0);
			level++;
			continue;
		}
		B fi[32] = {0};
		memcpy(fi, h + 66, 10);
		put(stack[level], ".finf", name, fi, 32);
		for (int j = 0; j < 2; j++) {
			unsigned raw = u32(h + 84 + 4 * j), stored = u32(h + 92 + 4 * j);
			check(stored <= size - pos);
			budget(raw);
			B *out = space(raw);
			if (!h[j]) {
				check(stored == raw);
				memcpy(out, p + pos, raw);
			} else if (h[j] == 13)
				method13(out, raw, p + pos, stored);
			else if (h[j] == 1)
				check(rle(out, raw, p + pos, stored) == raw);
			else
				fail("Unsupported StuffIt method. Try StuffIt Expander.");
			check(crc(out, raw, 0) == u16(h + 100 + 2 * j));
			if (j || raw)
				put(stack[level], j ? NULL : ".rsrc", name, out, raw);
			free(out);
			pos += stored;
		}
	}
	check(count && !level);
}
static void classic(int dir, B *p, unsigned n, int hex)
{
	char name[256];
	unsigned d, r, ds, rs;
	B fi[32] = {0};
	if (hex) {
		check(n >= 24 && p[0] <= 63 && n >= p[0] + 22u);
		leaf(name, p + 1, p[0]);
		unsigned h = p[0] + 20;
		check(crc(p, h, 1) == u16(p + h));
		memcpy(fi, p + 2 + p[0], 10);
		d = u32(p + h - 8);
		r = u32(p + h - 4);
		ds = h + 2;
		check(d <= n - ds && n - ds - d >= 2 && crc(p + ds, d, 1) == u16(p + ds + d));
		rs = ds + d + 2;
		check(r <= n - rs && n - rs - r >= 2 && crc(p + rs, r, 1) == u16(p + rs + r));
	} else {
		check(n >= 128 && !p[0] && p[1] <= 63 && !p[74] && !p[82]);
		leaf(name, p + 2, p[1]);
		memcpy(fi, p + 65, 9);
		fi[9] = p[101];
		d = u32(p + 83);
		r = u32(p + 87);
		ds = 128;
		check(d <= n - ds);
		rs = ds + ((d + 127) & ~127u);
		check(!r || (rs <= n && r <= n - rs));
	}
	if (d >= 22 && !memcmp(p + ds, "SIT!", 4)) {
		sit(dir, p + ds, d);
		return;
	}
	budget(d);
	budget(r);
	put(dir, NULL, name, p + ds, d);
	if (r)
		put(dir, ".rsrc", name, p + rs, r);
	put(dir, ".finf", name, fi, 32);
}
static void binhex(int dir, B *p, unsigned n)
{
	static const char alpha[] = "!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr";
	unsigned j = 0, v = 0, left = 0, i = 0;
	while (i < n && p[i] != ':')
		i++;
	check(i < n);
	i++;
	for (; i < n && p[i] != ':'; i++) {
		if (strchr(" \t\r\n", p[i]))
			continue;
		const char *c = strchr(alpha, p[i]);
		check(c != NULL);
		v = (v << 6) | (c - alpha);
		left += 6;
		if (left >= 8) {
			left -= 8;
			p[j++] = v >> left;
		}
	}
	check(i < n);
	B *decoded = space(LIMIT);
	unsigned size = rle(decoded, LIMIT, p, j);
	classic(dir, decoded, size, 1);
	free(decoded);
}
/* macOS Archive Utility stores Finder information and resource forks
 * separately in __MACOSX/dir/._name. Never honor an embedded filename. */
static void apple_double(int parent, const char *entry, const B *data, unsigned size)
{
	char name[256];
	leaf(name, (const B *)entry, strlen(entry));
	check(size >= 26 && u32(data) == 0x00051607 && u32(data + 4) == 0x00020000);
	unsigned count = u16(data + 24);
	check(count <= (size - 26) / 12);
	for (unsigned i = 0; i < count; i++) {
		const B *h = data + 26 + 12 * i;
		unsigned id = u32(h), offset = u32(h + 4), length = u32(h + 8);
		check(offset <= size && length <= size - offset);
		if (id == 2 && length)
			put(parent, ".rsrc", name, data + offset, length);
		if (id == 9 && length >= 32)
			put(parent, ".finf", name, data + offset, 32);
	}
}

/* Inflate one member to a pipe. We choose each destination and create
 * only regular files, never apply ZIP permissions or follow symlinks. */
static void zip(int dir, const char *archive, B *p, unsigned n)
{
	check(n >= 22);
	unsigned e = n - 22;
	while (e && le32(p + e) != 0x06054b50)
		e--;
	check(e && e + 22 + le16(p + e + 20) == n);
	unsigned count = le16(p + e + 10), pos = le32(p + e + 16);
	check(count && count <= 2048 && pos <= e);
	for (unsigned k = 0; k < count; k++) {
		check(pos <= e && e - pos >= 46);
		B *h = p + pos;
		check(le32(h) == 0x02014b50 && !(h[8] & 1));
		unsigned len = le16(h + 28), size = le32(h + 24);
		pos += 46 + len + le16(h + 30) + le16(h + 32);
		check(pos <= e && len && len < 1024 && !memchr(h + 46, 0, len));
		char full[1024], name[256];
		memcpy(full, h + 46, len);
		full[len] = 0;
		check(!strpbrk(full, "*?[]") && *full != '-');
		int parent = dup(dir);
		int side = !strncmp(full, "__MACOSX/", 9) && !strncmp(strrchr(full, '/') + 1, "._", 2);
		const char *s = side ? full + 9 : full, *next;
		while ((next = strchr(s, '/'))) {
			leaf(name, (const B *)s, next - s);
			int sub = folder(parent, name, 1);
			close(parent);
			parent = sub;
			s = next + 1;
		}
		if (*s) {
			leaf(name, (const B *)s, strlen(s));
			budget(size);
			B *data = space(size);
			int fd[2];
			check(!pipe(fd));
			pid_t pid = fork();
			check(pid >= 0);
			if (!pid) {
				close(fd[0]);
				dup2(fd[1], 1);
				close(fd[1]);
				execlp("unzip", "unzip", "-p", archive, full, (char *)0);
				_exit(127);
			}
			close(fd[1]);
			unsigned got = 0;
			while (got < size) {
				ssize_t a = read(fd[0], data + got, size - got);
				if (a <= 0)
					break;
				got += a;
			}
			B b;
			int status, exact = read(fd[0], &b, 1) == 0;
			close(fd[0]);
			check(waitpid(pid, &status, 0) == pid && !status && exact && got == size);
			if (side)
				apple_double(parent, name + 2, data, size);
			else
				put(parent, NULL, name, data, size);
			free(data);
		}
		close(parent);
	}
}
int main(int argc, char **argv)
{
	if (argc != 3)
		fail("usage: macexpand archive new-directory");
	int f = open(argv[1], O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	struct stat st;
	check(f >= 0 && !fstat(f, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= LIMIT);
	unsigned n = st.st_size;
	B *p = space(n);
	for (unsigned i = 0; i < n;) {
		ssize_t z = read(f, p + i, n - i);
		check(z > 0);
		i += z;
	}
	close(f);
	int dir = folder(AT_FDCWD, argv[2], 0);
	if (n >= 22 && !memcmp(p, "SIT!", 4))
		sit(dir, p, n);
	else if (n >= 4 && !memcmp(p, "PK\003\004", 4))
		zip(dir, argv[1], p, n);
	else if (!p[0])
		classic(dir, p, n, 0);
	else if (p[0] == ':' || memmem(p, n, "BinHex", 6))
		binhex(dir, p, n);
	else
		fail("Unknown format. Try StuffIt Expander.");
	close(dir);
	free(p);
	return 0;
}

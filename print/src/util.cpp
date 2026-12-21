#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

void buf_init(Buf* b, size_t limit)
{
    b->p = 0;
    b->n = b->cap = 0;
    b->limit = limit ? limit : (size_t)1 << 30;
    b->err = false;
}

void buf_free(Buf* b)
{
    free(b->p);
    b->p = 0;
    b->n = b->cap = 0;
}

bool buf_reserve(Buf* b, size_t more)
{
    size_t need;
    if (b->err) return false;
    if (!mp_add(b->n, more, &need) || need > b->limit) {
        b->err = true;
        return false;
    }
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > b->limit / 2) { cap = b->limit; break; }
        cap *= 2;
    }
    uint8_t* p = (uint8_t*)realloc(b->p, cap);
    if (!p) {
        b->err = true;
        return false;
    }
    b->p = p;
    b->cap = cap;
    return true;
}

void buf_put(Buf* b, const void* d, size_t n)
{
    if (!n || !buf_reserve(b, n)) return;
    memcpy(b->p + b->n, d, n);
    b->n += n;
}

void buf_puts(Buf* b, const char* s) { buf_put(b, s, strlen(s)); }

void buf_int(Buf* b, long v)
{
    char t[24];
    int i = sizeof t;
    unsigned long u = v < 0 ? 0ul - (unsigned long)v : (unsigned long)v;
    do {
        t[--i] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (v < 0) t[--i] = '-';
    buf_put(b, t + i, sizeof t - i);
}

// a/d rounded to `places` decimals (d > 0, places <= 6)
static void put_dec(Buf* b, long long a, long d, int places)
{
    long scale = 1;
    for (int i = 0; i < places; i++) scale *= 10;
    bool neg = a < 0;
    unsigned long long u = neg ? 0ull - (unsigned long long)a : (unsigned long long)a;
    unsigned long long ip = u / (unsigned long)d, rem = u % (unsigned long)d;
    // rem < d <= 2^17 and scale <= 10^6: no overflow
    unsigned long long fp = (rem * scale + d / 2) / d;
    if (fp >= (unsigned long long)scale) { ip++; fp -= scale; }
    if (neg && (ip || fp)) buf_putc(b, '-');
    char t[24];
    int i = sizeof t;
    do { t[--i] = (char)('0' + ip % 10); ip /= 10; } while (ip);
    buf_put(b, t + i, sizeof t - i);
    if (fp) {
        int n = places;
        while (n > 0 && fp % 10 == 0) { fp /= 10; n--; }
        for (int k = n - 1; k >= 0; k--) { t[k] = (char)('0' + fp % 10); fp /= 10; }
        buf_putc(b, '.');
        buf_put(b, t, n);
    }
}

void buf_fix64(Buf* b, long v)
{
    if ((v & 63) == 0) buf_int(b, v / 64);
    else put_dec(b, v, 64, 3);
}

void buf_fix16(Buf* b, long long v) { put_dec(b, v, 65536, 5); }
void buf_ratio(Buf* b, long long a, long d) { put_dec(b, a, d > 0 ? d : 1, 4); }

const uint16_t kMacRomanUni[128] = {
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
    0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
    0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
    0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
    0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
    0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
    0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
    0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
    0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
    0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
    0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
    0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
    0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
    0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

const uint8_t kMacToWin[128] = {
    0xC4, 0xC5, 0xC7, 0xC9, 0xD1, 0xD6, 0xDC, 0xE1,
    0xE0, 0xE2, 0xE4, 0xE3, 0xE5, 0xE7, 0xE9, 0xE8,
    0xEA, 0xEB, 0xED, 0xEC, 0xEE, 0xEF, 0xF1, 0xF3,
    0xF2, 0xF4, 0xF6, 0xF5, 0xFA, 0xF9, 0xFB, 0xFC,
    0x86, 0xB0, 0xA2, 0xA3, 0xA7, 0x95, 0xB6, 0xDF,
    0xAE, 0xA9, 0x99, 0xB4, 0xA8, 0x00, 0xC6, 0xD8,
    0x00, 0xB1, 0x00, 0x00, 0xA5, 0xB5, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xAA, 0xBA, 0x00, 0xE6, 0xF8,
    0xBF, 0xA1, 0xAC, 0x00, 0x83, 0x00, 0x00, 0xAB,
    0xBB, 0x85, 0xA0, 0xC0, 0xC3, 0xD5, 0x8C, 0x9C,
    0x96, 0x97, 0x93, 0x94, 0x91, 0x92, 0xF7, 0x00,
    0xFF, 0x9F, 0x00, 0x80, 0x8B, 0x9B, 0x00, 0x00,
    0x87, 0xB7, 0x82, 0x84, 0x89, 0xC2, 0xCA, 0xC1,
    0xCB, 0xC8, 0xCD, 0xCE, 0xCF, 0xCC, 0xD3, 0xD4,
    0x00, 0xD2, 0xDA, 0xDB, 0xD9, 0x00, 0x88, 0x98,
    0xAF, 0x00, 0x00, 0x00, 0xB8, 0x00, 0x00, 0x00,
};

// Length of the valid UTF-8 sequence at s (n bytes left), 0 if invalid
static size_t utf8_len(const uint8_t* s, size_t n)
{
    uint8_t c = s[0];
    size_t len;
    uint32_t cp;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
    else return 0;
    if (len > n) return 0;
    for (size_t i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = cp << 6 | (s[i] & 0x3F);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF))
        return 0;
    return len;
}

static size_t put_utf8(uint32_t cp, char* o)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | cp >> 6);
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    o[0] = (char)(0xE0 | cp >> 12);
    o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

void mp_text_utf8(const char* in, size_t inlen, char* out, size_t outsz)
{
    const uint8_t* s = (const uint8_t*)in;
    size_t n = 0;
    while (n < inlen && s[n]) n++;
    bool utf8 = true;
    for (size_t i = 0; i < n;) {
        size_t l = utf8_len(s + i, n - i);
        if (!l) { utf8 = false; break; }
        i += l;
    }
    size_t o = 0;
    if (!outsz) return;
    for (size_t i = 0; i < n;) {
        char t[4];
        size_t tl;
        if (utf8) {
            tl = utf8_len(s + i, n - i);
            memcpy(t, s + i, tl);
            i += tl;
        } else {
            uint8_t c = s[i++];
            tl = put_utf8(c < 0x80 ? c : kMacRomanUni[c - 0x80], t);
        }
        if (tl == 1 && ((uint8_t)t[0] < 0x20 || t[0] == 0x7F)) t[0] = ' ';
        if (o + tl >= outsz) break;
        memcpy(out + o, t, tl);
        o += tl;
    }
    out[o] = 0;
}

void mp_strlcpy_utf8(char* dst, const char* src, size_t outsz)
{
    if (!outsz) return;
    size_t n = strlen(src);
    if (n >= outsz) {
        n = outsz - 1;
        while (n > 0 && ((uint8_t)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

void mp_safe_filename(const char* in, char* out, size_t outsz)
{
    size_t o = 0;
    if (outsz < 9) { if (outsz) out[0] = 0; return; }
    // `in` is UTF-8 (mp_text_utf8); copy whole characters only
    for (const uint8_t* s = (const uint8_t*)in; *s;) {
        uint8_t c = *s;
        size_t l = c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        size_t avail = strnlen((const char*)s, l);
        if (avail < l) break;
        if (o + l >= outsz) break;
        if (l == 1) {
            if (c < 0x20 || c == 0x7F || c >= 0x80) c = ' ';
            if (c == '/') c = '-';
            s++;
            if (o == 0 && (c == '.' || c == ' ' || c == '-')) continue;
            out[o++] = (char)c;
        } else {
            memcpy(out + o, s, l);
            o += l;
            s += l;
        }
    }
    out[o] = 0;
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;
    // a trailing ".pdf" from the application is dropped; we add our own
    if (o >= 4 && (out[o - 4] == '.') &&
        (out[o - 3] | 32) == 'p' && (out[o - 2] | 32) == 'd' && (out[o - 1] | 32) == 'f') {
        o -= 4;
        out[o] = 0;
        while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;
    }
    if (!o) memcpy(out, "Untitled", 9);
}

bool mp_getpw_uid(const char* path, unsigned uid, PwEnt* out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    // /etc/passwd is small; read at most 256 KB
    size_t cap = 256 * 1024, n = 0;
    char* d = (char*)malloc(cap + 1);
    if (!d) { close(fd); return false; }
    for (;;) {
        ssize_t r = read(fd, d + n, cap - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
        if (n == cap) break;
    }
    close(fd);
    d[n] = 0;
    bool found = false;
    for (char* line = d; line && *line && !found;) {
        char* nl = strchr(line, '\n');
        if (nl) *nl = 0;
        // name:pw:uid:gid:gecos:home:shell
        char* f[7];
        int nf = 0;
        char* p = line;
        f[nf++] = p;
        while (*p && nf < 7) {
            if (*p == ':') { *p = 0; f[nf++] = p + 1; }
            p++;
        }
        if (nf >= 6 && f[2][0] && f[3][0]) {
            char* e;
            unsigned long u = strtoul(f[2], &e, 10);
            unsigned long g = strtoul(f[3], &e, 10);
            if (u == uid && strlen(f[0]) < sizeof out->name && strlen(f[5]) < sizeof out->home) {
                out->uid = (unsigned)u;
                out->gid = (unsigned)g;
                strcpy(out->name, f[0]);
                strcpy(out->home, f[5]);
                found = true;
            }
        }
        line = nl ? nl + 1 : 0;
    }
    free(d);
    return found;
}

bool mp_write_all(int fd, const void* p, size_t n)
{
    const uint8_t* s = (const uint8_t*)p;
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        s += w;
        n -= (size_t)w;
    }
    return true;
}

// Small helpers shared by the converter, the daemon and the CLI. No C++
// library: plain C headers, malloc, no exceptions (docs/printing.md).
#ifndef MP_UTIL_H
#define MP_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Overflow-checked size arithmetic. Every size computed from input goes
// through these.
static inline bool mp_mul(size_t a, size_t b, size_t* r) { return !__builtin_mul_overflow(a, b, r); }
static inline bool mp_add(size_t a, size_t b, size_t* r) { return !__builtin_add_overflow(a, b, r); }

// A growable byte buffer. Allocation failure or passing `limit` sets `err`
// and later writes are dropped; callers check err once at the end.
struct Buf {
    uint8_t* p;
    size_t n, cap, limit;
    bool err;
};
void buf_init(Buf* b, size_t limit);
void buf_free(Buf* b);
bool buf_reserve(Buf* b, size_t more);
void buf_put(Buf* b, const void* d, size_t n);
static inline void buf_putc(Buf* b, char c) {
    if (b->n < b->cap) b->p[b->n++] = (uint8_t)c;
    else buf_put(b, &c, 1);
}
void buf_puts(Buf* b, const char* s);
void buf_int(Buf* b, long v);
// v in 1/64 units, printed as a decimal with at most 3 places
void buf_fix64(Buf* b, long v);
// v / 65536 with up to 5 places
void buf_fix16(Buf* b, long long v);
// a / b (b > 0) with up to 4 places
void buf_ratio(Buf* b, long long a, long d);

// MacRoman 0x80-0xFF as Unicode, and to Windows-1252 (0 = not there)
extern const uint16_t kMacRomanUni[128];
extern const uint8_t kMacToWin[128];

// Copy a fixed-size field (NUL-padded or full) into UTF-8. If the bytes
// are valid UTF-8 they are kept, else they are read as MacRoman. Control
// characters become spaces. out gets at most outsz-1 bytes plus a NUL,
// cut at a character boundary.
void mp_text_utf8(const char* in, size_t inlen, char* out, size_t outsz);
// Truncate a UTF-8 string to fit dst (outsz incl. NUL) at a char boundary.
void mp_strlcpy_utf8(char* dst, const char* src, size_t outsz);
// Make a file name from a document name: no '/', no leading '.', no
// control characters, at most maxlen bytes; "Untitled" when empty.
void mp_safe_filename(const char* in, char* out, size_t outsz);

// Minimal /etc/passwd lookup (static binaries: no NSS)
struct PwEnt {
    unsigned uid, gid;
    char name[33];
    char home[256];
};
bool mp_getpw_uid(const char* passwd_path, unsigned uid, PwEnt* out);

// write() all of it, retrying on EINTR and short writes
bool mp_write_all(int fd, const void* p, size_t n);

#endif

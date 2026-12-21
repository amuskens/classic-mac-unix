/*
 * core.h - the parts of Copland Installer that need no Mac: the pre-flight
 * rules, the ROM classes, the disk eligibility rules (partition map and
 * marker parsing) and CRC-32. Plain C, used by main.c on the Mac and by
 * test_core.c on the host. The rules are the ones in docs/installer.md.
 *
 * Nothing here writes a disk. ci_marker_build only fills a buffer.
 */
#ifndef CI_CORE_H
#define CI_CORE_H

#include <stdint.h>
#include <stddef.h>

/* ---- pre-flight ---- */

enum { CI_PASS = 0, CI_INFO, CI_WARN, CI_STOP };

/* bits of ci_facts.have: the Gestalt selector answered */
enum {
    CI_HAVE_PROC = 1 << 0, CI_HAVE_MMU = 1 << 1, CI_HAVE_FPU = 1 << 2,
    CI_HAVE_RAM = 1 << 3, CI_HAVE_VM = 1 << 4, CI_HAVE_ADDR = 1 << 5,
    CI_HAVE_SYSV = 1 << 6, CI_HAVE_FS = 1 << 7, CI_HAVE_ALIS = 1 << 8,
    CI_HAVE_MACH = 1 << 9, CI_HAVE_ROMSIZE = 1 << 10, CI_HAVE_ROMV = 1 << 11,
    CI_HAVE_FREE = 1 << 12, CI_HAVE_TEMPFREE = 1 << 13
};

typedef struct {
    uint32_t have;
    int32_t proc;           /* 'proc' */
    int32_t mmu;            /* 'mmu ' */
    int32_t fpu;            /* 'fpu ' */
    uint32_t ram_kb;        /* 'ram ' / 1024 */
    int32_t vm;             /* 'vm  ' */
    int32_t addr;           /* 'addr' */
    int32_t sysv;           /* 'sysv', BCD */
    int32_t fs;             /* 'fs  ' */
    int32_t alis;           /* 'alis' */
    int32_t mach;           /* 'mach' */
    uint32_t rom_size;      /* 'rom ', bytes */
    int32_t romv;           /* 'romv' */
    uint32_t rom_first;     /* first long of the ROM */
    uint32_t free_kb;       /* free space on the volume that would get the Copland folder */
    uint32_t tempfree_kb;   /* TempFreeMem() / 1024 */
    char volume[32];        /* name of that volume */
} ci_facts;

typedef struct {
    const char *name;
    int level;              /* CI_PASS .. CI_STOP */
    char text[200];
} ci_check;

enum { CI_MAX_CHECKS = 16 };

/* Fill out[] (room for CI_MAX_CHECKS); returns the number of checks. */
int ci_preflight(const ci_facts *f, ci_check *out);
/* The worst level in a list. */
int ci_worst(const ci_check *c, int n);
const char *ci_level_name(int level);
const char *ci_machine_name(int32_t mach);      /* NULL if unknown */
/* May the SCSI bus be used directly? Not while Virtual Memory is on: the
 * application's buffers are not held, and a page fault while the installer
 * holds the bus could not be served from a SCSI disk. */
int ci_scan_allowed(const ci_facts *f);

/* limits, docs/installer.md "Pre-flight checks" */
enum {
    CI_RAM_STOP_KB = 16 * 1024,     /* below: stop */
    CI_RAM_WARN_KB = 32 * 1024,     /* below: warning */
    CI_FREE_NEED_KB = 7 * 1024,     /* kernel + Penguin + ROM + 1 MB */
    CI_TEMPFREE_NEED_KB = 6 * 1024  /* Penguin's 2 MB minimum + the kernel */
};

/* ---- ROM ---- */

/* 'A' tested, 'B' same family not run, 'C' 32-bit clean but unknown,
 * 'D' not usable by MacBox. version is 'romv' for the machine's own ROM or
 * the word at offset 8 of a ROM file. */
char ci_rom_class(uint32_t size, uint32_t version, uint32_t first_long);
/* Class of a ROM file from its first 16 bytes and its length. */
char ci_rom_file_class(const uint8_t *head, uint32_t size);
const char *ci_rom_class_text(char cls);
/* Does the design offer to save a ROM of this class? */
int ci_rom_saveable(char cls);

/* ---- CRC-32 (IEEE 802.3, as zlib) ---- */

uint32_t ci_crc32(uint32_t crc, const void *data, size_t len);

/* ---- the marker block (block 0 of a disk the installer is working on) ---- */

enum { CI_MARK_INSTALLING = 1, CI_MARK_RELEASED = 2 };
enum { CI_BLOCK = 512, CI_LABEL_LEN = 24 };    /* "Copland-" + 16 hex digits */

typedef struct {
    int state;
    char label[32];
    uint8_t nonce[8];
} ci_marker;

/* Fill a 512-byte block. Returns 0, or -1 if the label is not a Copland label. */
int ci_marker_build(uint8_t *block, const ci_marker *m);
/* Returns 0 and fills m if block is a valid marker. */
int ci_marker_parse(const uint8_t *block, ci_marker *m);
/* "Copland-" followed by exactly 16 lower-case hex digits */
int ci_label_valid(const char *label);

/* ---- disks ---- */

/* Layout of the target disk, in 512-byte blocks. */
enum {
    CI_HEAD_BLOCKS = 2048,          /* blocks 0..2047: block 0, map, unused */
    CI_ROOT_START = 2048,
    CI_ROOT_BLOCKS = 480L * 2048,   /* the fixed 480 MB filesystem */
    CI_NEED_BLOCKS = CI_ROOT_START + CI_ROOT_BLOCKS,
    CI_TAIL_BLOCKS = 2048,
    CI_SPOTS = 32, CI_SPOT_BLOCKS = 64
};

/* Read count blocks at lba into buf. 0 = success. */
typedef int (*ci_read_fn)(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf);

/* What the Mac side found out about one SCSI ID before any block is read. */
typedef struct {
    int scsi_id;
    int ptype;              /* INQUIRY peripheral device type */
    int removable;          /* INQUIRY RMB */
    char vendor[9], product[17], revision[5];
    int cap_ok;             /* READ CAPACITY answered */
    uint32_t blocks;
    uint32_t block_size;
    int wp_known;           /* MODE SENSE answered */
    int write_protected;
    int in_use;             /* a drive queue entry belongs to this ID's driver */
    int use_unknown;        /* Mac OS has a drive that could not be tied to any
                             * SCSI ID, so "not in use" cannot be shown for this disk */
    int startup;            /* it carries the startup volume */
    int app_volume;         /* it carries the volume the installer runs from */
    char volume[32];        /* a volume mounted from it, or "" */
} ci_disk_in;

/* what the sampled blocks hold */
enum {
    CI_C_UNREAD = 0,        /* not read (in use, not a disk, too small, ...) */
    CI_C_BLANK,
    CI_C_COPLAND,           /* a complete Copland disk */
    CI_C_MARKER,            /* marker in block 0, rest of the head as the rule allows */
    CI_C_APM,               /* some other Apple partition map */
    CI_C_PC,                /* PC partition table or boot sector */
    CI_C_HFS,               /* bare HFS or HFS+ volume */
    CI_C_EXT,               /* bare ext2/3/4 */
    CI_C_DATA               /* anything else that is not zero */
};

/* verdict */
enum {
    CI_V_NO = 0,
    CI_V_INSTALL,           /* blank: a first install may write it */
    CI_V_REINSTALL,         /* complete Copland disk: Reinstall or Remove only */
    CI_V_OWN                /* marker disk: the installer's own, any state */
};

/* reasons a disk is not eligible (bits) */
enum {
    CI_R_IN_USE = 1 << 0, CI_R_NOT_DISK = 1 << 1, CI_R_REMOVABLE = 1 << 2,
    CI_R_NO_CAPACITY = 1 << 3, CI_R_BLOCK_SIZE = 1 << 4, CI_R_READ_ERROR = 1 << 5,
    CI_R_CONTENT = 1 << 6, CI_R_WRITE_PROTECTED = 1 << 7, CI_R_TOO_SMALL = 1 << 8,
    CI_R_USE_UNKNOWN = 1 << 9
};

typedef struct {
    int verdict;
    uint32_t reasons;
    int content;
    ci_marker marker;       /* content == CI_C_MARKER */
    int marker_has_map;     /* ... and blocks 1-2 hold the Copland map */
    char label[32];         /* content == CI_C_COPLAND or CI_C_MARKER */
    uint32_t blocks_read;
    uint32_t first_nonzero; /* content == CI_C_DATA: where */
    char text[240];         /* verdict and reasons in plain words */
} ci_disk_out;

/* The i-th range the blank test reads (i from 0). Returns 0 when i is past
 * the end. Range 0 is always the head. */
int ci_sample_range(uint32_t blocks, int i, uint32_t *lba, uint32_t *count);

/* Decide. buf is scratch of at least bufblocks * 512 bytes (bufblocks >= 4).
 * read is not called at all for a disk that is or may be in use, is not a
 * fixed 512-byte disk, gave no capacity, or is too small for Copland. */
void ci_classify_disk(const ci_disk_in *in, ci_read_fn read, void *ctx,
                      uint8_t *buf, uint32_t bufblocks, ci_disk_out *out);

/* One line for the list: "ID 3  QUANTUM BlueSCSI Pico 1.0  512 MB". */
void ci_disk_title(const ci_disk_in *in, char *text, size_t size);

#endif

/*
 * core.c - see core.h. No Mac headers, no I/O.
 */
#include "core.h"
#include <stdio.h>
#include <string.h>

/* ---------- small helpers ---------- */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static unsigned be16(const uint8_t *p) { return ((unsigned)p[0] << 8) | p[1]; }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static int all_zero(const uint8_t *p, size_t n)
{
    while (n--)
        if (*p++) return 0;
    return 1;
}

static void append(char *text, size_t size, const char *more)
{
    size_t n = strlen(text);
    if (n + 1 < size)
        snprintf(text + n, size - n, "%s", more);
}

/* ---------- CRC-32 ---------- */

uint32_t ci_crc32(uint32_t crc, const void *data, size_t len)
{
    static uint32_t table[256];
    const uint8_t *p = data;
    if (!table[1]) {
        uint32_t i, c;
        int k;
        for (i = 0; i < 256; i++) {
            c = i;
            for (k = 0; k < 8; k++)
                c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    }
    crc = ~crc;
    while (len--)
        crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc & 0xFFFFFFFFUL;
}

/* ---------- pre-flight ---------- */

const char *ci_level_name(int level)
{
    switch (level) {
    case CI_PASS: return "Pass";
    case CI_INFO: return "Note";
    case CI_WARN: return "Warning";
    default:      return "Stop";
    }
}

const char *ci_machine_name(int32_t mach)
{
    /* gestaltMachineType values: Linux passes the same number from Penguin
     * as its model ID, so this is the table of Linux 6.18.68
     * arch/m68k/include/uapi/asm/bootinfo-mac.h, with its "aka" names.
     * copland-report (rootfs/usr/bin) carries the same table. */
    switch (mach) {
    case 6:   return "Macintosh II";
    case 7:   return "Macintosh IIx";
    case 8:   return "Macintosh IIcx";
    case 9:   return "Macintosh SE/30";
    case 11:  return "Macintosh IIci";
    case 13:  return "Macintosh IIfx";
    case 18:  return "Macintosh IIsi";
    case 19:  return "Macintosh LC";
    case 20:  return "Quadra 900";
    case 21:  return "PowerBook 170";
    case 22:  return "Quadra 700";
    case 23:  return "Classic II (Performa 200)";
    case 25:  return "PowerBook 140";
    case 26:  return "Quadra 950";
    case 27:  return "Macintosh LC III (Performa 450)";
    case 29:  return "PowerBook Duo 210";
    case 30:  return "Centris 650";
    case 32:  return "PowerBook Duo 230";
    case 33:  return "PowerBook 180";
    case 34:  return "PowerBook 160";
    case 35:  return "Quadra 800";
    case 36:  return "Quadra 650";
    case 37:  return "Macintosh LC II (Performa 400-430)";
    case 38:  return "PowerBook Duo 250";
    case 44:  return "Macintosh IIvi";
    case 45:  return "Performa 600";
    case 48:  return "Macintosh IIvx";
    case 49:  return "Color Classic (Performa 250)";
    case 50:  return "PowerBook 165c";
    case 52:  return "Centris 610";
    case 53:  return "Quadra 610";
    case 54:  return "PowerBook 145";
    case 56:  return "Performa 520 (LC 520)";
    case 60:  return "Centris 660AV";
    case 62:  return "Performa 460 (LC III+, Performa 466/467)";
    case 71:  return "PowerBook 180c";
    case 72:  return "PowerBook 520 (520c, 540, 540c, 550c)";
    case 77:  return "PowerBook Duo 270c";
    case 78:  return "Quadra 840AV";
    case 80:  return "Performa 550 (LC 550, Performa 560)";
    case 83:  return "Color Classic II (Performa 275)";
    case 84:  return "PowerBook 165";
    case 85:  return "PowerBook 190";
    case 88:  return "Macintosh TV";
    case 89:  return "Performa 475 (LC 475, Performa 476)";
    case 90:  return "Performa 475 with FPU";
    case 92:  return "Performa 575 (LC 575, Performa 577/578)";
    case 94:  return "Quadra 605";
    case 95:  return "Quadra 605 at 33 MHz";
    case 98:  return "Quadra 630 (LC 630, Performa 630-640)";
    case 99:  return "Performa 580 (LC 580)";
    case 102: return "PowerBook Duo 280";
    case 103: return "PowerBook Duo 280c";
    case 115: return "PowerBook 150";
    }
    return NULL;
}

static ci_check *add(ci_check *out, int *n, const char *name, int level)
{
    ci_check *c = &out[(*n)++];
    c->name = name;
    c->level = level;
    c->text[0] = 0;
    return c;
}

#define TEXT(c, ...) snprintf((c)->text, sizeof (c)->text, __VA_ARGS__)

static ci_check *missing(ci_check *out, int *n, const char *name)
{
    ci_check *c = add(out, n, name, CI_WARN);
    TEXT(c, "This Macintosh did not answer the question. Not checked.");
    return c;
}

int ci_preflight(const ci_facts *f, ci_check *out)
{
    int n = 0;
    ci_check *c;

    /* CPU */
    if (!(f->have & CI_HAVE_PROC))
        missing(out, &n, "Processor");
    else if (f->proc == 4 || f->proc == 5) {
        c = add(out, &n, "Processor", CI_PASS);
        TEXT(c, "%s.", f->proc == 4 ? "68030" : "68040");
    } else if (f->proc >= 1 && f->proc <= 3) {
        static const char *const names[] = { "68000", "68010", "68020" };
        c = add(out, &n, "Processor", CI_STOP);
        TEXT(c, "%s. Copland needs a 68030 or 68040%s.", names[f->proc - 1],
             f->proc == 3 ? " (its Linux kernel is not built for the 68020)" : "");
    } else {
        c = add(out, &n, "Processor", CI_STOP);
        TEXT(c, "Unknown processor type %ld. Copland needs a 68030 or 68040.", (long)f->proc);
    }

    /* MMU */
    if (!(f->have & CI_HAVE_MMU))
        missing(out, &n, "Memory management");
    else if (f->mmu >= 2 && f->mmu <= 4) {
        static const char *const names[] = { "68851", "68030 built in", "68040 built in" };
        c = add(out, &n, "Memory management", CI_PASS);
        TEXT(c, "%s.", names[f->mmu - 2]);
    } else {
        c = add(out, &n, "Memory management", CI_STOP);
        TEXT(c, "None. Linux needs a memory management unit.");
    }

    /* FPU */
    if (!(f->have & CI_HAVE_FPU))
        missing(out, &n, "Floating point");
    else if (f->fpu >= 1 && f->fpu <= 3) {
        static const char *const names[] = { "68881", "68882", "68040 built in" };
        c = add(out, &n, "Floating point", CI_PASS);
        TEXT(c, "%s.", names[f->fpu - 1]);
    } else if (f->fpu == 0) {
        c = add(out, &n, "Floating point", CI_WARN);
        TEXT(c, "No floating-point unit. Linux then emulates one, which is slow and has not been tested.");
    } else {
        c = add(out, &n, "Floating point", CI_WARN);
        TEXT(c, "Unknown floating-point unit type %ld.", (long)f->fpu);
    }

    /* RAM */
    if (!(f->have & CI_HAVE_RAM))
        missing(out, &n, "Memory");
    else if (f->ram_kb < CI_RAM_STOP_KB) {
        c = add(out, &n, "Memory", CI_STOP);
        TEXT(c, "%lu MB. Copland needs 16 MB or more.", (unsigned long)(f->ram_kb / 1024));
    } else if (f->ram_kb < CI_RAM_WARN_KB) {
        c = add(out, &n, "Memory", CI_WARN);
        TEXT(c, "%lu MB. Enough for Linux and one Macintosh, without snapshots. 32 MB or more is better.",
             (unsigned long)(f->ram_kb / 1024));
    } else {
        c = add(out, &n, "Memory", CI_PASS);
        TEXT(c, "%lu MB.", (unsigned long)(f->ram_kb / 1024));
    }

    /* Virtual memory. A System without the selector has no virtual memory. */
    if ((f->have & CI_HAVE_VM) && (f->vm & 1)) {
        c = add(out, &n, "Virtual memory", CI_STOP);
        TEXT(c, "On. Turn off Virtual Memory in the Memory control panel and restart.");
    } else {
        c = add(out, &n, "Virtual memory", CI_PASS);
        TEXT(c, "Off.");
    }

    /* 32-bit addressing: bit 0 = running 32-bit, bit 2 = 32-bit capable */
    if (!(f->have & CI_HAVE_ADDR))
        missing(out, &n, "32-bit addressing");
    else if (f->addr & 1) {
        c = add(out, &n, "32-bit addressing", CI_PASS);
        TEXT(c, "On.");
    } else if (f->addr & 4) {
        c = add(out, &n, "32-bit addressing", CI_STOP);
        TEXT(c, "Off. Turn on 32-Bit Addressing in the Memory control panel and restart.");
    } else {
        c = add(out, &n, "32-bit addressing", CI_STOP);
        TEXT(c, "Not available. Install MODE32 7.5 or the 32-Bit System Enabler "
                "(not included), turn on 32-Bit Addressing and restart.");
    }

    /* System version */
    if (!(f->have & CI_HAVE_SYSV))
        missing(out, &n, "System software");
    else {
        int major = (f->sysv >> 8) & 0xFF, minor = (f->sysv >> 4) & 0xF, bug = f->sysv & 0xF;
        if (f->sysv < 0x0700) {
            c = add(out, &n, "System software", CI_STOP);
            TEXT(c, "%x.%d.%d. The installer needs System 7 or later.", major, minor, bug);
        } else if (f->sysv == 0x0753) {
            c = add(out, &n, "System software", CI_PASS);
            TEXT(c, "7.5.3. This System Folder can be the source of Mac OS for Copland.");
        } else {
            c = add(out, &n, "System software", CI_PASS);
            TEXT(c, "%x.%d.%d. Copland can start from it. The Macs it runs need System 7.5.3 "
                    "from an install disk or a download.", major, minor, bug);
        }
    }

    /* File Manager: bit 1 = FSSpec calls */
    if (!(f->have & CI_HAVE_FS) || !(f->fs & 2)) {
        c = add(out, &n, "File Manager", CI_STOP);
        TEXT(c, "The System 7 file calls are missing.");
    } else {
        c = add(out, &n, "File Manager", CI_PASS);
        TEXT(c, "System 7 file calls present.");
    }

    /* Alias Manager: bit 0 */
    if (!(f->have & CI_HAVE_ALIS) || !(f->alis & 1)) {
        c = add(out, &n, "Alias Manager", CI_STOP);
        TEXT(c, "Missing. Penguin's settings need it.");
    } else {
        c = add(out, &n, "Alias Manager", CI_PASS);
        TEXT(c, "Present.");
    }

    /* Machine: information only */
    c = add(out, &n, "Machine", CI_INFO);
    if (!(f->have & CI_HAVE_MACH))
        TEXT(c, "Unknown.");
    else if (ci_machine_name(f->mach))
        TEXT(c, "%s (type %ld).", ci_machine_name(f->mach), (long)f->mach);
    else
        TEXT(c, "Type %ld.", (long)f->mach);

    /* ROM */
    if (!(f->have & CI_HAVE_ROMSIZE)) {
        c = add(out, &n, "Mac ROM", CI_WARN);
        TEXT(c, "Size unknown. Mac OS under Copland needs a ROM file from a supported Macintosh.");
    } else {
        char cls = ci_rom_class(f->rom_size, (f->have & CI_HAVE_ROMV) ? (uint32_t)f->romv : 0, f->rom_first);
        c = add(out, &n, "Mac ROM", cls == 'A' ? CI_PASS : cls == 'D' ? CI_WARN : CI_INFO);
        TEXT(c, "%lu KB, version %04lX, checksum %08lX. Class %c: %s",
             (unsigned long)(f->rom_size / 1024),
             (unsigned long)((f->have & CI_HAVE_ROMV) ? f->romv : 0),
             (unsigned long)f->rom_first, cls, ci_rom_class_text(cls));
    }

    /* Free disk */
    if (!(f->have & CI_HAVE_FREE))
        missing(out, &n, "Free disk space");
    else if (f->free_kb < CI_FREE_NEED_KB) {
        c = add(out, &n, "Free disk space", CI_STOP);
        TEXT(c, "%lu KB free on \"%s\". The Copland folder needs about 7 MB. Free some space or use another volume.",
             (unsigned long)f->free_kb, f->volume);
    } else {
        c = add(out, &n, "Free disk space", CI_PASS);
        TEXT(c, "%lu MB free on \"%s\".", (unsigned long)(f->free_kb / 1024), f->volume);
    }

    /* Free memory for Penguin */
    if (!(f->have & CI_HAVE_TEMPFREE))
        missing(out, &n, "Free memory");
    else if (f->tempfree_kb < CI_TEMPFREE_NEED_KB) {
        c = add(out, &n, "Free memory", CI_WARN);
        TEXT(c, "%lu KB free now. Penguin and the kernel need about 6 MB: quit other "
                "applications or start with extensions off.", (unsigned long)f->tempfree_kb);
    } else {
        c = add(out, &n, "Free memory", CI_PASS);
        TEXT(c, "%lu MB free now.", (unsigned long)(f->tempfree_kb / 1024));
    }
    return n;
}

int ci_scan_allowed(const ci_facts *f)
{
    return !((f->have & CI_HAVE_VM) && (f->vm & 1));
}

int ci_worst(const ci_check *c, int n)
{
    int worst = CI_PASS, i;
    for (i = 0; i < n; i++)
        if (c[i].level > worst) worst = c[i].level;
    return worst;
}

/* ---------- ROM ---------- */

char ci_rom_class(uint32_t size, uint32_t version, uint32_t first_long)
{
    if (size != 524288UL && size != 1048576UL)
        return 'D';                     /* MacBox takes 512 KB or 1 MB only */
    if ((version & 0xFFFF) != 0x067C)
        return 'D';
    if (size == 1048576UL) {
        if (first_long == 0xF1ACAD13UL)
            return 'A';
        if (first_long == 0x420DBFF3UL || first_long == 0xF1A6F343UL || first_long == 0x06684214UL)
            return 'B';
    }
    return 'C';
}

char ci_rom_file_class(const uint8_t *head, uint32_t size)
{
    return ci_rom_class(size, be16(head + 8), be32(head));
}

const char *ci_rom_class_text(char cls)
{
    switch (cls) {
    case 'A': return "this ROM can run Mac OS under Copland.";
    case 'B': return "same family as the tested ROM, but never run. Mac OS under Copland may not start.";
    case 'C': return "32-bit clean, but unknown to Copland. Mac OS under Copland may well not start.";
    default:  return "this ROM cannot run Mac OS under Copland. Linux and the Copland desktop "
                     "still work; Mac OS needs a ROM file saved on a supported Macintosh you own.";
    }
}

int ci_rom_saveable(char cls) { return cls == 'A' || cls == 'B' || cls == 'C'; }

/* ---------- marker ---------- */

/*  0  8  "CoplMark"
 *  8  2  version (1)
 * 10  2  state
 * 12 32  label, NUL padded
 * 44  8  nonce
 * 52  4  CRC-32 of bytes 0..51
 * rest zero */
static const char kMagic[8] = { 'C', 'o', 'p', 'l', 'M', 'a', 'r', 'k' };

int ci_label_valid(const char *label)
{
    int i;
    if (strncmp(label, "Copland-", 8) != 0)
        return 0;
    for (i = 8; i < CI_LABEL_LEN; i++) {
        char ch = label[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return 0;
    }
    return label[CI_LABEL_LEN] == 0;
}

int ci_marker_build(uint8_t *block, const ci_marker *m)
{
    if (!ci_label_valid(m->label) ||
        (m->state != CI_MARK_INSTALLING && m->state != CI_MARK_RELEASED))
        return -1;
    memset(block, 0, CI_BLOCK);
    memcpy(block, kMagic, 8);
    block[9] = 1;
    block[11] = (uint8_t)m->state;
    memcpy(block + 12, m->label, CI_LABEL_LEN);
    memcpy(block + 44, m->nonce, 8);
    put32(block + 52, ci_crc32(0, block, 52));
    return 0;
}

int ci_marker_parse(const uint8_t *block, ci_marker *m)
{
    char label[33];
    if (memcmp(block, kMagic, 8) != 0 || be16(block + 8) != 1)
        return -1;
    if (be32(block + 52) != ci_crc32(0, block, 52))
        return -1;
    if (!all_zero(block + 56, CI_BLOCK - 56))
        return -1;
    memcpy(label, block + 12, 32);
    label[32] = 0;
    if (!ci_label_valid(label))
        return -1;
    if (be16(block + 10) != CI_MARK_INSTALLING && be16(block + 10) != CI_MARK_RELEASED)
        return -1;
    m->state = be16(block + 10);
    memcpy(m->label, label, 32);
    memcpy(m->nonce, block + 44, 8);
    return 0;
}

/* ---------- disks ---------- */

int ci_sample_range(uint32_t blocks, int i, uint32_t *lba, uint32_t *count)
{
    uint32_t span, step;
    if (i == 0) {
        *lba = 0;
        *count = blocks < CI_HEAD_BLOCKS ? blocks : CI_HEAD_BLOCKS;
        return *count != 0;
    }
    if (blocks <= CI_HEAD_BLOCKS)
        return 0;
    if (i == 1) {
        *lba = blocks - CI_TAIL_BLOCKS > CI_HEAD_BLOCKS && blocks > CI_TAIL_BLOCKS
                   ? blocks - CI_TAIL_BLOCKS : CI_HEAD_BLOCKS;
        *count = blocks - *lba;
        return 1;
    }
    i -= 2;
    if (i >= CI_SPOTS || blocks < CI_HEAD_BLOCKS + CI_TAIL_BLOCKS + CI_SPOT_BLOCKS)
        return 0;
    span = blocks - CI_HEAD_BLOCKS - CI_TAIL_BLOCKS;
    step = (span - CI_SPOT_BLOCKS) / (CI_SPOTS - 1);
    *lba = CI_HEAD_BLOCKS + step * (uint32_t)i;
    *count = CI_SPOT_BLOCKS;
    return 1;
}

/* partition map entry fields */
static int pm_is(const uint8_t *b, const char *type)
{
    return b[0] == 'P' && b[1] == 'M' && strncmp((const char *)b + 48, type, 32) == 0;
}

/* Blocks 1 and 2 are exactly the two entries the installer writes: a map of
 * two entries, and a root that starts at CI_ROOT_START and ends on the disk.
 * The root's length is not pinned to CI_ROOT_BLOCKS, because the size of the
 * root is not final (docs/installer.md, open question 4). */
static int copland_map(const uint8_t *b1, const uint8_t *b2, uint32_t blocks, char *label)
{
    char name[33];
    if (!pm_is(b1, "Apple_partition_map") || !pm_is(b2, "Apple_UNIX_SVR2"))
        return 0;
    if (be32(b1 + 4) != 2 || be32(b2 + 4) != 2)
        return 0;
    if (be32(b1 + 8) != 1 || be32(b1 + 12) != 63)
        return 0;
    if (be32(b2 + 8) != CI_ROOT_START || be32(b2 + 12) == 0)
        return 0;
    if (blocks < CI_ROOT_START || be32(b2 + 12) > blocks - CI_ROOT_START)
        return 0;
    memcpy(name, b2 + 16, 32);
    name[32] = 0;
    if (!ci_label_valid(name))
        return 0;
    strcpy(label, name);
    return 1;
}

void ci_disk_title(const ci_disk_in *in, char *text, size_t size)
{
    char cap[40];
    if (!in->cap_ok)
        strcpy(cap, "size unknown");
    else if (in->block_size != CI_BLOCK)
        snprintf(cap, sizeof cap, "%lu blocks of %lu bytes",
                 (unsigned long)in->blocks, (unsigned long)in->block_size);
    else if (in->blocks < 2048)
        snprintf(cap, sizeof cap, "%lu KB", (unsigned long)(in->blocks / 2));
    else
        snprintf(cap, sizeof cap, "%lu MB", (unsigned long)(in->blocks / 2048));
    snprintf(text, size, "ID %d  %s %s %s  %s", in->scsi_id, in->vendor, in->product, in->revision, cap);
}

static void describe(const ci_disk_in *in, ci_disk_out *out)
{
    char *t = out->text;
    size_t size = sizeof out->text;
    char part[120];
    int first = 1;
    static const char *const content[] = {
        "", "", "", "",
        "contains a Macintosh partition map",
        "contains a PC partition table or boot sector",
        "contains a Macintosh volume",
        "contains a Linux filesystem",
        "contains data"
    };

    t[0] = 0;
    if (out->verdict == CI_V_INSTALL) {
        snprintf(t, size, "Eligible: blank disk.");
        return;
    }
    if (out->verdict == CI_V_REINSTALL) {
        snprintf(t, size, "Copland disk (%s). Reinstall or Remove only.", out->label);
        return;
    }
    if (out->verdict == CI_V_OWN) {
        if (out->marker.state == CI_MARK_RELEASED)
            snprintf(t, size, "Eligible: released by Remove Copland (%s).", out->label);
        else
            snprintf(t, size, "Eligible: unfinished Copland installation (%s). It can be installed again.",
                     out->label);
        return;
    }
    snprintf(t, size, "Not eligible: ");
#define REASON(bit, str) \
    if (out->reasons & (bit)) { if (!first) append(t, size, "; "); append(t, size, str); first = 0; }
    if (out->reasons & CI_R_IN_USE) {
        if (in->volume[0])
            snprintf(part, sizeof part, "in use by Mac OS (%svolume %s)",
                     in->startup ? "startup " : in->app_volume ? "the installer's " : "", in->volume);
        else
            snprintf(part, sizeof part, "in use by Mac OS (a driver is loaded for it)");
        REASON(CI_R_IN_USE, part)
    }
    REASON(CI_R_USE_UNKNOWN, "Mac OS has a drive that the installer cannot match to a SCSI ID, "
                             "so this disk may be in use")
    REASON(CI_R_NOT_DISK, "not a hard disk")
    REASON(CI_R_REMOVABLE, "removable media")
    REASON(CI_R_NO_CAPACITY, "it did not report its size")
    REASON(CI_R_BLOCK_SIZE, "blocks are not 512 bytes")
    REASON(CI_R_READ_ERROR, "it could not be read")
    if (out->reasons & CI_R_CONTENT) {
        if (out->content == CI_C_DATA && out->marker.state)
            snprintf(part, sizeof part, "a Copland marker in block 0, but other data after it");
        else if (out->content == CI_C_DATA)
            snprintf(part, sizeof part, "contains data (block %lu)", (unsigned long)out->first_nonzero);
        else
            snprintf(part, sizeof part, "%s", content[out->content]);
        REASON(CI_R_CONTENT, part)
    }
    if (out->content == CI_C_COPLAND || out->content == CI_C_MARKER) {
        snprintf(part, sizeof part, "a Copland disk (%s), but", out->label);
        if (!first) append(t, size, "; ");
        append(t, size, part);
        append(t, size, " ");
        first = 1;
    }
    REASON(CI_R_WRITE_PROTECTED, "write-protected")
    if (out->reasons & CI_R_TOO_SMALL) {
        snprintf(part, sizeof part, "too small (%lu MB, %lu MB needed)",
                 (unsigned long)(in->blocks / 2048), (unsigned long)(CI_NEED_BLOCKS / 2048));
        REASON(CI_R_TOO_SMALL, part)
    }
#undef REASON
    append(t, size, ".");
}

void ci_classify_disk(const ci_disk_in *in, ci_read_fn read, void *ctx,
                      uint8_t *buf, uint32_t bufblocks, ci_disk_out *out)
{
    uint8_t first[4 * CI_BLOCK];
    uint32_t lba, count, got, i, k;
    /* first non-zero block at or after block 0, 1 and 3; 0xFFFFFFFF = none */
    uint32_t nz0 = 0xFFFFFFFFUL, nz1 = 0xFFFFFFFFUL, nz3 = 0xFFFFFFFFUL;
    int range;

    memset(out, 0, sizeof *out);
    if (in->in_use || in->startup || in->app_volume) out->reasons |= CI_R_IN_USE;
    else if (in->use_unknown) out->reasons |= CI_R_USE_UNKNOWN;
    if (in->ptype != 0) out->reasons |= CI_R_NOT_DISK;
    if (in->removable) out->reasons |= CI_R_REMOVABLE;
    if (!in->cap_ok || in->blocks == 0) out->reasons |= CI_R_NO_CAPACITY;
    else if (in->block_size != CI_BLOCK) out->reasons |= CI_R_BLOCK_SIZE;
    if (out->reasons)
        goto done;                      /* never read such a device */
    /* Nor one that is too small anyway: on a slow SCSI chip the head alone
     * takes a while to read. */
    if (in->blocks < CI_NEED_BLOCKS || bufblocks < 4) {
        out->reasons |= CI_R_TOO_SMALL;
        if (in->wp_known && in->write_protected) out->reasons |= CI_R_WRITE_PROTECTED;
        goto done;
    }

    /* the head: blocks 0..2047 */
    memset(first, 0, sizeof first);
    ci_sample_range(in->blocks, 0, &lba, &count);
    for (got = 0; got < count; got += k) {
        k = count - got < bufblocks ? count - got : bufblocks;
        if (read(ctx, lba + got, k, buf) != 0) {
            out->reasons |= CI_R_READ_ERROR;
            goto done;
        }
        out->blocks_read += k;
        for (i = 0; i < k; i++) {
            uint32_t b = lba + got + i;
            const uint8_t *p = buf + (size_t)i * CI_BLOCK;
            if (b < 4) memcpy(first + b * CI_BLOCK, p, CI_BLOCK);
            if (!all_zero(p, CI_BLOCK)) {
                if (nz0 == 0xFFFFFFFFUL) nz0 = b;
                if (b >= 1 && nz1 == 0xFFFFFFFFUL) nz1 = b;
                if (b >= 3 && nz3 == 0xFFFFFFFFUL) nz3 = b;
            }
        }
    }

    if (nz0 == 0xFFFFFFFFUL) {
        /* head is zero: the tail and the spots decide between blank and data */
        out->content = CI_C_BLANK;
        for (range = 1; out->content == CI_C_BLANK && ci_sample_range(in->blocks, range, &lba, &count); range++) {
            for (got = 0; got < count && out->content == CI_C_BLANK; got += k) {
                k = count - got < bufblocks ? count - got : bufblocks;
                if (read(ctx, lba + got, k, buf) != 0) {
                    out->content = CI_C_UNREAD;
                    out->reasons |= CI_R_READ_ERROR;
                    goto done;
                }
                out->blocks_read += k;
                for (i = 0; i < k; i++)
                    if (!all_zero(buf + (size_t)i * CI_BLOCK, CI_BLOCK)) {
                        out->content = CI_C_DATA;
                        out->first_nonzero = lba + got + i;
                        break;
                    }
            }
        }
    } else if (first[0] == 'E' && first[1] == 'R') {
        if (be16(first + 2) == CI_BLOCK && be16(first + 16) == 0 &&
            copland_map(first + CI_BLOCK, first + 2 * CI_BLOCK, in->blocks, out->label) && nz3 == 0xFFFFFFFFUL)
            out->content = CI_C_COPLAND;
        else
            out->content = CI_C_APM;
    } else if (ci_marker_parse(first, &out->marker) == 0) {
        /* The installer's own disk only while nothing else has been put in
         * the head: either nothing after block 0, or exactly its own map. */
        if (nz1 == 0xFFFFFFFFUL) {
            out->content = CI_C_MARKER;
            strcpy(out->label, out->marker.label);
        } else if (nz3 == 0xFFFFFFFFUL &&
                   copland_map(first + CI_BLOCK, first + 2 * CI_BLOCK, in->blocks, out->label) &&
                   strcmp(out->label, out->marker.label) == 0) {
            out->content = CI_C_MARKER;
            out->marker_has_map = 1;
        } else {
            out->content = CI_C_DATA;
            out->label[0] = 0;
            out->first_nonzero = nz1;
        }
    } else if (first[CI_BLOCK] == 'P' && first[CI_BLOCK + 1] == 'M') {
        out->content = CI_C_APM;
    } else if (first[510] == 0x55 && first[511] == 0xAA) {
        out->content = CI_C_PC;
    } else if ((first[1024] == 'B' && first[1025] == 'D') ||
               (first[1024] == 'H' && (first[1025] == '+' || first[1025] == 'X'))) {
        out->content = CI_C_HFS;
    } else if (first[1024 + 56] == 0x53 && first[1024 + 57] == 0xEF) {
        out->content = CI_C_EXT;
    } else {
        out->content = CI_C_DATA;
        out->first_nonzero = nz0;
    }

    if (out->content != CI_C_BLANK && out->content != CI_C_COPLAND && out->content != CI_C_MARKER)
        out->reasons |= CI_R_CONTENT;
    if (in->wp_known && in->write_protected) out->reasons |= CI_R_WRITE_PROTECTED;

done:
    if (out->reasons)
        out->verdict = CI_V_NO;
    else
        out->verdict = out->content == CI_C_BLANK ? CI_V_INSTALL
                     : out->content == CI_C_COPLAND ? CI_V_REINSTALL : CI_V_OWN;
    describe(in, out);
}

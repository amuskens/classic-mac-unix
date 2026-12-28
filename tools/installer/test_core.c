/*
 * test_core.c - host unit test of core.c (cc, no Mac). Synthetic disks are
 * sparse: a list of non-zero blocks over an otherwise zero disk.
 */
#include "core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define OK(cond) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* ---- a sparse disk ---- */
enum { MAXB = 16 };
typedef struct {
    uint32_t blocks;
    int n;
    uint32_t lba[MAXB];
    uint8_t data[MAXB][512];
    uint32_t fail_at;       /* a read touching this block fails (0 = never) */
    uint32_t reads, blocks_read;
} disk;

static uint8_t *blk(disk *d, uint32_t lba)
{
    int i;
    for (i = 0; i < d->n; i++)
        if (d->lba[i] == lba) return d->data[i];
    if (d->n == MAXB) { printf("test: too many blocks\n"); exit(2); }
    d->lba[d->n] = lba;
    memset(d->data[d->n], 0, 512);
    return d->data[d->n++];
}

static int rd(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    disk *d = ctx;
    uint32_t i;
    int k;
    d->reads++;
    d->blocks_read += count;
    if (lba + count > d->blocks) return -1;
    if (d->fail_at && d->fail_at >= lba && d->fail_at < lba + count) return -1;
    memset(buf, 0, (size_t)count * 512);
    for (k = 0; k < d->n; k++)
        if (d->lba[k] >= lba && d->lba[k] < lba + count)
            memcpy(buf + (size_t)(d->lba[k] - lba) * 512, d->data[k], 512);
    (void)i;
    return 0;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static void pm(uint8_t *b, uint32_t count, uint32_t start, uint32_t len, const char *name, const char *type)
{
    memset(b, 0, 512);
    b[0] = 'P'; b[1] = 'M';
    put32(b + 4, count); put32(b + 8, start); put32(b + 12, len);
    strncpy((char *)b + 16, name, 32);
    strncpy((char *)b + 48, type, 32);
    put32(b + 84, len); put32(b + 88, 0x37);
}

#define LABEL "Copland-0e0ae47b7d082077"

static void copland_map(disk *d, const char *label)
{
    pm(blk(d, 1), 2, 1, 63, "Apple", "Apple_partition_map");
    pm(blk(d, 2), 2, CI_ROOT_START, CI_ROOT_BLOCKS, label, "Apple_UNIX_SVR2");
}

static void er(disk *d, int drivers)
{
    uint8_t *b = blk(d, 0);
    b[0] = 'E'; b[1] = 'R'; b[2] = 2; b[3] = 0;
    put32(b + 4, d->blocks);
    b[17] = (uint8_t)drivers;
}

static void marker(disk *d, int state, const char *label)
{
    ci_marker m;
    memset(&m, 0, sizeof m);
    m.state = state;
    strcpy(m.label, label);
    memcpy(m.nonce, "\1\2\3\4\5\6\7\10", 8);
    if (ci_marker_build(blk(d, 0), &m) != 0) { printf("test: marker\n"); exit(2); }
}

static ci_disk_in good(uint32_t blocks)
{
    ci_disk_in in;
    memset(&in, 0, sizeof in);
    in.scsi_id = 3;
    strcpy(in.vendor, "QUANTUM"); strcpy(in.product, "BlueSCSI Pico"); strcpy(in.revision, "1.0");
    in.cap_ok = 1; in.blocks = blocks; in.block_size = 512; in.wp_known = 1;
    return in;
}

static uint8_t buf[128 * 512];
static ci_disk_out out;

static void run(disk *d, const ci_disk_in *in)
{
    d->reads = d->blocks_read = 0;
    ci_classify_disk(in, rd, d, buf, 128, &out);
}

enum { BIG = 1024L * 2048 };    /* 1 GB */

static void test_crc(void)
{
    OK(ci_crc32(0, "123456789", 9) == 0xCBF43926UL);
    OK(ci_crc32(0, "", 0) == 0);
    OK(ci_crc32(ci_crc32(0, "1234", 4), "56789", 5) == 0xCBF43926UL);
}

static void test_rom(void)
{
    uint8_t head[16] = { 0xF1, 0xAC, 0xAD, 0x13, 0x40, 0x80, 0x00, 0x2A, 0x06, 0x7C };
    OK(ci_rom_class(1048576, 0x067C, 0xF1ACAD13UL) == 'A');
    OK(ci_rom_class(1048576, 0x067C, 0x420DBFF3UL) == 'B');
    OK(ci_rom_class(1048576, 0x067C, 0xF1A6F343UL) == 'B');
    OK(ci_rom_class(1048576, 0x067C, 0x06684214UL) == 'B');
    OK(ci_rom_class(1048576, 0x067C, 0x12345678UL) == 'C');
    OK(ci_rom_class(524288, 0x067C, 0x368CADFEUL) == 'C');
    OK(ci_rom_class(524288, 0x067C, 0xF1ACAD13UL) == 'C');     /* wrong size for the tested ROM */
    OK(ci_rom_class(262144, 0x0178, 0x97221136UL) == 'D');
    OK(ci_rom_class(262144, 0x067C, 0) == 'D');
    OK(ci_rom_class(1048576, 0x0178, 0xF1ACAD13UL) == 'D');
    OK(ci_rom_class(2097152, 0x077D, 0) == 'D');
    OK(ci_rom_file_class(head, 1048576) == 'A');
    OK(ci_rom_file_class(head, 1048575) == 'D');
    head[9] = 0x7D;
    OK(ci_rom_file_class(head, 1048576) == 'D');
    OK(ci_rom_saveable('A') && ci_rom_saveable('B') && ci_rom_saveable('C') && !ci_rom_saveable('D'));
}

static ci_facts quadra(void)
{
    ci_facts f;
    memset(&f, 0, sizeof f);
    f.have = 0x3FFF;
    f.proc = 5; f.mmu = 4; f.fpu = 3; f.ram_kb = 40960; f.vm = 0; f.addr = 7;
    f.sysv = 0x0753; f.fs = 2; f.alis = 1; f.mach = 53;
    f.rom_size = 1048576; f.romv = 0x067C; f.rom_first = 0xF1ACAD13UL;
    f.free_kb = 100000; f.tempfree_kb = 30000;
    strcpy(f.volume, "Macintosh HD");
    return f;
}

static const ci_check *find(const ci_check *c, int n, const char *name)
{
    int i;
    for (i = 0; i < n; i++)
        if (!strcmp(c[i].name, name)) return &c[i];
    printf("test: no check %s\n", name);
    exit(2);
}

static void test_preflight(void)
{
    ci_check c[CI_MAX_CHECKS];
    ci_facts f = quadra();
    int n = ci_preflight(&f, c);
    OK(n == 13 && n <= CI_MAX_CHECKS);
    OK(ci_worst(c, n) == CI_INFO);              /* only the Machine note */
    OK(strstr(find(c, n, "Machine")->text, "Quadra 610") != NULL);
    OK(strstr(find(c, n, "Mac ROM")->text, "Class A") != NULL);
    OK(find(c, n, "Mac ROM")->level == CI_PASS);

    f = quadra(); f.proc = 3; f.mmu = 2;         /* Mac II with a 68851 */
    n = ci_preflight(&f, c);
    OK(find(c, n, "Processor")->level == CI_STOP);
    OK(find(c, n, "Memory management")->level == CI_PASS);
    OK(ci_worst(c, n) == CI_STOP);
    f.proc = 1; n = ci_preflight(&f, c); OK(find(c, n, "Processor")->level == CI_STOP);
    f.proc = 4; n = ci_preflight(&f, c); OK(find(c, n, "Processor")->level == CI_PASS);

    f = quadra(); f.mmu = 0; n = ci_preflight(&f, c); OK(find(c, n, "Memory management")->level == CI_STOP);
    f = quadra(); f.mmu = 1; n = ci_preflight(&f, c); OK(find(c, n, "Memory management")->level == CI_STOP);
    f = quadra(); f.fpu = 0; n = ci_preflight(&f, c);
    OK(find(c, n, "Floating point")->level == CI_WARN && ci_worst(c, n) == CI_WARN);

    f = quadra(); f.ram_kb = 16 * 1024 - 1; n = ci_preflight(&f, c); OK(find(c, n, "Memory")->level == CI_STOP);
    f.ram_kb = 16 * 1024; n = ci_preflight(&f, c); OK(find(c, n, "Memory")->level == CI_WARN);
    f.ram_kb = 32 * 1024 - 1; n = ci_preflight(&f, c); OK(find(c, n, "Memory")->level == CI_WARN);
    f.ram_kb = 32 * 1024; n = ci_preflight(&f, c); OK(find(c, n, "Memory")->level == CI_PASS);
    f.ram_kb = 3072UL * 1024; n = ci_preflight(&f, c);  /* 3 GB: no signed overflow */
    OK(find(c, n, "Memory")->level == CI_PASS && strstr(find(c, n, "Memory")->text, "3072 MB"));

    f = quadra(); f.vm = 1; n = ci_preflight(&f, c); OK(find(c, n, "Virtual memory")->level == CI_STOP);
    OK(!ci_scan_allowed(&f));
    f.vm = 0; OK(ci_scan_allowed(&f));
    f.vm = 3; OK(!ci_scan_allowed(&f));
    f.have &= ~CI_HAVE_VM; OK(ci_scan_allowed(&f));    /* no selector: no virtual memory */
    f = quadra(); f.have &= ~CI_HAVE_VM; f.vm = 1; n = ci_preflight(&f, c);
    OK(find(c, n, "Virtual memory")->level == CI_PASS);

    f = quadra(); f.addr = 6; n = ci_preflight(&f, c);  /* capable, running 24-bit */
    OK(find(c, n, "32-bit addressing")->level == CI_STOP);
    OK(strstr(find(c, n, "32-bit addressing")->text, "Memory control panel") != NULL);
    OK(strstr(find(c, n, "32-bit addressing")->text, "MODE32") == NULL);
    f.addr = 0; n = ci_preflight(&f, c);                /* stock IIcx */
    OK(find(c, n, "32-bit addressing")->level == CI_STOP);
    OK(strstr(find(c, n, "32-bit addressing")->text, "MODE32") != NULL);

    f = quadra(); f.sysv = 0x0608; n = ci_preflight(&f, c); OK(find(c, n, "System software")->level == CI_STOP);
    f.sysv = 0x0710; n = ci_preflight(&f, c);
    OK(find(c, n, "System software")->level == CI_PASS);
    OK(strstr(find(c, n, "System software")->text, "7.1.0") != NULL);
    OK(strstr(find(c, n, "System software")->text, "can be the source") == NULL);
    f.sysv = 0x0753; n = ci_preflight(&f, c);
    OK(strstr(find(c, n, "System software")->text, "can be the source") != NULL);

    f = quadra(); f.fs = 0; n = ci_preflight(&f, c); OK(find(c, n, "File Manager")->level == CI_STOP);
    f = quadra(); f.alis = 0; n = ci_preflight(&f, c); OK(find(c, n, "Alias Manager")->level == CI_STOP);
    f = quadra(); f.mach = 999; n = ci_preflight(&f, c);
    OK(find(c, n, "Machine")->level == CI_INFO && strstr(find(c, n, "Machine")->text, "999"));
    /* the full Linux bootinfo-mac.h table */
    OK(strcmp(ci_machine_name(48), "Macintosh IIvx") == 0);
    OK(strcmp(ci_machine_name(115), "PowerBook 150") == 0);
    OK(strcmp(ci_machine_name(83), "Color Classic II (Performa 275)") == 0);
    OK(ci_machine_name(10) == NULL && ci_machine_name(116) == NULL);
    f = quadra(); f.mach = 62; n = ci_preflight(&f, c);
    OK(strstr(find(c, n, "Machine")->text, "Performa 460 (LC III+, Performa 466/467) (type 62)") != NULL);

    f = quadra(); f.rom_size = 262144; f.romv = 0x0178; f.rom_first = 0x97221136UL; f.mach = 8;
    n = ci_preflight(&f, c);
    OK(find(c, n, "Mac ROM")->level == CI_WARN && strstr(find(c, n, "Mac ROM")->text, "Class D"));
    OK(ci_worst(c, n) == CI_WARN);                      /* class D is not a stop */

    f = quadra(); f.free_kb = 7 * 1024 - 1; n = ci_preflight(&f, c); OK(find(c, n, "Free disk space")->level == CI_STOP);
    f = quadra(); f.tempfree_kb = 5000; n = ci_preflight(&f, c); OK(find(c, n, "Free memory")->level == CI_WARN);
    f = quadra(); f.have &= ~CI_HAVE_PROC; n = ci_preflight(&f, c); OK(find(c, n, "Processor")->level == CI_WARN);
}

static void test_marker(void)
{
    uint8_t b[512];
    ci_marker m, r;
    memset(&m, 0, sizeof m);
    m.state = CI_MARK_INSTALLING;
    strcpy(m.label, LABEL);
    memcpy(m.nonce, "abcdefgh", 8);
    OK(ci_marker_build(b, &m) == 0);
    OK(ci_marker_parse(b, &r) == 0 && r.state == CI_MARK_INSTALLING);
    OK(!strcmp(r.label, LABEL) && !memcmp(r.nonce, "abcdefgh", 8));
    OK(!(b[0] == 'E' && b[1] == 'R'));
    b[20] ^= 1; OK(ci_marker_parse(b, &r) != 0); b[20] ^= 1;    /* label bit flipped */
    b[45] ^= 1; OK(ci_marker_parse(b, &r) != 0); b[45] ^= 1;    /* nonce */
    b[300] = 1; OK(ci_marker_parse(b, &r) != 0); b[300] = 0;    /* junk after it */
    b[11] = 9;  OK(ci_marker_parse(b, &r) != 0);                /* state, CRC now wrong */
    strcpy(m.label, "Copland-XYZ"); OK(ci_marker_build(b, &m) != 0);
    strcpy(m.label, LABEL); m.state = 7; OK(ci_marker_build(b, &m) != 0);
    OK(ci_label_valid(LABEL) && !ci_label_valid("Copland-0E0AE47B7D082077"));
    OK(!ci_label_valid("Copland-0e0ae47b7d08207") && !ci_label_valid("Copland-0e0ae47b7d0820777"));
    OK(!ci_label_valid("Linux root"));
}

static void test_ranges(void)
{
    uint32_t lba, count, prev_end = 0, total = 0;
    int i, n = 0;
    for (i = 0; ci_sample_range(BIG, i, &lba, &count); i++) {
        OK(lba + count <= BIG);
        if (i >= 3) OK(lba >= prev_end);    /* spots ascend and do not overlap */
        if (i >= 2) prev_end = lba + count;
        total += count;
        n++;
    }
    OK(n == 34 && total == 2048 + 2048 + 32 * 64);
    OK(ci_sample_range(BIG, 0, &lba, &count) && lba == 0 && count == 2048);
    OK(ci_sample_range(BIG, 1, &lba, &count) && lba == BIG - 2048 && count == 2048);
    OK(ci_sample_range(BIG, 2, &lba, &count) && lba == 2048);
    OK(ci_sample_range(BIG, 33, &lba, &count) && lba + count <= BIG - 2048 && lba + count > BIG - 2048 - 64);
    /* small disks: no range runs past the end or overlaps the head */
    OK(ci_sample_range(100, 0, &lba, &count) && count == 100 && !ci_sample_range(100, 1, &lba, &count));
    OK(ci_sample_range(3000, 1, &lba, &count) && lba == 2048 && count == 952);
    OK(!ci_sample_range(3000, 2, &lba, &count));
    OK(!ci_sample_range(0, 0, &lba, &count));
}

static void test_disks(void)
{
    disk d;
    ci_disk_in in;

    /* blank, big enough */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG);
    run(&d, &in);
    OK(out.verdict == CI_V_INSTALL && out.content == CI_C_BLANK && out.reasons == 0);
    OK(out.blocks_read == 2048 + 2048 + 32 * 64 && d.blocks_read == out.blocks_read);
    OK(!strcmp(out.text, "Eligible: blank disk."));

    /* exactly the needed size, and one block short */
    memset(&d, 0, sizeof d); d.blocks = CI_NEED_BLOCKS; in = good(CI_NEED_BLOCKS);
    run(&d, &in); OK(out.verdict == CI_V_INSTALL);
    d.blocks = in.blocks = CI_NEED_BLOCKS - 1;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.reasons == CI_R_TOO_SMALL);

    /* a 24 MB blank: too small, and for that reason not read at all */
    memset(&d, 0, sizeof d); d.blocks = 24 * 2048; in = good(24 * 2048);
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.reasons == CI_R_TOO_SMALL && out.content == CI_C_UNREAD);
    OK(d.reads == 0 && out.blocks_read == 0);
    OK(!strcmp(out.text, "Not eligible: too small (24 MB, 481 MB needed)."));
    memset(&d, 0, sizeof d); d.blocks = CI_NEED_BLOCKS - 1; in = good(CI_NEED_BLOCKS - 1);
    run(&d, &in); OK(out.reasons == CI_R_TOO_SMALL && d.reads == 0);
    memset(&d, 0, sizeof d); d.blocks = 2; in = good(2);
    run(&d, &in); OK(out.reasons == CI_R_TOO_SMALL && d.reads == 0);

    /* one non-zero byte in the tail, in a spot, and between spots */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG);
    blk(&d, BIG - 1)[511] = 1;
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.content == CI_C_DATA && out.first_nonzero == BIG - 1);
    memset(&d, 0, sizeof d); d.blocks = BIG;
    blk(&d, 2048 + 10)[0] = 1;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_DATA && out.first_nonzero == 2058);
    memset(&d, 0, sizeof d); d.blocks = BIG;
    blk(&d, 2048 + 64)[0] = 1;                  /* just after the first spot: the test is a sample */
    run(&d, &in); OK(out.verdict == CI_V_INSTALL);

    /* one non-zero byte late in the head */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    blk(&d, 2047)[5] = 1;
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.content == CI_C_DATA && out.first_nonzero == 2047);
    OK(out.blocks_read == 2048);                /* stops after the head */

    /* an Apple disk with a driver, as make-hda.sh builds */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    er(&d, 1);
    pm(blk(&d, 1), 3, 1, 63, "Apple", "Apple_partition_map");
    pm(blk(&d, 2), 3, 64, 32, "Macintosh", "Apple_Driver43");
    pm(blk(&d, 3), 3, 2048, 458752, "MacOS", "Apple_HFS");
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.content == CI_C_APM && (out.reasons & CI_R_CONTENT));
    OK(strstr(out.text, "Macintosh partition map") != NULL);

    /* a map with no ER block */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    pm(blk(&d, 1), 1, 1, 63, "Apple", "Apple_partition_map");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);

    /* PC partition table */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    blk(&d, 0)[510] = 0x55; blk(&d, 0)[511] = 0xAA;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_PC);

    /* bare HFS with zero boot blocks: block 0 is zero */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    blk(&d, 2)[0] = 'B'; blk(&d, 2)[1] = 'D';
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.content == CI_C_HFS && strstr(out.text, "Macintosh volume"));

    /* bare ext2: first 1024 bytes zero */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    blk(&d, 2)[56] = 0x53; blk(&d, 2)[57] = 0xEF;
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.content == CI_C_EXT && strstr(out.text, "Linux filesystem"));

    /* a complete Copland disk */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    er(&d, 0); copland_map(&d, LABEL);
    blk(&d, 2048 + 2)[56] = 0x53;               /* the root is of course not zero */
    run(&d, &in);
    OK(out.verdict == CI_V_REINSTALL && out.content == CI_C_COPLAND && !strcmp(out.label, LABEL));
    OK(strstr(out.text, "Reinstall or Remove only") != NULL && out.blocks_read == 2048);

    /* same, but with a driver count, a third entry, a bad label, junk in the head */
    er(&d, 1); run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    er(&d, 0); blk(&d, 3)[0] = 'P'; run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    memset(&d, 0, sizeof d); d.blocks = BIG;
    er(&d, 0); copland_map(&d, "Linux root");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    memset(&d, 0, sizeof d); d.blocks = BIG;
    er(&d, 0); copland_map(&d, LABEL); blk(&d, 1000)[0] = 1;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);

    /* the map rule, field by field: a root that starts elsewhere, a map
     * that claims three entries, a root that runs past the end of the disk,
     * a root of no length; and a root shorter than CI_ROOT_BLOCKS, which
     * is accepted (the size of the root is not final) */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    er(&d, 0); copland_map(&d, LABEL);
    pm(blk(&d, 2), 2, CI_ROOT_START + 8, CI_ROOT_BLOCKS, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    copland_map(&d, LABEL);
    run(&d, &in); OK(out.verdict == CI_V_REINSTALL);
    pm(blk(&d, 1), 3, 1, 63, "Apple", "Apple_partition_map");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    copland_map(&d, LABEL);
    pm(blk(&d, 2), 3, CI_ROOT_START, CI_ROOT_BLOCKS, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    copland_map(&d, LABEL);
    pm(blk(&d, 2), 2, CI_ROOT_START, BIG - CI_ROOT_START + 1, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    pm(blk(&d, 2), 2, CI_ROOT_START, BIG - CI_ROOT_START, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_REINSTALL);
    pm(blk(&d, 2), 2, CI_ROOT_START, 0, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    pm(blk(&d, 2), 2, CI_ROOT_START, 0xFFFFFFFFUL, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_APM);
    pm(blk(&d, 2), 2, CI_ROOT_START, CI_ROOT_BLOCKS / 2, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_REINSTALL);
    /* a marker disk whose map has a root past the end is not the installer's own */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    marker(&d, CI_MARK_INSTALLING, LABEL); copland_map(&d, LABEL);
    pm(blk(&d, 2), 2, CI_ROOT_START, BIG, LABEL, "Apple_UNIX_SVR2");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_DATA);

    /* Copland disk, write-protected */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    er(&d, 0); copland_map(&d, LABEL);
    in.write_protected = 1;
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.reasons == CI_R_WRITE_PROTECTED);
    OK(strstr(out.text, "a Copland disk (" LABEL "), but write-protected.") != NULL);
    in.write_protected = 0;

    /* marker, nothing else in the head, root half written */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    marker(&d, CI_MARK_INSTALLING, LABEL);
    blk(&d, 2048 + 2)[56] = 0x53;
    run(&d, &in);
    OK(out.verdict == CI_V_OWN && out.content == CI_C_MARKER && !out.marker_has_map);
    OK(out.marker.state == CI_MARK_INSTALLING && !strcmp(out.label, LABEL));
    OK(!memcmp(out.marker.nonce, "\1\2\3\4\5\6\7\10", 8));
    OK(strstr(out.text, "unfinished Copland installation") != NULL);

    /* marker and the map written (power lost before block 0 became ER) */
    copland_map(&d, LABEL);
    run(&d, &in); OK(out.verdict == CI_V_OWN && out.marker_has_map);

    /* marker with the map of another label */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    marker(&d, CI_MARK_INSTALLING, LABEL);
    copland_map(&d, "Copland-ffffffffffffffff");
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_DATA);

    /* released marker */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    marker(&d, CI_MARK_RELEASED, LABEL);
    blk(&d, 500000)[0] = 9;                     /* old root data further in: allowed */
    run(&d, &in);
    OK(out.verdict == CI_V_OWN && out.marker.state == CI_MARK_RELEASED);
    OK(strstr(out.text, "released by Remove Copland") != NULL);

    /* the review's scenario: a marker disk on which someone then made a
     * filesystem that leaves block 0 alone. ext2 and HFS both write block 2. */
    blk(&d, 2)[56] = 0x53; blk(&d, 2)[57] = 0xEF;
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.content == CI_C_DATA && (out.reasons & CI_R_CONTENT));
    OK(strstr(out.text, "a Copland marker in block 0, but other data after it") != NULL);

    /* a damaged marker is just data */
    memset(&d, 0, sizeof d); d.blocks = BIG;
    marker(&d, CI_MARK_INSTALLING, LABEL);
    blk(&d, 0)[30] ^= 0x40;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.content == CI_C_DATA && out.marker.state == 0);

    /* devices that are never read */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG);
    in.in_use = 1; in.startup = 1; strcpy(in.volume, "Macintosh HD");
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.reasons == CI_R_IN_USE && d.reads == 0);
    OK(strstr(out.text, "in use by Mac OS (startup volume Macintosh HD)") != NULL);
    in = good(BIG); in.in_use = 1;
    run(&d, &in); OK(d.reads == 0 && strstr(out.text, "a driver is loaded for it"));
    in = good(BIG); in.app_volume = 1; strcpy(in.volume, "Copland Install");
    run(&d, &in); OK(out.verdict == CI_V_NO && d.reads == 0 && strstr(out.text, "the installer's volume"));
    /* Mac OS has a drive nobody could tie to a SCSI ID: no disk is read,
     * not a blank one and not a Copland disk; "in use" itself wins */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG); in.use_unknown = 1;
    run(&d, &in);
    OK(out.verdict == CI_V_NO && out.reasons == CI_R_USE_UNKNOWN && d.reads == 0);
    OK(strstr(out.text, "cannot match to a SCSI ID") != NULL);
    er(&d, 0); copland_map(&d, LABEL);
    run(&d, &in); OK(out.verdict == CI_V_NO && out.reasons == CI_R_USE_UNKNOWN && d.reads == 0);
    in.in_use = 1;
    run(&d, &in); OK(out.reasons == CI_R_IN_USE && d.reads == 0);
    memset(&d, 0, sizeof d); d.blocks = BIG;
    in = good(BIG); in.ptype = 5;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.reasons == CI_R_NOT_DISK && d.reads == 0);
    in = good(BIG); in.removable = 1;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.reasons == CI_R_REMOVABLE && d.reads == 0);
    in = good(BIG); in.cap_ok = 0;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.reasons == CI_R_NO_CAPACITY && d.reads == 0);
    in = good(BIG); in.block_size = 2048;
    run(&d, &in); OK(out.verdict == CI_V_NO && out.reasons == CI_R_BLOCK_SIZE && d.reads == 0);

    /* several reasons at once */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG); in.write_protected = 1;
    blk(&d, 0)[510] = 0x55; blk(&d, 0)[511] = 0xAA;
    run(&d, &in);
    OK(out.reasons == (CI_R_CONTENT | CI_R_WRITE_PROTECTED));
    OK(!strcmp(out.text, "Not eligible: contains a PC partition table or boot sector; write-protected."));
    memset(&d, 0, sizeof d); d.blocks = 24 * 2048; in = good(24 * 2048); in.write_protected = 1;
    blk(&d, 0)[510] = 0x55; blk(&d, 0)[511] = 0xAA;
    run(&d, &in);
    OK(out.reasons == (CI_R_WRITE_PROTECTED | CI_R_TOO_SMALL) && d.reads == 0);
    OK(!strcmp(out.text, "Not eligible: write-protected; too small (24 MB, 481 MB needed)."));

    /* read errors: in the head, and in a spot of a blank disk */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG); d.fail_at = 700;
    run(&d, &in); OK(out.verdict == CI_V_NO && (out.reasons & CI_R_READ_ERROR));
    d.fail_at = 2048 + 5;
    run(&d, &in); OK(out.verdict == CI_V_NO && (out.reasons & CI_R_READ_ERROR) && out.content == CI_C_UNREAD);

    /* write protection unknown does not block */
    memset(&d, 0, sizeof d); d.blocks = BIG; in = good(BIG); in.wp_known = 0; in.write_protected = 1;
    run(&d, &in); OK(out.verdict == CI_V_INSTALL);

    /* title */
    {
        char t[100];
        in = good(BIG);
        ci_disk_title(&in, t, sizeof t);
        OK(!strcmp(t, "ID 3  QUANTUM BlueSCSI Pico 1.0  1024 MB"));
    }
}

int main(void)
{
    test_crc();
    test_rom();
    test_preflight();
    test_marker();
    test_ranges();
    test_disks();
    printf("test_core: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

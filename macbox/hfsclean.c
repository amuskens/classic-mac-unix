/*
 * hfsclean - set or clear the "unmounted cleanly" bit (kHFSVolumeUnmountedBit,
 * attribute bit 8) of the HFS/HFS+ volumes on a Mac disk.
 *
 * Mac OS clears the bit on disk while a volume is mounted and sets it on a
 * proper unmount. macbox is usually killed with the machine, so the bit stays
 * clear. Linux's HFS driver then mounts the volume read-only, which stops
 * S50macbox from deleting the "Shutdown Check" file that makes Mac OS 7.5 warn
 * about an improper shutdown (that file, not this bit, is what triggers the
 * warning). S50macbox marks the volume clean and deletes the file. -d puts the
 * bit back to dirty, so Mac OS would run its own check on mount; not used at
 * boot yet because a dirty boot volume crashes macbox (docs/known-issues.md).
 *
 * Handles a bare volume (signature at byte 1024) and an Apple partition map
 * (every Apple_HFS partition).
 *   usage: hfsclean [-n] [-d] DISK
 *   -n  dry run   -d  mark dirty instead of clean
 * Exit status: 0 nothing changed, 10 something changed, 1 error.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int dry_run, mark_dirty;

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* Volume header at byte offset vol+1024. Returns 1 if it was changed. */
static int clean_volume(int fd, off_t vol, const char *what)
{
    unsigned char hdr[512];
    off_t at = vol + 1024;
    if (pread(fd, hdr, sizeof hdr, at) != (ssize_t)sizeof hdr) {
        fprintf(stderr, "hfsclean: %s: read failed: %s\n", what, strerror(errno));
        return -1;
    }
    int attr_off;
    const char *kind;
    if (hdr[0] == 'B' && hdr[1] == 'D') {          /* HFS MDB: drAtrb u16 at 10 */
        attr_off = 10; kind = "HFS";
    } else if (hdr[0] == 'H' && (hdr[1] == '+' || hdr[1] == 'X')) {
        attr_off = 6; kind = "HFS+";               /* attributes u32 at 4: bit 8 is in byte 6 */
    } else {
        fprintf(stderr, "hfsclean: %s: no HFS volume\n", what);
        return 0;
    }
    int clean = hdr[attr_off] & 0x01;
    if (clean != mark_dirty) {
        printf("hfsclean: %s: %s volume already %s\n", what, kind,
               clean ? "clean" : "dirty");
        return 0;
    }
    printf("hfsclean: %s: %s volume marked %s%s\n", what, kind,
           mark_dirty ? "dirty" : "clean", dry_run ? " (dry run)" : "");
    if (dry_run)
        return 1;
    hdr[attr_off] ^= 0x01;
    if (pwrite(fd, hdr + attr_off, 1, at + attr_off) != 1) {
        fprintf(stderr, "hfsclean: %s: write failed: %s\n", what, strerror(errno));
        return -1;
    }
    return 1;
}

int main(int argc, char **argv)
{
    int a = 1;
    for (; a < argc && argv[a][0] == '-'; a++) {
        if (!strcmp(argv[a], "-n")) dry_run = 1;
        else if (!strcmp(argv[a], "-d")) mark_dirty = 1;
        else break;
    }
    if (a + 1 != argc) {
        fprintf(stderr, "usage: hfsclean [-n] [-d] DISK\n");
        return 2;
    }
    const char *dev = argv[a];
    int fd = open(dev, dry_run ? O_RDONLY : O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "hfsclean: %s: %s\n", dev, strerror(errno));
        return 1;
    }

    unsigned char blk[512];
    if (pread(fd, blk, sizeof blk, 0) != (ssize_t)sizeof blk) {
        fprintf(stderr, "hfsclean: %s: short read\n", dev);
        return 1;
    }
    int changed = 0, bad = 0;
    if (blk[0] == 'E' && blk[1] == 'R') {
        /* Apple partition map: entries in 512-byte blocks from block 1. */
        uint32_t n = 1;
        for (uint32_t i = 1; i <= n && i < 256; i++) {
            if (pread(fd, blk, sizeof blk, (off_t)i * 512) != (ssize_t)sizeof blk)
                break;
            if (blk[0] != 'P' || blk[1] != 'M')
                break;
            n = be32(blk + 4);
            char type[33];
            memcpy(type, blk + 48, 32);
            type[32] = 0;
            if (strcmp(type, "Apple_HFS"))
                continue;
            char what[64];
            snprintf(what, sizeof what, "%s partition %u", dev, i);
            int r = clean_volume(fd, (off_t)be32(blk + 8) * 512, what);
            if (r > 0) changed++;
            if (r < 0) bad++;
        }
    } else {
        int r = clean_volume(fd, 0, dev);
        if (r > 0) changed++;
        if (r < 0) bad++;
    }
    if (changed && !dry_run)
        fsync(fd);
    close(fd);
    return bad ? 1 : changed ? 10 : 0;
}

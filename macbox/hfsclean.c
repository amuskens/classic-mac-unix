/*
 * hfsclean - mark the HFS/HFS+ volumes on a Mac disk as cleanly unmounted.
 *
 * Mac OS 7.5+ shows "the computer was not shut down properly" when the boot
 * volume's kHFSVolumeUnmountedBit (attribute bit 8) is clear at mount time.
 * macbox is killed with the machine rather than shutting the Mac down, so
 * the bit stays clear and the warning comes up on every start. Run this on
 * the disk just before macbox opens it.
 *
 * Caveat: this hides the warning, it does not check the volume. If the Mac
 * was killed mid-write the catalog can still be damaged; Disk First Aid is
 * the tool for that. Proper fix later: shut the Mac down cleanly on SIGTERM.
 *
 * Handles a bare volume (signature at byte 1024) and an Apple partition map
 * (every Apple_HFS partition). usage: hfsclean [-n] /dev/sdX
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int dry_run;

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
    if (hdr[attr_off] & 0x01) {
        printf("hfsclean: %s: %s volume already clean\n", what, kind);
        return 0;
    }
    printf("hfsclean: %s: %s volume marked clean%s\n", what, kind,
           dry_run ? " (dry run)" : "");
    if (dry_run)
        return 1;
    hdr[attr_off] |= 0x01;
    if (pwrite(fd, hdr + attr_off, 1, at + attr_off) != 1) {
        fprintf(stderr, "hfsclean: %s: write failed: %s\n", what, strerror(errno));
        return -1;
    }
    return 1;
}

int main(int argc, char **argv)
{
    int a = 1;
    if (a < argc && !strcmp(argv[a], "-n")) { dry_run = 1; a++; }
    if (a + 1 != argc) {
        fprintf(stderr, "usage: hfsclean [-n] DISK\n");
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
    return bad ? 1 : 0;
}

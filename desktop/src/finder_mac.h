#ifndef FINDER_MAC_H
#define FINDER_MAC_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>
#define MAC_VOLUME "/Volumes/Macintosh HD"
#define MAC_PANELS MAC_VOLUME "/System Folder/Control Panels"
typedef unsigned char Byte;
typedef struct {
	char type[5], creator[5], version[24];
	uint32_t size, preferred, minimum;
	int invisible, resources;
	/* Pixels use the desktop's standard Mac 8-bit palette. */
	struct MacIcon {
		Byte image[1024], mask[128], small[256], smask[32];
	} *icon;
} MacInfo;
static inline unsigned be16(const Byte *p) { return (unsigned)p[0] * 256 + p[1]; }
static inline uint32_t be32(const Byte *p) { return (uint32_t)be16(p) << 16 | be16(p + 2); }
typedef struct {
	uint32_t id, size;
	Byte info[32];
	Byte ext[12];
} MacFork;
int mac_launcher_resources(const MacFork *fork, int fd);
enum MacBoot { MAC_BOOT_SOURCE, MAC_BOOT_SIZE, MAC_BOOT_DEVICE };
int mac_boot_source(const char *path, enum MacBoot mode, FILE *out);
int mac_boot_partition(int fd, unsigned length);
int mac_boot_resources(const MacFork *fork);
int mac_install_catalog(const char *key);
int mac_install_icons(const char *key);
void mac_queue(const char *dev, dev_t mounted);
int mac_pending(dev_t dev);
int mac_progress(void);
void mac_index_scsi(const char *path, dev_t mounted);
int mac_index(const char *dev, dev_t mounted);
int mac_volume(dev_t dev);
const MacFork *mac_fork(ino_t ino);
/* The icon position the Mac Finder stored, in window coordinates. */
int mac_location(ino_t ino, int *h, int *v);
const MacFork *mac_application(const char *creator);
int mac_read(const MacFork *fork, uint32_t offset, void *data, size_t len);
int mac_export(const struct stat *st, int dir, const char *name);
void mac_system_icons(const int *ids, struct MacIcon **icons, size_t count);
struct MacIcon *mac_stock_icon(const char *path, int id);
int mac_app_size(const char *path);
void mac_info(const char *path, const struct stat *st, MacInfo *info);
#endif

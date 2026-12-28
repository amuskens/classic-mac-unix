#ifndef STARTUP_MEDIA_H
#define STARTUP_MEDIA_H
#include "startup_disk.h"

enum { STARTUP_PARTS = 256 };
typedef struct {
	uint32_t start, sectors;
} StartupSlice;

enum StartupStatus { OK_DISK, NO_BUS, NO_PRAM, BAD_PRAM, CHANGED_DISK,
                     SAVE_FAILED, VERIFY_FAILED, NO_DISK };

int startup_map(int fd, uint64_t bytes, StartupSlice parts[STARTUP_PARTS]);
int startup_pram(int fd, StartupList *list, const StartupTarget *target, const unsigned char expected[4]);

/* sysfs is "/sys" except in host tests. */
int startup_bus(const char *sysfs, int *dock);
int startup_scsi_id(const char *sysfs, char drive, int host);
int startup_drives(const char *sysfs, char drives[7]);
#endif

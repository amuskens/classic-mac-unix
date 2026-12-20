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
#endif

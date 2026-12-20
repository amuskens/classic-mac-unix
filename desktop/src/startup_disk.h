#ifndef STARTUP_DISK_H
#define STARTUP_DISK_H
#include <stdint.h>

typedef struct {
	int id;
	char name[40];
	uint32_t start, created;
} StartupTarget;

typedef struct {
	int count, current;
	unsigned char record[4];
	StartupTarget targets[7];
} StartupList;

int startup_disk_main(int argc, char **argv);
int startup_helper(void);
const char *startup_scan(StartupList *list);
const char *startup_save(StartupList *list, int index);
#endif

/*
 * grants.h - places a Mac may use beyond its shared folder: the user's
 * home folders and other mounted volumes (docs/volume-grants.md). The
 * desktop mounts a granted place into the Mac's "Volumes" folder from
 * outside its sandbox, and keeps root's record of who was granted what.
 */
#ifndef DESK_GRANTS_H
#define DESK_GRANTS_H

#include <sys/types.h>

#define PLACE_MAX 8
#define GRANT_KEY 40

typedef struct {
	char id[128];		/* in the record: "home", or the mount point */
	char name[32];		/* the folder under Volumes, and what the user sees */
	char path[256];		/* where it is on Linux */
	unsigned char home;	/* the session user's home: its folders, not itself */
	unsigned char readonly;
} Place;

/* The places that can be granted: Home first, then the volumes mounted
 * under /Volumes, /media and /mnt. Returns the count. */
int places_list(const char *home, Place *out, int max);

/* The record's key for the Mac in cgroup macbox-INSTANCE of user UID.
 * 0 if INSTANCE is not a name it can be recorded under. */
int grants_key(unsigned uid, const char *instance, char key[GRANT_KEY]);
int grants_has(unsigned uid, const char *key, const char *place_id);
/* Record (ON) or forget the grant. 0, or -1 if it could not be written. */
int grants_set(unsigned uid, const char *key, const char *place_id, int on);

/* Mount P into the Volumes folder of the Mac whose macbox is PID and whose
 * shared folder is SHARE, or add what is new in it (Home's folders).
 * 0, or what failed. Only for a Mac in a mount namespace of its own. */
int grants_mount(pid_t pid, const char *share, const Place *p);
int grants_unmount(pid_t pid, const char *share, const Place *p);
/* Offer P to that Mac without giving it: a folder of root's in Volumes
 * with P's name that the Mac cannot list. When the Mac tries, macbox asks
 * the desktop (DESK_FILE_PLACE), and grants_mount opens it. 0, or what
 * failed. */
int grants_offer(pid_t pid, const char *share, const Place *p);

#endif

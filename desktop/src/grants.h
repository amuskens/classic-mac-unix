/*
 * grants.h - places a Mac may use beyond its shared folder: the user's
 * home folders and other mounted volumes (docs/volume-grants.md). The
 * desktop mounts a granted place into the Mac's "Volumes" folder from
 * outside its sandbox, and keeps root's record of who was granted what.
 */
#ifndef DESK_GRANTS_H
#define DESK_GRANTS_H

#include <stdint.h>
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

/* How the question names the Mac whose record key is KEY, in WHO. Mac
 * code shares macbox's address space and its socket, so nothing the Mac
 * says may pass for the desktop's own words: an application's Mac is
 * named by its profile and any other by its instance, both from the
 * kernel's cgroup. Only a private MacBox ("i-ID"), whose key says nothing
 * to the user, is named by TITLE, what it calls itself: between quotation
 * marks after "the Mac", at most PLACE_WHO_TITLE printable ASCII
 * characters of it and no quotation mark. */
#define PLACE_WHO 48
#define PLACE_WHO_TITLE 20
void grants_who(const char *key, const char *title, char who[PLACE_WHO]);

/* What the desktop remembers of one Mac's requests to be asked about a
 * place (DESK_FILE_PLACE), for as long as the Mac's connection lasts.
 * macbox keeps a list of the places it asked about, but in memory that
 * Mac code can write: the Mac could ask again at once after a refusal,
 * and without end. So the desktop counts, and keeps the refusals. */
#define PLACE_ASK_N	4	/* requests that are looked at, per PLACE_ASK_MS and Mac */
#define PLACE_ASK_MS	60000
#define PLACE_OFFER_MS	10000	/* a Mac's requests bring root's mount work at most this often */

typedef struct PlaceAsks {
	uint32_t rate_ms;	/* start of the current period, and requests in it */
	int rate_n;
	uint32_t offer_ms;	/* when the places were last offered */
	int offered;
	int nrefused;		/* PLACE_MAX + 1: more than can be kept, so every place */
	char refused[PLACE_MAX][32];	/* the places (Place.name) the user said no to */
	uint32_t limited;	/* requests over the rate, for the log */
	uint32_t again;		/* requests for a place the user refused, for the log */
} PlaceAsks;

/* The Mac asks for the question about the place NAME (at most 31 bytes).
 * 0: go on (it counts against the rate). EPERM: the user refused that
 * place in this connection. EBUSY: too many requests. */
int place_ask_check(PlaceAsks *a, const char *name, uint32_t now_ms);
/* The user said no to NAME: place_ask_check refuses it from now on. */
void place_ask_refused(PlaceAsks *a, const char *name);
/* May a request of the Mac's bring the mount work that offers it new
 * places (grants_offer: a child of root's for each)? 1 at most once in
 * PLACE_OFFER_MS, and the time is noted. */
int place_offer_due(PlaceAsks *a, uint32_t now_ms);
/* Is the next of something a Mac can do as often as it likes worth a line
 * in the log? Counts it in *N; 1 for the 1st, 2nd, 4th, 8th... The log
 * is a file in memory (/run), and a line for each would let the Mac fill
 * it. */
int place_log_due(uint32_t *n);

#endif

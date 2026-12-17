/*
 *  user_macbox.h - run macbox as an ordinary user (user_macbox.cpp,
 *  docs/accounts.md)
 */
#ifndef USER_MACBOX_H
#define USER_MACBOX_H

#include <sys/types.h>

// After PrefsInit(): reads "--user NAME" (still root), sets no_new_privs and
// empties the capability bounding set, expands "~" in the extfs pref.
void MacboxUserInit(int argc, char **argv);

// After everything privileged (InitAll, kernel personality), before the Mac
// starts: become NAME for good, verify it, load NAME's XPRAM. Exits on error.
void MacboxDropPrivileges(void);

// The user macbox runs as (NULL without --user), e.g. for the Linux
// Terminal's shells
const char *MacboxUserName(void);
const char *MacboxUserHome(void);
// NAME's uid/gid (false without --user)
bool MacboxUserIds(uid_t *uid, gid_t *gid);
// Folder for XPRAM etc. ("statedir" pref, default /var/lib/macbox/INSTANCE/USER); NULL without --user
const char *MacboxStateDir(void);

// The uid/gid macbox will run as once MacboxDropPrivileges() has run: the
// --user account, or the current effective ids without --user. For things
// set up while still root that the user must own afterwards (the Remote
// Toolbox socket).
#include <sys/types.h>
void MacboxTargetIds(uid_t *uid, gid_t *gid);

#endif

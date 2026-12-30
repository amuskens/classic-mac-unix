/*
 * bluebox_pref.h - whether this Mac has a Bluebox, and whether the Bluebox
 * is where applications should run unless the user chose otherwise
 * (docs/control-panels.md, "Sharing the Bluebox").
 *
 * S05machine writes the machine's class to /run/copland/macbox.env at
 * boot. A private MacBox boots its own System 7 and holds its own RAM; on
 * a 68030 that costs much more than opening the application in the
 * Bluebox, which is already running. Only on the "normal" memory tier
 * (over 24 MB visible to Linux): below that the Bluebox and app Macs
 * cannot run at the same time (S05machine, macbox-start, macbox-app), so a
 * Bluebox default for some applications would refuse the launch of
 * others. Without the file (a host test, an old boot script) the Mac has
 * a Bluebox and no preference.
 */
#ifndef BLUEBOX_PREF_H
#define BLUEBOX_PREF_H
#include <stdio.h>
#include <string.h>

#ifndef MACBOX_ENV
#define MACBOX_ENV "/run/copland/macbox.env"
#endif

enum { BLUEBOX_NONE, BLUEBOX_AVAILABLE, BLUEBOX_PREFERRED };

static inline int bluebox_pref(void)
{
	FILE *f = fopen(MACBOX_ENV, "re");
	if (!f)
		return BLUEBOX_AVAILABLE;
	char line[64];
	int none = 0, slow = 0, roomy = 0;
	while (fgets(line, sizeof line, f)) {
		if (!strcmp(line, "COPLAND_CONSOLE_RAM=0\n")) none = 1;
		if (!strcmp(line, "COPLAND_CPU=030\n")) slow = 1;
		if (!strcmp(line, "COPLAND_MEM_TIER=normal\n")) roomy = 1;
	}
	fclose(f);
	return none ? BLUEBOX_NONE : slow && roomy ? BLUEBOX_PREFERRED : BLUEBOX_AVAILABLE;
}
#endif

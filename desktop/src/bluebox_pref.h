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
 * others. The tier is "normal" also when MemTotal could not be read, so
 * the preference also needs the memory size (COPLAND_MEM_MB, empty when
 * unknown). Without the file (a host test, an old boot script) the Mac
 * has a Bluebox and no preference.
 */
#ifndef BLUEBOX_PREF_H
#define BLUEBOX_PREF_H
#include <stdio.h>
#include <stdlib.h>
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
	int none = 0, slow = 0, roomy = 0, mb = 0;
	while (fgets(line, sizeof line, f)) {
		if (!strcmp(line, "COPLAND_CONSOLE_RAM=0\n")) none = 1;
		if (!strcmp(line, "COPLAND_CPU=030\n")) slow = 1;
		if (!strcmp(line, "COPLAND_MEM_TIER=normal\n")) roomy = 1;
		if (!strncmp(line, "COPLAND_MEM_MB=", 15)) mb = atoi(line + 15);
	}
	fclose(f);
	return none ? BLUEBOX_NONE : slow && roomy && mb > 24 ? BLUEBOX_PREFERRED : BLUEBOX_AVAILABLE;
}

/*
 * Whether the session starts the Bluebox at login, with the startup
 * picture held until it is ready (bluebox_login.h; docs/desktop.md, "The
 * Bluebox at login"). The rule is the one the console login used before
 * desk started the Bluebox itself (/etc/profile): "macbox" on the kernel
 * command line, and 25 MB or more of MemTotal unless "showmac" asks for
 * the Bluebox anyway. Below 25 MB the Bluebox and app Macs do not fit at
 * the same time (S05machine), so there it starts when it is chosen in the
 * Apple menu. An image made with MAC_ON_DEMAND=1 has no "macbox" word.
 * Root's /etc/desk/bluebox-login overrides the rule: "on" (any memory
 * size that has a Bluebox at all) or "off". copland.safe and a Mac
 * without a Bluebox (COPLAND_CONSOLE_RAM=0) never start it. why: a short
 * reason for the log.
 */
#ifndef BLUEBOX_LOGIN_FILE
#define BLUEBOX_LOGIN_FILE "/etc/desk/bluebox-login"
#endif
enum { BLUEBOX_LOGIN_AUTO, BLUEBOX_LOGIN_ON, BLUEBOX_LOGIN_OFF };

static inline int bluebox_word(const char *cmdline, const char *word)
{
	size_t n = strlen(word);
	for (const char *p = cmdline; p && *p; ) {
		while (*p == ' ' || *p == '\t' || *p == '\n') p++;
		size_t len = strcspn(p, " \t\n");
		if (len == n && !strncmp(p, word, n)) return 1;
		p += len;
	}
	return 0;
}

static inline int bluebox_login_rule(const char *cmdline, long memtotal_kb, int pref, int setting, const char **why)
{
	const char *w;
	int on = 0;
	if (bluebox_word(cmdline, "copland.safe")) w = "safe mode (copland.safe)";
	else if (pref == BLUEBOX_NONE) w = "this Mac has too little RAM for a Bluebox";
	else if (setting == BLUEBOX_LOGIN_OFF) w = BLUEBOX_LOGIN_FILE " says off";
	else if (setting == BLUEBOX_LOGIN_ON) w = BLUEBOX_LOGIN_FILE " says on", on = 1;
	else if (!bluebox_word(cmdline, "macbox")) w = "on demand: no \"macbox\" on the kernel command line";
	else if (bluebox_word(cmdline, "showmac")) w = "\"macbox showmac\" on the kernel command line", on = 1;
	else if (memtotal_kb >= 0 && memtotal_kb < 25600)
		w = "on demand: under 25 MB the Bluebox and app Macs do not fit together";
	else w = "\"macbox\" on the kernel command line", on = 1;
	if (why) *why = w;
	return on;
}

/* The rule for this Mac: /proc/cmdline, MemTotal (-1: unknown) and the
 * setting file's first word. */
static inline int bluebox_login_wanted(const char **why)
{
	char cmdline[1024] = "", line[128];
	long kb = -1;
	int setting = BLUEBOX_LOGIN_AUTO;
	FILE *f = fopen("/proc/cmdline", "re");
	if (f) {
		if (!fgets(cmdline, sizeof cmdline, f)) cmdline[0] = 0;
		fclose(f);
	}
	if ((f = fopen("/proc/meminfo", "re"))) {
		while (fgets(line, sizeof line, f))
			if (!strncmp(line, "MemTotal:", 9)) {
				kb = atol(line + 9);
				break;
			}
		fclose(f);
	}
	if ((f = fopen(BLUEBOX_LOGIN_FILE, "re"))) {
		if (fgets(line, sizeof line, f)) {
			if (bluebox_word(line, "on")) setting = BLUEBOX_LOGIN_ON;
			else if (bluebox_word(line, "off")) setting = BLUEBOX_LOGIN_OFF;
		}
		fclose(f);
	}
	return bluebox_login_rule(cmdline, kb, bluebox_pref(), setting, why);
}
#endif

/*
 *  host_fpu.h - does the Linux host have a floating-point unit, and what the
 *  emulated Mac is told (main_macbox.cpp; docs/duo-230.md "FPU")
 *
 *  A 68030 Mac without a 68882 (the PowerBook Duo 230, docked in a MiniDock
 *  or not) or a 68LC040 runs Linux with the kernel's FPU emulator. MacBox
 *  then tells its Mac there is no FPU, as the same machine would under its
 *  own Mac OS: Basilisk clears the FPU flag in HWCfgFlags at reset
 *  (emul_op.cpp, EMUL_OP_RESET) and makes the FPU optional in the ROM's
 *  resource selection (rom_patches.cpp, "Make FPU optional"), so Gestalt
 *  answers no FPU and SANE and applications take their software paths.
 *
 *  The answer comes from the kernel's /proc/cpuinfo line "FPU:", which the
 *  m68k kernel prints from m68k_fputype (arch/m68k/kernel/setup_mm.c,
 *  show_cpuinfo): "68881", "68882", "68040", "68060" for a hardware FPU,
 *  "none" when there is none (the emulator, CONFIG_M68KFPU_EMU, takes the
 *  F-line traps) and "none(soft float)" in an emulator-only kernel. Anything
 *  this code does not recognise, or a missing line or file, keeps the old
 *  answer: an FPU.
 *
 *  Override, for tests and for a machine the detection gets wrong: the
 *  environment variable MACBOX_FPU, else the first word of the root-owned
 *  file /etc/macbox/fpu. "on" or "1" forces an FPU, "off" or "0" forces
 *  none, "auto" (or anything else) detects.
 *
 *  Plain C with no macbox dependencies, so the host test builds it as it is
 *  (test_host_fpu.c, make -C macbox/basilisk host-test).
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#ifndef MACBOX_HOST_FPU_H
#define MACBOX_HOST_FPU_H

#include <stdio.h>
#include <string.h>

enum { HOST_FPU_NONE = 0, HOST_FPU_PRESENT = 1, HOST_FPU_UNKNOWN = -1 };
enum { HOST_FPU_AUTO = -1, HOST_FPU_FORCE_OFF = 0, HOST_FPU_FORCE_ON = 1 };

/* The "FPU:" line of /proc/cpuinfo: HOST_FPU_NONE, HOST_FPU_PRESENT or
 * HOST_FPU_UNKNOWN (no such line, or a value this code does not know). */
static inline int host_fpu_from_cpuinfo(FILE *f)
{
	char line[256];
	int result = HOST_FPU_UNKNOWN;
	if (!f)
		return result;
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, "FPU:", 4) != 0)
			continue;
		const char *v = line + 4;
		while (*v == ' ' || *v == '\t')
			v++;
		if (strncmp(v, "none", 4) == 0)
			result = HOST_FPU_NONE;
		else if (strstr(v, "68881") || strstr(v, "68882") || strstr(v, "68040") || strstr(v, "68060"))
			result = HOST_FPU_PRESENT;
		else
			result = HOST_FPU_UNKNOWN;
		break;
	}
	return result;
}

/* An override word ("on", "1", "off", "0", "auto"): HOST_FPU_FORCE_ON,
 * HOST_FPU_FORCE_OFF or HOST_FPU_AUTO. NULL and empty mean auto. */
static inline int host_fpu_override(const char *s)
{
	if (!s)
		return HOST_FPU_AUTO;
	while (*s == ' ' || *s == '\t')
		s++;
	size_t n = strcspn(s, " \t\r\n#");
	if ((n == 2 && !strncmp(s, "on", 2)) || (n == 1 && s[0] == '1'))
		return HOST_FPU_FORCE_ON;
	if ((n == 3 && !strncmp(s, "off", 3)) || (n == 1 && s[0] == '0'))
		return HOST_FPU_FORCE_OFF;
	return HOST_FPU_AUTO;
}

/* What the Mac is told (Basilisk's FPUType: 1 FPU, 0 none). The override
 * wins; otherwise only a host known to have no FPU gets none. */
static inline int host_fpu_choose(int override, int detected)
{
	if (override == HOST_FPU_FORCE_ON)
		return 1;
	if (override == HOST_FPU_FORCE_OFF)
		return 0;
	return detected == HOST_FPU_NONE ? 0 : 1;
}

#endif

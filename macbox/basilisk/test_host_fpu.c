/* Host test of host_fpu.h: what the Mac is told about the FPU for each kind
 * of /proc/cpuinfo and override. make -C macbox/basilisk host-test */

#include <stdio.h>
#include <stdlib.h>
#include "host_fpu.h"

static int failures;

static int parse(const char *text)
{
	FILE *f = fmemopen((void *)text, strlen(text), "r");
	int r = host_fpu_from_cpuinfo(f);
	fclose(f);
	return r;
}

static void expect(const char *what, int got, int want)
{
	printf("%-58s %3d %s\n", what, got, got == want ? "ok" : "FAIL");
	if (got != want)
		failures++;
}

/* Lines as the m68k kernel prints them (arch/m68k/kernel/setup_mm.c) */
#define HEAD "CPU:\t\t68030\nMMU:\t\t68851\n"
#define TAIL "Clocking:\t15.6MHz\nBogoMips:\t15.52\nCalibration:\t77568 loops\n"

int main(void)
{
	expect("Duo 230 (68030, FPU none)", parse(HEAD "FPU:\t\tnone\n" TAIL), HOST_FPU_NONE);
	expect("emulator-only kernel (none(soft float))", parse(HEAD "FPU:\t\tnone(soft float)\n" TAIL), HOST_FPU_NONE);
	expect("IIcx (68882)", parse(HEAD "FPU:\t\t68882\n" TAIL), HOST_FPU_PRESENT);
	expect("SE/30 bootinfo 68881", parse(HEAD "FPU:\t\t68881\n" TAIL), HOST_FPU_PRESENT);
	expect("Quadra 610 (68040)", parse("CPU:\t\t68040\nMMU:\t\t68040\nFPU:\t\t68040\n" TAIL), HOST_FPU_PRESENT);
	expect("68060", parse("CPU:\t\t68060\nMMU:\t\t68060\nFPU:\t\t68060\n"), HOST_FPU_PRESENT);
	expect("no FPU line", parse(HEAD TAIL), HOST_FPU_UNKNOWN);
	expect("empty file", parse(""), HOST_FPU_UNKNOWN);
	expect("unknown value (Sun FPA)", parse(HEAD "FPU:\t\tSun FPA\n"), HOST_FPU_UNKNOWN);
	expect("no file", host_fpu_from_cpuinfo(NULL), HOST_FPU_UNKNOWN);
	expect("\"FPU\" elsewhere is not the line", parse("Model:\t\tFPU none box\nFPU:\t\t68882\n"), HOST_FPU_PRESENT);

	expect("override NULL", host_fpu_override(NULL), HOST_FPU_AUTO);
	expect("override \"\"", host_fpu_override(""), HOST_FPU_AUTO);
	expect("override auto", host_fpu_override("auto"), HOST_FPU_AUTO);
	expect("override off", host_fpu_override("off"), HOST_FPU_FORCE_OFF);
	expect("override 0", host_fpu_override("0"), HOST_FPU_FORCE_OFF);
	expect("override on", host_fpu_override("on"), HOST_FPU_FORCE_ON);
	expect("override 1", host_fpu_override("1"), HOST_FPU_FORCE_ON);
	expect("override file \"off\\n\"", host_fpu_override("off\n"), HOST_FPU_FORCE_OFF);
	expect("override file \"  on # comment\\n\"", host_fpu_override("  on # comment\n"), HOST_FPU_FORCE_ON);
	expect("override offline (not off)", host_fpu_override("offline"), HOST_FPU_AUTO);
	expect("override 10 (not 1)", host_fpu_override("10"), HOST_FPU_AUTO);

	/* FPUType for every pair */
	expect("auto + none -> no FPU", host_fpu_choose(HOST_FPU_AUTO, HOST_FPU_NONE), 0);
	expect("auto + present -> FPU", host_fpu_choose(HOST_FPU_AUTO, HOST_FPU_PRESENT), 1);
	expect("auto + unknown -> FPU (unchanged behaviour)", host_fpu_choose(HOST_FPU_AUTO, HOST_FPU_UNKNOWN), 1);
	expect("off + present -> no FPU", host_fpu_choose(HOST_FPU_FORCE_OFF, HOST_FPU_PRESENT), 0);
	expect("on + none -> FPU", host_fpu_choose(HOST_FPU_FORCE_ON, HOST_FPU_NONE), 1);

	printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}

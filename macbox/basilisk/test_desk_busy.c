// SPDX-License-Identifier: GPL-2.0-or-later
/* Host test of desk_busy.h. make -C macbox/basilisk host-test */
#include <stdio.h>
#include "desk_busy.h"

static int failures;

static void expect(const char *what, int got, int want)
{
	printf("%-58s %d %s\n", what, got, got == want ? "ok" : "FAIL");
	if (got != want) failures++;
}

int main(void)
{
	expect("no idle point yet (start-up)", desk_busy_due(500, 0, 0), 0);
	expect("idle point this tick, even count", desk_busy_due(100, desk_idle_stamp(100), 0), 0);
	expect("idle point this tick, odd count", desk_busy_due(101, desk_idle_stamp(101), 0), 0);
	expect("29 ticks without one", desk_busy_due(129, desk_idle_stamp(100), 0), 0);
	expect("30 ticks without one", desk_busy_due(131, desk_idle_stamp(100), 0), 1);
	expect("30 ticks, but in an idle wait", desk_busy_due(131, desk_idle_stamp(100), 1), 0);
	expect("across the 32-bit wrap", desk_busy_due(40, desk_idle_stamp(0xfffffff0u), 0), 1);
	expect("just before the wrap, idle", desk_busy_due(0xfffffffeu, desk_idle_stamp(0xfffffffeu), 0), 0);
	/* Tick signal: the check runs once a second (every 60 ticks). For an
	 * idle point at any tick of the second, busy is first reported 30 to
	 * 90 ticks later, and never while the Mac is still idle. */
	{
		int worst = 0, best = 1000, early = 0;
		for (uint32_t idle = 1000; idle < 1060; idle++) {
			uint32_t stamp = desk_idle_stamp(idle), t;
			for (t = 1020; t < idle + 200; t += 60) {
				if (!desk_busy_due(t, stamp, 0))
					continue;
				if ((int)(t - idle) < DESK_BUSY_TICKS - 1)
					early++;
				if ((int)(t - idle) > worst) worst = (int)(t - idle);
				if ((int)(t - idle) < best) best = (int)(t - idle);
				break;
			}
		}
		expect("once a second: never before 30 ticks", early, 0);
		expect("once a second: always by 90 ticks", worst <= 90, 1);
		expect("once a second: some at 30 ticks", best <= 31, 1);
	}
	printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}

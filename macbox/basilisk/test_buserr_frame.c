// SPDX-License-Identifier: GPL-2.0-or-later
/* Host test of buserr_frame.h. make -C macbox/basilisk host-test */
#include <stdio.h>
#include "buserr_frame.h"

static int failures;

static void expect(const char *what, uint32_t got, uint32_t want)
{
	printf("%-58s %04x %s\n", what, (unsigned)got, got == want ? "ok" : "FAIL");
	if (got != want) failures++;
}

int main(void)
{
	/* the frames Linux reports for a user data fault on each CPU */
	expect("68030 format $A bus error -> format 0", macbox_buserr_formatvec(0xa008, 3), 0x0008);
	expect("68030 format $B bus error -> format 0", macbox_buserr_formatvec(0xb008, 3), 0x0008);
	expect("68020 format $A bus error -> format 0", macbox_buserr_formatvec(0xa008, 2), 0x0008);
	expect("68020 format $B bus error -> format 0", macbox_buserr_formatvec(0xb008, 2), 0x0008);
	expect("68040 format 7 access error unchanged", macbox_buserr_formatvec(0x7008, 4), 0x7008);
	expect("68060 format 4 access error unchanged", macbox_buserr_formatvec(0x4008, 6), 0x4008);
	/* a format $A/$B word cannot come from an 040; leave it to Linux */
	expect("format $B with CPUType 4 unchanged", macbox_buserr_formatvec(0xb008, 4), 0xb008);
	/* only the format nibble changes; the vector offset is kept */
	expect("68030 $A, other vector offset kept", macbox_buserr_formatvec(0xa00c, 3), 0x000c);
	/* every other format on an 030 stays as Linux saved it */
	for (uint32_t f = 0; f < 16; f++) {
		if (f == 0xa || f == 0xb)
			continue;
		char what[64];
		snprintf(what, sizeof what, "68030 format $%X unchanged", (unsigned)f);
		expect(what, macbox_buserr_formatvec(f << 12 | 0x008, 3), f << 12 | 0x008);
	}
	/* SIG_IRQ (sigirq_handler): which saved frames may it move to the
	 * Mac's level-1 handler? Not those RTE continues on a 68020/030. */
	expect("interrupt on format 0: redirected", macbox_frame_redirectable(0x0064), 1);
	expect("68030 page fault, format $A: left pending", macbox_frame_redirectable(0xa008), 0);
	expect("68030 page fault, format $B: left pending", macbox_frame_redirectable(0xb008), 0);
	expect("68882 mid-instruction, format $9: left pending", macbox_frame_redirectable(0x902c), 0);
	expect("68040 access error, format 7: redirected", macbox_frame_redirectable(0x7008), 1);
	expect("format $2 (trace, CHK, TRAPcc): redirected", macbox_frame_redirectable(0x2024), 1);
	printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}

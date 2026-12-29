/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The "Bluebox" note when there is no /etc/macbox/ROM. S04macrom (the
 * first-boot import of the user's own ROM, docs/universal-image.md "Beta
 * images without a ROM") writes its outcome to /run/copland/rom as
 * "state=..." lines; the note says what that means for this Mac.
 * Included by server.c; host-tested by macbox/romimport/test.sh. */
#ifndef ROM_NOTE_H
#define ROM_NOTE_H
#include <string.h>

#define ROM_NOTE_STATUS "/run/copland/rom"

static const char *rom_note_text(const char *status)
{
	const char *s = status ? strstr(status, "state=") : NULL;
	if (s && !strncmp(s + 6, "unusable", 8))
		return "The Bluebox cannot start. The \"Mac ROM\" file Copland found is from a "
		       "Macintosh II, IIx, IIcx or SE/30, or another ROM that is not 32-bit "
		       "clean. Mac OS under Copland needs the ROM of a Quadra, Centris, IIci, "
		       "IIsi, IIvx or LC that you own. Linux and this desktop work without it.";
	if (s && !strncmp(s + 6, "damaged", 7))
		return "The Bluebox cannot start. The \"Mac ROM\" file Copland found is not a "
		       "complete copy of a Mac ROM. Save it again with Copland Installer's "
		       "Save ROM, then restart.";
	if (s && !strncmp(s + 6, "untrusted", 9))
		return "The Bluebox cannot start. Copland did not look for a ROM because this "
		       "boot's command line was changed. Accept it (doas boot-cmdline accept) "
		       "and restart.";
	if (s && !strncmp(s + 6, "error", 5))
		return "The Bluebox cannot start. Copland could not read the Mac startup volume, "
		       "or could not read or install the \"Mac ROM\" file it found; the "
		       "startup messages say why.";
	return "Mac OS needs a copy of your own Mac's ROM. On a Mac you own, save it "
	       "with Copland Installer's Save ROM as \"Mac ROM\" at the top of this "
	       "disk's Mac startup volume, then restart: Copland installs it at "
	       "startup. Linux and this desktop work without it.";
}
#endif

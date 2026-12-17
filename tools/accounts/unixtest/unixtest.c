/*
 * UnixTest: checks the Mac's "Unix" volume (the user's Linux home folder,
 * shared by macbox's extfs) from the Mac side. Retro68, 68k; put it in
 * "System Folder:Startup Items" on a COPY of the Mac disk (run.sh does).
 *   1. reads  Unix:from-linux.txt   (made on Linux by the test)
 *   2. writes Unix:from-mac.txt     (Linux checks its owner: the user macbox
 *                                    runs as, docs/accounts.md)
 * then quits. The result is the file itself; errors go into it too.
 */
#include <Files.h>
#include <Memory.h>
#include <string.h>
#include <stdio.h>

int main(void)
{
	char in[200], out[400];
	long n = sizeof in - 1;
	short ref;
	OSErr rerr = HOpenDF(0, 0, (ConstStringPtr)"\pUnix:from-linux.txt", fsRdPerm, &ref);
	if (rerr == noErr) {
		OSErr e = FSRead(ref, &n, in);
		if (e != noErr && e != eofErr) rerr = e;
		FSClose(ref);
	}
	if (rerr != noErr) n = 0;
	in[n] = 0;
	char *nl = strpbrk(in, "\r\n");
	if (nl) *nl = 0;

	OSErr cerr = HCreate(0, 0, (ConstStringPtr)"\pUnix:from-mac.txt", 'ttxt', 'TEXT');
	OSErr oerr = HOpenDF(0, 0, (ConstStringPtr)"\pUnix:from-mac.txt", fsRdWrPerm, &ref);
	if (oerr == noErr) {
		sprintf(out, "hello from Mac OS; from-linux.txt said: \"%s\" (read %d, create %d)\n",
		        in, rerr, cerr);
		long len = strlen(out);
		SetEOF(ref, 0);
		FSWrite(ref, &len, out);
		FSClose(ref);
		FlushVol(NULL, 0);
	}
	return 0;
}

/*
 * extfs_types.h - the Mac type and creator ExtFS gives a Linux file that has
 * no .finf/NAME record, by its name's extension.
 *
 * Shared by ExtFS (third_party/basilisk/src/Unix/extfs_unix.cpp) and the
 * desktop's native Standard File dialog (desktop/src/filedialog.c), which
 * must filter files by type exactly as the Mac would. Plain C, no includes.
 */
#ifndef EXTFS_TYPES_H
#define EXTFS_TYPES_H

struct extfs_ext_type {
	const char *ext;
	char type[5], creator[5];
};

static const struct extfs_ext_type extfs_ext_types[] = {
	{".Z", "ZIVM", "LZIV"},
	{".gz", "Gzip", "Gzip"},
	{".hqx", "TEXT", "SITx"},
	{".bin", "TEXT", "SITx"},
	{".pdf", "PDF ", "CARO"},
	{".ps", "TEXT", "ttxt"},
	{".sit", "SIT!", "SITx"},
	{".tar", "TARF", "TAR "},
	{".uu", "TEXT", "SITx"},
	{".uue", "TEXT", "SITx"},
	{".zip", "ZIP ", "ZIP "},
	{".8svx", "8SVX", "SNDM"},
	{".aifc", "AIFC", "TVOD"},
	{".aiff", "AIFF", "TVOD"},
	{".au", "ULAW", "TVOD"},
	{".mid", "MIDI", "TVOD"},
	{".midi", "MIDI", "TVOD"},
	{".mp2", "MPG ", "TVOD"},
	{".mp3", "MPG ", "TVOD"},
	{".wav", "WAVE", "TVOD"},
	{".bmp", "BMPf", "ogle"},
	{".gif", "GIFf", "ogle"},
	{".lbm", "ILBM", "GKON"},
	{".ilbm", "ILBM", "GKON"},
	{".jpg", "JPEG", "ogle"},
	{".jpeg", "JPEG", "ogle"},
	{".pict", "PICT", "ogle"},
	{".png", "PNGf", "ogle"},
	{".sgi", ".SGI", "ogle"},
	{".tga", "TPIC", "ogle"},
	{".tif", "TIFF", "ogle"},
	{".tiff", "TIFF", "ogle"},
	{".htm", "TEXT", "MOSS"},
	{".html", "TEXT", "MOSS"},
	{".txt", "TEXT", "ttxt"},
	{".rtf", "TEXT", "MSWD"},
	{".c", "TEXT", "R*ch"},
	{".C", "TEXT", "R*ch"},
	{".cc", "TEXT", "R*ch"},
	{".cpp", "TEXT", "R*ch"},
	{".cxx", "TEXT", "R*ch"},
	{".h", "TEXT", "R*ch"},
	{".hh", "TEXT", "R*ch"},
	{".hpp", "TEXT", "R*ch"},
	{".hxx", "TEXT", "R*ch"},
	{".s", "TEXT", "R*ch"},
	{".S", "TEXT", "R*ch"},
	{".i", "TEXT", "R*ch"},
	{".mpg", "MPEG", "TVOD"},
	{".mpeg", "MPEG", "TVOD"},
	{".mov", "MooV", "TVOD"},
	{".qt", "MooV", "TVOD"},
	{".fli", "FLI ", "TVOD"},
	{".avi", "VfW ", "TVOD"},
	{".qxd", "XDOC", "XPR3"},
	{".hfv", "DDim", "ddsk"},
	{".dsk", "DDim", "ddsk"},
	{".img", "rohd", "ddsk"},
	{0, "", ""}
};

/* The entry for NAME, or 0. Extensions match exactly, except QuickTime
 * movies, which match in any case (as ExtFS always did). */
static const struct extfs_ext_type *extfs_ext_lookup(const char *name)
{
	unsigned long len = 0;
	const struct extfs_ext_type *e;
	while (name[len]) len++;
	for (e = extfs_ext_types; e->ext; e++) {
		unsigned long n = 0, i;
		int same = 1, fold = e->type[0] == 'M' && e->type[1] == 'o' && e->type[2] == 'o' && e->type[3] == 'V';
		while (e->ext[n]) n++;
		if (len < n)
			continue;
		for (i = 0; i < n && same; i++) {
			char a = name[len - n + i], b = e->ext[i];
			if (fold && a >= 'A' && a <= 'Z') a += 32;
			same = a == b;
		}
		if (same)
			return e;
	}
	return 0;
}

#endif

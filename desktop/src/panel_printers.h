/* Included by panels.c: the Sharing and Printers panels, which have
 * controls of their own (docs/control-panels.md, docs/printing-spec.md).
 * Nothing here runs with privileges of its own: system files change only
 * through the admin hooks, the user's files through user_file, and the
 * print queue through a socket connected with the user's credentials. */

/* ------------------------------------------------------------ Sharing */
enum { SH_NAME = CUSTOM, SH_REMOTE, SH_PRINTERS };
static struct {
	char name[64], name0[64];
	unsigned services;
	char appletalk[96];
} sh;

static void appletalk_summary(char *out, size_t size)
{
	PrintConf c;
	char text[8192];
	const char *path = hooks.printers_conf ? hooks.printers_conf : PRINTERS_CONF;
	FILE *f = fopen(path, "re");
	size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
	if (f) fclose(f);
	text[n] = 0;
	if (!f || printconf_parse(&c, text) || !c.nappletalk) {
		snprintf(out, size, "Off");
		return;
	}
	snprintf(out, size, c.nappletalk == 1 ? "On: \"%s\"" : "On: \"%s\" and %d more", c.appletalk[0].name,
		 c.nappletalk - 1);
}

static void sharing_open(Open *o)
{
	(void)o;
	if (gethostname(sh.name, sizeof sh.name - 1)) strcpy(sh.name, "copland");
	sh.name[sizeof sh.name - 1] = 0;
	memcpy(sh.name0, sh.name, sizeof sh.name);
	sh.services = hooks.sharing ? hooks.sharing() : 0;
	appletalk_summary(sh.appletalk, sizeof sh.appletalk);
}

static int sharing_controls(Open *o, UiControl *c)
{
	(void)o;
	c[0] = (UiControl){SH_NAME, UI_FIELD, rect_make(150, 12, 214, 24), .flags = admin() ? 0 : UI_DISABLED};
	c[1] = (UiControl){SH_REMOTE, UI_BUTTON, rect_make(16, 172, 140, 24), "Remote Access..."};
	c[2] = (UiControl){SH_PRINTERS, UI_BUTTON, rect_make(166, 172, 110, 24), "Printers..."};
	return 3;
}

static void sharing_draw(Open *o, Surface *s)
{
	gfx_text(s, 16, 29, "Computer name", C_BLACK, 0);
	field_box(s, o, SH_NAME, rect_make(150, 12, 214, 24), sh.name, admin());
	gfx_text(s, 16, 56, admin() ? "Letters, digits and hyphens, set when you save." :
		 "An administrator can change the name.", C_BLACK, 0);
	gfx_hline(s, 16, 364, 70, C_GRAY3);
	gfx_text(s, 16, 90, "Services", C_BLACK, 1);
	unsigned v = sh.services;
	const char *ssh = !(v & SHARE_REMOTE_INSTALLED) ? "Not installed" : v & SHARE_SSH ? "On" : "Off";
	const char *screen = !(v & SHARE_REMOTE_INSTALLED) ? "Not installed" :
			     !(v & SHARE_SCREEN) ? "Off" : v & SHARE_INPUT ? "On" : "On, view only";
	static const char *const names[] = {"Remote login (SSH)", "Screen sharing", "AppleTalk printers"};
	const char *states[] = {ssh, screen, sh.appletalk};
	for (int i = 0; i < 3; i++) {
		gfx_text(s, 24, 112 + 18*i, names[i], C_BLACK, 0);
		gfx_text(s, 180, 112 + 18*i, gfx_text_tail(states[i], 184, 0), C_BLACK, 0);
	}
	gfx_text(s, 16, 216, "To use another computer's files: Go > Connect to Server.", C_BLACK, 0);
}

static void sharing_hit(Open *o, int id, int value)
{
	(void)value;
	if (id == SH_REMOTE) plat_command(CMD_REMOTE);
	else if (id == SH_PRINTERS) panels_open(PANEL_PRINTERS);
	(void)o;
}

static int sharing_key(Open *o, int id, const struct desk_event *e)
{
	(void)o;
	if (id != SH_NAME || !admin()) return 0;
	/* Only what a host name may hold, so the field never shows more. */
	if (e->ch >= 32 && e->ch < 127 && !((e->ch >= 'a' && e->ch <= 'z') || (e->ch >= 'A' && e->ch <= 'Z') ||
	    (e->ch >= '0' && e->ch <= '9') || e->ch == '-'))
		return e->value != 0;
	return edit_text(sh.name, sizeof sh.name, e, "");
}

static int sharing_save(Open *o)
{
	if (!strcmp(sh.name, sh.name0) || !admin()) return 0;
	if (!panels_hostname_ok(sh.name)) {
		o->note = "Use 1-63 letters, digits and inner hyphens.";
		return -1;
	}
	if (!hooks.set_hostname || hooks.set_hostname(sh.name)) {
		o->note = "Could not set the computer name.";
		return -1;
	}
	memcpy(sh.name0, sh.name, sizeof sh.name);
	return 0;
}

const Custom sharing_panel = {sharing_open, sharing_controls, sharing_draw, sharing_hit, sharing_key, sharing_save, NULL};

/* ----------------------------------------------------------- Printers */
enum {
	PR_PAGE = CUSTOM, PR_LIST, PR_DEFAULT, PR_REMOVE, PR_NBP, PR_NAME, PR_KIND, PR_ADD, PR_ADDRESS,
	PR_FOLDER, PR_OPEN, PR_JOBS, PR_REFRESH, PR_CANCEL
};
enum { PAGE_PRINTERS, PAGE_PDF, PAGE_QUEUE };
static const char *const pr_pages[] = {"Printers", "PDF Printer", "Print Queue"};
static const char *const pr_kinds[] = {"IPP", "Socket", "LPD"};	/* PK_IPP.. */
static struct {
	PrintConf conf, conf0;
	PrintUser user, user0;
	int bad;			/* line of printers.conf that did not parse */
	int page, sel, first, kind, job, job_first, running, njobs;
	char nbp[PC_NBP], name[PC_NAME], address[PC_ADDRESS];
	MpItem jobs[MP_JOBS];
	const char *rows[PC_PRINTERS], *job_rows[MP_JOBS];
} pr;

static int pr_editable(void) { return admin() && !pr.bad; }
static const PrintPrinter *pr_selected(void)
{
	return pr.sel >= 0 && pr.sel < pr.conf.count ? &pr.conf.printers[pr.sel] : NULL;
}
static void pr_load_nbp(void)
{
	const PrintPrinter *p = pr_selected();
	snprintf(pr.nbp, sizeof pr.nbp, "%s", p ? printconf_appletalk(&pr.conf, p->name) : "");
}
/* The AppleTalk field belongs to the selected printer: apply it before
 * the selection changes, a printer goes or the panel saves. */
static int pr_apply_nbp(Open *o)
{
	const PrintPrinter *p = pr_selected();
	if (!p || !pr_editable() || !strcmp(pr.nbp, printconf_appletalk(&pr.conf, p->name))) return 0;
	if (printconf_set_appletalk(&pr.conf, p->name, pr.nbp)) {
		o->note = *pr.nbp && !printconf_nbp_ok(pr.nbp) ? "AppleTalk names: 1-32 characters, not : @ = ~" :
			  "That AppleTalk name is taken, or there are too many.";
		return -1;
	}
	return 0;
}

static void pr_refresh_queue(void)
{
	pr.njobs = 0;
	int fd = hooks.print_connect ? hooks.print_connect() : -1;
	pr.running = fd >= 0;
	if (fd < 0) return;
	int n = printconf_list(fd, pr.jobs, MP_JOBS);
	close(fd);
	if (n < 0) pr.running = 0;
	else pr.njobs = n;
	for (int i = 0; i < pr.njobs; i++) pr.job_rows[i] = pr.jobs[i].name;
	if (pr.job >= pr.njobs) pr.job = pr.njobs - 1;
}

static void printers_open(Open *o)
{
	(void)o;
	memset(&pr, 0, sizeof pr);
	const char *path = hooks.printers_conf ? hooks.printers_conf : PRINTERS_CONF;
	static char text[8192];
	FILE *f = fopen(path, "re");
	if (!f) printconf_defaults(&pr.conf);
	else {
		size_t n = fread(text, 1, sizeof text - 1, f);
		text[n] = 0;
		fclose(f);
		pr.bad = printconf_parse(&pr.conf, text);
		if (!pr.bad && !pr.conf.count) printconf_defaults(&pr.conf);
	}
	pr.conf0 = pr.conf;
	printconf_user_defaults(&pr.user, hooks.home);
	char user[1024];
	int n = hooks.user_file ? hooks.user_file(".macprint", user, sizeof user - 1, 0) : -1;
	if (n > 0) {
		user[n] = 0;
		printconf_user_parse(&pr.user, user);
	}
	pr.user0 = pr.user;
	pr.sel = pr.conf.count ? 0 : -1;
	pr.job = -1;
	pr_load_nbp();
}

static void printer_row(Surface *s, Rect r, int i, int selected)
{
	const PrintPrinter *p = &pr.conf.printers[i];
	uint8_t ink = selected ? (C_SELECT == C_BLACK ? C_WHITE : gfx_select_ink()) : C_BLACK;
	if (!strcmp(p->name, pr.conf.def)) gfx_disc(s, r.x0 + 8, r.y0 + 10, 3, ink);
	gfx_text(s, r.x0 + 18, r.y0 + 14, gfx_text_tail(p->name, 120, 0), ink, 0);
	static const char *const kinds[] = {"PDF", "IPP", "Socket", "LPD"};
	gfx_text(s, r.x0 + 144, r.y0 + 14, kinds[p->kind], ink, 0);
	const char *where = p->kind == PK_PDF ? "Your PDF folder" : p->address;
	gfx_text(s, r.x0 + 200, r.y0 + 14, gfx_text_tail(where, r.x1 - r.x0 - 206, 0), ink, 0);
}
static void job_row(Surface *s, Rect r, int i, int selected)
{
	const MpItem *j = &pr.jobs[i];
	uint8_t ink = selected ? (C_SELECT == C_BLACK ? C_WHITE : gfx_select_ink()) : C_BLACK;
	char pages[16];
	snprintf(pages, sizeof pages, "%u p.", (unsigned)j->pages);
	gfx_text(s, r.x0 + 6, r.y0 + 14, gfx_text_tail(*j->name ? j->name : "Untitled", 150, 0), ink, 0);
	gfx_text(s, r.x0 + 164, r.y0 + 14, gfx_text_tail(*j->printer ? j->printer : "Default", 86, 0), ink, 0);
	gfx_text(s, r.x0 + 256, r.y0 + 14, pages, ink, 0);
	gfx_text(s, r.x0 + 306, r.y0 + 14, printconf_state(j->state), ink, 0);
}

static int printers_controls(Open *o, UiControl *c)
{
	(void)o;
	int n = 0, edit = pr_editable() ? 0 : UI_DISABLED;
	c[n++] = (UiControl){PR_PAGE, UI_POPUP, rect_make(80, 10, 160, 24), .items = pr_pages, .count = 3, .value = pr.page};
	if (pr.page == PAGE_PRINTERS) {
		for (int i = 0; i < pr.conf.count; i++) pr.rows[i] = pr.conf.printers[i].name;
		const PrintPrinter *p = pr_selected();
		c[n++] = (UiControl){PR_LIST, UI_LIST, rect_make(16, 44, 388, 102), .items = pr.rows,
				     .count = pr.conf.count, .value = pr.sel, .first = &pr.first, .row = printer_row};
		c[n++] = (UiControl){PR_DEFAULT, UI_BUTTON, rect_make(16, 154, 110, 24), "Make Default",
				     .flags = edit || !p || !strcmp(p->name, pr.conf.def) ? UI_DISABLED : 0};
		c[n++] = (UiControl){PR_REMOVE, UI_BUTTON, rect_make(134, 154, 80, 24), "Remove",
				     .flags = edit || !p || p->kind == PK_PDF ? UI_DISABLED : 0};
		c[n++] = (UiControl){PR_NBP, UI_FIELD, rect_make(150, 186, 254, 24), .flags = edit || !p ? UI_DISABLED : 0};
		c[n++] = (UiControl){PR_NAME, UI_FIELD, rect_make(62, 228, 120, 24), .flags = edit};
		c[n++] = (UiControl){PR_KIND, UI_POPUP, rect_make(230, 228, 90, 24), .items = pr_kinds, .count = 3,
				     .value = pr.kind, .flags = edit};
		c[n++] = (UiControl){PR_ADD, UI_BUTTON, rect_make(332, 228, 72, 24), "Add", .flags = edit};
		c[n++] = (UiControl){PR_ADDRESS, UI_FIELD, rect_make(80, 260, 324, 24), .flags = edit};
	} else if (pr.page == PAGE_PDF) {
		c[n++] = (UiControl){PR_FOLDER, UI_FIELD, rect_make(16, 64, 388, 24)};
		c[n++] = (UiControl){PR_OPEN, UI_CHECK, rect_make(16, 100, 388, 21),
				     "Show the PDF in the Finder when it is done", pr.user.open_pdf};
	} else {
		c[n++] = (UiControl){PR_JOBS, UI_LIST, rect_make(16, 62, 388, 142), .items = pr.job_rows,
				     .count = pr.njobs, .value = pr.job, .first = &pr.job_first, .row = job_row};
		c[n++] = (UiControl){PR_REFRESH, UI_BUTTON, rect_make(16, 214, 90, 24), "Refresh"};
		c[n++] = (UiControl){PR_CANCEL, UI_BUTTON, rect_make(114, 214, 100, 24), "Cancel Job",
				     .flags = pr.running && pr.job >= 0 && pr.job < pr.njobs &&
					      pr.jobs[pr.job].state <= MP_FAILED ? 0 : UI_DISABLED};
	}
	return n;
}

static void printers_draw(Open *o, Surface *s)
{
	int edit = pr_editable();
	gfx_text(s, 16, 27, "Show", C_BLACK, 0);
	if (pr.page == PAGE_PRINTERS) {
		gfx_text(s, 16, 203, "AppleTalk name", C_BLACK, 0);
		field_box(s, o, PR_NBP, rect_make(150, 186, 254, 24), pr.nbp, edit && pr_selected());
		gfx_hline(s, 16, 404, 218, C_GRAY3);
		gfx_text(s, 16, 245, "Name", C_BLACK, 0);
		field_box(s, o, PR_NAME, rect_make(62, 228, 120, 24), pr.name, edit);
		gfx_text(s, 192, 245, "Kind", C_BLACK, 0);
		gfx_text(s, 16, 277, "Address", C_BLACK, 0);
		field_box(s, o, PR_ADDRESS, rect_make(80, 260, 324, 24), pr.address, edit);
		if (!o->note) {
			char line[64];
			if (pr.bad) snprintf(line, sizeof line, "printers.conf line %d is not valid.", pr.bad);
			const char *text = pr.bad ? line : !admin() ? "Only an administrator can change printers." :
				pr.kind == PK_SOCKET - 1 ? "Address: host:9100" :
				pr.kind == PK_LPD - 1 ? "Address: lpd://host/queue" : "Address: ipp://host/ipp/print";
			gfx_text(s, 16, 304, text, C_BLACK, 0);
		}
	} else if (pr.page == PAGE_PDF) {
		gfx_text(s, 16, 56, "Save PDFs in this folder", C_BLACK, 1);
		field_box(s, o, PR_FOLDER, rect_make(16, 64, 388, 24), pr.user.folder, 1);
		gfx_text(s, 16, 150, "In Mac OS, choose PDF Printer in the Chooser.", C_BLACK, 0);
		gfx_text(s, 16, 168, "Each document you print becomes a PDF here.", C_BLACK, 0);
	} else {
		gfx_text(s, 22, 56, "Document", C_BLACK, 1);
		gfx_text(s, 182, 56, "Printer", C_BLACK, 1);
		gfx_text(s, 274, 56, "Pages", C_BLACK, 1);
		gfx_text(s, 324, 56, "Status", C_BLACK, 1);
		char line[48];
		snprintf(line, sizeof line, pr.njobs == 1 ? "1 job" : "%d jobs", pr.njobs);
		if (!o->note) gfx_text(s, 16, 262, pr.running ? (pr.njobs ? line : "No jobs") : "Print service not running", C_BLACK, 0);
	}
}

static void printers_hit(Open *o, int id, int value)
{
	PrintPrinter *p = (PrintPrinter *)pr_selected();
	switch (id) {
	case PR_PAGE:
		if (pr_apply_nbp(o)) return;
		pr.page = value;
		o->ui.focus = PR_PAGE;
		if (pr.page == PAGE_QUEUE) pr_refresh_queue();
		break;
	case PR_LIST:
		if (pr_apply_nbp(o)) return;
		pr.sel = value;
		pr_load_nbp();
		break;
	case PR_DEFAULT:
		if (p) strcpy(pr.conf.def, p->name);
		break;
	case PR_REMOVE:
		if (!p) break;
		printconf_remove(&pr.conf, p->name);
		if (pr.sel >= pr.conf.count) pr.sel = pr.conf.count - 1;
		pr_load_nbp();
		break;
	case PR_KIND:
		pr.kind = value;
		break;
	case PR_ADD:
		if (pr_apply_nbp(o)) return;
		if (!printconf_name_ok(pr.name)) o->note = "Name: 1-31 characters, no quotes or #.";
		else if (!printconf_address_ok(pr.kind + PK_IPP, pr.address)) o->note = "Check the address.";
		else if (printconf_find(&pr.conf, pr.name) < 0 && pr.conf.count == PC_PRINTERS)
			o->note = "There are too many printers.";
		else if (printconf_add(&pr.conf, pr.name, pr.kind + PK_IPP, pr.address)) o->note = "That name is taken.";
		else {
			pr.sel = printconf_find(&pr.conf, pr.name);
			pr.name[0] = pr.address[0] = 0;
			pr_load_nbp();
		}
		break;
	case PR_OPEN:
		pr.user.open_pdf = value;
		break;
	case PR_JOBS:
		pr.job = value;
		break;
	case PR_REFRESH:
		pr_refresh_queue();
		break;
	case PR_CANCEL: {
		if (pr.job < 0 || pr.job >= pr.njobs) break;
		int fd = hooks.print_connect ? hooks.print_connect() : -1;
		if (fd < 0 || printconf_cancel(fd, pr.jobs[pr.job].id)) o->note = "Could not cancel the job.";
		if (fd >= 0) close(fd);
		pr_refresh_queue();
		break;
	}
	}
}

static int printers_key(Open *o, int id, const struct desk_event *e)
{
	(void)o;
	if (id == PR_FOLDER) return edit_text(pr.user.folder, sizeof pr.user.folder, e, "");
	if (!pr_editable()) return 0;
	if (id == PR_NBP && pr_selected()) return edit_text(pr.nbp, sizeof pr.nbp, e, "\"\\#:@=~");
	if (id == PR_NAME) return edit_text(pr.name, sizeof pr.name, e, "\"\\#");
	if (id == PR_ADDRESS) return edit_text(pr.address, sizeof pr.address, e, " \"\\#");
	return 0;
}

static int printers_save(Open *o)
{
	if (pr_apply_nbp(o)) return -1;
	if (memcmp(&pr.user, &pr.user0, sizeof pr.user)) {
		if (!printconf_folder_ok(pr.user.folder)) {
			o->note = "The PDF folder must be a full path (/...).";
			pr.page = PAGE_PDF;
			return -1;
		}
		char text[1024];
		if (strcmp(pr.user.folder, pr.user0.folder) && hooks.user_mkdir) hooks.user_mkdir(pr.user.folder);
		if (printconf_user_format(&pr.user, text, sizeof text) < 0 || !hooks.user_file ||
		    hooks.user_file(".macprint", text, strlen(text), 1)) {
			o->note = "Could not save your PDF settings.";
			return -1;
		}
		pr.user0 = pr.user;
	}
	if (pr_editable() && memcmp(&pr.conf, &pr.conf0, sizeof pr.conf)) {
		static char text[8192];
		if (printconf_format(&pr.conf, text, sizeof text) < 0 || !hooks.write_printers ||
		    hooks.write_printers(text)) {
			o->note = "Could not save the printers.";
			return -1;
		}
		pr.conf0 = pr.conf;
	}
	return 0;
}

const Custom printers_panel = {printers_open, printers_controls, printers_draw, printers_hit, printers_key,
			       printers_save, NULL};

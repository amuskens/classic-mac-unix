/* Included by finder.c. Only Finder owns the per-user associations.
 * The menu stores catalog names. Resolve them again at launch, since
 * an alias may point at removable media or a removed installation. */
struct OpenWith {
	FindType type;
	UiState ui;
	int count, capacity, choice, original;
	char automatic[96];
	const char *doc;	/* the document's name and Mac type, for native handlers */
	char doc_type[4];
	const char **labels;
	char **ids;
};

static void free_open_with(View *v)
{
	OpenWith *o = v->open_with;
	if (!o) return;
	for (int k = 0; k < o->count; k++) {
		if (k) free((char *)o->labels[k]);
		free(o->ids[k]);
	}
	free(o->labels);
	free(o->ids);
	free(o);
	v->open_with = NULL;
}

static int document_type(const char *p, const Item *i, FindType *type)
{
	if (!S_ISREG(i->st.st_mode) || application(p, &i->mac) || i->badge ||
	    below(p, MAC_PANELS) || below(p, trash)) return 0;
	const char *ext = strrchr(base(p), '.');
	static const char *const special[] = {".hqx", ".bin", ".sit", ".sitx", ".zip",
	                                     ".img", ".iso", ".toast", ".dsk", ".sea"};
	for (unsigned j = 0; ext && j < sizeof special/sizeof *special; j++)
		if (!strcasecmp(ext, special[j])) return 0;
	return find_type(type, base(p), i->mac.type);
}

static int profile_ok(const char *p, const struct stat *st)
{
	return S_ISREG(st->st_mode) && !st->st_uid && !(st->st_mode & 022) &&
	       below(p, PROFILES) && route_app_ok(p + sizeof PROFILES);
}

static int document_profile(const char *path, const struct stat *st, char *creator)
{
	if (!profile_ok(path, st)) return 0;
	FILE *fp = fopen(path, "r");
	if (!fp) return 0;
	int startup = 0;
	char line[128];
	while (fgets(line, sizeof line, fp)) {
		if (!strncmp(line, "#@creator ", 10) && strlen(line+10) >= 4) memcpy(creator, line+10, 4);
		if (!strncmp(line, "startupapp ", 11)) startup = 1;
	}
	fclose(fp);
	return startup;
}

/* Resolve only actual Mac programs and installation launchers. Never
 * interpret document bytes or the preference value as a Linux program. */
static int handler_path(const char *id, char *path, MacInfo *m)
{
	int profile = !strncmp(id, "profile/", 8);
	struct stat st;
	if (!strncmp(id, "native/", 7)) {
		AppEntry a;
		return !appreg_get(id + 7, &a) && a.nopen && !find_join(path, appreg_dir, id + 7);
	}
	if (find_join(path, profile ? PROFILES : APPS, id + (profile ? 8 : 4)) || lstat(path, &st))
		return 0;
	if (!profile && S_ISLNK(st.st_mode)) {
		if (!resolve_app(path, m, NULL) || lstat(path, &st)) return 0;
	} else if (!profile && S_ISREG(st.st_mode)) mac_info(path, &st, m);
	if (below(path, PROFILES)) return document_profile(path, &st, m->creator);
	return S_ISREG(st.st_mode) && (launcher(base(path)) || !memcmp(m->type, "APPL", 4));
}

static int add_handler(OpenWith *o, const char *id, const char *label)
{
	if (o->count >= o->capacity) return -1;
	char *name = strdup(label), *key = strdup(id);
	if (!name || !key) { free(name); free(key); return -1; }
	o->labels[o->count] = name;
	o->ids[o->count++] = key;
	return 0;
}

/* Enumerate the same catalog as Applications. Ordinary opens need no scan.
 * Movies use a name or an APPL signature, never just a document creator. */
static int catalog_handlers(OpenWith *o, const char *saved, char *player)
{
	View apps = {.mode = F_NAME};
	strcpy(apps.path, APPS);
	scan(&apps);
	int best = 0, rc = -1;
	if (o) {
		/* Automatic, Finder's own handlers, every application, and the
		 * saved choice when it is no longer there. */
		o->capacity = 1 + FIND_BUILTIN_HANDLERS + apps.count + 1;
		o->labels = calloc(o->capacity, sizeof *o->labels);
		o->ids = calloc(o->capacity, sizeof *o->ids);
		if (!o->labels || !o->ids || !(o->ids[0] = strdup(""))) goto done;
		o->labels[0] = o->automatic;
		o->count = 1;
		for (int k = 0; k < FIND_BUILTIN_HANDLERS; k++)
			if (add_handler(o, find_builtin_handlers[k][0], find_builtin_handlers[k][1])) goto done;
	}
	for (int j = 0; j < apps.count; j++) {
		Item *a = apps.items + j;
		if (a->shortcut && below(a->shortcut, appreg_dir)) {
			/* A native application lists only the documents it declares. */
			AppEntry n;
			char id[APPREG_NAME + 8];
			if (!o || appreg_get(a->name, &n) || !appreg_opens(&n, o->doc, o->doc_type)) continue;
			snprintf(id, sizeof id, "native/%s", n.name);
			if (add_handler(o, id, n.name)) goto done;
			continue;
		}
		int profile = !!a->shortcut;
		if (profile && !document_profile(a->shortcut, &a->st, a->mac.creator)) continue;
		char id[264], title[256];
		snprintf(id, sizeof id, "%s/%s", profile ? "profile" : "app", a->name);
		const char *label = display_name(a, title);
		if (!profile && memcmp(a->mac.type, "APPL", 4) && !(S_ISREG(a->st.st_mode) && launcher(a->name))) {
			if (!S_ISLNK(a->st.st_mode)) continue;
			char target[FIND_PATH];
			if (!handler_path(id, target, &a->mac)) continue;
			if (launcher(base(target))) label = base(target);
			snprintf(title, sizeof title, "%.255s", label);
			if (launcher(title)) title[strlen(title)-7] = 0;
			label = title;
		}
		int rank = find_movie_player(label, a->mac.creator);
		if (rank > best) { strcpy(player, id); best = rank; }
		if (o && add_handler(o, id, label)) goto done;
	}
	if (o && *saved) {
		for (int k = 1; k < o->count; k++)
			if (!strcmp(saved, o->ids[k])) o->choice = k;
		if (!o->choice) {
			char missing[96];
			snprintf(missing, sizeof missing, "%.72s (unavailable)", base(saved));
			o->choice = o->count;
			if (add_handler(o, saved, missing)) goto done;
		}
		o->original = o->choice;
	}
	rc = 0;
done:
	free_items(apps.items, apps.count);
	return rc;
}

/* Automatic's registered application for a document (appreg.h): the
 * first by name that declares it, as "native/NAME" in id. */
static int native_default(const char *name, const char type[4], char id[264])
{
	char apps[APPREG_MAX][APPREG_NAME];
	int n = appreg_list(apps, APPREG_MAX, 0);
	for (int k = 0; k < n; k++) {
		AppEntry a;
		if (!appreg_get(apps[k], &a) && appreg_opens(&a, name, type)) {
			snprintf(id, 264, "native/%s", a.name);
			return 1;
		}
	}
	return 0;
}

static int simple_text(const FindType *type, const char *path)
{
	return type->kind == FIND_TEXT && below(path, share);
}

static void prepare_open_with(View *v, const char *p, const Item *i)
{
	FindType type;
	if (!document_type(p, i, &type)) return;
	OpenWith *o = v->open_with = calloc(1, sizeof *o);
	if (!o) return;
	o->type = type;
	o->doc = base(p);
	memcpy(o->doc_type, i->mac.type, 4);
	char saved[264], player[264] = "";
	int bad = find_handler_read(home, &type, saved);
	if (catalog_handlers(o, saved, player)) { free_open_with(v); return; }
	o->doc = NULL;	/* (p is the caller's) */
	const char *def = "Text Viewer";
	if (type.kind == FIND_MOVIE) {
		def = "MoviePlayer missing";
		for (int k = 1 + FIND_BUILTIN_HANDLERS; *player && k < o->count; k++)
			if (!strcmp(o->ids[k], player)) def = o->labels[k];
	}
	else if (type.kind == FIND_HTML) def = "Expedition";
	else if (simple_text(&type, p)) def = "SimpleText";
	else if (preview_file_kind(p, i->mac.type)) def = "Preview";
	else if (native_default(base(p), i->mac.type, player)) def = player + 7;
	else if (i->st.st_size > 1024*1024 || (!i->st.st_size && (i->mac.size || below(p, share))))
		def = "Get Info";
	snprintf(o->automatic, sizeof o->automatic, "Automatic (%.70s)", def);
	if (bad) o->original = -1; /* Saving Automatic can repair invalid preferences. */
}

static Rect open_panel(Surface *s)
{
	return rect_make((s->w-360)/2, (s->h-154)/2, 360, 154);
}

static void open_controls(OpenWith *o, Rect r, UiControl c[3])
{
	int x = r.x0, y = r.y0;
	c[0] = (UiControl){.id=1, .kind=UI_POPUP, .r=rect_make(x+96,y+85,242,22),
	                   .value=o->choice, .items=o->labels, .count=o->count};
	c[1] = (UiControl){.id=2, .kind=UI_BUTTON, .r=rect_make(x+173,y+118,74,22), .label="Cancel"};
	c[2] = (UiControl){.id=3, .kind=UI_BUTTON, .r=rect_make(x+264,y+118,74,22),
	                   .label=o->choice == o->original ? "OK" : "Save", .flags=UI_DEFAULT};
}

static void draw_open_with(View *v, Surface *s, Rect r)
{
	OpenWith *o = v->open_with;
	UiControl c[3];
	open_controls(o, r, c);
	gfx_text(s, r.x0+15, r.y0+100, "Open with", C_BLACK, 0);
	char label[72], short_label[256];
	snprintf(label, sizeof label, "All %s files", o->type.label);
	fit(short_label, label, 148);
	gfx_text(s, r.x0+15, r.y0+133, short_label, C_BLACK, 0);
	ui_draw(s, &o->ui, c, 3);
}

static void open_event(View *v, const struct desk_event *e)
{
	OpenWith *o = v->open_with;
	Surface *s = &v->win->s;
	UiControl c[3];
	open_controls(o, open_panel(s), c);
	int id = ui_event(&o->ui, c, 3, rect_make(0,0,s->w,s->h), e);
	if (id == 1) {
		o->choice = o->ui.value;
		o->ui.focus = 3;
	} else if (id == 2 || id == 3 || (!id && e->kind == DESK_EV_KEY && e->value && e->code == KEY_ESC)) {
		int failed = id == 3 && o->choice != o->original &&
		             find_handler_write(home, &o->type, o->ids[o->choice]);
		free_open_with(v);
		v->dialog = 0;
		if (failed) failure(v);
	}
}

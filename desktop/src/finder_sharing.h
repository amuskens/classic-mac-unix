/* Included by finder.c. The file clipboard and Share window each remember
 * their own selection. Cutting never changes a file until Paste succeeds. */
typedef struct {
	char *path;
	ino_t ino;
	dev_t dev;
	int application;
} FileRef;
typedef struct {
	FileRef *files;
	int count, cut;
} FileSelection;
static FileSelection file_clip;

static void clear_selection(FileSelection *s)
{
	for (int k = 0; k < s->count; k++) free(s->files[k].path);
	free(s->files);
	*s = (FileSelection){0};
}

static int remember_files(View *v, FileSelection *out, int cut)
{
	FileSelection next = {.cut = cut};
	int count = 0;
	for (int k = 0; k < v->count; k++) count += v->items[k].selected;
	if (!count) { message(v, "Select a file or folder first."); return 0; }
	next.files = calloc(count, sizeof(FileRef));
	if (!next.files) { failure(v); return 0; }
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items+k;
		if (!i->selected) continue;
		char path[FIND_PATH];
		if (path_of(v, i, path)) goto fail;
		if (i->shortcut || reserved(path) || below(path, trash) ||
		    (cut && mac_volume(i->st.st_dev))) { errno = EPERM; goto fail; }
		FileRef *f = &next.files[next.count];
		f->path = strdup(path);
		if (!f->path) goto fail;
		f->ino = i->st.st_ino;
		f->dev = i->st.st_dev;
		f->application = S_ISREG(i->st.st_mode) && application(path, &i->mac);
		next.count++;
	}
	clear_selection(out);
	*out = next;
	return 1;
fail:
	failure(v);
	clear_selection(&next);
	return 0;
}

static int transfer_files_how(FileSelection *s, const char *dir, const signed char *how)
{
	if (!s->count) { errno = ENODATA; return -1; }
	struct stat st;
	if (lstat(dir, &st)) return -1;
	if (!S_ISDIR(st.st_mode) || !strcmp(dir, trash) || below(dir, trash)) {
		errno = EPERM;
		return -1;
	}
	int done = 0;
	for (; done < s->count; done++) {
		FileRef *f = s->files + done;
		char dest[FIND_PATH], leaf[300], bin[FIND_PATH];
		if (how && how[done] == HOW_SKIP) continue;
		if (lstat(f->path, &st)) break;
		if (st.st_dev != f->dev || st.st_ino != f->ino) { errno = ESTALE; break; }
		if (!strcmp(dir, APPS) && f->application &&
		    (!below(f->path, APPS) || strchr(f->path + strlen(APPS) + 1, '/'))) {
			if (find_app_alias(APPS, f->path)) break;
			continue;
		}
		snprintf(leaf, sizeof leaf, "%s", base(f->path));
		if (how && how[done] == HOW_KEEP && find_free_name(dir, base(f->path), "copy", leaf)) break;
		if (find_join(dest, dir, leaf)) break;
		if (how && how[done] == HOW_REPLACE) {
			size_t n = strlen(dest);
			if (!strncmp(f->path, dest, n) && f->path[n] == '/') { errno = EINVAL; break; }
			if (trash_for(dest, bin) || find_trash(dest, bin)) break;
			record(FIND_UNDO_TRASH, dest, find_trashed);
		}
		if (find_transfer(f->path, dest, !s->cut)) break;
		record(s->cut ? FIND_UNDO_MOVE : FIND_UNDO_CREATE, f->path, dest);
	}
	int failed = done < s->count, err = errno;
	/* On partial failure retain only the pending moves or shares for retry. */
	if (s != &file_clip || s->cut) {
		for (int k = 0; k < done; k++) free(s->files[k].path);
		s->count -= done;
		if (!s->count) clear_selection(s);
		else memmove(s->files, s->files + done, s->count * sizeof(FileRef));
	}
	/* A copy job's child must never draw into the shared window buffers. */
	if (done && job_pipe < 0) refresh();
	errno = err;
	return failed ? -1 : 0;
}
static int transfer_files(FileSelection *s, const char *dir) { return transfer_files_how(s, dir, NULL); }

/* The file clipboard for copy jobs and conflict questions. */
static const char *file_clip_path(int k) { return k < file_clip.count ? file_clip.files[k].path : ""; }
static int file_clip_count(void) { return file_clip.count; }
static void total_clip(long long *bytes, int *items)
{
	for (int k = 0; k < file_clip.count; k++) total(file_clip.files[k].path, bytes, items, 0);
}
static int clip_transfer(const signed char *how, const char *dir) { return transfer_files_how(&file_clip, dir, how); }
static void clip_report(View *v)
{
	if (errno == EXDEV) message(v, "Use Copy and Paste between different volumes.");
	else failure(v);
}
static void clip_run(View *v, const char *dir, signed char *how)
{
	if (!file_clip.cut) {
		long long bytes = 0;
		int items = 0, big = 0;
		for (int k = 0; k < file_clip.count && !big; k++)
			if (!(how && how[k] == HOW_SKIP)) big = measure(file_clip.files[k].path, &bytes, &items, 0);
		if (big) {
			start_job(v, F_PASTE, dir, how, "clipboard", 0, -1, -1);
			return;
		}
	}
	undo_start(file_clip.cut ? "Move" : "Copy");
	if (transfer_files_how(&file_clip, dir, how)) clip_report(v);
	undo_stop();
}
static void clip_resume(View *v)
{
	signed char *how = pend.how;
	char dir[FIND_PATH];
	snprintf(dir, sizeof dir, "%s", pend.dir);
	pend.how = NULL;
	pend.ready = pend.active = pend.clip = 0;
	clip_run(v, dir, how);
	free(how);
}
/* Paste, Paste Into Folder and Move Item Here (Command-Option-V). */
static void paste_clip(View *v, const char *dir, int move)
{
	if (!file_clip.count) {
		message(v, "Cut or copy a file or folder first.");
		return;
	}
	if (pend.active || job.pid) {
		message(v, "Wait for the current copy to finish.");
		return;
	}
	if (move) file_clip.cut = 1;
	signed char *how = calloc(file_clip.count, 1);
	if (!how) { failure(v); return; }
	int asks = 0;
	for (int k = 0; k < file_clip.count; k++) {
		char dst[FIND_PATH];
		struct stat st;
		const char *src = file_clip.files[k].path;
		if (file_clip.files[k].application && !strcmp(dir, APPS)) continue;
		if (find_join(dst, dir, base(src)) || lstat(dst, &st)) continue;
		if (!strcmp(src, dst)) {
			/* Pasting a copy beside its original makes "name copy". */
			if (!file_clip.cut) how[k] = HOW_KEEP;
			continue;
		}
		how[k] = HOW_ASK;
		asks++;
	}
	if (!asks) {
		clip_run(v, dir, how);
		free(how);
		return;
	}
	pend_clear();
	pend.how = how;
	pend.n = file_clip.count;
	pend.active = pend.clip = 1;
	pend.cmd = file_clip.cut ? F_OPEN : F_PASTE;
	pend.v = v;
	snprintf(pend.dir, sizeof pend.dir, "%s", dir);
	conflict_next(v);
}

/* Use names and file types for the menu. Leave the catalog and resource
 * checks to a separate process. Older installations lack the launcher. */
static int boot_candidate(const char *path, Item *i)
{
	if (access("/usr/bin/desk-boot", X_OK)) return 0;
	if (S_ISREG(i->st.st_mode)) {
		const char *ext = strrchr(i->name, '.');
		return ext && (!strcasecmp(ext, ".img") || !strcasecmp(ext, ".dsk") ||
		               !strcasecmp(ext, ".hda") || !strcasecmp(ext, ".hfs") ||
		               !strcasecmp(ext, ".iso") || !strcasecmp(ext, ".toast"));
	}
	if (!S_ISDIR(i->st.st_mode)) return 0;
	if (below(path, "/Volumes/SCSI") && i->st.st_ino == 2) return 1;
	char file[FIND_PATH];
	struct stat st;
	return !find_join(file, path, "System") && !lstat(file, &st) && S_ISREG(st.st_mode) &&
	       !find_join(file, path, "Finder") && !lstat(file, &st) && S_ISREG(st.st_mode);
}

static void finder_context(View *v, struct desk_event e, int hit_index)
{
	unsigned flags = (e.code == 1 || (e.mods & DESK_MOD_CTRL) ? FC_NOW : 0) | context_extra;
	int bin = is_bin(v->path) || below(v->path, trash);
	if (bin) flags |= FC_TRASH;
	if (v != views) flags |= FC_VIEW;
	if (!bin && !v->volume) flags |= FC_EDIT;
	if (file_clip.count && (flags & FC_EDIT)) flags |= FC_PASTE;
	if (hit_index >= 0) {
		int count = 0;
		flags |= FC_ITEM | FC_FILES;
		for (int k = 0; k < v->count; k++) {
			Item *i = v->items+k;
			if (!i->selected) continue;
			count++;
			char path[FIND_PATH];
			if (bin || i->shortcut || path_of(v, i, path) || reserved(path))
				flags &= ~(FC_EDIT | FC_FILES);
			if (mac_volume(i->st.st_dev)) flags &= ~FC_EDIT;
		}
		Item *i = v->items+hit_index;
		if (count == 1) {
			flags |= FC_SINGLE;
			if (!bin && S_ISDIR(i->st.st_mode) && i->shortcut != trash && (!i->shortcut || strcmp(i->shortcut, volume))) {
				flags |= FC_FOLDER;
				if (file_clip.count) flags |= FC_PASTE;
			}
			char path[FIND_PATH];
			if (!bin && !path_of(v, i, path)) {
				char where[FIND_PATH];
				if (routable(v, i, where)) flags |= FC_ROUTE;
				if (S_ISREG(i->st.st_mode) && application(path, &i->mac)) flags |= FC_APP;
				else if (boot_candidate(path, i)) flags |= FC_BOOT;
			}
		}
	}
	struct desk_context m = {{DESK_CONTEXT, sizeof m, v->win->id}, e.time_ms, flags};
	send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
}

static struct {
	View view;
	FileSelection selection;
	char volumes[33][SHARE_MAX+1], status[128];
	int count, first, row;
} sharing;

static void sharing_list(void)
{
	sharing.count = 1;
	DIR *dir = opendir(NETWORK_DIR);
	if (!dir) return;
	struct dirent *e;
	while (sharing.count < 33 && (e = readdir(dir))) {
		char path[FIND_PATH];
		struct statvfs fs;
		if (*e->d_name == '.' || strlen(e->d_name) > SHARE_MAX ||
		    find_join(path, NETWORK_DIR, e->d_name) || statvfs(path, &fs) ||
		    (fs.f_flag & ST_RDONLY) || access(path, W_OK)) continue;
		strcpy(sharing.volumes[sharing.count++], e->d_name);
	}
	closedir(dir);
}

static void sharing_draw(void)
{
	DeskWin *w = sharing.view.win;
	Surface *s = &w->s;
	char text[256];
	gfx_fill(s, s->clip, C_WHITE);
	if (sharing.selection.count == 1)
		fit(text, base(sharing.selection.files[0].path), NW-40);
	else snprintf(text, sizeof text, "%d selected items", sharing.selection.count);
	gfx_text(s, 15, 21, "Share a copy of", C_BLACK, 1);
	gfx_text(s, 15, 40, text, C_BLACK, 0);
	box(s, 14, 53, NW-28, 94, C_WHITE);
	for (int k = sharing.first; k < sharing.count && k < sharing.first+5; k++) {
		int y = 55 + 18*(k-sharing.first), on = k == sharing.row;
		if (on) gfx_fill(s, rect_make(16, y, NW-32, 18), C_BLACK);
		fit(text, k ? sharing.volumes[k] : "Mac Share", 230);
		gfx_text(s, 22, y+13, text, on ? C_WHITE : C_BLACK, 0);
		gfx_text(s, 267, y+13, k ? "Network volume" : "MacBox Unix volume", on ? C_WHITE : C_BLACK, 0);
	}
	gfx_text(s, 15, 164, "Choose Mac Share or a writable connected volume.", C_BLACK, 0);
	fit(text, *sharing.status ? sharing.status : "The originals stay in place. Existing files are kept.", NW-30);
	gfx_text(s, 15, 181, text, C_BLACK, 0);
	net_button(s, 14, 155, "Connect to Server...", 1, 0);
	net_button(s, 237, 80, "Cancel", 1, 0);
	net_button(s, 331, 84, "Share", 1, 1);
	desk_damage(w, s->clip);
}

static void sharing_show(View *v)
{
	if (!remember_files(v, &sharing.selection, 0)) return;
	if (sharing.view.win) request(&sharing.view, DESK_SELECT);
	else sharing.view.win = desk_window(&conn, NW, NH, (conn.screen_w-NW)/2,
	                                   (conn.screen_h-NH)/2, "Sharing", 0);
	if (!sharing.view.win) { clear_selection(&sharing.selection); failure(v); return; }
	sharing.first = sharing.row = 0;
	*sharing.status = 0;
	sharing_list();
	sharing_draw();
}

static void sharing_event(struct desk_event e)
{
	int key = e.kind == DESK_EV_KEY && e.value;
	int click = e.kind == DESK_EV_MOUSE_DOWN;
	int button = click && e.y >= 198 && e.y < 222;
	if (e.kind == DESK_EV_ACTIVATE) {
		char selected_name[SHARE_MAX+1];
		strcpy(selected_name, sharing.volumes[sharing.row]);
		sharing_list();
		sharing.row = 0;
		for (int i = 1; i < sharing.count; i++)
			if (!strcmp(selected_name, sharing.volumes[i])) sharing.row = i;
	} else if (e.kind == DESK_EV_CLOSE || (button && e.x >= 237 && e.x < 317) ||
	           (key && (e.code == KEY_ESC || ((e.mods & DESK_MOD_META) && e.code == KEY_W)))) {
		clear_selection(&sharing.selection);
		close_view(&sharing.view);
		return;
	} else if (button && e.x >= 14 && e.x < 169) {
		network_show(F_CONNECT);
		return;
	} else if ((button && e.x >= 331 && e.x < 415) || (key && e.code == KEY_ENTER)) {
		char path[FIND_PATH];
		int failed = sharing.row && find_join(path, NETWORK_DIR, sharing.volumes[sharing.row]);
		if (!failed && !transfer_files(&sharing.selection, sharing.row ? path : share)) {
			close_view(&sharing.view);
			open_folder(sharing.row ? path : share, 0);
			return;
		}
		snprintf(sharing.status, sizeof sharing.status, "Cannot share: %.90s", strerror(errno));
	} else if (click && e.x >= 16 && e.x < NW-16 && e.y >= 55 && e.y < 145) {
		int row = sharing.first + (e.y-55)/18;
		if (row < sharing.count) sharing.row = row;
	} else if (key && e.code == KEY_UP && sharing.row) sharing.row--;
	else if (key && e.code == KEY_DOWN && sharing.row+1 < sharing.count) sharing.row++;
	else return;
	if (sharing.row < sharing.first) sharing.first = sharing.row;
	if (sharing.row >= sharing.first+5) sharing.first = sharing.row-4;
	sharing_draw();
}

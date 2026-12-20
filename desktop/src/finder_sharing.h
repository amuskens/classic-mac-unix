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

static int transfer_files(FileSelection *s, const char *dir)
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
		char dest[FIND_PATH];
		if (lstat(f->path, &st)) break;
		if (st.st_dev != f->dev || st.st_ino != f->ino) { errno = ESTALE; break; }
		if (!strcmp(dir, APPS) && f->application &&
		    (!below(f->path, APPS) || strchr(f->path + strlen(APPS) + 1, '/'))) {
			if (find_app_alias(APPS, f->path)) break;
			continue;
		}
		if (find_join(dest, dir, base(f->path)) || find_transfer(f->path, dest, !s->cut)) break;
	}
	int failed = done < s->count, err = errno;
	/* On partial failure retain only the pending moves or shares for retry. */
	if (s != &file_clip || s->cut) {
		for (int k = 0; k < done; k++) free(s->files[k].path);
		s->count -= done;
		if (!s->count) clear_selection(s);
		else memmove(s->files, s->files + done, s->count * sizeof(FileRef));
	}
	if (done) refresh();
	errno = err;
	return failed ? -1 : 0;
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
	unsigned flags = e.code == 1 || (e.mods & DESK_MOD_CTRL) ? FC_NOW : 0;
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

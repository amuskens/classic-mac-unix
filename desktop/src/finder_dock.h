/* Included by finder.c. Only Finder reads pin paths and Mac resources.
 * The window manager sees a display name, flattened icon and slot number. */
enum { MAX_PINS = 12 };
static char pins[MAX_PINS][FIND_PATH], pin_file[FIND_PATH];
static int npins, manual;
static struct timespec pins_time;

static int pinned_path(const char *path)
{
	for (int k = 0; k < npins; k++)
		if (!strcmp(pins[k], path)) return 1;
	return 0;
}

static void load_pins(void)
{
	if (find_join(pin_file, home, ".dock-pins")) return;
	int fd = open(pin_file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return;
	FILE *f = fdopen(fd, "r");
	if (!f) { close(fd); return; }
	char path[FIND_PATH + 1];
	while (npins < MAX_PINS && fgets(path, sizeof path, f)) {
		char *end = strchr(path, '\n');
		if (!end) break;
		*end = 0;
		if (path[0] == '/' && find_name_ok(base(path)) && !pinned_path(path))
			strcpy(pins[npins++], path);
	}
	fclose(f);
	manual = npins;
}

/* Write only explicit pins. Applications remains a dynamic source of tiles. */
static int save_pins(int remove_index)
{
	char tmp[FIND_PATH];
	if (find_join(tmp, home, ".dock-pins.XXXXXX")) return -1;
	int fd = mkstemp(tmp);
	if (fd < 0) return -1;
	int ok = 1;
	for (int k = 0; k < manual; k++)
		if (k != remove_index && dprintf(fd, "%s\n", pins[k]) < 0) ok = 0;
	if (!close(fd) && ok && !rename(tmp, pin_file)) return 0;
	int err = errno;
	unlink(tmp);
	errno = err;
	return -1;
}

/* Whether a pin (path, aliases not yet followed) is a Mac application that
 * may run in the Bluebox: a profile or a Mac program, not an installed
 * shortcut (.macapp) on its own disk, as routable() decides in Finder. */
static int pin_routable(const char *path, const MacInfo *mac)
{
	char real[FIND_PATH];
	struct stat st;
	if (!realpath(path, real) || stat(real, &st) || !S_ISREG(st.st_mode)) return 0;
	if (below(real, PROFILES)) return 1;
	if (below(real, appreg_dir)) return 0;
	const char *ext = strrchr(real, '.');
	if (ext && !strcasecmp(ext, ".macapp")) return 0;
	if (!strcmp(real, path)) return !memcmp(mac->type, "APPL", 4);
	MacInfo m = {0};
	mac_info(real, &st, &m);
	int ok = !memcmp(m.type, "APPL", 4);
	free(m.icon);
	return ok;
}

static void send_pin(Item *i, const char *path, int type)
{
	struct desk_dock_item m = {.h = {type, sizeof m, views->win->id}};
	if (path && pin_routable(path, &i->mac)) m.flags |= DESK_PIN_ROUTE;
	char label[256];
	snprintf(m.name, sizeof m.name, "%.47s", display_name(i, label));
	char *suffix = strrchr(m.name, '.');
	if (suffix && suffix != m.name && !strcasecmp(suffix, ".macapp")) *suffix = 0;
	struct MacIcon *ic = stock_icon(i);
	if (ic) {
		memcpy(m.pixels, ic->image, sizeof m.pixels);
		memcpy(m.mask, ic->mask, sizeof m.mask);
	} else {
		Surface s;
		surface_init(&s, m.pixels, 32, 32, 32);
		memset(m.pixels, 254, sizeof m.pixels);
		paint_icon(&s, i, 0, 0, 0);
		for (int k = 0; k < 32*32; k++)
			if (m.pixels[k] != 254) m.mask[k/8] |= 128 >> (k%8);
	}
	send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
}

static void refresh_pins(void)
{
	struct desk_dock_item reset = {.h = {DESK_DOCK_ITEM, sizeof reset, views->win->id}};
	send(conn.fd, &reset, sizeof reset, MSG_NOSIGNAL);
	npins = manual;
	pins_waiting = 0;
	for (int k = 0; k < manual; k++) {
		Item item = {0};
		strcpy(item.name, base(pins[k]));
		if (!lstat(pins[k], &item.st) && S_ISREG(item.st.st_mode)) {
			if (mac_pending(item.st.st_dev)) pins_waiting = 1;
			else {
				mac_index_scsi(pins[k], item.st.st_dev);
				mac_info(pins[k], &item.st, &item.mac);
			}
			item.app = application(pins[k], &item.mac);
		}
		send_pin(&item, pins[k], DESK_DOCK_PIN);
		free(item.mac.icon);
	}
	View menu = {.mode = F_NAME};
	strcpy(menu.path, APPS);
	scan(&menu);
	if (menu.links_waiting) pins_waiting = 1;
	pins_time = menu.modified;
	for (int j = 0; j < menu.count && npins < MAX_PINS; j++) {
		Item *i = menu.items + j;
		char path[FIND_PATH];
		if (path_of(&menu, i, path) || pinned_path(path)) continue;
		if (!S_ISDIR(i->st.st_mode) && !i->app) continue;
		strcpy(pins[npins++], path);
		send_pin(i, path, DESK_DOCK_ITEM);
	}
	free_items(menu.items, menu.count);
}

static void pin_selection(View *v)
{
	int old = manual;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		if (!i->selected) continue;
		char path[FIND_PATH];
		if (path_of(v, i, path)) { failure(v); break; }
		int app = S_ISLNK(i->st.st_mode) ? resolve_app(path, &i->mac, NULL) :
		          S_ISREG(i->st.st_mode) && application(path, &i->mac);
		if (!app || below(path, trash) || strpbrk(path, "\r\n")) {
			message(v, "Drag an application or its alias to the Dock.");
			break;
		}
		if (pinned_path(path)) continue;
		if (manual == MAX_PINS) {
			message(v, "Remove a Dock shortcut before adding another.");
			break;
		}
		if (npins < MAX_PINS) npins++;
		memmove(pins + manual + 1, pins + manual, (npins-manual-1) * sizeof pins[0]);
		strcpy(pins[manual++], path);
	}
	if (manual == old) return;
	if (save_pins(-1)) {
		manual = old;
		failure(v);
	}
	refresh_pins();
}

static void dock_event(View *v, struct desk_event e)
{
	int bin = e.code == DESK_DOCK_TRASH;
	if (!bin && e.code >= npins) return;
	if (e.value == DESK_DOCK_UNPIN) {
		if (e.code >= manual) return;
		if (save_pins(e.code)) { failure(v); return; }
		manual--;
		memmove(pins + e.code, pins + e.code + 1, (manual-e.code) * sizeof pins[0]);
		refresh_pins();
		return;
	}
	if (bin && e.value != DESK_DOCK_CONTEXT) {
		if (open_folder(trash, 0)) failure(v);
		return;
	}
	const char *path = bin ? trash : pins[e.code];
	if (e.value == DESK_DOCK_CONTEXT) {
		char dir[FIND_PATH];
		strcpy(dir, path);
		if (!bin) {
			*strrchr(dir, '/') = 0;
			if (!*dir) strcpy(dir, "/");
			if (!strcmp(dir, PROFILES) || !strcmp(dir, appreg_dir)) strcpy(dir, APPS);
		}
		View *folder;
		if (locate_view(dir, 0, 0, &folder)) { failure(v); return; }
		if (bin) action(folder, F_EMPTY);
		else {
			scan(folder);
			for (int j = 0; j < folder->count; j++) {
				char candidate[FIND_PATH];
				if (!path_of(folder, folder->items+j, candidate) && !strcmp(path, candidate)) {
					select_one(folder, j);
					folder->scroll = j / columns(folder);
					break;
				}
			}
		}
		draw(folder);
		return;
	}
	Item item = {.shortcut = path};
	strcpy(item.name, base(path));
	if (lstat(path, &item.st)) { failure(v); return; }
	mac_info(path, &item.st, &item.mac);
	if (e.code < manual && (!S_ISREG(item.st.st_mode) || !application(path, &item.mac)))
		message(v, "This application is no longer available.");
	else {
		/* Open in Bluebox / Open in Own MacBox from the Dock */
		if (e.value == DESK_DOCK_BLUEBOX || e.value == DESK_DOCK_PRIVATE)
			route_once = e.value == DESK_DOCK_BLUEBOX ? 1 : 2;
		open_item(v, &item);
		route_once = 0;
	}
	free(item.mac.icon);
}

/* A one-shot notification from desk-local. Only reveal a regular launcher
 * inside this user's Applications folder. Never execute the marker. */
static void reveal_installed(void)
{
	char marker[FIND_PATH], entry[257], path[FIND_PATH];
	if (find_join(marker, home, ".macbox/installed")) return;
	int fd = open(marker, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return;
	struct stat st;
	ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) ? read(fd, entry, sizeof entry) : -1;
	close(fd);
	if (n < 2 || n > 256 || entry[n-1] != '\n') return;
	entry[n-1] = 0;
	if (!find_name_ok(entry) || !launcher(entry) || find_join(path, APPS, entry) ||
	    lstat(path, &st) || !S_ISREG(st.st_mode)) return;
	for (View *v = views; v < views+WINDOWS; v++)
		if (v->win && (v->drag >= 0 || v->dialog)) return;
	View *folder;
	if (locate_view(APPS, 0, 0, &folder)) return;
	refresh_pins();
	scan(folder);
	for (int k = 0; k < folder->count; k++) {
		if (strcmp(folder->items[k].name, entry)) continue;
		select_one(folder, k);
		folder->scroll = k / columns(folder);
		draw(folder);
		break;
	}
	unlink(marker);
}

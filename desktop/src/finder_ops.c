/* Finder bookkeeping that needs no window: name order, free names,
 * type-to-select, per-window history and the one-level undo journal.
 * Kept apart from finder.c so the host tests can exercise it. */
#define _GNU_SOURCE
#include "finder.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Case-insensitive, with runs of digits compared by value, as the
 * modern Finder sorts: "Track 2" before "Track 10". */
int find_name_cmp(const char *a, const char *b)
{
	for (;;) {
		unsigned char x = *a, y = *b;
		if (isdigit(x) && isdigit(y)) {
			while (*a == '0' && isdigit((unsigned char)a[1])) a++;
			while (*b == '0' && isdigit((unsigned char)b[1])) b++;
			size_t la = 0, lb = 0;
			while (isdigit((unsigned char)a[la])) la++;
			while (isdigit((unsigned char)b[lb])) lb++;
			if (la != lb) return la < lb ? -1 : 1;
			int c = memcmp(a, b, la);
			if (c) return c < 0 ? -1 : 1;
			a += la;
			b += lb;
			continue;
		}
		x = tolower(x);
		y = tolower(y);
		if (x != y) return x < y ? -1 : 1;
		if (!x) return 0;
		a++;
		b++;
	}
}

/* Put the suffix before a short extension so the type survives:
 * "Report.txt" becomes "Report copy.txt", then "Report copy 2.txt". */
int find_free_name(const char *dir, const char *leaf, const char *suffix, char *out)
{
	const char *dot = strrchr(leaf, '.');
	size_t stem = dot && dot != leaf && strlen(dot) <= 6 && strlen(dot) > 1 ? (size_t)(dot - leaf) : strlen(leaf);
	const char *ext = leaf + stem;
	for (int n = 1; n < 1000; n++) {
		char name[300], path[FIND_PATH];
		char count[16] = "";
		if (n > 1) snprintf(count, sizeof count, " %d", n);
		int len = snprintf(name, sizeof name, "%.*s %s%s%s", (int)(stem > 230 ? 230 : stem), leaf, suffix,
		                   count, ext);
		if (len < 0 || len > 255) {
			errno = ENAMETOOLONG;
			return -1;
		}
		if (find_join(path, dir, name)) return -1;
		struct stat st;
		if (lstat(path, &st)) {
			if (errno != ENOENT) return -1;
			strcpy(out, name);
			return 0;
		}
	}
	errno = EEXIST;
	return -1;
}

/* The first name, in name order, that starts with the typed prefix;
 * otherwise the first that sorts after it, otherwise the last. */
int find_type_select(const char *const *names, int n, const char *prefix)
{
	int best = -1, after = -1;
	size_t len = strlen(prefix);
	for (int k = 0; k < n; k++) {
		if (!strncasecmp(names[k], prefix, len)) {
			if (best < 0 || find_name_cmp(names[k], names[best]) < 0) best = k;
		} else if (find_name_cmp(names[k], prefix) > 0) {
			if (after < 0 || find_name_cmp(names[k], names[after]) < 0) after = k;
		}
	}
	if (best >= 0) return best;
	if (after >= 0) return after;
	int last = -1;
	for (int k = 0; k < n; k++)
		if (last < 0 || find_name_cmp(names[k], names[last]) > 0) last = k;
	return last;
}

/* Tab and Shift-Tab: the neighbour of current in name order, wrapping. */
int find_next_name(const char *const *names, int n, int current, int step)
{
	if (n <= 0) return -1;
	if (current < 0 || current >= n) {
		int pick = 0;
		for (int k = 1; k < n; k++)
			if ((find_name_cmp(names[k], names[pick]) < 0) == (step > 0)) pick = k;
		return pick;
	}
	int pick = -1, wrap = -1;
	for (int k = 0; k < n; k++) {
		if (k == current) continue;
		int c = find_name_cmp(names[k], names[current]);
		if (!c) c = k < current ? -1 : 1;
		if (step > 0) {
			if (c > 0 && (pick < 0 || find_name_cmp(names[k], names[pick]) < 0)) pick = k;
			if (wrap < 0 || find_name_cmp(names[k], names[wrap]) < 0) wrap = k;
		} else {
			if (c < 0 && (pick < 0 || find_name_cmp(names[k], names[pick]) > 0)) pick = k;
			if (wrap < 0 || find_name_cmp(names[k], names[wrap]) > 0) wrap = k;
		}
	}
	return pick >= 0 ? pick : wrap >= 0 ? wrap : current;
}

/* ------------------------------------------------------------ history */

static void drop_oldest(char **list, int *n)
{
	free(list[0]);
	memmove(list, list + 1, (FIND_HISTORY - 1) * sizeof *list);
	(*n)--;
}

static int push(char **list, int *n, const char *path)
{
	char *copy = strdup(path);
	if (!copy) return -1;
	if (*n == FIND_HISTORY) drop_oldest(list, n);
	list[(*n)++] = copy;
	return 0;
}

void find_history_clear(FindHistory *h)
{
	for (int k = 0; k < h->nback; k++) free(h->back[k]);
	for (int k = 0; k < h->nfwd; k++) free(h->fwd[k]);
	h->nback = h->nfwd = 0;
}

/* Leaving current for a new place: remember it and forget the future. */
int find_history_visit(FindHistory *h, const char *current)
{
	for (int k = 0; k < h->nfwd; k++) free(h->fwd[k]);
	h->nfwd = 0;
	if (h->nback && !strcmp(h->back[h->nback - 1], current)) return 0;
	return push(h->back, &h->nback, current);
}

/* Step back (dir < 0) or forward. Copies the destination into out and
 * records current on the other list. 0, or -1 when there is nowhere to go. */
int find_history_step(FindHistory *h, int dir, const char *current, char *out)
{
	char **from = dir < 0 ? h->back : h->fwd, **to = dir < 0 ? h->fwd : h->back;
	int *nfrom = dir < 0 ? &h->nback : &h->nfwd, *nto = dir < 0 ? &h->nfwd : &h->nback;
	if (!*nfrom) return -1;
	char *dest = from[*nfrom - 1];
	if (push(to, nto, current)) return -1;
	(*nfrom)--;
	snprintf(out, FIND_PATH, "%s", dest);
	free(dest);
	return 0;
}

/* --------------------------------------------------------------- undo */

static struct {
	char label[32];
	int n, open;
	FindStep steps[FIND_UNDO_STEPS];
} journal;

void find_undo_clear(void)
{
	for (int k = 0; k < journal.n; k++) {
		free(journal.steps[k].from);
		free(journal.steps[k].to);
	}
	journal.n = 0;
	journal.label[0] = 0;
}

void find_undo_begin(const char *label)
{
	find_undo_clear();
	snprintf(journal.label, sizeof journal.label, "%s", label);
	journal.open = 1;
}

/* A batch that overflows can no longer be undone exactly. Forget it
 * rather than undo only part of what the person did. */
void find_undo_add(int kind, const char *from, const char *to)
{
	if (!journal.open) return;
	if (journal.n == FIND_UNDO_STEPS) {
		find_undo_clear();
		journal.open = 0;
		return;
	}
	FindStep *s = &journal.steps[journal.n];
	s->kind = kind;
	s->from = from ? strdup(from) : NULL;
	s->to = to ? strdup(to) : NULL;
	if ((from && !s->from) || (to && !s->to)) {
		free(s->from);
		free(s->to);
		find_undo_clear();
		journal.open = 0;
		return;
	}
	journal.n++;
}

void find_undo_end(void)
{
	journal.open = 0;
	if (!journal.n) journal.label[0] = 0;
}

const char *find_undo_label(void) { return journal.n ? journal.label : NULL; }
int find_undo_count(void) { return journal.n; }

/* Reverse the batch, newest step first. A step that cannot be reversed
 * stops the undo; the steps after it stay done. Copies and new items go
 * to the Trash (never unlinked), as on macOS. */
int find_undo_run(const char *trash)
{
	int rc = 0, err = 0;
	for (int k = journal.n - 1; k >= 0; k--) {
		FindStep *s = &journal.steps[k];
		int r = 0;
		switch (s->kind) {
		case FIND_UNDO_MOVE:
			r = find_transfer(s->to, s->from, 0);
			break;
		case FIND_UNDO_CREATE:
			r = find_trash(s->to, trash);
			break;
		case FIND_UNDO_TRASH: {
			char bin[FIND_PATH];
			const char *slash = strrchr(s->to, '/');
			if (!slash || slash == s->to) { errno = EINVAL; r = -1; break; }
			snprintf(bin, sizeof bin, "%.*s", (int)(slash - s->to), s->to);
			r = find_restore(s->to, bin);
			break;
		}
		}
		if (r) {
			rc = -1;
			err = errno;
			break;
		}
	}
	find_undo_clear();
	errno = err;
	return rc;
}

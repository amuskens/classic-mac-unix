/*
 * launch_send.c - a launch helper's reports for the Opening dialog
 * (launch_progress.h, deskproto.h desk_launch):
 *
 *   desk launch-progress copy|start|ready|end [DONE TOTAL]
 *   desk launch-progress fail [REASON]
 *
 * The launch is the one in DESK_LAUNCH, which the Finder puts in the
 * launcher's environment. Without it (desk-app typed in Terminal) there is
 * no dialog to tell, and this does nothing and succeeds. Exit status 1:
 * the desktop could not be told, so the caller shows its own note.
 * `desk stage-folder` reports its bytes through launch_copy_progress.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "deskc.h"
#include "finder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static uint32_t launch_token(void)
{
	const char *v = getenv("DESK_LAUNCH");
	char *end;
	unsigned long t = v && *v ? strtoul(v, &end, 10) : 0;
	return t && !*end && t <= 0xffffffffUL ? (uint32_t)t : 0;
}

static DeskConn conn = {.fd = -1};

int launch_send(int stage, uint32_t done, uint32_t total, const char *text)
{
	uint32_t token = launch_token();
	if (!token) return 0;
	if (conn.fd < 0 && desk_connect(&conn, "launch progress")) {
		conn.fd = -1;
		return -1;
	}
	struct desk_launch m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_LAUNCH;
	m.h.len = DESK_LAUNCH_SHORT;
	m.token = token;
	m.stage = stage;
	m.done = done;
	m.total = total;
	if (text) snprintf(m.text, sizeof m.text, "%s", text);
	if (send(conn.fd, &m, DESK_LAUNCH_SHORT, MSG_NOSIGNAL) != DESK_LAUNCH_SHORT)
		return -1;
	if (stage != DESK_LS_FAIL || !text || !*text)
		return 0;
	/* The answer says whether the dialog shows the reason. Skip what the
	 * desktop sends first (its preferences), as box_request does; never
	 * wait long for a desktop that does not answer. */
	struct timeval limit = {2, 0};
	setsockopt(conn.fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
	struct desk_hdr reply;
	for (int skipped = 0; skipped < 64; skipped++) {
		if (recv(conn.fd, &reply, sizeof reply, 0) != sizeof reply)
			return -1;
		if (reply.type == DESK_LAUNCH)
			return reply.win ? 0 : -1;
	}
	return -1;
}

static uint32_t mono_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000u + t.tv_nsec / 1000000;
}

/* find_progress for `desk stage-folder`: at most four reports a second. */
static int copy_progress(long long bytes)
{
	static uint64_t done;
	static uint32_t last;
	done += bytes;
	uint32_t now = mono_ms();
	if (now - last >= 250) {
		last = now;
		uint64_t total = find_stage_bytes;
		/* (sizes in KB past 4 GB: the dialog wants a ratio only) */
		int kb = total > 0xffffffffu || done > 0xffffffffu;
		launch_send(DESK_LS_COPY, kb ? done >> 10 : done, kb ? total >> 10 : total, NULL);
	}
	return 0;
}

void launch_copy_progress(void)
{
	if (launch_token()) find_progress = copy_progress;
}

int launch_progress_main(int argc, char **argv)
{
	static const struct { const char *name; int stage; } stages[] = {
		{"copy", DESK_LS_COPY}, {"start", DESK_LS_START}, {"ready", DESK_LS_READY},
		{"end", DESK_LS_END}, {"fail", DESK_LS_FAIL},
	};
	if (argc < 2) return 2;
	int stage = 0;
	for (unsigned i = 0; i < sizeof stages / sizeof *stages; i++)
		if (!strcmp(argv[1], stages[i].name)) stage = stages[i].stage;
	if (!stage) return 2;
	if (stage == DESK_LS_FAIL && !launch_token())
		return 1;	/* no dialog: the caller says it */
	if (stage == DESK_LS_FAIL)
		return launch_send(stage, 0, 0, argc > 2 ? argv[2] : NULL) ? 1 : 0;
	uint32_t done = argc > 2 ? strtoul(argv[2], NULL, 10) : 0;
	uint32_t total = argc > 3 ? strtoul(argv[3], NULL, 10) : 0;
	return launch_send(stage, done, total, NULL) ? 1 : 0;
}

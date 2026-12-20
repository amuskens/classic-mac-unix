/* macOS host regression using two HFS app bases. The Linux implementation
 * additionally requires a hardware read-only block device matching st_dev.
 * cc -Idesktop/src tools/desktop/test-hfs-volumes.c desktop/src/{finder_hfs,finder_resources,finder_files,gfx}.c -o /tmp/forks
 * /tmp/forks classic.dsk photoshop.dsk
 */
#include "finder_mac.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	assert(argc == 3);
	assert(!mac_index(argv[1], 101));
	const MacFork *text = mac_application("ttxt");
	assert(text && text->size && !mac_application("8BIM"));
	mac_queue(argv[2], 102);
	for (int n = 0; mac_progress(); n++) {
		assert(n < 10000);
		assert(mac_volume(101) && mac_fork(text->id) == text);
		usleep(1000);
	}
	assert(mac_volume(102));
	const MacFork *photo = mac_application("8BIM");
	assert(photo && photo->size);
	for (int i = 0; i < 4; i++) {
		const MacFork *app = i % 2 ? text : photo;
		assert(mac_volume(i % 2 ? 101 : 102));
		assert(mac_fork(app->id) == app);
		struct stat st = {.st_ino = app->id, .st_dev = i % 2 ? 101 : 102, .st_mode = S_IFREG};
		MacInfo m = {0};
		mac_info("test", &st, &m);
		assert(m.size == app->size && m.resources && !memcmp(m.type, "APPL", 4));
		printf("%.4s: %u resource bytes, %d resources, preferred %u, minimum %u\n",
		       m.creator, m.size, m.resources, m.preferred, m.minimum);
		free(m.icon);
	}
	assert(mac_index("/dev/null", 103) && mac_volume(101) && mac_application("ttxt") == text);
}

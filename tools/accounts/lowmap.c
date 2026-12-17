/*
 * lowmap: try to map page 0, as macbox does for Mac RAM. With the kernel's
 * default vm.mmap_min_addr (4096) only a process with CAP_SYS_RAWIO (root)
 * may; macbox does it before it drops privileges (docs/accounts.md).
 * Exit status 0 if page 0 could be mapped, 1 if not.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void)
{
	unsigned long min = 0;
	FILE *f = fopen("/proc/sys/vm/mmap_min_addr", "r");
	if (f) {
		if (fscanf(f, "%lu", &min) != 1) min = 0;
		fclose(f);
	}
	void *p = mmap((void *)0, 4096, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (p == MAP_FAILED) {
		printf("lowmap: uid %u: mmap(0, MAP_FIXED) failed: %s (vm.mmap_min_addr %lu)\n",
		       (unsigned)getuid(), strerror(errno), min);
		return 1;
	}
	printf("lowmap: uid %u: mapped page 0 at %p (vm.mmap_min_addr %lu)\n",
	       (unsigned)getuid(), p, min);
	return 0;
}

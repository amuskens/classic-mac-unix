/*
 * main.c - one static binary for the desktop and its clients (busybox
 * style), so all processes share one copy of the program text in memory:
 *   desk       the server        (also: desk server ...)
 *   deskfinder  file manager      (also: desk finder)
 *   deskclock  clock client      (also: desk clock)
 *   desktext   text window       (also: desk text FILE)
 *   deskpreview  picture viewer  (also: desk preview FILE)
 *   deskweb    Expedition, the web browser (also: desk web [ADDRESS])
 *   deskbench  polling benchmark (also: desk bench MODE SECONDS)
 *   deskindex  file indexer for Finder search (also: desk index)
 *   desk console-font  Monaco 9 from the ROM, black on white, for tty1
 */
#include "boxsettings.h"
#include "netshare.h"
#include "startup_disk.h"
#include "finder_mac.h"
#include "finder.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int snapshots_main(int argc, char **argv);
int desk_term_main(void);
int desk_finder_main(void);
int desk_server_main(int argc, char **argv);
int desk_clock_main(int argc, char **argv);
int desk_text_main(int argc, char **argv);
int desk_alert_main(int argc, char **argv);
int desk_bench_main(int argc, char **argv);
int desk_preview_main(int argc, char **argv);
int desk_web_main(int argc, char **argv);
int console_font_main(int argc, char **argv);
int deskindex_main(int argc, char **argv);
int launch_progress_main(int argc, char **argv);
void launch_copy_progress(void);

int main(int argc, char **argv)
{
	const char *name = strrchr(argv[0], '/');
	name = name ? name + 1 : argv[0];
	if (!strcmp(name, "desk") && argc > 1 && argv[1][0] != '-') {
		name = argv[1];
		argc--;
		argv++;
	}
	if (!strcmp(name, "console-font")) return console_font_main(argc, argv);
	if (!strcmp(name, "snapshots")) return snapshots_main(argc, argv);
	if (!strcmp(name, "startup-disk")) return startup_disk_main(argc, argv);
	if (!strcmp(name, "startup-targets") && argc == 1) return startup_helper();
	if (!strcmp(name, "netmount") && argc == 1) return netmount_main();
	if (!strcmp(name, "stage-app") || !strcmp(name, "stage-folder")) {
		if (argc != 3) return 1;
		if (!strcmp(name, "stage-folder")) launch_copy_progress();
		if (!find_stage(argv[1], argv[2], !strcmp(name, "stage-folder"))) return 0;
		if (errno == EFBIG && !strcmp(name, "stage-folder"))
			fprintf(stderr, "The application and its files exceed the %d MiB staging limit.\n", FIND_STAGE_MIB);
		else if (errno == E2BIG)
			fprintf(stderr, "The application folder has more than %d items.\n", FIND_STAGE_ENTRIES);
		else if (errno == ELOOP)
			fprintf(stderr, "Cannot stage symbolic links or folders deeper than %d levels.\n", FIND_STAGE_DEPTH);
		else
			perror("Could not stage Mac file");
		return 1;
	}
	if (!strcmp(name, "boot-source") || !strcmp(name, "boot-size") || !strcmp(name, "boot-device")) {
		if (argc != 2 || !getuid() || getuid() != geteuid()) return 1;
		enum MacBoot mode = !strcmp(name, "boot-source") ? MAC_BOOT_SOURCE :
		                    !strcmp(name, "boot-size") ? MAC_BOOT_SIZE : MAC_BOOT_DEVICE;
		if (!mac_boot_source(argv[1], mode, stdout)) return 0;
		if (mode != MAC_BOOT_DEVICE)
			fprintf(stderr, "Cannot read a unique classic HFS startup volume. Select a bootable image, "
			                "a read-only HFS volume or its blessed System Folder.\n");
		return 1;
	}
	if (!strcmp(name, "launch-progress")) return launch_progress_main(argc, argv);
	if (!strcmp(name, "install-catalog")) return argc == 2 ? mac_install_catalog(argv[1]) : 1;
	if (!strcmp(name, "install-icons")) return argc == 2 ? mac_install_icons(argv[1]) : 1;
	if (!strcmp(name, "app-size")) return argc == 2 ? mac_app_size(argv[1]) : 1;
	if (!strcmp(name, "box-settings") || !strcmp(name, "box-route")) return box_request(argc, argv);
	if (!strcmp(name, "box-resolve")) return box_resolve(argc, argv);
	if (!strcmp(name, "box-finder")) return box_finder(argc, argv);
	if (!strcmp(name, "box-scanner")) return box_scanner(argc, argv);
	if (!strcmp(name, "deskterm") || !strcmp(name, "terminal"))
		return desk_term_main();
	if (!strcmp(name, "deskfinder") || !strcmp(name, "finder"))
		return desk_finder_main();
	if (!strcmp(name, "deskclock") || !strcmp(name, "clock"))
		return desk_clock_main(argc, argv);
	if (!strcmp(name, "desktext") || !strcmp(name, "text"))
		return desk_text_main(argc, argv);
	if (!strcmp(name, "deskalert"))
		return desk_alert_main(argc, argv);
	if (!strcmp(name, "deskpreview") || !strcmp(name, "preview"))
		return desk_preview_main(argc, argv);
	if (!strcmp(name, "deskweb") || !strcmp(name, "web"))
		return desk_web_main(argc, argv);
	if (!strcmp(name, "deskindex") || !strcmp(name, "index"))
		return deskindex_main(argc, argv);
	if (!strcmp(name, "deskbench") || !strcmp(name, "bench"))
		return desk_bench_main(argc, argv);
	return desk_server_main(argc, argv);
}

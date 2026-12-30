# The native desktop (docs/desktop.md): one static Linux binary, "desk", with
# the clients as symlinks to it (busybox style: one copy of the program text
# in memory however many clients run).
# Built inside the apple-linux-build container (scripts/build-in-container.sh):
#   make -C desktop OBJ=/work/desk-obj OUT=/src/out/rootfs-extra/usr/bin
# Host test of the window manager (no Linux needed):
#   make -C desktop test
DESK_CROSS ?= m68k-linux-gnu-
CPUFLAGS ?= -m68030
OPT      ?= -Os
CC       = $(DESK_CROSS)gcc
OBJ     ?= obj
OUT     ?= .
CFLAGS   = $(CPUFLAGS) $(OPT) -Wall -Wno-sign-compare -fno-delete-null-pointer-checks
LDFLAGS  = $(CPUFLAGS) -static -pthread
SRCS     = main.c prefs.c printconf.c panels.c controls.c snapshots.c netmount.c afp.c boxsettings.c dockprefs.c mission.c terminal.c patterns.c finder.c finder_ops.c finder_types.c finder_files.c finder_resources.c finder_hfs.c findindex.c deskindex.c tcpip.c server.c startup.c clients.c clip.c route.c filedialog.c grants.c appreg.c launch_send.c about_mem.c
SRCS    += alert.c
SRCS    += startup_disk.c startup_device.c startup_media.c consolefont.c screenmode.c
# Preview and the picture decoders it shares with Quick Look (docs/preview.md)
PREVIEW  = preview.c doc.c pdf.c pdf_page.c pic.c pic_png.c pic_jpeg.c pic_formats.c inflate.c lzw.c
SRCS    += $(PREVIEW) preview_app.c
# Expedition, the web browser (docs/expedition.md)
WEB      = web.c web_url.c web_html.c web_css.c web_layout.c web_font.c web_reader.c web_ftp.c
SRCS    += $(WEB) web_fetch.c web_app.c
# Its confinement: Landlock and seccomp (confine.c), and what Expedition
# allows itself (web_confine.c)
SRCS    += confine.c web_confine.c
# The client library, as the SDK ships it (docs/sdk.md). desk links the
# same objects, so an application outside this tree runs the code that the
# built-in clients run.
LIBSRCS  = deskc.c gfx.c controls.c clip.c prefs.c alert.c
LIBOBJS  = $(LIBSRCS:%.c=$(OBJ)/%.o) $(OBJ)/vt.o
# The objects that draw the screen, linked last and in one piece between two
# markers: desk keeps what lies between them in memory (src/pin.h). Keep
# pin_begin.c first and pin_end.c last. gfx.o and deskc.o are also in
# libdesk.a; desk takes them from here, so the archive adds no second copy.
PIN_SRCS = pin_begin.c display.c wm.c gfx.c deskc.c pin_end.c
PINOBJS  = $(PIN_SRCS:%.c=$(OBJ)/%.o)
OBJS     = $(filter-out $(LIBOBJS) $(PINOBJS),$(SRCS:%.c=$(OBJ)/%.o)) $(PINOBJS)
HDRS     = $(wildcard src/*.h)
CLIENTS  = deskterm deskfinder deskclock desktext deskalert deskbench deskindex deskpreview deskweb

all: $(OUT)/desk

# Separate objects AND binaries so switching modes never reuses a stale desk.
.PHONY: portable
portable:
	$(MAKE) all OBJ="$(OBJ)/portable" OUT="$(OBJ)/portable/bin" CFLAGS="$(CFLAGS) -DDESK_FORCE_C"

$(OUT)/desk: $(OBJS) $(OBJ)/libdesk.a
	@mkdir -p $(OUT)
	$(CC) $(LDFLAGS) -o $(OBJ)/desk.debug $(OBJS) $(OBJ)/libdesk.a
	$(DESK_CROSS)strip -o $@ $(OBJ)/desk.debug
	for c in $(CLIENTS); do ln -sf desk $(OUT)/$$c; done

$(OBJ)/libdesk.a: $(LIBOBJS)
	rm -f $@
	$(DESK_CROSS)ar rcs $@ $(LIBOBJS)

# The SDK: headers, the library for this compiler's machine, app.mk and the
# examples. Run once per architecture into the same SDK directory.
SDK     ?= $(OBJ)/sdk
SDKHDRS  = gfx.h deskc.h deskproto.h controls.h prefs.h clip.h alert.h
.PHONY: sdk
sdk: $(OBJ)/libdesk.a
	@mkdir -p $(SDK)/include/desk $(SDK)/lib/$(shell $(CC) -dumpmachine)
	cp $(SDKHDRS:%=src/%) sdk/desk/desk.h ../macbox/sf_layout.h $(SDK)/include/desk/
	sed 's|"../../macbox/sf_layout.h"|"sf_layout.h"|' src/deskproto.h > $(SDK)/include/desk/deskproto.h
	cp $(OBJ)/libdesk.a $(SDK)/lib/$(shell $(CC) -dumpmachine)/
	cp sdk/app.mk $(SDK)/
	rm -rf $(SDK)/examples && cp -R sdk/examples $(SDK)/examples

$(OBJ)/terminal.o $(OBJ)/finder.o $(OBJ)/deskc.o: ../tools/terminal/vt.h
$(OBJ)/vt.o: ../tools/terminal/vt.c ../tools/terminal/vt.h
	@mkdir -p $(OBJ)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ)/tcpip.o: ../macbox/bluescsi_wifi.h
$(OBJ)/%.o: src/%.c $(HDRS)
	@mkdir -p $(OBJ)
	$(CC) $(CFLAGS) -c $< -o $@

src/font_data.h: tools/mkfont.py
	python3 tools/mkfont.py > $@

HOSTCC  ?= cc
$(OBJ)/test_sync_row: src/test_sync_row.c src/sync_row.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ $<
# PowerPC frame buffer fill routing (gfx.h), compiled in on the host
$(OBJ)/test_gfx_memset: src/test_gfx_memset.c src/gfx.h src/sync_row.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -DDESK_TEST_UNCACHED -o $@ $<
# MacBox's lower screen depths (macbox/basilisk/shadow_expand.h)
$(OBJ)/test_shadow_expand: src/test_shadow_expand.c src/sync_row.h ../macbox/basilisk/shadow_expand.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ $<

# Optional Linux user-mode checks. Keep cross tools out of normal host tests.
.PHONY: test-sync-cross
test-sync-cross:
	@mkdir -p $(OBJ)
	m68k-linux-gnu-gcc -m68030 -Os -static src/test_sync_row.c -o $(OBJ)/sync-68k
	m68k-linux-gnu-gcc -m68030 -Os -static -DDESK_FORCE_C src/test_sync_row.c -o $(OBJ)/sync-68k-c
	powerpc-linux-gnu-gcc -Os -static src/test_sync_row.c -o $(OBJ)/sync-ppc
	qemu-m68k $(OBJ)/sync-68k
	qemu-m68k $(OBJ)/sync-68k-c
	powerpc-linux-gnu-gcc -Os -static src/test_gfx_memset.c -o $(OBJ)/gfxmem-ppc
	qemu-ppc $(OBJ)/sync-ppc
	qemu-ppc $(OBJ)/gfxmem-ppc
	m68k-linux-gnu-gcc -m68030 -O2 -static src/test_shadow_expand.c -o $(OBJ)/shadow-68k
	m68k-linux-gnu-gcc -m68030 -O2 -static -DDESK_FORCE_C src/test_shadow_expand.c -o $(OBJ)/shadow-68k-c
	qemu-m68k $(OBJ)/shadow-68k
	qemu-m68k $(OBJ)/shadow-68k-c

test: $(OBJ)/test_printconf $(OBJ)/test_boxsettings $(OBJ)/test_direct $(OBJ)/test_sync_row $(OBJ)/test_gfx_memset $(OBJ)/test_shadow_expand $(OBJ)/test_display $(OBJ)/test_render $(OBJ)/test_race $(OBJ)/test_clip $(OBJ)/test_route $(OBJ)/test_finder $(OBJ)/test_audio $(OBJ)/test_controls $(OBJ)/test_startup $(OBJ)/test_launch_boost $(OBJ)/test_mac_priority $(OBJ)/test_filedialog $(OBJ)/test_grants $(OBJ)/test_findindex $(OBJ)/test_bounds $(OBJ)/test_pic $(OBJ)/test_preview $(OBJ)/test_doc $(OBJ)/test_pdf $(OBJ)/test_alert $(OBJ)/test_quiet_hint $(OBJ)/test_input_hint $(OBJ)/test_pin $(OBJ)/test_web $(OBJ)/test_sdk $(OBJ)/test_confine $(OBJ)/test_first_password $(OBJ)/test_passwd_rule $(OBJ)/test_launch_progress $(OBJ)/test_bluebox_login $(OBJ)/test_scanners $(OBJ)/test_screenmode
	$(OBJ)/test_printconf
	$(OBJ)/test_scanners
	$(OBJ)/test_screenmode $(OBJ)/rom-264.bin $(OBJ)/rom-plain.bin
	$(OBJ)/test_direct
	$(OBJ)/test_sync_row
	$(OBJ)/test_gfx_memset
	$(OBJ)/test_shadow_expand
	$(OBJ)/test_startup
	$(OBJ)/test_controls
	mkdir -p $(OBJ)/shots && $(OBJ)/test_boxsettings $(OBJ)/shots
	$(OBJ)/test_audio
	$(OBJ)/test_display
	mkdir -p $(OBJ)/shots && $(OBJ)/test_render $(OBJ)/shots
	$(OBJ)/test_race
	$(OBJ)/test_clip
	$(OBJ)/test_route
	$(OBJ)/test_finder
	$(OBJ)/test_launch_boost
	$(OBJ)/test_mac_priority
	$(OBJ)/test_quiet_hint
	$(OBJ)/test_input_hint
	$(OBJ)/test_pin
	$(OBJ)/test_filedialog $(OBJ)/shots
	$(OBJ)/test_grants
	$(OBJ)/test_findindex
	$(OBJ)/test_bounds
	$(OBJ)/test_pic tests/pics $(OBJ)/shots
	$(OBJ)/test_preview tests/pics $(OBJ)/shots
	$(OBJ)/test_doc tests/docs $(OBJ)/shots
	$(OBJ)/test_pdf tests/pdfs $(OBJ)/shots
	$(OBJ)/test_alert $(OBJ)/shots
	$(OBJ)/test_web tests/web tests/pics $(OBJ)/shots
	$(OBJ)/test_confine
	$(OBJ)/test_sdk
	$(OBJ)/test_first_password $(OBJ)/shots
	$(OBJ)/test_launch_progress $(OBJ)/shots
	$(OBJ)/test_bluebox_login $(OBJ)/shots
	$(OBJ)/test_passwd_rule
	sh ../tools/accounts/test-no-password.sh
	sh ../tools/accounts/test-nameuser.sh
# The system-call filter Expedition confines itself with, without a kernel
$(OBJ)/test_confine: src/test_confine.c src/confine.c src/web_confine.c src/confine.h src/web_confine.h src/web_local.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_confine.c src/confine.c src/web_confine.c
# The SDK's example, from the headers an application outside the tree sees
SDKTEST  = src/test_sdk.c sdk/examples/hello/hello.c src/controls.c src/gfx.c src/prefs.c
$(OBJ)/test_sdk: $(SDKTEST) sdk/desk/desk.h $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -DHELLO_TEST -Isdk -Isrc -o $@ $(SDKTEST)
# test_web reads a file back by its address through web_fetch.c, which asks
# the confinement what state it is in
WEBTEST  = src/test_web.c $(WEB:%=src/%) src/web_fetch.c src/web_confine.c src/confine.c $(filter-out src/preview.c,$(PREVIEW:%=src/%)) src/gfx.c
$(OBJ)/test_web: $(WEBTEST) $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wno-sign-compare -o $@ $(WEBTEST)
# The decoders' offset and size checks, built with a 32-bit size type: the
# other tests have the host's 64 bits and cannot see what wraps on a Mac.
$(OBJ)/test_bounds: src/test_bounds.c src/bounds.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ src/test_bounds.c
$(OBJ)/test_pdf: src/test_pdf.c $(PREVIEW:%=src/%) src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wno-sign-compare -o $@ src/test_pdf.c $(PREVIEW:%=src/%) src/gfx.c
$(OBJ)/test_doc: src/test_doc.c $(PREVIEW:%=src/%) src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wno-sign-compare -o $@ src/test_doc.c $(PREVIEW:%=src/%) src/gfx.c
$(OBJ)/test_pic: src/test_pic.c $(PREVIEW:%=src/%) src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wno-sign-compare -o $@ src/test_pic.c $(filter-out src/preview.c,$(PREVIEW:%=src/%)) src/gfx.c
$(OBJ)/test_preview: src/test_preview.c $(PREVIEW:%=src/%) src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wno-sign-compare -o $@ src/test_preview.c $(PREVIEW:%=src/%) src/gfx.c
# The same two with the sanitizers: the decoders read untrusted files.
.PHONY: test-preview-asan
test-preview-asan:
	@mkdir -p $(OBJ)/shots
	$(HOSTCC) -g -O1 -fsanitize=address,undefined -Wall -Wextra -o $(OBJ)/test_bounds_asan src/test_bounds.c
	$(OBJ)/test_bounds_asan
	$(HOSTCC) -g -O1 -fsanitize=address,undefined -Wall -Wno-sign-compare -o $(OBJ)/test_pic_asan src/test_pic.c $(filter-out src/preview.c,$(PREVIEW:%=src/%)) src/gfx.c
	$(HOSTCC) -g -O1 -fsanitize=address,undefined -Wall -Wno-sign-compare -o $(OBJ)/test_preview_asan src/test_preview.c $(PREVIEW:%=src/%) src/gfx.c
	$(OBJ)/test_pic_asan tests/pics $(OBJ)/shots
	$(HOSTCC) -g -O1 -fsanitize=address,undefined -Wall -Wno-sign-compare -o $(OBJ)/test_doc_asan src/test_doc.c $(PREVIEW:%=src/%) src/gfx.c
	$(OBJ)/test_preview_asan tests/pics $(OBJ)/shots
	$(HOSTCC) -g -O1 -fsanitize=address,undefined -Wall -Wno-sign-compare -o $(OBJ)/test_pdf_asan src/test_pdf.c $(PREVIEW:%=src/%) src/gfx.c
	$(OBJ)/test_doc_asan tests/docs $(OBJ)/shots
	$(OBJ)/test_pdf_asan tests/pdfs $(OBJ)/shots
	$(HOSTCC) -g -O1 -fsanitize=address,undefined -Wall -Wno-sign-compare -o $(OBJ)/test_web_asan $(WEBTEST)
	$(OBJ)/test_web_asan tests/web tests/pics $(OBJ)/shots
# The decoders' tests as a 32-bit program, with the sanitizers. Optional and
# not part of "make test": it wants Emscripten (emcc) and node on the host,
# which the build container does not have, and the container has nothing
# that runs a 32-bit or an m68k program either. WebAssembly has the Macs'
# 32-bit int, long, size_t and pointers, so a size that wraps there wraps
# here; it is little-endian and aligns as the host does, so it is not a
# test of the m68k build.
EMCC    ?= emcc
NODE    ?= node
W32      = $(OBJ)/w32
W32FLAGS = -g -O1 -fsanitize=address,undefined -DDESK_TEST32 -Wall -Wno-sign-compare \
	-sNODERAWFS=1 -sEXIT_RUNTIME=1 -sSTACK_SIZE=1MB \
	-sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=512MB -sMAXIMUM_MEMORY=4GB
.PHONY: test32
test32:
	@mkdir -p $(W32)/shots
	$(EMCC) $(W32FLAGS) -o $(W32)/test_bounds.js src/test_bounds.c
	$(NODE) $(W32)/test_bounds.js
	$(EMCC) $(W32FLAGS) -o $(W32)/test_pic.js src/test_pic.c $(filter-out src/preview.c,$(PREVIEW:%=src/%)) src/gfx.c
	$(NODE) $(W32)/test_pic.js tests/pics $(W32)/shots
	$(EMCC) $(W32FLAGS) -o $(W32)/test_doc.js src/test_doc.c $(PREVIEW:%=src/%) src/gfx.c
	$(NODE) $(W32)/test_doc.js tests/docs $(W32)/shots
	$(EMCC) $(W32FLAGS) -o $(W32)/test_pdf.js src/test_pdf.c $(PREVIEW:%=src/%) src/gfx.c
	$(NODE) $(W32)/test_pdf.js tests/pdfs $(W32)/shots
# The screen depth's ROM modes and slot PRAM byte, on synthetic ROMs
$(OBJ)/test_screenmode: src/test_screenmode.c src/screenmode.c src/screenmode.h $(OBJ)/rom-264.bin $(OBJ)/rom-plain.bin
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_screenmode.c src/screenmode.c
$(OBJ)/rom-264.bin: ../tools/cards/mkdeclrom.py
	@mkdir -p $(OBJ)
	python3 ../tools/cards/mkdeclrom.py $@ --drhw 13b --board "ColorBoard 264 (synthetic)" --boardid 26 \
	    --pram 0000830000 --modes 1:1024,2:1024,4:1024,8:1024,32:4096 --driver-hex 207c00ff700010bc0000
$(OBJ)/rom-plain.bin: ../tools/cards/mkdeclrom.py
	@mkdir -p $(OBJ)
	python3 ../tools/cards/mkdeclrom.py $@
$(OBJ)/test_startup: src/test_startup.c src/startup_media.c src/startup_media.h src/startup_disk.h src/finder_mac.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_startup.c src/startup_media.c
# The first-password step and the passwd front end's rule (docs/accounts.md)
$(OBJ)/test_launch_progress: src/test_launch_progress.c src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_launch_progress.c src/gfx.c
# The Bluebox at login: the rule, the wait and the panel (docs/desktop.md)
$(OBJ)/test_bluebox_login: src/test_bluebox_login.c src/gfx.c src/startup.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_bluebox_login.c src/gfx.c src/startup.c
$(OBJ)/test_first_password: src/test_first_password.c src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_first_password.c src/gfx.c
$(OBJ)/test_passwd_rule: ../tools/accounts/test_passwd_rule.c ../tools/accounts/passwd_rule.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ ../tools/accounts/test_passwd_rule.c
$(OBJ)/test_alert: src/test_alert.c src/alert.c src/controls.c src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_alert.c src/alert.c src/controls.c src/gfx.c
$(OBJ)/test_scanners: src/test_scanners.c src/scanners.h ../macbox/basilisk/scsi_pass.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ src/test_scanners.c
$(OBJ)/test_boxsettings: src/test_boxsettings.c src/boxsettings.c src/controls.c src/gfx.c $(HDRS) ../macbox/basilisk/scsi_pass.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wno-sign-compare -DEXT_HELPER='"$(abspath $(OBJ))/fake-macbox-extensions"' \
	    -DEXT_BASE='"/dev/null"' -o $@ src/test_boxsettings.c src/controls.c src/gfx.c
$(OBJ)/test_controls: src/test_controls.c src/controls.c src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_controls.c src/controls.c src/gfx.c
$(OBJ)/test_audio: src/test_audio.c src/controls.c src/gfx.c src/prefs.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_audio.c src/controls.c src/gfx.c src/prefs.c
$(OBJ)/test_display: src/test_display.c src/display.c src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_display.c src/display.c src/gfx.c
$(OBJ)/test_printconf: src/test_printconf.c src/printconf.c src/printconf.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_printconf.c src/printconf.c
$(OBJ)/test_direct: src/test_direct.c ../macbox/basilisk/direct_swap.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_direct.c
$(OBJ)/test_render: src/test_render.c src/dockprefs.c src/mission.c src/panels.c src/prefs.c src/printconf.c src/wm.c src/controls.c src/gfx.c src/startup.c src/about_mem.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_render.c src/dockprefs.c src/mission.c src/panels.c src/prefs.c src/printconf.c src/wm.c src/controls.c src/gfx.c src/startup.c src/about_mem.c
$(OBJ)/test_race: src/test_race.c src/wm.c src/panels.c src/prefs.c src/printconf.c src/controls.c src/gfx.c src/startup.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -pthread -o $@ src/test_race.c src/wm.c src/panels.c src/prefs.c src/printconf.c src/controls.c src/gfx.c src/startup.c
$(OBJ)/test_grants: src/test_grants.c src/grants.c src/grants.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_grants.c src/grants.c

$(OBJ)/test_filedialog: src/test_filedialog.c src/filedialog.c src/wm.c src/panels.c src/prefs.c src/printconf.c src/controls.c src/gfx.c src/startup.c ../macbox/extfs_types.h ../macbox/sf_layout.h $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_filedialog.c src/filedialog.c src/wm.c src/panels.c src/prefs.c src/printconf.c src/controls.c src/gfx.c src/startup.c
# macOS only: the layout of a customised file dialog, read by Swift
test-swift: ../tools/sfprobe/layout.swift ../macbox/sf_layout.h
	@mkdir -p $(OBJ)
	swiftc -import-objc-header ../macbox/sf_layout.h -o $(OBJ)/layout_swift ../tools/sfprobe/layout.swift
	$(OBJ)/layout_swift
$(OBJ)/test_clip: src/test_clip.c src/clip.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_clip.c src/clip.c
$(OBJ)/test_launch_boost: src/test_launch_boost.c src/launch_boost.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_launch_boost.c
$(OBJ)/test_pin: src/test_pin.c src/pin.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_pin.c
$(OBJ)/test_quiet_hint: src/test_quiet_hint.c src/quiet_hint.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_quiet_hint.c
$(OBJ)/test_input_hint: src/test_input_hint.c src/input_hint.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_input_hint.c
$(OBJ)/test_mac_priority: src/test_mac_priority.c src/mac_priority.h src/launch_boost.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_mac_priority.c
$(OBJ)/test_findindex: src/test_findindex.c src/deskindex.c src/findindex.c src/findindex.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_findindex.c src/findindex.c
$(OBJ)/test_route: src/test_route.c src/route.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -o $@ src/test_route.c src/route.c

$(OBJ)/test_finder: src/test_finder.c src/finder_ops.c src/finder_types.c src/appreg.c src/route.c src/finder_files.c src/finder_hfs.c src/finder_resources.c src/gfx.c $(HDRS)
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -pthread -o $@ src/test_finder.c src/finder_ops.c src/finder_types.c src/appreg.c src/route.c src/finder_files.c src/finder_hfs.c src/finder_resources.c src/gfx.c

clean:
	rm -rf $(OBJ) $(OUT)/desk $(CLIENTS:%=$(OUT)/%)

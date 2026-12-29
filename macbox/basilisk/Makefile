# macbox: Basilisk II core + native Linux/m68k front end.
# Built inside the apple-linux-build container (see scripts/build-in-container.sh):
#   make -C macbox/basilisk OBJ=/work/macbox-obj OUT=/src/out/rootfs-extra/usr/bin
CXX      = m68k-linux-gnu-g++
CC       = m68k-linux-gnu-gcc
B        = ../../third_party/basilisk/src
OBJ     ?= obj
OUT     ?= .
CPUFLAGS ?= -m68030
OPT      ?= -O2
CXXFLAGS = $(CPUFLAGS) $(OPT) -g -fno-omit-frame-pointer -fno-strict-aliasing -fno-delete-null-pointer-checks \
           -Wno-narrowing -Wno-write-strings -DDATADIR=\"/etc/macbox\" -DMACBOX \
           -I. -I$(B)/Unix -I$(B)/include -I$(B)/native_cpu -I$(B)
LDFLAGS  = $(CPUFLAGS) -static -pthread
# fast_tp.cpp: new threads put their stacks in the thread-pointer table
LDFLAGS += -Wl,--wrap=pthread_create

COMMON = main rom_patches rsrc_patches emul_op macos_util xpram timer adb serial \
         ether sony disk cdrom scsi video audio extfs user_strings prefs prefs_items slot_rom
UNIX   = sys_unix prefs_unix xpram_unix timer_unix user_strings_unix extfs_unix ether_unix
# clip_dummy is replaced by the shared clipboard in rtb_macbox (Remote Toolbox)
DUMMY  = serial_dummy
LOCAL  = audio_macbox main_macbox video_fbdev net_macbox pty_macbox rtb_macbox print_macbox video_desk crash_macbox pvsr_macbox \
         snapshot_macbox snapshot_format disk_overlay nubus_pt appmac_macbox opendoc_macbox qdprobe_macbox sf_macbox sf_proxy syserr_macbox wm_sync_macbox
# Basilisk's user-mode NAT (qemu 0.9 slirp), for "ether slirp"
SLIRP  = bootp cksum debug if ip_icmp ip_input ip_output mbuf misc sbuf slirp \
         socket tcp_input tcp_output tcp_subr tcp_timer tftp udp
# Only what slirp_config.h leaves alone: it #undefs HAVE_GETHOSTID, _SRANDOM,
# _RANDOM, _SETENV, _INDEX and _BCMP and #defines HAVE_MEMMOVE itself.
SLIRP_DEFS = -DHAVE_STDINT_H -DHAVE_STDLIB_H -DHAVE_STRING_H -DHAVE_INET_ATON \
         -DHAVE_SYS_SELECT_H -DHAVE_SYS_SIGNAL_H -DHAVE_SYS_WAIT_H
SLIRP_H = $(wildcard $(B)/slirp/*.h)

OBJS = $(COMMON:%=$(OBJ)/%.o) $(UNIX:%=$(OBJ)/%.o) $(DUMMY:%=$(OBJ)/%.o) \
       $(LOCAL:%=$(OBJ)/%.o) $(SLIRP:%=$(OBJ)/slirp/%.o) $(OBJ)/asm_support.o $(OBJ)/snapshot_asm.o \
       $(OBJ)/fast_tp_asm.o

# Running as an ordinary user (user_macbox.cpp, docs/accounts.md)
LOCAL += user_macbox
# Sandbox: namespaces, Landlock, seccomp, limits (docs/sandbox.md)
LOCAL += sandbox_macbox
# SCSI Manager passthrough to scanners and the like (docs/scsi-passthrough.md)
LOCAL += scsi_macbox
# Screen depths below the surface's own (docs/desktop.md "Lower screen depths")
LOCAL += video_shadow
# The Mac thread's thread pointer without get_thread_area (fast_tp.h)
LOCAL += fast_tp

all: $(OUT)/macbox

$(OUT)/macbox: $(OBJS)
	@mkdir -p $(OUT)
	$(CXX) $(LDFLAGS) -o $(OBJ)/macbox.debug $(OBJS)
	m68k-linux-gnu-strip -o $@ $(OBJ)/macbox.debug

$(OBJ)/%.o: $(B)/%.cpp config.h macbox_exit.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/%.o: $(B)/Unix/%.cpp config.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/%.o: $(B)/dummy/%.cpp config.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
# ether_unix.cpp includes libslirp.h and ctl.h; nothing else needs slirp/
$(OBJ)/ether_unix.o: CXXFLAGS += -I$(B)/slirp
$(OBJ)/ether_unix.o: $(B)/slirp/libslirp.h $(B)/slirp/ctl.h
# AppleTalk frames to the atmacN tap (docs/appletalk.md)
$(OBJ)/ether_unix.o $(OBJ)/net_macbox.o: atalk_frame.h
$(OBJ)/slirp/%.o: $(B)/slirp/%.c config.h $(SLIRP_H)
	@mkdir -p $(OBJ)/slirp
	$(CC) $(CPUFLAGS) $(OPT) -g -fno-strict-aliasing -I. -I$(B)/slirp $(SLIRP_DEFS) -w -c $< -o $@
$(OBJ)/%.o: %.cpp config.h keymap_adb.h macbox_exit.h font8x16.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/rtb_macbox.o: ../rtb_proto.h ../rtb_charset.h ../../desktop/src/deskproto.h
$(OBJ)/print_macbox.o: ../macprint_client.h ../print_proto.h ../rtb_charset.h
$(OBJ)/asm_support.o: asm_support.S
	@mkdir -p $(OBJ)
	$(CC) $(CPUFLAGS) -c $< -o $@
$(OBJ)/snapshot_asm.o: snapshot_asm.S
	@mkdir -p $(OBJ)
	$(CC) $(CPUFLAGS) -c $< -o $@
$(OBJ)/fast_tp_asm.o: fast_tp_asm.S
	@mkdir -p $(OBJ)
	$(CC) $(CPUFLAGS) -c $< -o $@
$(OBJ)/fast_tp.o $(OBJ)/main_macbox.o: fast_tp.h
# macbox snapshot (docs/snapshots.md): device save/restore code includes these
$(COMMON:%=$(OBJ)/%.o) $(UNIX:%=$(OBJ)/%.o) $(LOCAL:%=$(OBJ)/%.o): snapshot.h snapshot_format.h $(B)/include/video.h

# desktop window mode (docs/desktop.md)
$(OBJ)/audio_macbox.o $(OBJ)/video_desk.o $(OBJ)/main_macbox.o $(OBJ)/appmac_macbox.o $(OBJ)/snapshot_macbox.o: ../../desktop/src/deskproto.h
$(OBJ)/video_shadow.o: video_shadow.h shadow_expand.h ../../desktop/src/sync_row.h
$(OBJ)/video_desk.o $(OBJ)/video_fbdev.o: video_shadow.h
$(OBJ)/video_fbdev.o $(OBJ)/sandbox_macbox.o: fb_map.h

clean:
	rm -rf $(OBJ) $(OUT)/macbox

# Host tests: plain C pieces built with the host's compiler (HOSTCC)
HOSTCC ?= cc
host-test: $(OBJ)/test_host_fpu $(OBJ)/test_fast_tp $(OBJ)/test_desk_busy $(OBJ)/test_buserr_frame $(OBJ)/test_fb_map \
           $(OBJ)/test_scsi_pass
	$(OBJ)/test_host_fpu
	$(OBJ)/test_fast_tp
	$(OBJ)/test_desk_busy
	$(OBJ)/test_buserr_frame
	$(OBJ)/test_fb_map
	$(OBJ)/test_scsi_pass
	sh ../test_crash_cause.sh ../../rootfs/usr/sbin/macbox-crash-cause
	sh ../test_desk_app_end.sh ../../rootfs/usr/bin/desk-app
$(OBJ)/test_fast_tp: test_fast_tp.c fast_tp.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ test_fast_tp.c
$(OBJ)/test_desk_busy: test_desk_busy.c desk_busy.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ test_desk_busy.c
$(OBJ)/test_host_fpu: test_host_fpu.c host_fpu.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ test_host_fpu.c
$(OBJ)/test_buserr_frame: test_buserr_frame.c buserr_frame.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ test_buserr_frame.c
$(OBJ)/test_fb_map: test_fb_map.c fb_map.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ test_fb_map.c
.PHONY: host-test
$(OBJ)/test_scsi_pass: test_scsi_pass.c scsi_pass.h
	@mkdir -p $(OBJ)
	$(HOSTCC) -O2 -Wall -Wextra -o $@ test_scsi_pass.c
$(OBJ)/scsi_macbox.o: scsi_pass.h
$(OBJ)/pvsr_macbox.o: pvsr_sites.h
$(OBJ)/main_macbox.o: background.h irq_mutex.h tick_clock.h wait_pace.h fpe_frame.h buserr_frame.h host_fpu.h desk_busy.h
$(OBJ)/timer.o: tick_clock.h timer_bound.h
$(OBJ)/adb.o $(OBJ)/video_desk.o: $(B)/include/adb.h

$(OBJ)/snapshot_macbox.o: snapshot_page.h
$(OBJ)/snapshot_format.o $(OBJ)/video_fbdev.o: snapshot_screen.h

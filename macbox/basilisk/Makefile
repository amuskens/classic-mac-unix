# macbox: Basilisk II core + native Linux/m68k front end.
# Built inside the apple-linux-build container (see scripts/build-in-container.sh):
#   make -C macbox/basilisk OBJ=/work/macbox-obj OUT=/src/out/rootfs-extra/usr/bin
CXX      = m68k-linux-gnu-g++
CC       = m68k-linux-gnu-gcc
B        = ../../third_party/basilisk/src
OBJ     ?= obj
OUT     ?= .
CPUFLAGS = -m68030
CXXFLAGS = $(CPUFLAGS) -O2 -g -fno-omit-frame-pointer -fno-strict-aliasing -fno-delete-null-pointer-checks \
           -Wno-narrowing -Wno-write-strings -DDATADIR=\"/etc/macbox\" \
           -I. -I$(B)/Unix -I$(B)/include -I$(B)/native_cpu -I$(B)
LDFLAGS  = $(CPUFLAGS) -static -pthread

COMMON = main rom_patches rsrc_patches emul_op macos_util xpram timer adb serial \
         ether sony disk cdrom scsi video audio extfs user_strings prefs prefs_items slot_rom
UNIX   = sys_unix prefs_unix xpram_unix timer_unix user_strings_unix extfs_unix
DUMMY  = audio_dummy ether_dummy scsi_dummy serial_dummy clip_dummy
LOCAL  = main_macbox video_fbdev

OBJS = $(COMMON:%=$(OBJ)/%.o) $(UNIX:%=$(OBJ)/%.o) $(DUMMY:%=$(OBJ)/%.o) \
       $(LOCAL:%=$(OBJ)/%.o) $(OBJ)/asm_support.o

all: $(OUT)/macbox

$(OUT)/macbox: $(OBJS)
	@mkdir -p $(OUT)
	$(CXX) $(LDFLAGS) -o $(OBJ)/macbox.debug $(OBJS)
	m68k-linux-gnu-strip -o $@ $(OBJ)/macbox.debug

$(OBJ)/%.o: $(B)/%.cpp config.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/%.o: $(B)/Unix/%.cpp config.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/%.o: $(B)/dummy/%.cpp config.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/%.o: %.cpp config.h keymap_adb.h
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(OBJ)/asm_support.o: asm_support.S
	@mkdir -p $(OBJ)
	$(CC) $(CPUFLAGS) -c $< -o $@

clean:
	rm -rf $(OBJ) $(OUT)/macbox

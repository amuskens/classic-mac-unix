# macpapd: AppleTalk printers for the Macs (docs/appletalk.md).
# Built by scripts/build-in-container.sh through build.sh (static musl, m68k):
#   make -C appletalk CC=.../musl-gcc OUT=/src/out/rootfs-extra/usr/sbin
# Host tests (any C compiler):
#   make -C appletalk test
CC       ?= cc
OUT      ?= .
CPUFLAGS ?= -m68030
CFLAGS   ?= $(CPUFLAGS) -Os -Wall -Wextra
HOSTCC   ?= cc
OBJ      ?= .

all: $(OUT)/macpapd

$(OUT)/macpapd: macpapd.c at.c at.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -static -o $@ macpapd.c at.c

# Under AddressSanitizer and UBSan where the host compiler has them
test: $(OBJ)/test_at
	$(OBJ)/test_at

$(OBJ)/test_at: test_at.c at.c at.h
	$(HOSTCC) -Wall -Wextra -g -O1 $(SANITIZE) -o $@ test_at.c at.c

SANITIZE ?= -fsanitize=address,undefined -fno-omit-frame-pointer

clean:
	rm -f macpapd test_at

.PHONY: all test clean

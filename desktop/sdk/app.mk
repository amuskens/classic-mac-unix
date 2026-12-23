# app.mk - build a Copland OS desktop application (docs/sdk.md).
#
#   APP  = hello
#   SRCS = hello.c
#   include /path/to/sdk/app.mk
#
# make                     68030 and later (every 68k Mac that runs Copland OS)
# make DESK_ARCH=powerpc   32-bit PowerPC
# The binary is build/$(DESK_ARCH)/$(APP), static, ready to copy to /usr/bin.
DESK_SDK  := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
DESK_ARCH ?= m68k
ifeq ($(DESK_ARCH),powerpc)
DESK_CROSS ?= powerpc-linux-gnu-
CPUFLAGS   ?= -mcpu=powerpc
else
DESK_CROSS ?= m68k-linux-gnu-
CPUFLAGS   ?= -m68030
endif
OPT       ?= -Os
BUILD     ?= build/$(DESK_ARCH)
DESK_CC    = $(DESK_CROSS)gcc
DESK_LIB   = $(DESK_SDK)/lib/$(shell $(DESK_CC) -dumpmachine)/libdesk.a

$(BUILD)/$(APP): $(SRCS) $(DESK_LIB)
	@mkdir -p $(BUILD)
	$(DESK_CC) $(CPUFLAGS) $(OPT) -Wall -I$(DESK_SDK)/include $(CFLAGS) -static -o $@.debug $(SRCS) $(DESK_LIB) $(LDLIBS)
	$(DESK_CROSS)strip -o $@ $@.debug

.PHONY: clean
clean:
	rm -rf build

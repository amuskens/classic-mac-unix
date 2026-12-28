# app.mk - build a Copland OS desktop application (docs/sdk.md).
#
#   APP  = hello
#   SRCS = hello.c
#   include /path/to/sdk/app.mk
#
# make                     68030 and later (every 68k Mac that runs Copland OS)
# make DESK_ARCH=powerpc   32-bit PowerPC
# The binary is build/$(DESK_ARCH)/$(APP), static, ready to copy to /usr/bin.
#
# make install DESTDIR=ROOT   the program, its entry in the registry of
#                             applications and its icon, into a root tree
#   APP_NAME = Hello          its name in the Apple menu and Finder (APP)
#   APP_OPEN = TEXT .md       the documents it opens (none)
#   APP_MENU = no             leave it out of the Apple menu (yes)
#   APP_ICON = hello.r        its icon, ICN# 128, built with Retro68's Rez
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

# Installing (docs/sdk.md, "Installing an application")
APP_NAME ?= $(APP)
APP_OPEN ?=
APP_MENU ?= yes
APP_ICON ?=
BINDIR   ?= /usr/bin
APPREG   ?= /usr/share/desk/apps
REZ      ?= $(shell command -v Rez 2>/dev/null)
ifneq ($(APP_ICON),)
ifneq ($(REZ),)
DESK_ICON = $(BUILD)/$(APP).rsrc
endif
endif

# Rez writes a MacBinary file on any host. The registry wants the bare
# resource fork, which follows the 128-byte header when the data fork is
# empty.
$(BUILD)/$(APP).rsrc: $(APP_ICON)
	@mkdir -p $(BUILD)
	$(REZ) $(REZFLAGS) $< -o $(BUILD)/$(APP).icon.bin
	len=$$(od -An -tu1 -j83 -N8 $(BUILD)/$(APP).icon.bin | \
	  awk 'NF { if ($$1 + $$2 + $$3 + $$4) exit 1; print $$5 * 16777216 + $$6 * 65536 + $$7 * 256 + $$8 }') && \
	tail -c +129 $(BUILD)/$(APP).icon.bin | head -c $$len > $@

.PHONY: install
install: $(BUILD)/$(APP) $(DESK_ICON)
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(APPREG)
	install -m 755 $(BUILD)/$(APP) $(DESTDIR)$(BINDIR)/$(APP)
	{ echo "exec $(BINDIR)/$(APP)"; \
	  if [ -n "$(APP_OPEN)" ]; then echo "open $(APP_OPEN)"; fi; \
	  if [ "$(APP_MENU)" = no ]; then echo "menu no"; fi; } > "$(DESTDIR)$(APPREG)/$(APP_NAME)"
	chmod 644 "$(DESTDIR)$(APPREG)/$(APP_NAME)"
ifneq ($(DESK_ICON),)
	install -d $(DESTDIR)$(APPREG)/.rsrc
	install -m 644 $(DESK_ICON) "$(DESTDIR)$(APPREG)/.rsrc/$(APP_NAME)"
else ifneq ($(APP_ICON),)
	@echo "app.mk: no Rez on the PATH (set REZ): $(APP_NAME) is installed without its icon"
endif

.PHONY: clean
clean:
	rm -rf build

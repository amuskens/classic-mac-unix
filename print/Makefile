# Printing (docs/printing.md): macprintd, the macprint client (a symbolic
# link to the same binary) and the PICT-to-PDF converter, in C++17 without
# exceptions, RTTI or the C++ library (linked with gcc, so a stray use of
# libstdc++ fails the link).
# Built inside the apple-linux-build container (scripts/build-in-container.sh):
#   make -C print OBJ=/work/print-obj OUT=/src/out/rootfs-extra/usr/bin
# Host tests (any Unix; the service tests need Linux):
#   make -C print test
CROSS    ?= m68k-linux-gnu-
CPUFLAGS ?= -m68030
OPT      ?= -Os
OBJ      ?= obj
OUT      ?= $(OBJ)/bin
CXX      = $(CROSS)g++
CC       = $(CROSS)gcc
CXXFLAGS = $(CPUFLAGS) $(OPT) -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
           -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections \
           -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-format-truncation
LDFLAGS  = $(CPUFLAGS) -static -Wl,--gc-sections
CONV     = util deflate pdf pict convert
SRCS     = $(CONV) conf netprint sandbox macprintd macprint main
OBJS     = $(SRCS:%=$(OBJ)/%.o)
HDRS     = $(wildcard src/*.h) macprint_proto.h

all: $(OUT)/macprintd

$(OUT)/macprintd: $(OBJS)
	@mkdir -p $(OUT)
	$(CC) $(LDFLAGS) -o $(OBJ)/macprintd.debug $(OBJS)
	$(CROSS)strip -o $@ $(OBJ)/macprintd.debug
	ln -sf macprintd $(OUT)/macprint

$(OBJ)/%.o: src/%.cpp $(HDRS)
	@mkdir -p $(OBJ)
	$(CXX) $(CXXFLAGS) -c $< -o $@

# ---------------------------------------------------------------- host tests
HOSTCXX  ?= c++
HOSTOBJ  = $(OBJ)/host
SAN      ?= -fsanitize=address,undefined -fno-sanitize-recover=undefined
HOSTFLAGS = -std=c++17 -g -O1 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter \
            -Wno-missing-field-initializers -Wno-unused-function
HOSTCONV = $(CONV:%=src/%.cpp)
UNAME   := $(shell uname -s)

$(HOSTOBJ)/test_pict: tests/test_pict.cpp tests/pictgen.h tests/pdfcheck.h $(HOSTCONV) $(HDRS)
	@mkdir -p $(HOSTOBJ)
	$(HOSTCXX) $(HOSTFLAGS) $(SAN) -o $@ tests/test_pict.cpp $(HOSTCONV)

# The service for the host, without ASan: its converter runs under an
# address-space limit that ASan's shadow memory would not fit.
$(HOSTOBJ)/macprintd: $(SRCS:%=src/%.cpp) $(HDRS)
	@mkdir -p $(HOSTOBJ)
	$(HOSTCXX) $(HOSTFLAGS) -o $@ $(SRCS:%=src/%.cpp)
	ln -sf macprintd $(HOSTOBJ)/macprint

$(HOSTOBJ)/test_daemon: tests/test_daemon.cpp tests/pictgen.h tests/pdfcheck.h src/util.cpp macprint_proto.h
	@mkdir -p $(HOSTOBJ)
	$(HOSTCXX) $(HOSTFLAGS) -o $@ tests/test_daemon.cpp src/util.cpp

.PHONY: all test test-pict test-daemon clean
test: test-pict test-daemon

test-pict: $(HOSTOBJ)/test_pict
	rm -rf $(HOSTOBJ)/pdf && $(HOSTOBJ)/test_pict $(HOSTOBJ)/pdf
	@if command -v python3 >/dev/null; then python3 -I tests/pdfcheck.py $(HOSTOBJ)/pdf; \
	 else echo "python3 not found: zlib cross-check skipped"; fi
	@if command -v qpdf >/dev/null; then \
	   for f in $(HOSTOBJ)/pdf/*.pdf; do qpdf --check "$$f" >/dev/null || { echo "qpdf: $$f"; exit 1; }; done; \
	   echo "qpdf --check: all PDFs good"; \
	 else echo "qpdf not found: qpdf --check skipped"; fi

ifeq ($(UNAME),Linux)
test-daemon: $(HOSTOBJ)/macprintd $(HOSTOBJ)/test_daemon
	$(HOSTOBJ)/test_daemon $(HOSTOBJ)/macprintd
else
test-daemon:
	@echo "test-daemon: macprintd needs Linux (SOCK_SEQPACKET, SO_PEERCRED, setfsuid);"
	@echo "  run: docker run --rm -v \"\$$PWD\":/src -w /src apple-linux-build:latest make -C print test"
endif

clean:
	rm -rf $(OBJ)

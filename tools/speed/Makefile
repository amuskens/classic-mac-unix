# Host tests for the idle-wait, background-pause and Wi-Fi poll rules
# (macbox/basilisk/tick_clock.h, background.h, macbox/bluescsi_poll.h)
# and speedprobe's ATC layout (macbox/speedprobe_atc.h).
# make -C tools/speed test
OBJ ?= ../../out/host-speed-tests

.PHONY: test
test:
	@mkdir -p $(OBJ)
	$(CXX) -std=c++11 -O2 -Wall tick-clock-test.cpp -o $(OBJ)/tick-clock-test
	$(CC) -O2 -Wall wifi-poll-test.c -o $(OBJ)/wifi-poll-test
	$(CC) -O2 -Wall atc-walk-test.c -o $(OBJ)/atc-walk-test
	$(OBJ)/tick-clock-test
	$(OBJ)/wifi-poll-test
	$(OBJ)/atc-walk-test

# Host tests for the idle-wait, background-pause, sound pacing and Wi-Fi
# poll rules (macbox/basilisk/tick_clock.h, background.h, wait_pace.h, audio_pace.h,
# macbox/bluescsi_poll.h), speedprobe's ATC layout (macbox/speedprobe_atc.h)
# the range logic of the kernel's Mac cache push (patches/kernel/0100,
# kflush-test.c), the kernel's virq rule against macbox's SIG_IRQ
# handler (patches/kernel/0150, virq-test.c), the Time Manager's clock bound
# (macbox/basilisk/timer_bound.h), and snow-bench's scored
# window and cycle ledger (ledger-test.py) and step window (window-test.py).
# make -C tools/speed test
OBJ ?= ../../out/host-speed-tests

.PHONY: test
test:
	@mkdir -p $(OBJ)
	$(CXX) -std=c++11 -O2 -Wall tick-clock-test.cpp -o $(OBJ)/tick-clock-test
	$(CXX) -std=c++11 -O2 -Wall -Wextra wait-pace-test.cpp -o $(OBJ)/wait-pace-test
	$(CC) -O2 -Wall wifi-poll-test.c -o $(OBJ)/wifi-poll-test
	$(CXX) -std=c++11 -O2 -Wall audio-pace-test.cpp -o $(OBJ)/audio-pace-test
	$(CC) -O2 -Wall atc-walk-test.c -o $(OBJ)/atc-walk-test
	$(CC) -O2 -Wall kflush-test.c -o $(OBJ)/kflush-test
	$(CC) -O2 -Wall virq-test.c -o $(OBJ)/virq-test
	$(CXX) -std=c++11 -O2 -Wall -Wextra timer-bound-test.cpp -o $(OBJ)/timer-bound-test
	$(OBJ)/tick-clock-test
	$(OBJ)/wait-pace-test
	$(OBJ)/audio-pace-test
	$(OBJ)/wifi-poll-test
	$(OBJ)/atc-walk-test
	$(OBJ)/kflush-test
	$(OBJ)/virq-test
	$(OBJ)/timer-bound-test
	python3 ledger-test.py
	python3 window-test.py

# Host (PC) build of the SNES runner: build/snesrun, snesrun.c on the
# firmware's core (src/snes9x).
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wno-unused-function -Wno-sign-compare
# as the firmware is built (platformio.ini)
CFLAGS += -DENABLE_SPC7110=1
BUILD := build

S9X_DIR := ../../src/snes9x
S9X_SRC := $(wildcard $(S9X_DIR)/*.c)
S9X_OBJ := $(patsubst $(S9X_DIR)/%.c,$(BUILD)/s9x/%.o,$(S9X_SRC))

all: $(BUILD)/snesrun

$(BUILD)/snesrun: $(BUILD)/snesrun.o $(S9X_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lm -lpthread

# snes9x is mostly as pico-snesplus has it; keep its warnings out of ours.
$(BUILD)/s9x/%.o: $(S9X_DIR)/%.c $(wildcard $(S9X_DIR)/*.h) ../../src/snes/snescore.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/%.o: %.c ../../src/snes/snescore.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# The test-ROM suite and the game scenarios (your ROMs in roms/), compared
# with the recorded hashes (make golden).
check: $(BUILD)/snesrun
	tests/suite.sh $(BUILD)/snesrun | tests/check.sh tests/golden.txt
	bench/bench.sh $(BUILD)/snesrun | tests/check.sh bench/golden.txt

# The same drawn on two threads, as the device draws on both cores: every
# hash must stay the same.
check-threaded: $(BUILD)/snesrun
	SNESRUN_ARGS=-t tests/suite.sh $(BUILD)/snesrun | tests/check.sh tests/golden.txt
	SNESRUN_ARGS=-t bench/bench.sh $(BUILD)/snesrun | tests/check.sh bench/golden.txt

# Frame skipping as on the device (every 2nd frame drawn), on one thread and
# on two: the frames drawn match the recorded ones.
check-skip: $(BUILD)/snesrun
	SNESRUN_ARGS="-k 2" bench/bench.sh $(BUILD)/snesrun | tests/check.sh bench/golden-skip2.txt
	SNESRUN_ARGS="-k 2 -t" bench/bench.sh $(BUILD)/snesrun | tests/check.sh bench/golden-skip2.txt

check-all: check check-threaded check-skip

# Timings of the game scenarios.
bench: $(BUILD)/snesrun
	bench/bench.sh $(BUILD)/snesrun

# Record the hashes the checks compare with: only when the core's output is
# meant to change (and checked by eye: tests/contact.sh, -p).
golden: $(BUILD)/snesrun
	tests/suite.sh $(BUILD)/snesrun > tests/golden.txt
	bench/bench.sh $(BUILD)/snesrun > bench/golden.txt
	SNESRUN_ARGS="-k 2" bench/bench.sh $(BUILD)/snesrun > bench/golden-skip2.txt

clean:
	rm -rf $(BUILD)

.PHONY: all check check-threaded check-skip check-all bench golden clean

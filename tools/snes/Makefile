# Host (PC) build of the SNES runner. `make` builds two runners from the same
# snesrun.c: build/snesrun-ref (LakeSnes reference) and build/snesrun
# (the yomogame core in src/snes).
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wno-unused-function -Wno-sign-compare
BUILD := build

REF_SRC := $(wildcard lakesnes/*.c)
REF_OBJ := $(REF_SRC:%.c=$(BUILD)/%.o)

YOMO_DIR := ../../src/snes
YOMO_SRC := $(wildcard $(YOMO_DIR)/*.c)
YOMO_OBJ := $(patsubst $(YOMO_DIR)/%.c,$(BUILD)/yomo/%.o,$(YOMO_SRC))

all: $(BUILD)/snesrun-ref $(BUILD)/snesrun

$(BUILD)/snesrun: $(BUILD)/snesrun.o $(YOMO_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lm -lpthread

$(BUILD)/yomo/%.o: $(YOMO_DIR)/%.c $(wildcard $(YOMO_DIR)/*.h) snescore.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/snesrun-ref: $(BUILD)/snesrun.o $(BUILD)/core_lakesnes.o $(REF_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lm -lpthread

# LakeSnes is vendored as-is; keep its warnings out of our output.
$(BUILD)/lakesnes/%.o: lakesnes/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/%.o: %.c snescore.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# Run the test-ROM suite with the yomogame core and diff against the reference.
check: $(BUILD)/snesrun
	tests/suite.sh $(BUILD)/snesrun | tests/check.sh

# Game scenarios (your own ROMs in roms/) with the yomogame core: timings +
# compare with the reference's bench/golden.txt.
bench: $(BUILD)/snesrun
	bench/bench.sh $(BUILD)/snesrun | tee /dev/stderr | tests/check.sh bench/golden.txt

# The same three checks with PPU lines rendered on a second thread and the
# output fetched one frame late (as on the device).
check-threaded: $(BUILD)/snesrun
	SNESRUN_ARGS="-t -P" tests/suite.sh $(BUILD)/snesrun | tests/check.sh
	SNESRUN_ARGS="-t -P" bench/bench.sh $(BUILD)/snesrun | tests/check.sh bench/golden.txt
	SNESRUN_ARGS="-t -P" bench/windows.sh $(BUILD)/snesrun | tests/check.sh bench/window_golden.txt

# Device benchmark windows, replayed from their save states on the host.
windows: $(BUILD)/snesrun
	bench/windows.sh $(BUILD)/snesrun | tee /dev/stderr | tests/check.sh bench/window_golden.txt

# Regenerate tests/golden.txt (only when the reference itself changes).
golden: $(BUILD)/snesrun-ref
	tests/suite.sh $(BUILD)/snesrun-ref > tests/golden.txt

clean:
	rm -rf $(BUILD)

.PHONY: all check check-threaded bench windows golden clean

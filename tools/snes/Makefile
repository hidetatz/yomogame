# Host (PC) build of the SNES runner. `make` builds the LakeSnes reference
# runner (build/snesrun-ref); the yomogame core gets its own target later.
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wno-unused-function -Wno-sign-compare
BUILD := build

REF_SRC := $(wildcard lakesnes/*.c)
REF_OBJ := $(REF_SRC:%.c=$(BUILD)/%.o)

all: $(BUILD)/snesrun-ref

$(BUILD)/snesrun-ref: $(BUILD)/snesrun.o $(BUILD)/core_lakesnes.o $(REF_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ -lm

# LakeSnes is vendored as-is; keep its warnings out of our output.
$(BUILD)/lakesnes/%.o: lakesnes/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/%.o: %.c snescore.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

# Run the test-ROM suite with the reference runner and diff against golden.
check: $(BUILD)/snesrun-ref
	tests/suite.sh $(BUILD)/snesrun-ref | tests/check.sh

# Game scenarios (your own ROMs in roms/): timings + compare with bench/golden.txt.
bench: $(BUILD)/snesrun-ref
	bench/bench.sh $(BUILD)/snesrun-ref | tee /dev/stderr | tests/check.sh bench/golden.txt

# Regenerate tests/golden.txt (only when the reference itself changes).
golden: $(BUILD)/snesrun-ref
	tests/suite.sh $(BUILD)/snesrun-ref > tests/golden.txt

clean:
	rm -rf $(BUILD)

.PHONY: all check bench golden clean

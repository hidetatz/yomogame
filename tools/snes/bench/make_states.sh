#!/bin/sh
# For each window in bench/windows.txt: saves the state at its first frame to
# bench/states/<name>.lss, then replays the window from that state and records
# its hashes in bench/window_golden.txt (what the device run must reproduce).
# The states hold game RAM/VRAM, so they stay out of git like the ROMs.
set -eu
cd "$(dirname "$0")/.."
RUNNER="${1:-build/snesrun-ref}"
mkdir -p bench/states
: > bench/window_golden.txt
grep -v -E '^\s*(#|$)' bench/windows.txt | while read -r name first frames; do
  line=$(grep -E "^$name " bench/games.txt)
  rom="roms/$(echo "$line" | awk '{print $2}' | tr _ ' ')"
  input=$(echo "$line" | awk '{print $3}')
  "$RUNNER" "$rom" -i "$input" -n "$((first + 1))" -s "$first:bench/states/$name.lss" >/dev/null 2>&1
  out=$("$RUNNER" "$rom" -i "$input" -l "bench/states/$name.lss" -f "$first" -n "$frames" 2>/dev/null | tail -1)
  v=$(echo "$out" | sed -n 's/.*vhash=\([0-9a-f]*\).*/\1/p')
  a=$(echo "$out" | sed -n 's/.*ahash=\([0-9a-f]*\).*/\1/p')
  avg=$(echo "$out" | sed -n 's/.*avg=\([0-9.]*\)ms.*/\1/p')
  max=$(echo "$out" | sed -n 's/.*max=\([0-9.]*\)ms.*/\1/p')
  echo "$name $v $a $avg $max" | tee -a bench/window_golden.txt
done

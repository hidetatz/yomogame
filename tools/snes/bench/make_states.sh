#!/bin/sh
# For each window in bench/windows.txt: saves the reference core's state at
# its first frame to bench/states/<name>.lss, then records the reference's
# hashes over the window in bench/window_golden.txt (what the device run, and
# bench/windows.sh with the yomogame core, must reproduce).
# The states hold game RAM/VRAM, so they stay out of git like the ROMs.
set -eu
cd "$(dirname "$0")/.."
REF=build/snesrun-ref
mkdir -p bench/states
grep -v -E '^\s*(#|$)' bench/windows.txt | while read -r name scenario first frames; do
  line=$(grep -E "^$scenario " bench/games.txt)
  rom="roms/$(echo "$line" | awk '{print $2}' | tr _ ' ')"
  input=$(echo "$line" | awk '{print $3}')
  "$REF" "$rom" -i "$input" -n "$((first + 1))" -s "$first:bench/states/$name.lss" >/dev/null 2>&1
done
bench/windows.sh "$REF" | tee bench/window_golden.txt

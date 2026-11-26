#!/bin/sh
# Replays each device benchmark window (bench/windows.txt) from its save state
# and prints "<name> <vhash> <ahash> <avg ms> <max ms>", as on the device.
# Usage: bench/windows.sh [runner]   (default: build/snesrun)
#   bench/windows.sh | tests/check.sh bench/window_golden.txt
set -eu
# extra runner flags (e.g. -t) come from $SNESRUN_ARGS
cd "$(dirname "$0")/.."
RUNNER="${1:-build/snesrun}"
grep -v -E '^\s*(#|$)' bench/windows.txt | while read -r name scenario first frames; do
  line=$(grep -E "^$scenario " bench/games.txt)
  rom="roms/$(echo "$line" | awk '{print $2}' | tr _ ' ')"
  input=$(echo "$line" | awk '{print $3}')
  out=$("$RUNNER" "$rom" -i "$input" -l "bench/states/$name.lss" -f "$first" -n "$frames" ${SNESRUN_ARGS:-} 2>/dev/null | tail -1)
  v=$(echo "$out" | sed -n 's/.*vhash=\([0-9a-f]*\).*/\1/p')
  a=$(echo "$out" | sed -n 's/.*ahash=\([0-9a-f]*\).*/\1/p')
  avg=$(echo "$out" | sed -n 's/.*avg=\([0-9.]*\)ms.*/\1/p')
  max=$(echo "$out" | sed -n 's/.*max=\([0-9.]*\)ms.*/\1/p')
  echo "$name ${v:-FAIL} ${a:-FAIL} ${avg:--} ${max:--}"
done

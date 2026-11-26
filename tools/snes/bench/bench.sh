#!/bin/sh
# Runs the game scenarios in bench/games.txt and prints, per game:
#   <name> <vhash> <ahash> <avg ms/frame> <max ms/frame>
# Usage: bench/bench.sh [runner]   (default: build/snesrun-ref)
# Pipe into `bench/bench.sh X | tests/check.sh bench/golden.txt` to compare.
# ROM file names in games.txt use '_' for spaces.
set -eu
# extra runner flags (e.g. -t) come from $SNESRUN_ARGS
cd "$(dirname "$0")/.."
RUNNER="${1:-build/snesrun-ref}"
grep -v -E '^\s*(#|$)' bench/games.txt | while read -r name rom input frames; do
  path="roms/$(echo "$rom" | tr _ ' ')"
  if [ ! -f "$path" ]; then echo "$name MISSING - - -"; continue; fi
  out=$("$RUNNER" "$path" -i "$input" -n "$frames" ${SNESRUN_ARGS:-} 2>/dev/null | tail -1) || out=""
  v=$(echo "$out" | sed -n 's/.*vhash=\([0-9a-f]*\).*/\1/p')
  a=$(echo "$out" | sed -n 's/.*ahash=\([0-9a-f]*\).*/\1/p')
  avg=$(echo "$out" | sed -n 's/.*avg=\([0-9.]*\)ms.*/\1/p')
  max=$(echo "$out" | sed -n 's/.*max=\([0-9.]*\)ms.*/\1/p')
  echo "$name ${v:-FAIL} ${a:-FAIL} ${avg:--} ${max:--}"
done

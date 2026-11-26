#!/bin/sh
# Runs every ROM in tests/suite.txt through a runner and prints one line each:
#   <rom> <vhash> <ahash> <avg ms/frame> <max ms/frame>
# Usage: tests/suite.sh [runner]   (default: build/snesrun-ref)
# Compare against the reference with: tests/suite.sh build/X | tests/check.sh
set -eu
# extra runner flags (e.g. -t) come from $SNESRUN_ARGS
cd "$(dirname "$0")/.."
RUNNER="${1:-build/snesrun-ref}"
[ -d roms/peterlemon ] || tests/fetch_testroms.sh >&2
grep -v -E '^\s*(#|$)' tests/suite.txt | while read -r rom frames; do
  out=$("$RUNNER" "roms/$rom" -n "$frames" ${SNESRUN_ARGS:-} 2>/dev/null | tail -1) || out=""
  v=$(echo "$out" | sed -n 's/.*vhash=\([0-9a-f]*\).*/\1/p')
  a=$(echo "$out" | sed -n 's/.*ahash=\([0-9a-f]*\).*/\1/p')
  avg=$(echo "$out" | sed -n 's/.*avg=\([0-9.]*\)ms.*/\1/p')
  max=$(echo "$out" | sed -n 's/.*max=\([0-9.]*\)ms.*/\1/p')
  echo "$rom ${v:-FAIL} ${a:-FAIL} ${avg:--} ${max:--}"
done

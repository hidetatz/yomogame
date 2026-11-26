#!/bin/sh
# Frame skipping must not change what is drawn: runs each game scenario
# (bench/games.txt) with the reference and with the yomogame core rendering
# every Nth frame (threaded, pipelined, as on the device), and checks every
# rendered frame's CRC against the reference's for that frame.
# Usage: tests/skip_check.sh [N]   (default 2)
set -eu
cd "$(dirname "$0")/.."
N="${1:-2}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail=0
grep -v -E '^\s*(#|$)' bench/games.txt | while read -r name rom input frames; do
  path="roms/$(echo "$rom" | tr _ ' ')"
  [ -f "$path" ] || { echo "$name MISSING"; continue; }
  build/snesrun-ref "$path" -i "$input" -n "$frames" -c "$tmp/ref" >/dev/null 2>&1
  build/snesrun "$path" -i "$input" -n "$frames" -k "$N" -t -P -c "$tmp/skip" >/dev/null 2>&1
  n=$(wc -l < "$tmp/skip")
  bad=$(awk 'NR==FNR { c[$1] = $2; next } c[$1] != $2' "$tmp/ref" "$tmp/skip" | wc -l)
  echo "$name: $n frames rendered, $bad differ"
  [ "$bad" -eq 0 ] || echo FAIL > "$tmp/failed"
done
[ ! -f "$tmp/failed" ]

#!/bin/sh
# Contact sheet of a run: snapshots every STEP frames, tiled with labels.
# Usage: tests/contact.sh ROM INPUT|- START END STEP OUT.png [runner]
# (needs ImageMagick's montage)
set -eu
rom=$1 input=$2 start=$3 end=$4 step=$5 out=$6 runner=${7:-build/snesrun-ref}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
set -- "$rom" -n $((end + 1))
[ "$input" = "-" ] || set -- "$@" -i "$input"
f=$start
while [ "$f" -le "$end" ]; do set -- "$@" -p "$f:$tmp/$(printf %06d "$f").png"; f=$((f + step)); done
"$runner" "$@" >/dev/null
montage -label '%t' -pointsize 10 -geometry 128x112+2+2 -tile 8x "$tmp"/*.png "$out"

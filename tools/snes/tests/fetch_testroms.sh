#!/bin/sh
# Fetches PeterLemon's SNES test ROMs (prebuilt .sfc) at a pinned commit into
# tools/snes/roms/peterlemon. They are not committed here: the upstream repo
# carries no license file.
set -eu
COMMIT=350b394e86ec5d62f600b5cbf64cdce3721bb6ef
DIR="$(cd "$(dirname "$0")/.." && pwd)/roms/peterlemon"
if [ -d "$DIR/.git" ] && [ "$(git -C "$DIR" rev-parse HEAD)" = "$COMMIT" ]; then
  echo "already at $COMMIT"; exit 0
fi
rm -rf "$DIR"
mkdir -p "$DIR"
git -C "$DIR" init -q
git -C "$DIR" remote add origin https://github.com/PeterLemon/SNES.git
git -C "$DIR" fetch -q --depth 1 origin "$COMMIT"
git -C "$DIR" checkout -q FETCH_HEAD
echo "fetched PeterLemon/SNES@$COMMIT"

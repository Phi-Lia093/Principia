#!/bin/sh
# Pack the planet/moon texture DDS files into res01.dat (PRAAR: XOR-obfuscated
# only, NO LZMA - the DDS are already DXT-compressed, LZMA would waste CPU for
# no size gain).  Entries are stored as "textures/<file>.dds", exactly what
# the texture loader (src/render/tex.c) looks up.
#
# The canonical texture source dir is ./assets (gitignored): drop a new/replaced
# DDS in there and run `make texpack` (or `tools/mktex.sh`) - nothing else.
# Override with $TEXDIR (also falls back to ./textures, then ~/4096).
# Usage:  tools/mktex.sh            (writes ./res01.dat)
#         TEXDIR=~/4096 tools/mktex.sh
set -e
cd "$(dirname "$0")/.."
BIN=build/mkpak
if [ ! -x "$BIN" ]; then
    make "$BIN" >/dev/null
fi
SRC=""
if [ -n "$TEXDIR" ] && [ -d "$TEXDIR" ]; then
    SRC="$TEXDIR"
elif [ -d assets ]; then
    SRC=assets
elif [ -d textures ]; then
    SRC=textures
elif [ -d "$HOME/4096" ]; then
    SRC="$HOME/4096"
else
    echo "mktex: no texture source dir (set TEXDIR, or use ./assets, ./textures, or ~/4096)" >&2
    exit 1
fi
OUT=${OUT:-res01.dat}
rm -f "$OUT"
# EarthSurface.dds is superseded by EarthColor.dds (kept in the source dir but
# no longer referenced by the game) - skip it.
ARGS=""
for f in "$SRC"/*.dds; do
    b=$(basename "$f")
    if [ "$b" = "EarthSurface.dds" ]; then
        echo "mktex: skipping $b (superseded by EarthColor.dds)" >&2
        continue
    fi
    ARGS="$ARGS $f"
done
# shellcheck disable=SC2086
"$BIN" --raw --name-prefix textures/ "$OUT" $ARGS

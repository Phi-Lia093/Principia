#!/bin/sh
# Pack all static game data into res00.dat (PRAAR: LZMA + obfuscated).
# `config/settings.json` is intentionally EXCLUDED - it is external (cwd) and
# carries only the language item (generated at first run).
#
# Usage:  tools/mkpak.sh            (writes ./res00.dat)
#         OUT=foo.dat tools/mkpak.sh
set -e
cd "$(dirname "$0")/.."
BIN=build/mkpak
if [ ! -x "$BIN" ]; then
    make "$BIN" >/dev/null
fi
OUT=${OUT:-res00.dat}
rm -f "$OUT"
"$BIN" "$OUT" \
    config/solar_system.json \
    config/bodies.json \
    config/planets.json \
    config/moons.json \
    config/campaign.json \
    config/static.json \
    lang/en_us.lang \
    lang/ru_ru.lang \
    shaders/color.vs \
    shaders/color.fs \
    shaders/sphere.vs \
    shaders/sphere.fs \
    shaders/tex.vs \
    shaders/tex.fs

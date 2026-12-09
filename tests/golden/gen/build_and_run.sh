#!/usr/bin/env bash
# Legacy-only golden baseline generator (M0).  Builds tests/golden/gen/golden_gen.c
# against the v1 C core objects and writes tests/golden/.  Requires the v1 tree
# (tag legacy-final) and its MSYS2/UCRT64 build objects; deleted together with
# the legacy tree at M7.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
cd "$ROOT"
export PATH="/c/Program Files/Git/cmd:$PATH"   # MSYS2 shell does not see Windows git by default

CF="$(pkg-config --cflags sdl2) -DSDL_MAIN_HANDLED"
OBJS="$(ls build/msys/objs/core/*.o 2>/dev/null) build/msys/objs/third_party/cJSON.o"
if [ -z "$OBJS" ] || [ ! -f build/msys/objs/core/physics.o ]; then
  echo "building v1 core objects..." >&2
  make BUILD=build/msys SDL_CFLAGS="$CF" build/msys/tests/test_physics >/dev/null
fi

mkdir -p tests/golden
rm -rf tests/golden/scenarios tests/golden/frames tests/golden/saves tests/golden/predictions
mkdir -p tests/golden/scenarios tests/golden/frames tests/golden/saves tests/golden/predictions
gcc -std=c99 -O2 -g -Isrc -Isrc/core $CF \
    -o build/golden_gen tests/golden/gen/golden_gen.c $OBJS -llzma -lm
./build/golden_gen tests/golden

# v1 test-suite output as a behavioral baseline (legacy; tests need /tmp to be
# writable, i.e. D:\tmp exists on native Windows MinGW builds).
if [ -x build/msys/tests/test_physics.exe ]; then
  {
    echo "# legacy v1 headless test suite output"
    echo "# commit $(git rev-parse --short HEAD)  $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    for t in test_hotkey test_orbit test_spk test_apsides test_physics test_save test_real test_challenge; do
      echo "==== $t ===="
      "./build/msys/tests/$t.exe" 2>&1
      echo "---- $t exit=$? ----"
    done
  } > tests/golden/legacy_tests.txt 2>&1 || true
fi

# Metadata: exact source revision, platform, compiler and config hashes.
{
  echo "{"
  echo "  \"generator\": \"tests/golden/gen/golden_gen.c\","
  echo "  \"tag\": \"$(git describe --tags --always --dirty 2>/dev/null)\","
  echo "  \"commit\": \"$(git rev-parse HEAD)\","
  echo "  \"generated_at_utc\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
  echo "  \"platform\": \"$(uname -srm)\","
  echo "  \"compiler\": \"$(gcc --version | head -1 | sed 's/"/\\"/g')\","
  echo "  \"config_sha256\": {"
  first=1
  for f in config/*.json; do
    if [ $first -eq 0 ]; then echo ","; fi
    first=0
    printf '    "%s": "%s"' "$f" "$(sha256sum "$f" | cut -d' ' -f1)"
  done
  echo ""
  echo "  }"
  echo "}"
} > tests/golden/metadata.json

echo "GOLDEN_DONE"

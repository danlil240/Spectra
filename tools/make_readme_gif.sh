#!/usr/bin/env bash
# Regenerate the animated clips (docs/images/hero/{wave,zoom}.gif and
# fourier-drone.webp) from examples/readme_hero.cpp.  Needs a build with examples,
# the ffmpeg CLI and Python with numpy and Pillow.
#
#   tools/make_readme_gif.sh [build-dir]
set -euo pipefail

BUILD="${1:-build}"
OUT="docs/images/hero"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$OUT"
export SPECTRA_CONFIG_DIR="$TMP/config"   # the window as a new user sees it

make_gif() {
    "$BUILD/examples/readme_hero" "$1" "$TMP/$1" &&
        python3 tools/encode_gif.py "$TMP/$1/%03d.png" "$OUT/$1.gif" --size 1000x524 --window 9
}
make_gif wave &
wave=$!
make_gif zoom
wait "$wave"
"$BUILD/examples/readme_hero" drone "$TMP/drone"
python3 tools/encode_webp.py "$TMP/drone/%03d.png" "$OUT/fourier-drone.webp" --window 9 --quality 68

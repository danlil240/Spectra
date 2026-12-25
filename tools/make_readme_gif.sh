#!/usr/bin/env bash
# Regenerate the animated README clips (docs/images/hero/{wave,zoom}.gif) from
# examples/readme_hero.cpp.  Needs a build with examples, the ffmpeg CLI and
# Python with numpy.
#
#   tools/make_readme_gif.sh [build-dir]
set -euo pipefail

BUILD="${1:-build}"
OUT="docs/images/hero"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$OUT"

make_gif() {
    "$BUILD/examples/readme_hero" "$1" "$TMP/$1" &&
        python3 tools/encode_gif.py "$TMP/$1/%03d.png" "$OUT/$1.gif"
}
make_gif wave &
wave=$!
make_gif zoom
wait "$wave"

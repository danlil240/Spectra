#!/usr/bin/env bash
#
# Fails when the spectra .deb is much larger than it has to be: the programs
# share one library, the C++ library is in spectra-dev, and nothing carries its
# symbol table (up to 0.9.2 it was 52 MB).
# usage: check-deb-size.sh spectra_VERSION_ARCH.deb

set -euo pipefail
deb="$1"
limit=$((15 * 1000 * 1000))
size="$(stat -c %s "$deb")"
echo "$(basename "$deb"): $size bytes"
if [ "$size" -gt "$limit" ]; then
    echo "::error::$(basename "$deb") is larger than $limit bytes. Its largest files:"
    dpkg-deb -c "$deb" | sort -k3 -rn | head -5
    exit 1
fi
if dpkg-deb -c "$deb" | grep -E '\.a$|/usr/include/'; then
    echo "::error::these files belong into spectra-dev"
    exit 1
fi

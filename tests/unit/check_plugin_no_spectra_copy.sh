#!/bin/sh
# Checks that a native plugin carries no copy of Spectra: it links no Spectra
# library, and none of its strongly defined symbols is one that the spectra
# executable (or libspectra_runtime.so, which it links) already exports (a second copy of Spectra code in the plugin
# would run with its own statics, beside the executable's).
# usage: check_plugin_no_spectra_copy.sh <spectra executable or libspectra_runtime.so> <plugin library>
bin="$1"
plugin="$2"
for f in "$bin" "$plugin"; do
    if [ ! -f "$f" ]; then
        echo "no such file: $f"
        exit 1
    fi
done
fail=0

needed=$(readelf -d "$plugin" | awk '/NEEDED/ {print $5}' | tr -d '[]')
if printf '%s\n' "$needed" | grep -q '^libspectra'; then
    echo "the plugin links a Spectra library:"
    printf '%s\n' "$needed" | grep '^libspectra'
    fail=1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# Strong definitions only (code, data, bss, read-only data): weak ones are
# inline functions and templates, which every user may carry.
nm -D --defined-only "$bin" | awk '$2 ~ /^[TDBR]$/ {print $3}' | sort -u > "$tmp/exe"
nm --defined-only "$plugin" | awk '$2 ~ /^[TDBR]$/ {print $3}' | sort -u > "$tmp/plugin"
both=$(comm -12 "$tmp/exe" "$tmp/plugin")
if [ -n "$both" ]; then
    echo "the plugin defines symbols the executable exports:"
    printf '%s\n' "$both" | head -20
    fail=1
fi

[ $fail -eq 0 ] && echo "no Spectra copy ($(wc -l < "$tmp/plugin") plugin symbols)"
exit $fail

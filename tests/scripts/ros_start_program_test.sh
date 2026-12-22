#!/usr/bin/env bash
#
# spectra-ros: finds the spectra program near it, starts it with the add-on's
# name and its own arguments, and answers --help and wrong options itself.
#   usage: ros_start_program_test.sh <path/to/spectra-ros (the program)>

PROGRAM="$1"
[ -x "$PROGRAM" ] || { echo "usage: $0 <spectra-ros>" >&2; exit 2; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/spectra-ros-start.XXXXXX")" || exit 2
trap 'rm -rf "$WORK"' EXIT
FAILED=0

# check <name> <expected exit> <expected output> <command...>
check() {
    local name="$1" code="$2" want="$3" got rc
    shift 3
    got="$("$@" 2>&1)"
    rc=$?
    if [ "$rc" -ne "$code" ] || [[ "$got" != *"$want"* ]]; then
        printf 'FAIL %s: exit %s (want %s), output:\n%s\nwant: %s\n' "$name" "$rc" "$code" "$got" "$want"
        FAILED=1
    fi
}

stub() {
    mkdir -p "$(dirname "$1")"
    printf '#!/bin/sh\necho "$0"\nfor a in "$@"; do echo "[$a]"; done\n' > "$1"
    chmod +x "$1"
}

for place in "installed/lib/spectra/ros installed/bin" \
             "multiarch/lib/x86_64-linux-gnu/spectra/ros multiarch/bin" \
             "build/.spectra-ros-real build" "beside beside"; do
    read -r mine theirs <<< "$place"
    mkdir -p "$WORK/$mine"
    cp "$PROGRAM" "$WORK/$mine/spectra-ros"
    [ "$theirs" = beside ] || check "$place without spectra" 127 "install the spectra package" \
        "$WORK/$mine/spectra-ros"
    stub "$WORK/$theirs/spectra"
    check "$place" 0 "$WORK/$theirs/spectra"$'\n[--addon]\n[ROS 2]\n[--topics]\n[/a b]\n[/c:x]\n[--rows]\n[2]' \
        "$WORK/$mine/spectra-ros" --topics "/a b" "/c:x" --rows 2
done
ln -s "$WORK/installed/lib/spectra/ros/spectra-ros" "$WORK/link"
check "through a link" 0 "[ROS 2]" "$WORK/link"
L="$WORK/installed/lib/spectra/ros/spectra-ros"
check "help" 0 "Usage: spectra-ros" "$L" --help
check "help lists the options" 0 "--no-restore" "$L" -h
check "wrong option" 1 "spectra-ros: unknown option --window" "$L" --window 1600x900

[ "$FAILED" -eq 0 ] && echo "ros start program: OK"
exit "$FAILED"

#!/usr/bin/env bash
#
# The installed spectra-ros launcher (packaging/ros/launcher.sh.in): sources
# ROS when none is sourced, passes its arguments on, and names the problem when
# ROS is missing or another distro is sourced.  Needs no ROS.
#   usage: ros_launcher_test.sh <path/to/launcher.sh.in>

TEMPLATE="$1"
[ -f "$TEMPLATE" ] || { echo "usage: $0 <launcher.sh.in>" >&2; exit 2; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/spectra-ros-launcher.XXXXXX")" || exit 2
trap 'rm -rf "$WORK"' EXIT
FAILED=0

mkdir -p "$WORK/usr/bin" "$WORK/usr/lib/spectra/ros" "$WORK/ros" "$WORK/links"
echo 'ROS_DISTRO=jazzy; export ROS_DISTRO' > "$WORK/ros/setup.sh"
cat > "$WORK/usr/lib/spectra/ros/spectra-ros" <<'STUB'
#!/bin/sh
echo "ros=$ROS_DISTRO args=$#"
for a in "$@"; do echo "[$a]"; done
STUB
sed -e "s|@SPECTRA_ROS_PROGRAM@|spectra-ros|g" -e "s|@SPECTRA_ROS_DISTRO@|jazzy|g" \
    -e "s|@SPECTRA_ROS_SETUP@|$WORK/ros/setup.sh|g" \
    -e "s|@SPECTRA_ROS_REL_LIBEXEC@|../lib/spectra/ros|g" "$TEMPLATE" > "$WORK/usr/bin/spectra-ros"
chmod +x "$WORK/usr/bin/spectra-ros" "$WORK/usr/lib/spectra/ros/spectra-ros"
ln -s "$WORK/usr/bin/spectra-ros" "$WORK/links/spectra-ros"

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

L="$WORK/usr/bin/spectra-ros"
if grep -q '@[A-Z_]*@' "$L"; then
    echo "FAIL: a placeholder is left in the launcher"
    FAILED=1
fi
check "sources ROS, keeps arguments" 0 $'ros=jazzy args=3\n[--bag]\n[my bag.db3]\n[]' \
    env -u ROS_DISTRO "$L" --bag "my bag.db3" ""
check "started through a link" 0 "ros=jazzy args=0" env -u ROS_DISTRO "$WORK/links/spectra-ros"
check "another distro is sourced" 1 "built for ROS 2 jazzy, but ROS 2 humble is sourced" \
    env ROS_DISTRO=humble "$L"
rm "$WORK/ros/setup.sh"
check "ROS already sourced" 0 "ros=jazzy args=1" env ROS_DISTRO=jazzy "$L" --help
check "ROS is not installed" 1 "Install ROS 2 jazzy" env -u ROS_DISTRO "$L"

[ "$FAILED" -eq 0 ] && echo "ros launcher: OK"
exit "$FAILED"

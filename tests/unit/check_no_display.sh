#!/bin/sh
# Without a display `spectra` says so and fails, so that a script sees it.
#   check_no_display.sh <spectra>
unset WAYLAND_DISPLAY SPECTRA_SOCKET
export DISPLAY=:9137 SPECTRA_NO_DAEMON_DISCOVERY=1 SPECTRA_LOG_FILE=0
out=$("$1" 2>&1)
code=$?
echo "$out"
if [ "$code" -ne 1 ]; then
    echo "exit code $code instead of 1" >&2
    exit 1
fi
case $out in
    *"no display found"*AppConfig*) echo "advice for programmers" >&2; exit 1 ;;
    *"no display found"* | *"Failed to initialize Vulkan"*) exit 0 ;;
esac
echo "it does not say why" >&2
exit 1

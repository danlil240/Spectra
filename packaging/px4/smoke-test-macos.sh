#!/usr/bin/env bash
#
# Unpacks the Spectra and spectra-px4 archives for macOS into one folder, as the
# docs say, and checks that they work together: Spectra has no PX4 until it is
# switched on, and spectra-px4 starts Spectra with it.
#   smoke-test-macos.sh SPECTRA.tar.gz SPECTRA_PX4.tar.gz LOG.ulg

set -euo pipefail
log_file="$3"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

fail() {
    echo "::error::spectra-px4 smoke test: $*"
    exit 1
}

mkdir "$work/app" "$work/config"
tar -xzf "$1" -C "$work/app" --strip-components=1
if [ -e "$work/app/bin/spectra-px4" ] || [ -d "$work/app/lib/spectra/plugins" ]; then
    fail "the Spectra archive has PX4 in it"
fi
tar -xzf "$2" -C "$work/app" --strip-components=1
export SPECTRA_CONFIG_DIR="$work/config" SPECTRA_NO_NATIVE_DIALOGS=1 SPECTRA_NO_DAEMON_DISCOVERY=1

# run <program>: with a window for 10 s; it must stay up that long.
run() {
    "$work/app/bin/$1" "$log_file" > "$work/log.txt" 2>&1 &
    local pid=$!
    sleep 10
    local up=0
    kill -0 "$pid" 2> /dev/null && up=1
    kill "$pid" 2> /dev/null || true
    wait "$pid" || true
    cat "$work/log.txt"
    [ "$up" -eq 1 ] || fail "$1 ended early"
    grep -q "Opened $(basename "$log_file") (ULog" "$work/log.txt" || fail "$1 did not open the log"
}
loaded="Native plugin 'PX4' loaded"

run spectra
if grep -q "$loaded" "$work/log.txt"; then fail "spectra loaded the PX4 plugin unasked"; fi
grep -q "Native plugin 'PX4' not loaded: off" "$work/log.txt" || fail "spectra did not find the plugin"
run spectra-px4
grep -q "$loaded" "$work/log.txt" || fail "spectra-px4 did not start spectra with the PX4 plugin"
echo '{"enabled_native_plugins": ["PX4"]}' > "$SPECTRA_CONFIG_DIR/settings.json"
run spectra
grep -q "$loaded" "$work/log.txt" || fail "spectra did not load the PX4 plugin that is switched on"
echo "spectra-px4 smoke test: OK"

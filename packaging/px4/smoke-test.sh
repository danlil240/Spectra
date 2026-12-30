#!/usr/bin/env bash
#
# Checks the installed spectra and spectra-px4 packages together: spectra-px4
# opens a flight log in the PX4 plugin's view, and spectra and spectra-window
# load the plugin only once it is switched on.  The packages embed their C++
# runtime, so this needs a stock Ubuntu.  Run it as root in a throw-away
# container:
#   docker run --rm -v "$PWD:/w" ubuntu:22.04 bash /w/packaging/px4/smoke-test.sh DEB_DIR LOG.ulg

set -euo pipefail
debs="$1"
log_file="$2"
export DEBIAN_FRONTEND=noninteractive

fail() {
    echo "::error::spectra-px4 smoke test: $*"
    exit 1
}

echo 'Acquire::Retries "5";' > /etc/apt/apt.conf.d/80-retries
apt-get update -q > /dev/null
# Only the packages' own dependencies: a missing one must show.
apt-get install -y -q --no-install-recommends "$debs"/spectra_*.deb "$debs"/spectra-px4_*.deb \
    > /tmp/install.log || { tail -20 /tmp/install.log; fail "the packages do not install"; }
plugin=/usr/lib/spectra/plugins/libspectra_px4.so
[ -f "$plugin" ] || fail "no $plugin"
if ldd "$plugin" "$(command -v spectra-px4)" | grep "not found"; then fail "a library is missing"; fi

apt-get install -y -q --no-install-recommends xvfb mesa-vulkan-drivers > /dev/null
export SPECTRA_NO_NATIVE_DIALOGS=1 LIBGL_ALWAYS_SOFTWARE=1 DISPLAY=:99
VK_ICD_FILENAMES="$(ls /usr/share/vulkan/icd.d/lvp_icd*.json | head -1)"
SPECTRA_CONFIG_DIR="$(mktemp -d)"
XDG_RUNTIME_DIR="$(mktemp -d)"
export VK_ICD_FILENAMES SPECTRA_CONFIG_DIR XDG_RUNTIME_DIR
Xvfb :99 -screen 0 1600x1000x24 > /dev/null 2>&1 &
for _ in $(seq 50); do
    [ -S /tmp/.X11-unix/X99 ] && break
    sleep 0.1
done

# start <log> <command...>: the program must run for 8 s and end when asked to.
start() {
    local log="$1" code=0
    shift
    timeout -k 10 8 "$@" > "$log" 2>&1 || code=$?
    cat "$log"
    [ "$code" -eq 124 ] || fail "$1 ended early or did not stop when asked to (exit $code)"
}
loaded="Native plugin 'PX4' loaded"

# The plugin is installed, but nobody added it to Spectra itself.
SPECTRA_NO_DAEMON_DISCOVERY=1 start /tmp/plain.log spectra "$log_file"
if grep -q "$loaded" /tmp/plain.log; then fail "spectra loaded the PX4 plugin unasked"; fi
grep -q "Opened $(basename "$log_file") (ULog" /tmp/plain.log || fail "spectra did not open the log"

# spectra-px4 is spectra started for the add-on.
SPECTRA_NO_DAEMON_DISCOVERY=1 start /tmp/px4.log spectra-px4 "$log_file"
grep -q "$loaded" /tmp/px4.log || fail "spectra-px4 did not start spectra with the PX4 plugin"
grep -q "Opened $(basename "$log_file") (ULog" /tmp/px4.log || fail "spectra-px4 did not open the log"

# Switched on in the Plugins panel.
echo '{"enabled_native_plugins": ["PX4"]}' > "$SPECTRA_CONFIG_DIR/settings.json"
SPECTRA_NO_DAEMON_DISCOVERY=1 start /tmp/app.log spectra "$log_file"
grep -q "$loaded" /tmp/app.log || fail "spectra did not load the PX4 plugin that is switched on"
grep -q "Opened $(basename "$log_file") (ULog" /tmp/app.log || fail "spectra did not open the log"
# Said when no plugin shows the file.
if grep -q "spectra-px4 add-on" /tmp/app.log; then fail "the PX4 view did not open"; fi

# A window of the multi-process runtime (Python, Rust, a running backend).
socket="$XDG_RUNTIME_DIR/smoke.sock"
spectra-backend --socket "$socket" > /tmp/backend.log 2>&1 &
backend=$!
for _ in $(seq 50); do
    [ -S "$socket" ] && break
    sleep 0.1
done
start /tmp/window.log spectra-window --socket "$socket"
kill "$backend" 2> /dev/null || true
grep -q "$loaded" /tmp/window.log || fail "spectra-window did not load the PX4 plugin"
echo "spectra-px4 smoke test: OK"

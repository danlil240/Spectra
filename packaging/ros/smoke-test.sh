#!/usr/bin/env bash
#
# Installs the spectra and spectra-ros packages on a clean Ubuntu that only has
# the ROS 2 package source, and checks that they work together: the add-on is
# built apart from the spectra it loads into, so a mismatch shows only here.
# Run it as root in a throw-away container:
#   docker run --rm -v "$PWD:/w" ubuntu:24.04 bash /w/packaging/ros/smoke-test.sh DISTRO DEB_DIR BAG_DIR

set -euo pipefail
distro="$1"
debs="$2"
bag="$3"
export DEBIAN_FRONTEND=noninteractive
source_version=1.3.0

fail() {
    echo "::error::spectra-ros smoke test: $*"
    exit 1
}

echo 'Acquire::Retries "5";' > /etc/apt/apt.conf.d/80-retries
apt-get update -q > /dev/null
apt-get install -y -q --no-install-recommends ca-certificates curl > /dev/null
codename="$(. /etc/os-release && echo "$VERSION_CODENAME")"
curl -fsSL --retry 5 -o /tmp/ros-source.deb \
    "https://github.com/ros-infrastructure/ros-apt-source/releases/download/${source_version}/ros2-apt-source_${source_version}.${codename}_all.deb"
apt-get install -y -q /tmp/ros-source.deb > /dev/null
apt-get update -q > /dev/null
# Only the packages' own dependencies: a missing one must show.
apt-get install -y -q --no-install-recommends "$debs"/spectra_*.deb "$debs"/spectra-ros_*.deb \
    > /tmp/install.log || { tail -20 /tmp/install.log; fail "the packages do not install"; }

[ -z "${ROS_DISTRO:-}" ] || fail "ROS is sourced already"
spectra-ros --help > /dev/null || fail "spectra-ros does not start in a shell without ROS"
spectra-ros-analyze --bag "$bag" --fields /imu/data.linear_acceleration.z --csv /tmp/z.csv
[ "$(wc -l < /tmp/z.csv)" -eq 61 ] || fail "spectra-ros-analyze read $(wc -l < /tmp/z.csv) lines, not 61"

apt-get install -y -q --no-install-recommends xvfb mesa-vulkan-drivers > /dev/null
export SPECTRA_NO_NATIVE_DIALOGS=1 SPECTRA_NO_DAEMON_DISCOVERY=1 LIBGL_ALWAYS_SOFTWARE=1
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json
SPECTRA_CONFIG_DIR="$(mktemp -d)"
XDG_RUNTIME_DIR="$(mktemp -d)"
export SPECTRA_CONFIG_DIR XDG_RUNTIME_DIR
set +u
. "/opt/ros/$distro/setup.sh"
set -u
for f in /usr/lib/spectra/ros/* /usr/lib/spectra/plugins/libspectra_ros.so; do
    if ldd "$f" | grep "not found"; then fail "$f misses a library"; fi
done
Xvfb :99 -screen 0 1600x1000x24 > /dev/null 2>&1 &
export DISPLAY=:99
for _ in $(seq 50); do
    [ -S /tmp/.X11-unix/X99 ] && break
    sleep 0.1
done

# start <log> <command...>: runs a window for 10 s; it must stay up that long
# and exit by itself, without an error, when it is asked to.
start() {
    local log="$1" code=0
    shift
    timeout -k 10 10 "$@" > "$log" 2>&1 || code=$?
    cat "$log"
    case "$code" in
        124) ;;
        137) fail "$1 did not exit when asked to" ;;
        *) fail "$1 ended early (exit $code)" ;;
    esac
}

# The plugin is installed, but nobody added it to Spectra itself.
start /tmp/plain.log spectra
if grep -q "Native plugin 'ROS 2' loaded" /tmp/plain.log; then fail "spectra loaded the ROS 2 plugin unasked"; fi

start /tmp/spectra-ros.log spectra-ros --bag "$bag"
grep -q "Native plugin 'ROS 2' loaded" /tmp/spectra-ros.log || fail "spectra-ros did not load the ROS 2 plugin"
grep -q "Opened database" /tmp/spectra-ros.log || fail "spectra-ros did not open the bag"

# Switched on in the Plugins panel.
echo '{"enabled_native_plugins": ["ROS 2"]}' > "$SPECTRA_CONFIG_DIR/settings.json"
start /tmp/spectra.log spectra "$bag"
grep -q "Native plugin 'ROS 2' loaded" /tmp/spectra.log || fail "spectra did not load the ROS 2 plugin"
grep -q "Opened database" /tmp/spectra.log || fail "spectra did not open the bag"

# spectra embeds its C++ runtime and the plugin uses the system's: an exception
# while the plugin starts must still end as a message, not as a crash.
ROS_DOMAIN_ID=wrong start /tmp/refused.log spectra
grep -q "Native plugin 'ROS 2' not loaded: plugin refused to start" /tmp/refused.log \
    || fail "a plugin that cannot start is not reported"
echo "spectra-ros smoke test: OK"

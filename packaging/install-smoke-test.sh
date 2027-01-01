#!/bin/sh
#
# Runs install.sh, from a pipe as users do, against the real release and APT
# repository: installs Spectra, starts it, updates it and removes it again.
# For a throw-away system, as root in a container of any distribution:
#   docker run --rm -v "$PWD/packaging:/p:ro" ubuntu:24.04 sh /p/install-smoke-test.sh apt
# or as the user on a Mac:
#   sh packaging/install-smoke-test.sh user
# The argument is what must happen: apt, user (in ~/.local) or refuse.

set -eu
want="$1"
script="$(cd "$(dirname "$0")" && pwd)/install.sh"

fail() {
    echo "::error::install.sh smoke test: $*"
    exit 1
}
expect_gone() { [ ! -e "$1" ] && [ ! -L "$1" ] || fail "$1 is still there"; }

if [ "$want" = refuse ]; then
    if sh -s < "$script"; then fail "it did not refuse this system"; fi
    exit 0
fi

# A plain container: what the user has before the one-line command. Debian only
# gets wget, to try that too.
if [ "$(id -u)" -eq 0 ]; then
    if command -v apt-get > /dev/null; then
        tool=curl
        ! grep -q '^ID=debian' /etc/os-release || tool=wget
        apt-get update -q > /dev/null
        DEBIAN_FRONTEND=noninteractive apt-get install -y -q --no-install-recommends \
            ca-certificates sudo "$tool" > /dev/null
        echo 'tester ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/tester
    fi
    useradd -m tester
    exec su tester -c "sh '$0' $want"
fi
cd "$HOME"

if [ "$want" = apt ]; then
    sh -s < "$script"
    [ "$(command -v spectra)" = /usr/bin/spectra ] || fail "no /usr/bin/spectra"
    spectra --version
    spectra-backend --version
    sh -s < "$script"
    sh -s -- --uninstall < "$script"
    expect_gone /usr/bin/spectra
    expect_gone /etc/apt/sources.list.d/spectra.list
fi

# Everywhere, also where APT would be the default.
options=
[ "$want" != apt ] || options=--user
# shellcheck disable=SC2086
sh -s -- $options < "$script"
bin="$HOME/.local/bin"
"$bin/spectra" --version
"$bin/spectra-backend" --version
# A second run updates it, and does not change to APT.
sh -s < "$script"
[ -L "$bin/spectra" ] || fail "no $bin/spectra after the second run"
expect_gone /etc/apt/sources.list.d/spectra.list
sh -s -- --uninstall < "$script"
expect_gone "$bin/spectra"
expect_gone "$HOME/.local/opt/spectra"
echo "install.sh smoke test ($want): OK"

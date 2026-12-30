#!/usr/bin/env bash
#
# Checks the spectra-dev package: a C++ project finds Spectra with
# find_package() and with pkg-config, builds against it and runs.  Also that
# spectra-dev installs over the spectra package of 0.9.2, which held its files,
# when OLD_DEB is given.  Run it as root in a throw-away container:
#   docker run --rm -v "$PWD:/w" ubuntu:24.04 bash /w/packaging/linux/dev-smoke-test.sh DEB_DIR [OLD_DEB]

set -euo pipefail
debs="$1"
old="${2:-}"
here="$(cd "$(dirname "$0")" && pwd)"
export DEBIAN_FRONTEND=noninteractive

fail() {
    echo "::error::spectra-dev smoke test: $*"
    exit 1
}

echo 'Acquire::Retries "5";' > /etc/apt/apt.conf.d/80-retries
apt-get update -q > /dev/null
if [ -n "$old" ]; then
    apt-get install -y -q --no-install-recommends "$old" > /dev/null
    [ -f /usr/lib/libspectra.a ] || fail "$old is not a package from before spectra-dev"
fi
# Only the packages' own dependencies: a missing one must show.
apt-get install -y -q --no-install-recommends "$debs"/spectra_*.deb "$debs"/spectra-dev_*.deb \
    > /tmp/install.log || { tail -20 /tmp/install.log; fail "the packages do not install"; }
[ -f /usr/lib/libspectra.a ] || fail "no /usr/lib/libspectra.a"

# The release is built with GCC 13, and the C++ runtime of Ubuntu 22.04 is older:
# there a program needs the same compiler, from the toolchain PPA.
if [ "$(. /etc/os-release && echo "$VERSION_ID")" = "22.04" ]; then
    echo "spectra-dev smoke test: OK (installed; not built against on Ubuntu 22.04)"
    exit 0
fi

apt-get install -y -q --no-install-recommends cmake g++ make pkg-config > /dev/null
cp -r "$here/../../tests/consumer" /tmp/consumer
cmake -S /tmp/consumer -B /tmp/consumer/build -DSPECTRA_CONSUMER_INSTALLED_PACKAGE=ON
cmake --build /tmp/consumer/build
/tmp/consumer/build/consumer || fail "the program does not run"

read -r -a flags <<< "$(pkg-config --cflags --libs spectra)"
g++ /tmp/consumer/main.cpp "${flags[@]}" -o /tmp/pkg_config_consumer
/tmp/pkg_config_consumer || fail "the program built with pkg-config does not run"
echo "spectra-dev smoke test: OK"

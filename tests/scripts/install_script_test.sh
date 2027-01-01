#!/usr/bin/env bash
#
# packaging/install.sh without a network: curl, sudo, uname and the like are stubs,
# and the "release" is a folder. packaging/install-smoke-test.sh runs the script
# against the real release.
#   usage: install_script_test.sh <path/to/install.sh>

SCRIPT="$1"
[ -f "$SCRIPT" ] || { echo "usage: $0 <install.sh>" >&2; exit 2; }
SCRIPT="$(cd "$(dirname "$SCRIPT")" && pwd)/$(basename "$SCRIPT")"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/spectra install.XXXXXX")" || exit 2
# macOS has its temporary folders behind a link; the script prints real paths.
WORK="$(cd "$WORK" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
FAILED=0
SITE="$WORK/site"
ETC="$WORK/etc"
mkdir -p "$WORK/stub" "$SITE" "$WORK/home" "$ETC/apt/sources.list.d"

# ─── Stubs ───────────────────────────────────────────────────────────────────

stub() {
    { echo '#!/bin/sh'; cat; } > "$WORK/stub/$1"
    chmod +x "$WORK/stub/$1"
}
# Serves $SITE/<the URL after Spectra/>.
stub curl <<'STUB'
while [ $# -gt 0 ]; do
    case "$1" in
        -o) out="$2"; shift ;;
        https://*) url="$1" ;;
    esac
    shift
done
echo "$url" >> "$TEST_LOG"
cp "$TEST_SITE/${url#*/Spectra/}" "$out" 2> /dev/null || exit 22
STUB
stub sudo <<'STUB'
echo "sudo $*" >> "$TEST_LOG"
case "$1 $*" in
    "install "* | "rm "*) case "$*" in *"$TEST_ETC"*) exec "$@" ;; esac; exit 1 ;;
esac
STUB
stub uname <<'STUB'
case "$1" in -s) echo "${TEST_OS:-Linux}" ;; -m) echo "${TEST_ARCH:-x86_64}" ;; esac
STUB
stub getconf <<'STUB'
[ -n "${TEST_GLIBC-2.39}" ] || exit 1
echo "glibc ${TEST_GLIBC-2.39}"
STUB
stub id <<< 'echo 1000'
stub apt-get <<< 'exit 1'
stub sysctl <<< 'echo "$TEST_ARM64"'
stub sw_vers <<< 'echo 14.7'
stub update-desktop-database <<< 'exit 0'
real_mktemp="$(command -v mktemp)"
stub mktemp <<< "[ -z \"\${TEST_NO_MKTEMP:-}\" ] || exit 1; exec '$real_mktemp' \"\$@\""
# TEST_NO_LINK names the program whose link fails.
stub ln <<< 'case "$*" in *"/${TEST_NO_LINK:-none}") exit 1 ;; esac; exec /bin/ln "$@"'
# Right after the script moved the old version away: TEST_INTERRUPT ends it, and
# TEST_OVERLAP is another copy of it that runs meanwhile, with TEST_OVERLAP_OPTIONS.
# The same signal comes a second time when it puts the old version back.
stub mv <<'STUB'
/bin/mv "$@" || exit
case "$2" in
    */old)
        [ -z "${TEST_INTERRUPT:-}" ] || kill -"$TEST_INTERRUPT" "$PPID"
        [ -z "${TEST_OVERLAP:-}" ] || TEST_OVERLAP='' sh "$TEST_OVERLAP" $TEST_OVERLAP_OPTIONS > "$TEST_LOG.2" 2>&1
        ;;
    */removed) [ -z "${TEST_INTERRUPT:-}" ] || kill -"$TEST_INTERRUPT" "$PPID" ;;
    */opt/spectra)
        case "$1" in */old) [ -z "${TEST_INTERRUPT:-}" ] || kill -"$TEST_INTERRUPT" "$PPID" ;; esac
        ;;
esac
exit 0
STUB

sha256() { if command -v sha256sum > /dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }

# release VERSION [EXIT]: a release whose programs print VERSION and end with EXIT
release() {
    local dir="$SITE/releases/download/v$1" name="Spectra-$1-x86_64.AppImage"
    mkdir -p "$dir"
    cat > "$dir/$name" <<APPIMAGE
#!/bin/sh
[ "\$1" = --appimage-extract ] || exit 3
mkdir -p squashfs-root/usr/bin squashfs-root/usr/share/applications
for p in spectra spectra-backend spectra-window; do
    printf '#!/bin/sh\necho "%s $1"\nexit ${2:-0}\n' "\$p" > "squashfs-root/usr/bin/\$p"
    chmod +x "squashfs-root/usr/bin/\$p"
done
printf '[Desktop Entry]\nName=Spectra\nIcon=spectra\nExec=spectra %%F\n' \
    > squashfs-root/usr/share/applications/spectra.desktop
APPIMAGE
    cp "$dir/$name" "$dir/Spectra-$1-x86_64_ubuntu24.04.AppImage"
    (cd "$dir" && sha256 Spectra-* > SHA256SUMS)
    rm -rf "$SITE/releases/latest"
    mkdir -p "$SITE/releases/latest"
    cp -r "$dir" "$SITE/releases/latest/download"
}
mkdir -p "$SITE/apt"
echo key > "$SITE/apt/spectra-archive-keyring.asc"

# ─── Checks ──────────────────────────────────────────────────────────────────

export TEST_LOG="$WORK/log" TEST_SITE="$SITE" TEST_ETC="$ETC" TEST_ARM64=0
SYSTEM_PATH="$PATH"
fail() {
    printf 'FAIL %s\n' "$*"
    FAILED=1
}
# run [VAR=VALUE...] -- [options]: the script from a pipe; sets OUT and RC
run() {
    local vars=()
    while [ "$1" != -- ]; do vars+=("$1"); shift; done
    shift
    : > "$TEST_LOG"
    OUT="$(env HOME="$WORK/home" PATH="$WORK/stub:$SYSTEM_PATH" \
        SPECTRA_INSTALL_ETC="$ETC" ${vars[@]+"${vars[@]}"} \
        "${TEST_SHELL:-sh}" -s -- "$@" < "$SCRIPT" 2>&1)"
    RC=$?
}
# want NAME EXIT TEXT
want() {
    if [ "$RC" -ne "$2" ] || [[ "$OUT" != *"$3"* ]]; then
        fail "$1: exit $RC (want $2), output:"$'\n'"$OUT"$'\n'"want: $3"
    fi
}
L="$WORK/home/.local"
version_is() { [ "$("$L/bin/spectra" 2>&1)" = "spectra $2" ] || fail "$1: not version $2"; }
nothing_left() {
    [ -z "$(find "$L/opt" -mindepth 1 -maxdepth 1 ! -name spectra)" ] || fail "$1: files left in $L/opt"
}
empty_home() { [ -z "$(find "$WORK/home" ! -type d)" ] || fail "$1: files left: $(find "$WORK/home" ! -type d)"; }

release 1.0.0

# Ubuntu and systems made from it: APT, with the codename of Ubuntu.
printf 'ID=ubuntu\nVERSION_CODENAME=noble\n' > "$ETC/os-release"
LIST="$ETC/apt/sources.list.d/spectra.list"
URL=https://danlil240.github.io/Spectra/apt
installed() { grep -q "sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y -q spectra" "$TEST_LOG"; }
apt_files() { find "$ETC/apt" -type f | sort | while read -r file; do echo "$file:"; cat "$file"; done; }

no_apt_files="$(apt_files)"
run --
want "Ubuntu" 0 "from its APT repository (noble)"
installed || fail "Ubuntu: no apt-get install"
grep -q "^deb \[arch=amd64 signed-by=$ETC/apt/keyrings/[a-z-]*.asc\] $URL noble main\$" "$LIST" \
    || fail "Ubuntu: wrong source list: $(cat "$LIST")"
with_apt_files="$(apt_files)"
# An upgrade of Ubuntu switches the entries of others off.
sed 's/^deb/# deb/' "$LIST" > "$WORK/list" && cp "$WORK/list" "$LIST"
run --
[ "$(apt_files)" = "$with_apt_files" ] || fail "Ubuntu again: $(apt_files)"
run -- --uninstall
want "Ubuntu --uninstall" 0 "Spectra is removed"
grep -q "apt-get remove -y -q spectra" "$TEST_LOG" || fail "Ubuntu --uninstall: no apt-get remove"
[ "$(apt_files)" = "$no_apt_files" ] || fail "Ubuntu --uninstall: files left: $(apt_files)"

# Entries made by hand, as the README says or in another file, are used and stay.
for file in spectra.list my.list my.sources; do
    case "$file" in
        *.list) printf '# my own\ndeb [signed-by=/etc/apt/keyrings/spectra.gpg] %s noble main\n' "$URL" ;;
        *) printf 'Types: deb\nURIs: %s\nSuites: noble\nComponents: main\n' "$URL" ;;
    esac > "$ETC/apt/sources.list.d/$file"
    by_hand="$(apt_files)"
    run --
    want "$file by hand" 0 "$ETC/apt/sources.list.d/$file"
    installed || fail "$file by hand: no apt-get install"
    [ "$(apt_files)" = "$by_hand" ] || fail "$file by hand: changed to $(apt_files)"
    run -- --uninstall
    want "$file by hand, --uninstall" 1 "found no Spectra that this script installed"
    if grep -q sudo "$TEST_LOG"; then fail "$file by hand, --uninstall used sudo"; fi
    [ "$(apt_files)" = "$by_hand" ] || fail "$file by hand, --uninstall: changed to $(apt_files)"
    rm "$ETC/apt/sources.list.d/$file"
done
echo "deb $URL jammy main" > "$LIST"
run --
want "entry for another Ubuntu" 1 "is not for this Ubuntu (noble)"
echo "deb https://example.com/mirror noble main" > "$LIST"
run --
want "another spectra.list" 1 "$LIST is there already"
[ "$(cat "$LIST")" = "deb https://example.com/mirror noble main" ] || fail "another spectra.list was changed"
rm "$LIST"

printf 'ID=linuxmint\nVERSION_CODENAME=xia\nUBUNTU_CODENAME=noble\n' > "$ETC/os-release"
run --
want "Mint" 0 "from its APT repository (noble)"
run -- --uninstall
empty_home "APT"

# One user.
run TEST_NO_LINK=spectra-window -- --user
want "first install, links fail" 1 "cannot write $L/bin/spectra-window"
empty_home "first install, links fail"
nothing_left "first install, links fail"
run -- --user
want "--user on Ubuntu" 0 "Installed spectra 1.0.0"
want "--user: PATH" 0 "export PATH="
version_is "--user" 1.0.0
nothing_left "--user"
if grep -q sudo "$TEST_LOG"; then fail "--user used sudo"; fi
grep -q -F "Exec=\"$L/opt/spectra/usr/bin/spectra\" %F" "$L/share/applications/spectra.desktop" || fail "desktop entry"
[ "$("$L/bin/spectra-backend")" = "spectra-backend 1.0.0" ] || fail "no spectra-backend"

release 1.1.0
run --
want "update stays --user" 0 "Installed spectra 1.1.0"
version_is "update" 1.1.0
nothing_left "update"
run -- --version v1.0.0
want "--version" 0 "Installed spectra 1.0.0"
version_is "--version" 1.0.0

# What goes wrong leaves the installed version as it was.
release 1.2.0
echo "# changed" >> "$SITE/releases/download/v1.2.0/Spectra-1.2.0-x86_64.AppImage"
run --
want "wrong checksum" 1 "is damaged"
release 1.3.0 1
run --
want "does not start" 1 "does not start on this system"
run -- --version 7.7.7
want "no such version" 1 "Is there such a version"
version_is "after errors" 1.0.0
nothing_left "after errors"
release 1.3.1
for signal in INT TERM HUP PIPE; do
    # No shell can catch a signal that was ignored when it started, as INT is in a
    # background job.
    if (sh -c "kill -$signal \$\$"; exit $?) 2> /dev/null; then
        echo "skipped: $signal is ignored here"
        continue
    fi
    run TEST_INTERRUPT=$signal --
    [ "$RC" -gt 128 ] || fail "update ended by $signal: exit $RC, output: $OUT"
    version_is "update ended by $signal" 1.0.0
    nothing_left "update ended by $signal"
done
run TEST_NO_LINK=spectra-window --
[ "$RC" -eq 1 ] || fail "links fail: exit $RC (want 1), output: $OUT"
version_is "links fail" 1.0.0
nothing_left "links fail"

# The system is Ubuntu: without the copy of the user it would be the turn of APT.
for options in "--version 1.0.0" "--uninstall" ""; do
    run TEST_OVERLAP="$SCRIPT" TEST_OVERLAP_OPTIONS="$options" --
    want "update and '$options'" 0 "Installed spectra 1.3.1"
    version_is "update and '$options'" 1.3.1
    grep -q "another installation" "$TEST_LOG.2" || fail "update and '$options': the second one said: $(cat "$TEST_LOG.2")"
    if grep -q sudo "$TEST_LOG"; then fail "update and '$options': the second one used sudo"; fi
    nothing_left "update and '$options'"
done

before="$(find "$WORK/home" | sort)"
run TEST_NO_MKTEMP=1 -- --uninstall
[ "$RC" -eq 1 ] || fail "--uninstall fails: exit $RC (want 1), output: $OUT"
[ "$(find "$WORK/home" | sort)" = "$before" ] || fail "--uninstall fails: it removed something"
run TEST_INTERRUPT=TERM -- --uninstall
[ "$RC" -eq 143 ] || fail "--uninstall interrupted: exit $RC (want 143), output: $OUT"
empty_home "--uninstall interrupted"
nothing_left "--uninstall interrupted"
run -- --user
run -- --uninstall
want "--uninstall" 0 "Spectra is removed"
empty_home "--uninstall"
run -- --uninstall
want "--uninstall twice" 1 "found no Spectra"

# A spectra from somewhere else stays.
release 1.4.0
echo pip > "$L/bin/spectra"
run -- --user
want "spectra from pip" 1 "not from this script"
run -- --uninstall
[ "$(cat "$L/bin/spectra")" = pip ] || fail "the spectra from pip is gone"
rm "$L/bin/spectra"

# So does a menu entry.
entry="$L/share/applications/spectra.desktop"
mkdir -p "${entry%/*}"
echo 'Exec=/my/own/spectra' > "$entry"
run -- --user
want "own menu entry" 0 "Installed spectra 1.4.0"
want "own menu entry" 0 "$entry is not from this script"
[ "$(cat "$entry")" = 'Exec=/my/own/spectra' ] || fail "the own menu entry was overwritten"
run -- --uninstall
[ "$(cat "$entry")" = 'Exec=/my/own/spectra' ] || fail "the own menu entry is gone"
rm -rf "$L/share"
echo "a file, not a folder" > "$L/share"
run -- --user
want "no place for a menu entry" 0 "Installed spectra 1.4.0"
want "no place for a menu entry" 0 "warning: cannot write $entry"
run -- --uninstall
want "no menu entry to remove" 0 "Spectra is removed"
rm "$L/share"

run -- --prefix "$WORK/home/my apps"
want "--prefix" 0 "Installed spectra 1.4.0"
[ "$("$WORK/home/my apps/bin/spectra")" = "spectra 1.4.0" ] || fail "--prefix: does not run"
run -- --prefix "$WORK/home/my apps" --uninstall
empty_home "--prefix"

# The same folder by another name is the same installation.
ln -s "$WORK/home" "$WORK/alias"
cd "$WORK/home" || exit 2
for prefix in .local ./.local/ "$WORK/home//x/../.local" "$WORK/alias/.local"; do
    mkdir -p "$WORK/home/x"
    run -- --prefix "$prefix"
    want "--prefix $prefix" 0 "Installed spectra 1.4.0"
    run --
    want "update after --prefix $prefix" 0 "Installed spectra 1.4.0"
    run -- --uninstall
    want "--uninstall after --prefix $prefix" 0 "Spectra is removed"
    empty_home "--uninstall after --prefix $prefix"
    rm -rf "$L"
done
run HOME="$WORK/alias" PATH="$WORK/alias/.local/bin:$WORK/stub:$SYSTEM_PATH" -- --user
want "home behind a link" 0 "Start it with: spectra"
run -- --uninstall
empty_home "home behind a link"
cd "$WORK" || exit 2

# Systems without a download.
echo 'ID=alpine' > "$ETC/os-release"
run TEST_GLIBC= --
want "musl" 1 "needs a Linux system with glibc"
run TEST_GLIBC=2.31 --
want "old glibc" 1 "needs glibc 2.35 or newer"
run TEST_ARCH=aarch64 --
want "ARM" 1 "no Spectra download for Linux aarch64"
run TEST_OS=Darwin --
want "Intel Mac" 1 "no Spectra app for Intel Macs"
run TEST_OS=Darwin TEST_ARM64=1 --
want "old macOS" 1 "needs macOS 15 or newer"
run -- --nonsense
want "unknown option" 1 "unknown option --nonsense"
run -- --prefix
want "option without a value" 1 "--prefix needs a value"
empty_home "refused"

# Half a download must do nothing.
size="$(wc -c < "$SCRIPT")"
for part in 30 60 90 99; do
    : > "$TEST_LOG"
    head -c $((size * part / 100)) "$SCRIPT" \
        | env HOME="$WORK/home" PATH="$WORK/stub:$SYSTEM_PATH" sh -s -- --user > /dev/null 2>&1
    [ ! -s "$TEST_LOG" ] || fail "$part% of the script did something"
done
empty_home "half a download"

[ "$FAILED" -eq 0 ] && echo "install script: OK"
exit "$FAILED"

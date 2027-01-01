#!/bin/sh
#
# Installs or updates the Spectra app on Linux and macOS:
#
#   curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh
#
# Ubuntu 22.04, 24.04 and 26.04 (x86_64) get the package of Spectra's APT
# repository, which needs sudo. Other Linux systems get the files of the AppImage
# and Macs those of the macOS archive, in ~/.local and without sudo. Downloads are
# checked against the SHA256SUMS of the release. See usage() for the options.
#
# The website serves this file (.github/workflows/deploy-pages.yml), and sh may
# read it from a pipe. So it is POSIX sh, all of it is in functions that the last
# line starts (half a download does nothing), and no program it runs may read stdin.

set -eu

RELEASES=https://github.com/danlil240/Spectra/releases
APT_URL=https://danlil240.github.io/Spectra/apt
# Another folder is for the tests.
ETC="${SPECTRA_INSTALL_ETC:-/etc}"
# The app looks for this file when it says how to update (update_check.cpp).
APT_LIST="$ETC/apt/sources.list.d/spectra.list"
# Not the name that the README uses: a list that names this key is from this script.
APT_KEY="$ETC/apt/keyrings/spectra-install-sh.asc"
PROGRAMS="spectra spectra-backend spectra-window"
BREW_PACKAGES="zstd lz4 vulkan-loader molten-vk"

usage() {
    cat <<'EOF'
Installs or updates the Spectra app.

  curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh
  curl -fsSL https://danlil240.github.io/Spectra/install.sh | sh -s -- [options]

  --user         install for this user only, without sudo (also on Ubuntu)
  --prefix DIR   install into DIR instead of ~/.local; implies --user
  --version X    install version X (0.9.1 or newer); implies --user
  --uninstall    remove what this script installed; your settings stay
  --help         show this text
EOF
}

say() { printf '%s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*" >&2; }
die() {
    printf 'error: %s\n' "$*" >&2
    exit 1
}
has() { command -v "$1" > /dev/null 2>&1; }

# fetch URL FILE
fetch() {
    if has curl; then
        curl -fsSL --proto '=https' --retry 3 -o "$2" "$1" < /dev/null
    elif has wget; then
        wget -q -O "$2" "$1" < /dev/null
    else
        die "this needs curl or wget"
    fi
}

# The value of NAME in os-release: os_release NAME
os_release() {
    (
        eval "$1="
        # shellcheck disable=SC1091
        [ ! -r "$ETC/os-release" ] || . "$ETC/os-release"
        eval "printf '%s' \"\${$1:-}\""
    )
}

# at_least A B: whether version A (MAJOR.MINOR) is B or newer
at_least() {
    [ "${1%%.*}" -gt "${2%%.*}" ] \
        || { [ "${1%%.*}" -eq "${2%%.*}" ] && [ "${1#*.}" -ge "${2#*.}" ]; }
}

# ─── APT ─────────────────────────────────────────────────────────────────────

# The Ubuntu release whose packages fit this system (also Mint, Pop!_OS, ...), or
# nothing.
apt_codename() {
    [ "$(uname -s) $(uname -m)" = "Linux x86_64" ] && has apt-get || return 0
    codename="$(os_release UBUNTU_CODENAME)"
    [ -n "$codename" ] || codename="$(os_release VERSION_CODENAME)"
    case "$codename" in
        jammy | noble | resolute) printf '%s' "$codename" ;;
    esac
}

can_be_root() { [ "$(id -u)" -eq 0 ] || has sudo; }

as_root() {
    if [ "$(id -u)" -eq 0 ]; then
        "$@" < /dev/null
    else
        # sudo asks for the password on the terminal, not on stdin.
        sudo "$@" < /dev/null
    fi
}

install_apt() {
    say "Installing Spectra from its APT repository ($1)."
    [ "$(id -u)" -eq 0 ] || say "This uses sudo. To install without it: --user"
    by_hand="$(apt_entry_by_hand)"
    if is_our_apt_list || [ -z "$by_hand" ]; then
        write_apt_files "$1"
    else
        say "Using the entry for it in $by_hand."
        grep -v '^[[:space:]]*#' "$by_hand" | grep -q -w "$1" \
            || die "the entry in $by_hand is not for this Ubuntu ($1). Correct or remove it, then run this again"
    fi
    # Some other repository of this system may be broken: that is no reason to stop.
    as_root apt-get update -q || warn "apt-get update reported a problem (see above)"
    as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y -q spectra \
        || die "apt could not install Spectra (see above)"
    say "Installed $(/usr/bin/spectra --version). Updates come with: sudo apt update && sudo apt upgrade"
    check_path /usr/bin
}

# The first file with an entry for Spectra's repository that is not from this
# script, or nothing. Files with other endings are not read by APT.
apt_entry_by_hand() {
    for file in "$ETC/apt/sources.list" "$ETC"/apt/sources.list.d/*.list "$ETC"/apt/sources.list.d/*.sources; do
        if [ "$file" = "$APT_LIST" ] && is_our_apt_list; then continue; fi
        if grep -q -s "^[^#]*$APT_URL" "$file"; then
            printf '%s' "$file"
            return 0
        fi
    done
}

# write_apt_files CODENAME
write_apt_files() {
    if [ -e "$APT_LIST" ] && ! is_our_apt_list; then
        die "$APT_LIST is there already, and not from this script. Remove it, or install with --user"
    fi
    WORK="$(mktemp -d)"
    fetch "$APT_URL/spectra-archive-keyring.asc" "$WORK/key" || die "cannot download the signing key"
    echo "deb [arch=amd64 signed-by=$APT_KEY] $APT_URL $1 main" > "$WORK/list"
    as_root install -d -m 0755 "${APT_KEY%/*}" \
        || die "no administrator rights. To install without them: --user"
    as_root install -m 0644 "$WORK/key" "$APT_KEY"
    as_root install -m 0644 "$WORK/list" "$APT_LIST"
}

is_our_apt_list() { grep -q -s -F "signed-by=$APT_KEY]" "$APT_LIST"; }

uninstall_apt() {
    say "Removing the Spectra package and its APT repository."
    as_root env DEBIAN_FRONTEND=noninteractive apt-get remove -y -q spectra \
        || die "apt could not remove Spectra (see above)"
    as_root rm -f "$APT_LIST" "$APT_KEY"
}

# ─── One user ────────────────────────────────────────────────────────────────

# Sets the folders from PREFIX. Links and the menu entry have its real path, or a
# later run with another name for it (./x, a link) would not know them as ours.
set_folders() {
    [ ! -d "$PREFIX" ] || PREFIX="$(cd "$PREFIX" && pwd -P)" || die "cannot open $PREFIX"
    PREFIX="${PREFIX%/}"
    APP="$PREFIX/opt/spectra"
    DESKTOP_ENTRY="$PREFIX/share/applications/spectra.desktop"
}

# One run at a time may change $PREFIX; clean_up ends the lock. (macOS has no flock.)
lock() {
    [ -z "$LOCK" ] || return 0
    mkdir -p "${APP%/*}" || die "cannot write ${APP%/*}"
    lock="${APP%/*}/.spectra-install.lock"
    if ! mkdir "$lock" 2> /dev/null; then
        [ -d "$lock" ] || die "cannot write ${APP%/*}"
        die "another installation into $PREFIX is running. If that is not so, remove $lock"
    fi
    LOCK="$lock"
}

# Whether $1 is a link into our folder.
is_our_link() {
    [ -L "$1" ] || return 1
    case "$(readlink "$1")" in
        "$APP"/*) return 0 ;;
    esac
    return 1
}

# Sets ASSET_PATTERN, the download for this system (with VERSION in it), or stops.
choose_asset() {
    case "$(uname -s) $(uname -m)" in
        "Linux x86_64")
            glibc="$(getconf GNU_LIBC_VERSION 2> /dev/null | sed -n 's/^glibc \([0-9]*\.[0-9]*\).*/\1/p')"
            [ -n "$glibc" ] || die "Spectra needs a Linux system with glibc; this one has another C library"
            at_least "$glibc" 2.35 \
                || die "Spectra needs glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36); this system has $glibc"
            ASSET_PATTERN=Spectra-VERSION-x86_64.AppImage
            ;;
        Darwin\ *)
            # uname says x86_64 in a terminal that runs under Rosetta.
            [ "$(sysctl -n hw.optional.arm64 2> /dev/null)" = 1 ] \
                || die "there is no Spectra app for Intel Macs. The Python package has one: pip install spectra-plot"
            macos="$(sw_vers -productVersion)"
            [ "${macos%%.*}" -ge 15 ] || die "Spectra needs macOS 15 or newer; this is macOS $macos"
            ASSET_PATTERN=spectra-VERSION-Darwin.tar.gz
            ;;
        *)
            die "there is no Spectra download for $(uname -s) $(uname -m). To build it: https://github.com/danlil240/Spectra#build-from-source"
            ;;
    esac
}

# The macOS programs load these libraries from Homebrew's folder.
install_brew_packages() {
    brew=/opt/homebrew/bin/brew
    [ -x "$brew" ] || die "Spectra on macOS needs libraries from Homebrew. Install it from https://brew.sh, then run this again"
    missing=
    for package in $BREW_PACKAGES; do
        "$brew" list --formula "$package" > /dev/null 2>&1 < /dev/null || missing="$missing $package"
    done
    [ -n "$missing" ] || return 0
    say "Installing with Homebrew:$missing"
    # shellcheck disable=SC2086
    "$brew" install $missing < /dev/null || die "Homebrew could not install:$missing"
}

sha256_of() {
    if has sha256sum; then
        sha256sum "$1"
    else
        shasum -a 256 "$1"
    fi | cut -d' ' -f1
}

# install_user VERSION: the newest version when that is empty
install_user() {
    choose_asset
    mkdir -p "$PREFIX" || die "cannot write $PREFIX"
    set_folders
    lock
    for program in $PROGRAMS; do
        link="$PREFIX/bin/$program"
        if { [ -e "$link" ] || [ -L "$link" ]; } && ! is_our_link "$link"; then
            die "$link is there already, and not from this script (from pip, perhaps). Remove it, or install elsewhere with --prefix DIR"
        fi
    done
    if [ -e "$APP" ] && [ ! -f "$APP/$MARKER" ]; then
        die "$APP is there already, and not from this script"
    fi
    [ "$(uname -s)" != Darwin ] || install_brew_packages

    mkdir -p "$PREFIX/bin"
    # Next to the final place, so that moving it there is one rename.
    WORK="$(mktemp -d "${APP%/*}/.spectra-install.XXXXXX")"

    url="$RELEASES/latest/download"
    [ -z "$1" ] || url="$RELEASES/download/v$1"
    fetch "$url/SHA256SUMS" "$WORK/SHA256SUMS" \
        || die "cannot download $url/SHA256SUMS. Is there such a version, and a connection?"
    # "<sha256>  <file>", and the file's name has the version.
    pattern="$(printf '%s' "$ASSET_PATTERN" | sed -e 's/\./\\./g' -e 's/VERSION/[0-9][0-9A-Za-z.]*/')"
    line="$(grep -E "^[0-9a-f]{64} [ *]$pattern\$" "$WORK/SHA256SUMS")" \
        || die "this release of Spectra has no $ASSET_PATTERN. See $RELEASES"
    want="${line%% *}"
    asset="${line#* ?}"
    version="${asset#"${ASSET_PATTERN%%VERSION*}"}"
    version="${version%"${ASSET_PATTERN#*VERSION}"}"

    if [ -f "$APP/$MARKER" ] && [ "$(cat "$APP/$MARKER")" = "$version" ]; then
        say "Reinstalling Spectra $version in $PREFIX."
    else
        say "Installing Spectra $version in $PREFIX."
    fi
    # Not from latest/: a release may appear between the two downloads.
    fetch "$RELEASES/download/v$version/$asset" "$WORK/$asset" || die "cannot download $asset"
    got="$(sha256_of "$WORK/$asset")"
    [ "$got" = "$want" ] || die "$asset is damaged: its SHA-256 is $got, not $want. Nothing was changed"

    case "$asset" in
        *.AppImage)
            # Unpacked it needs no FUSE, and spectra-backend can be started too.
            chmod +x "$WORK/$asset"
            (cd "$WORK" && "./$asset" --appimage-extract > /dev/null < /dev/null) || die "cannot unpack $asset"
            mv "$WORK/squashfs-root" "$WORK/new"
            ;;
        *.tar.gz)
            mkdir "$WORK/new"
            tar -xzf "$WORK/$asset" -C "$WORK/new" --strip-components=1 || die "cannot unpack $asset"
            ;;
    esac
    bin=bin
    [ ! -d "$WORK/new/usr/bin" ] || bin=usr/bin
    "$WORK/new/$bin/spectra" --version > /dev/null < /dev/null \
        || die "Spectra $version does not start on this system (see above). Nothing was changed"
    echo "$version" > "$WORK/new/$MARKER"

    # From here until DONE, clean_up undoes it all.
    if [ -e "$APP" ]; then
        mv "$APP" "$WORK/old"
    else
        UNDO=1
    fi
    mv "$WORK/new" "$APP" || die "cannot write $APP"
    for program in $PROGRAMS; do
        ln -sf "$APP/$bin/$program" "$PREFIX/bin/$program" || die "cannot write $PREFIX/bin/$program"
    done
    DONE=1
    [ "$(uname -s)" = Darwin ] || install_desktop_entry
    say "Installed $("$PREFIX/bin/spectra" --version < /dev/null). To update, run this script again with the same options."
    check_path "$PREFIX/bin"
}

is_our_desktop_entry() { grep -q -s -F "Exec=\"$APP/" "$DESKTOP_ENTRY"; }

# Spectra in the menu of the desktop.
install_desktop_entry() {
    if { [ -e "$DESKTOP_ENTRY" ] || [ -L "$DESKTOP_ENTRY" ]; } && ! is_our_desktop_entry; then
        warn "$DESKTOP_ENTRY is not from this script, so it stays as it is"
        return 0
    fi
    {
        grep -v -e '^Exec=' -e '^Icon=' "$APP/usr/share/applications/spectra.desktop"
        printf 'Exec="%s" %%F\n' "$APP/$bin/spectra"
        printf 'Icon=%s\n' "$APP/usr/share/icons/hicolor/256x256/apps/spectra.png"
    } > "$WORK/entry"
    # Spectra works without it.
    if ! { mkdir -p "${DESKTOP_ENTRY%/*}" && mv -f "$WORK/entry" "$DESKTOP_ENTRY"; } 2> /dev/null; then
        warn "cannot write $DESKTOP_ENTRY, so Spectra is not in the menu"
        return 0
    fi
    ! has update-desktop-database || update-desktop-database -q "${DESKTOP_ENTRY%/*}" 2> /dev/null || true
}

uninstall_user() {
    lock
    say "Removing Spectra from $PREFIX."
    WORK="$(mktemp -d "${APP%/*}/.spectra-install.XXXXXX")" || die "cannot write ${APP%/*}"
    # One rename, so that half a folder never stays; clean_up deletes it, and does
    # the rest when this is interrupted.
    UNDO=1
    mv "$APP" "$WORK/removed" || die "cannot remove $APP"
    remove_links
}

# ─────────────────────────────────────────────────────────────────────────────

# check_path DIR: whether the shell finds the spectra in DIR
check_path() {
    found="$(command -v spectra || true)"
    if [ -n "$found" ] && [ "$(cd "$(dirname "$found")" 2> /dev/null && pwd -P)" = "$(cd "$1" && pwd -P)" ]; then
        say "Start it with: spectra"
        return 0
    fi
    [ -z "$found" ] || warn "the command spectra starts another copy, $found"
    say "Start it with: $1/spectra"
    case ":$PATH:" in
        *":$1:"*) ;;
        *) say "For the command spectra, add this line to your shell's startup file (~/.bashrc, ~/.zshrc):
  export PATH=\"$1:\$PATH\"" ;;
    esac
}

uninstall() {
    removed=
    if [ -f "$APP/$MARKER" ]; then
        uninstall_user
        removed=1
    fi
    if [ -n "$removed" ]; then
        # The package is for all users of this computer, and may not be meant.
        ! is_our_apt_list || say "The package of Spectra from APT stays. To remove it too, run this again."
    elif [ -z "$USER_ONLY" ] && is_our_apt_list; then
        uninstall_apt
        removed=1
    fi
    if [ -z "$removed" ]; then
        [ -n "$USER_ONLY" ] || [ ! -e /usr/bin/spectra ] \
            || say "There is a package of Spectra. To remove it: sudo apt remove spectra"
        die "found no Spectra that this script installed"
    fi
    say "Spectra is removed. Your settings are still in ~/.config/spectra."
}

# The links to the app and its menu entry.
remove_links() {
    for program in $PROGRAMS; do
        ! is_our_link "$PREFIX/bin/$program" || rm -f "$PREFIX/bin/$program"
    done
    ! is_our_desktop_entry || rm -f "$DESKTOP_ENTRY"
}

# At every end of the script, also an interrupted one.
clean_up() {
    trap '' INT TERM HUP PIPE
    set +e
    # A first installation that did not get to its end, or the end of an uninstall.
    if [ -n "$UNDO" ] && [ -z "$DONE" ]; then
        if [ ! -e "$APP" ] || mv "$APP" "$WORK/failed"; then remove_links; fi
    fi
    if [ -n "$WORK" ] && [ -z "$DONE" ] && [ -e "$WORK/old" ]; then
        if ! { { [ ! -e "$APP" ] || mv "$APP" "$WORK/failed"; } && mv "$WORK/old" "$APP"; }; then
            warn "the version of Spectra that was installed is now in $WORK/old"
            WORK=
        fi
    fi
    [ -z "$WORK" ] || rm -rf "$WORK"
    [ -z "$LOCK" ] || rmdir "$LOCK"
}

main() {
    PREFIX=
    USER_ONLY=
    version=
    action=install
    while [ $# -gt 0 ]; do
        case "$1" in
            --user) USER_ONLY=1 ;;
            --prefix | --version)
                [ $# -ge 2 ] && [ -n "$2" ] || die "$1 needs a value"
                USER_ONLY=1
                if [ "$1" = --prefix ]; then PREFIX="$2"; else version="${2#v}"; fi
                shift
                ;;
            --uninstall) action=uninstall ;;
            -h | --help)
                usage
                exit 0
                ;;
            *) die "unknown option $1 (see --help)" ;;
        esac
        shift
    done
    case "$version" in
        *[!0-9A-Za-z.]*) die "$version is not a version" ;;
    esac
    [ -n "$PREFIX" ] || PREFIX="${HOME:?}/.local"
    case "$PREFIX" in
        /*) ;;
        *) PREFIX="$(pwd)/$PREFIX" ;;
    esac
    set_folders
    MARKER=.installed-by-install-sh

    WORK=
    LOCK=
    UNDO=
    DONE=
    trap clean_up EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 141' PIPE
    trap 'exit 143' TERM

    # Before looking for an installation: another run may just have moved it away.
    [ ! -w "${APP%/*}" ] || lock
    if [ "$action" = uninstall ]; then
        uninstall
        return 0
    fi
    # An update stays the kind of installation that it is.
    [ ! -f "$APP/$MARKER" ] || USER_ONLY=1
    codename=
    [ -n "$USER_ONLY" ] || codename="$(apt_codename)"
    if [ -n "$codename" ] && can_be_root; then
        install_apt "$codename"
    else
        install_user "$version"
    fi
}

main "$@"

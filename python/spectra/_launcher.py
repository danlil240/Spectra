"""Auto-launch spectra-backend daemon if not already running."""

import os
import platform as _platform
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from typing import IO, Iterable, Optional

from ._log import log

_IS_WINDOWS = _platform.system() == "Windows"

LOCAL_HAS_NO_WINDOWS = (
    "This session draws in the Python process (transport='local') and has no windows. "
    "Save the figure with savefig() or show it in a notebook, or use a session with "
    "the Spectra backend."
)


def default_transport() -> str:
    """How Session() draws when it is not told: "socket" (a backend process) or "local"."""
    return os.environ.get("SPECTRA_TRANSPORT") or "socket"


def _runtime_socket_dir() -> str:
    """Directory the C++ side (daemon + inproc broker) places broker sockets in."""
    if _IS_WINDOWS:
        # TMP before TEMP, as in std::filesystem::temp_directory_path().
        temp = (
            os.environ.get("TMP")
            or os.environ.get("TEMP")
            or os.path.join(os.path.expanduser("~"), "AppData", "Local", "Temp")
        )
        return os.path.join(temp, "spectra")
    # Mirrors spectra::ipc::runtime_dir() in src/ipc/transport.cpp:
    # $XDG_RUNTIME_DIR when a `spectra-<pid>.sock` path fits in
    # sockaddr_un.sun_path, else std::filesystem::temp_directory_path()
    # ($TMPDIR, falling back to /tmp).
    xdg = os.environ.get("XDG_RUNTIME_DIR")
    if xdg:
        worst_case = os.path.join(xdg, "spectra-4194304.sock")
        if _socket_path_fits(worst_case):
            return xdg
        log.debug(
            "launcher XDG_RUNTIME_DIR too long for a UNIX socket (%d bytes), using temp dir",
            len(xdg),
        )
    return _posix_temp_dir()


def _posix_temp_dir() -> str:
    """Equivalent of libstdc++/libc++ std::filesystem::temp_directory_path()."""
    for var in ("TMPDIR", "TMP", "TEMP", "TEMPDIR"):
        val = os.environ.get(var)
        if val:
            if os.path.isdir(val):
                return val.rstrip("/") or "/"
            break  # C++ reports an error for an invalid first match; fall back
    return "/tmp" if os.path.isdir("/tmp") else tempfile.gettempdir()


def _sun_path_max() -> int:
    """Usable bytes in sockaddr_un.sun_path (incl. NUL): 108 Linux and Windows, 104 BSD/macOS."""
    return 108 if sys.platform.startswith(("linux", "win")) else 104


def _socket_path_fits(path: str) -> bool:
    return len(os.fsencode(path)) < _sun_path_max()


def _broker_sockets() -> set:
    """Paths of the `spectra-*.sock` files in the runtime dir, live or not."""
    dir_ = _runtime_socket_dir()
    try:
        names = os.listdir(dir_)
        shared = not _IS_WINDOWS and bool(os.stat(dir_).st_mode & 0o022)
    except OSError:
        return set()
    # `spectra-auto-<pid>.sock` is the UI automation server, not a topic broker.
    paths = {
        os.path.join(dir_, name)
        for name in names
        if name.startswith("spectra-")
        and name.endswith(".sock")
        and not name.startswith("spectra-auto-")
    }
    return {path for path in paths if not _left_by_another(path)} if shared else paths


def _left_by_another(path: str) -> bool:
    """Whether another account made this file.  In a directory that others can write
    to, such as /tmp, it may pose as a backend.  (Windows: Transport.connect() asks.)"""
    try:
        foreign = os.lstat(path).st_uid != os.geteuid()
    except OSError:
        return True
    if foreign:
        log.debug("launcher ignores %s: it belongs to another account", path)
    return foreign


def _newest_first(paths: Iterable[str]) -> list[str]:
    candidates = []
    for full in paths:
        try:
            candidates.append((os.path.getmtime(full), full))
        except OSError:
            continue
    return [full for _, full in sorted(candidates, reverse=True)]


def _discover_live_brokers(
    exclude: Optional[Iterable[str]] = None, limit: Optional[int] = None
) -> list[str]:
    """Return live `spectra-*.sock` entries in the runtime dir, newest first,
    at most *limit* of them (the probe of a live one takes a moment).

    Mirrors the C++ Publisher discovery (`src/ipc/publisher_client.cpp`) and
    the inproc daemon-attach logic (`src/app/main.cpp`): scan the flat runtime
    directory for `spectra-<pid>.sock` entries newest first and keep entries
    that respond to a connect probe.
    """
    live = []
    for path in _newest_first(_broker_sockets() - set(exclude or ())):
        if limit is not None and len(live) >= limit:
            break
        if _can_connect(path):
            log.debug("launcher discovered live broker at %s", path)
            live.append(path)
    return live


def _discover_live_broker(exclude: Optional[Iterable[str]] = None) -> Optional[str]:
    """Return the newest live `spectra-*.sock` in the runtime dir, or None."""
    brokers = _discover_live_brokers(exclude, limit=1)
    return brokers[0] if brokers else None


def resolve_socket_candidates(explicit: Optional[str] = None) -> list[str]:
    """Resolve candidate broker socket paths, ordered by preference.

    They are not probed, which takes a moment for each: the handshake that the
    publisher does with a candidate tells whether it lives.
    """
    if explicit:
        return [explicit]

    env_sock = os.environ.get("SPECTRA_SOCKET")
    if env_sock:
        return [env_sock]

    return _newest_first(_broker_sockets())


def resolve_socket_path(explicit: Optional[str] = None) -> str:
    """Resolve the broker socket path.

    Priority (matches the C++ Publisher in ``src/ipc/publisher_client.cpp``):

    1. Explicit path passed by the caller.
    2. ``$SPECTRA_SOCKET`` environment variable.
    3. Newest live ``spectra-<pid>.sock`` in the runtime dir (daemon *or*
       in-process app broker).
    4. Empty string sentinel — meaning "no broker yet". ``ensure_backend()``
       will launch one and discover its socket path.
    """
    # No live broker yet: an empty sentinel; ensure_backend() will launch one
    # and report the path it ended up on.
    return explicit or os.environ.get("SPECTRA_SOCKET") or _discover_live_broker() or ""


def _can_connect(path: str) -> bool:
    """Check if a backend is already listening and responsive on the socket.

    Connects, then does a non-blocking recv peek to detect backends that
    accept-then-immediately-close (shutting down).
    """
    import socket as _socket

    from ._transport import connect_unix_socket, readable

    try:
        s = connect_unix_socket(path, 1.0)
        # Peek for immediate close/reset — a healthy backend won't send
        # anything until it receives HELLO, so readable here means EOF/reset.
        if readable(s, 0.05):
            data = s.recv(1, _socket.MSG_PEEK)
            if not data:
                # Server accepted then immediately closed — dying backend
                s.close()
                return False
        s.close()
        log.debug("launcher _can_connect: healthy backend at %s", path)
        return True
    except OSError:
        log.debug("launcher _can_connect: unavailable %s", path)
        return False


def _is_socket(st: os.stat_result) -> bool:
    if _IS_WINDOWS:
        return getattr(st, "st_reparse_tag", 0) == 0x80000023  # IO_REPARSE_TAG_AF_UNIX
    return stat.S_ISSOCK(st.st_mode)


def _is_native_binary(path: str) -> bool:
    """Return True if *path* looks like a compiled (ELF / Mach-O / PE) executable
    rather than a script wrapper (e.g. the pip-installed console_scripts shim).
    """
    try:
        with open(path, "rb") as f:
            magic = f.read(4)
        # ELF: \x7fELF  |  Mach-O: \xfe\xed\xfa\xce / \xcf\xfa\xed\xfe
        # PE (Windows): MZ
        return (
            magic[:4] == b"\x7fELF"
            or magic[:4] in (
                b"\xfe\xed\xfa\xce",
                b"\xfe\xed\xfa\xcf",
                b"\xcf\xfa\xed\xfe",
                b"\xce\xfa\xed\xfe",
            )
            or magic[:2] == b"MZ"
        )
    except OSError:
        return False


def _find_backend_binary() -> Optional[str]:
    """Find the spectra-backend binary.

    Search order:
    1. $SPECTRA_BACKEND_PATH env var
    2. Bundled binary inside pip-installed package (_bin/spectra-backend[.exe])
    3. Heuristic: common build directories relative to project root
    4. System PATH (filtered — skips script wrappers to avoid exec loops)
    5. Previously downloaded binary in the user cache, only if it matches the
       installed package version and passes its SHA-256 manifest check
       (see ``spectra._download``)
    """
    _exe = ".exe" if _IS_WINDOWS else ""

    # 1. Explicit env var
    env_path = os.environ.get("SPECTRA_BACKEND_PATH")
    if env_path and os.path.isfile(env_path) and os.access(env_path, os.X_OK):
        log.debug("launcher backend binary via env: %s", env_path)
        return env_path
    if env_path:
        import warnings

        warnings.warn(
            f"SPECTRA_BACKEND_PATH={env_path!r} is not an executable file; "
            "looking for spectra-backend elsewhere",
            RuntimeWarning,
            stacklevel=2,
        )

    # 2. Bundled binary (pip install spectra-plot ships backend in _bin/)
    pkg_dir = os.path.dirname(os.path.abspath(__file__))
    bundled = os.path.join(pkg_dir, "_bin", f"spectra-backend{_exe}")
    if os.path.isfile(bundled) and os.access(bundled, os.X_OK):
        log.debug("launcher backend binary bundled: %s", bundled)
        return bundled

    # 3. Heuristic: look in common build directories relative to the project root.
    # The Python package lives at <project>/python/spectra/, so project root is ../../
    # Checked BEFORE system PATH so a freshly-built local binary is preferred
    # over a potentially stale installed one.
    project_root = os.path.normpath(os.path.join(pkg_dir, "..", ".."))
    for build_dir in ("build", "build_release", "build_debug", "build_asan",
                       "cmake-build-debug", "cmake-build-release", "out/build"):
        candidate = os.path.join(project_root, build_dir, f"spectra-backend{_exe}")
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            log.debug("launcher backend binary from build dir: %s", candidate)
            return candidate

    # 4. System PATH (fallback — may find stale installed binaries).
    #    Skip script wrappers (e.g. the pip console_scripts shim) to avoid
    #    an infinite os.execv loop where the wrapper calls _find_backend_binary
    #    which finds the wrapper again.
    found = shutil.which("spectra-backend")
    if found and _is_native_binary(found):
        log.debug("launcher backend binary from PATH: %s", found)
        return found

    # 5. Previously downloaded binary in user cache
    from ._download import find_cached_backend
    cached = find_cached_backend()
    if cached:
        log.debug("launcher backend binary from cache: %s", cached)
        return cached

    log.debug("launcher backend binary not found")
    return None


def ensure_backend(
    socket_path: str, timeout: float = 10.0, exclude: Optional[Iterable[str]] = None
) -> str:
    """Ensure a backend is running. Returns the socket path actually in use.

    Behaviour:

    * If ``socket_path`` is non-empty and a backend is already listening
      there, return it unchanged.
    * If ``socket_path`` is non-empty but nothing is listening, launch
      ``spectra-backend --socket <socket_path>`` and wait for it.
    * If ``socket_path`` is empty (no pinned path and no live broker was
      discovered), launch ``spectra-backend`` without a ``--socket`` argument
      so it picks its default ``$XDG_RUNTIME_DIR/spectra-<daemon_pid>.sock``,
      poll the runtime directory until a live broker appears, and return
      its path.

    ``exclude`` lists discovered sockets the caller already rejected (for
    example an in-process app's topic broker, which cannot host figures).
    They are never reused, and a fresh backend is launched instead.
    """
    skip = set(exclude or ())
    if socket_path in skip:
        socket_path = ""
    if socket_path and _can_connect(socket_path):
        log.info("launcher reusing existing backend socket=%s", socket_path)
        return socket_path

    # A live broker may have appeared between resolve_socket_path() and now —
    # e.g. the user just launched an inproc Spectra app in another terminal.
    rediscovered = _discover_live_broker(skip)
    if rediscovered and (not socket_path or rediscovered == socket_path):
        log.info("launcher attaching to live broker socket=%s", rediscovered)
        return rediscovered

    binary = _find_backend_binary()
    if binary is None:
        _dl_hint = ""
        from ._download import auto_download_enabled

        if auto_download_enabled():
            # Explicit opt-in (SPECTRA_AUTO_DOWNLOAD=1): fetch the release that
            # matches this package version, verified against SHA256SUMS.
            try:
                from ._download import download_backend

                log.info("launcher attempting verified backend download")
                download_backend()
                binary = _find_backend_binary()
            except Exception as dl_err:
                _dl_hint = f"\nVerified download failed: {dl_err}"
        else:
            _dl_hint = (
                "\nTo fetch a checksum-verified pre-built backend for this version, run "
                "`spectra-backend --download` (or set SPECTRA_AUTO_DOWNLOAD=1)."
            )
        if binary is None:
            raise RuntimeError(
                "spectra-backend binary not found. "
                "Install a spectra-plot platform wheel (bundles the binaries), "
                "set SPECTRA_BACKEND_PATH, or build with CMake "
                "(cmake -B build -DSPECTRA_RUNTIME_MODE=multiproc)."
                + _dl_hint
            )

    if socket_path and not _socket_path_fits(socket_path):
        raise RuntimeError(
            f"Socket path is too long for a UNIX domain socket "
            f"({len(os.fsencode(socket_path))} bytes, limit {_sun_path_max() - 1}): "
            f"{socket_path}\nUse a shorter SPECTRA_SOCKET / XDG_RUNTIME_DIR."
        )

    if not socket_path and not _IS_WINDOWS:
        xdg = os.environ.get("XDG_RUNTIME_DIR")
        if xdg and _runtime_socket_dir() != xdg:
            # XDG_RUNTIME_DIR is too long: the daemon's default path would not
            # fit sun_path. Pin a short path in the fallback dir instead.
            socket_path = os.path.join(_runtime_socket_dir(), f"spectra-{os.getpid()}.sock")
            log.info("launcher XDG_RUNTIME_DIR too long, pinning socket=%s", socket_path)

    # Ensure socket directory exists (only meaningful when we have a path).
    if socket_path:
        sock_dir = os.path.dirname(socket_path)
        if sock_dir:
            os.makedirs(sock_dir, mode=0o700, exist_ok=True)

        # Remove stale socket file — NEVER unlink a regular file, symlink, or directory.
        if os.path.lexists(socket_path):
            try:
                st = os.lstat(socket_path)
            except OSError:
                st = None
            if st is not None:
                if not _is_socket(st):
                    raise RuntimeError(
                        f"Refusing to overwrite non-socket path {socket_path!r}; "
                        "check SPECTRA_SOCKET."
                    )
                try:
                    log.debug("launcher removing stale socket: %s", socket_path)
                    os.unlink(socket_path)
                except OSError:
                    pass

    # Launch backend. Its stderr goes to a file (never an unread PIPE: a
    # long-lived daemon would block once the pipe buffer fills) so that a
    # startup failure can be reported with the backend's own error message.
    # The temporary one has no name, or loses it with the backend (Windows), so
    # logs do not pile up; set SPECTRA_DEBUG_LOG to keep the backend's.
    _debug_log = os.environ.get("SPECTRA_DEBUG_LOG")
    _stderr_target = open(_debug_log, "w+b") if _debug_log else tempfile.TemporaryFile()
    popen_kwargs: dict = dict(
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=_stderr_target,
    )
    if _IS_WINDOWS:
        # CREATE_NO_WINDOW (0x08000000) hides the console window.
        # CREATE_NEW_PROCESS_GROUP (0x200) detaches from the parent group.
        popen_kwargs["creationflags"] = 0x08000000 | 0x00000200
    else:
        popen_kwargs["start_new_session"] = True

    # Snapshot existing broker sockets so we can identify the newly-launched
    # daemon's socket when --socket is not pinned.
    pre_existing = set() if socket_path else _broker_sockets()

    # --idle-exit: the daemon we start ends itself once the last window is
    # closed and no Python client is connected, so nothing outlives a script
    # that only saved files.  A daemon started by hand stays up as a broker.
    argv = [binary, "--idle-exit"]
    if socket_path:
        argv += ["--socket", socket_path]
    with _stderr_target:
        proc = subprocess.Popen(argv, **popen_kwargs)
        log.info(
            "launcher started backend pid=%s binary=%s socket=%s",
            proc.pid, binary, socket_path or "<default>",
        )

        # Wait for socket to appear and be connectable.
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if socket_path:
                candidates = [socket_path]
            else:
                # Find a newly-created spectra-*.sock that wasn't there before.
                candidates = sorted(_broker_sockets() - pre_existing)
            for path in candidates:
                if _can_connect(path):
                    log.info("launcher backend ready socket=%s", path)
                    return path
            # If the process already exited, don't keep waiting
            if proc.poll() is not None:
                break
            time.sleep(0.05)

        exit_code = proc.poll()
        stderr_text = _read_tail(_stderr_target)

    if exit_code is not None:
        what = f"spectra-backend exited during startup with code {exit_code}"
    else:
        what = f"spectra-backend did not start within {timeout}s"
    hint = ""
    if stderr_text:
        hint = f"\nBackend stderr:\n{stderr_text}"
    shown_socket = socket_path or os.path.join(_runtime_socket_dir(), "spectra-<pid>.sock")
    raise RuntimeError(f"{what}.\nBinary: {binary}\nSocket: {shown_socket}{hint}")


def _read_tail(log_file: IO[bytes], max_bytes: int = 8192) -> str:
    """Return the last *max_bytes* of an open log file (best effort)."""
    try:
        size = log_file.seek(0, os.SEEK_END)
        log_file.seek(max(0, size - max_bytes))
        data = log_file.read()
    except OSError:
        return ""
    return data.decode(errors="replace").rstrip()

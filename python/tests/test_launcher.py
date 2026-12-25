"""Tests for spectra._launcher: socket-dir fallback and startup error reporting."""
import os
import pathlib
import shutil
import stat
import sys
import tempfile

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _launcher  # noqa: E402
from tests.unix_server import unix_server  # noqa: E402

WINDOWS = sys.platform == "win32"
posix_only = pytest.mark.skipif(WINDOWS, reason="XDG_RUNTIME_DIR and TMPDIR are not used there")


def _fake_backend(tmp_path, body):
    script = tmp_path / "fake-backend"
    script.write_text(f"#!{sys.executable}\nimport sys, time\n{body}\n")
    if WINDOWS:
        starter = tmp_path / "fake-backend.bat"
        starter.write_text(f'@"{sys.executable}" "{script}" %*\n')
        return str(starter)
    script.chmod(script.stat().st_mode | stat.S_IXUSR)
    return str(script)


@pytest.fixture
def short_dir():
    """Not tmp_path, whose name is too long for a socket on Windows and macOS."""
    name = tempfile.mkdtemp(prefix="spx")
    yield pathlib.Path(name)
    shutil.rmtree(name, ignore_errors=True)


@pytest.fixture
def isolated_runtime(short_dir, monkeypatch):
    run = short_dir
    if WINDOWS:
        monkeypatch.setenv("TMP", str(run))
        run = run / "spectra"
        run.mkdir()
    else:
        monkeypatch.setenv("XDG_RUNTIME_DIR", str(run))
    monkeypatch.delenv("SPECTRA_SOCKET", raising=False)
    monkeypatch.delenv("SPECTRA_DEBUG_LOG", raising=False)
    monkeypatch.setenv("SPECTRA_NO_DOWNLOAD", "1")
    return run


@posix_only
def test_runtime_dir_uses_short_xdg(monkeypatch):
    monkeypatch.setenv("XDG_RUNTIME_DIR", "/run/user/1000")
    assert _launcher._runtime_socket_dir() == "/run/user/1000"


@posix_only
def test_runtime_dir_falls_back_when_xdg_too_long(monkeypatch):
    long_dir = "/tmp/" + "x" * 120
    monkeypatch.setenv("XDG_RUNTIME_DIR", long_dir)
    for var in ("TMPDIR", "TMP", "TEMP", "TEMPDIR"):
        monkeypatch.delenv(var, raising=False)
    assert _launcher._runtime_socket_dir() == "/tmp"


@posix_only
def test_runtime_dir_uses_tmpdir_like_cpp(tmp_path, monkeypatch):
    # Without XDG, mirror std::filesystem::temp_directory_path() ($TMPDIR).
    monkeypatch.delenv("XDG_RUNTIME_DIR", raising=False)
    monkeypatch.setenv("TMPDIR", str(tmp_path) + "/")
    assert _launcher._runtime_socket_dir() == str(tmp_path)


def test_socket_path_fits_limit():
    limit = _launcher._sun_path_max()
    assert _launcher._socket_path_fits("/" + "a" * (limit - 2))
    assert not _launcher._socket_path_fits("/" + "a" * (limit - 1))


def test_startup_failure_surfaces_backend_stderr(tmp_path, isolated_runtime, monkeypatch):
    backend = _fake_backend(
        tmp_path,
        'sys.stderr.write("[spectra-backend] Failed to listen on /some/socket\\n"); sys.exit(3)',
    )
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", backend)
    with pytest.raises(RuntimeError) as info:
        _launcher.ensure_backend("", timeout=5.0)
    msg = str(info.value)
    assert "exited during startup with code 3" in msg
    assert "Failed to listen on /some/socket" in msg
    assert "did not start within" not in msg


def test_startup_timeout_surfaces_backend_stderr(tmp_path, isolated_runtime, monkeypatch):
    backend = _fake_backend(
        tmp_path, 'sys.stderr.write("still booting\\n"); sys.stderr.flush(); time.sleep(30)'
    )
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", backend)
    with pytest.raises(RuntimeError) as info:
        _launcher.ensure_backend("", timeout=1.0)
    msg = str(info.value)
    assert "did not start within 1.0s" in msg
    assert "still booting" in msg


@posix_only
def test_long_xdg_pins_short_socket(tmp_path, monkeypatch):
    long_dir = tmp_path / ("d" * 100)
    long_dir.mkdir()
    monkeypatch.setenv("XDG_RUNTIME_DIR", str(long_dir))
    monkeypatch.delenv("SPECTRA_SOCKET", raising=False)
    for var in ("TMPDIR", "TMP", "TEMP", "TEMPDIR"):
        monkeypatch.delenv(var, raising=False)
    monkeypatch.delenv("SPECTRA_DEBUG_LOG", raising=False)
    argv_file = tmp_path / "argv.txt"
    backend = _fake_backend(
        tmp_path,
        f'open({str(argv_file)!r}, "w").write("\\n".join(sys.argv[1:])); sys.exit(1)',
    )
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", backend)
    # /tmp is shared: a Spectra app running on this machine must not be
    # discovered in place of the fake backend.
    monkeypatch.setattr(_launcher, "_discover_live_brokers", lambda exclude=None, limit=None: [])
    with pytest.raises(RuntimeError):
        _launcher.ensure_backend("", timeout=5.0)
    args = argv_file.read_text().splitlines()
    assert args[0] == "--idle-exit"  # an auto-started daemon ends itself when unused
    args = args[1:]
    assert args[0] == "--socket"
    assert os.path.dirname(args[1]) == "/tmp"
    assert _launcher._socket_path_fits(args[1])


def test_explicit_socket_too_long_is_rejected(tmp_path, isolated_runtime, monkeypatch):
    backend = _fake_backend(tmp_path, "sys.exit(0)")
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", backend)
    with pytest.raises(RuntimeError, match="too long"):
        _launcher.ensure_backend("/tmp/" + "s" * 200 + ".sock", timeout=1.0)


def test_discovery_finds_only_live_brokers(isolated_runtime):
    stale = isolated_runtime / "spectra-1.sock"
    unix_server(stale).close()   # the file stays, as after a crash
    old = unix_server(isolated_runtime / "spectra-2.sock")
    new = unix_server(isolated_runtime / "spectra-3.sock")
    automation = unix_server(isolated_runtime / "spectra-auto-4.sock")
    with old, new, automation:
        found = _launcher._discover_live_brokers()
        assert sorted(found) == [str(isolated_runtime / f"spectra-{n}.sock") for n in (2, 3)]
        assert _launcher._discover_live_brokers(exclude=found[:1]) == found[1:]
    assert os.path.lexists(stale)


def test_a_stale_socket_is_replaced_but_a_file_is_not(tmp_path, isolated_runtime, monkeypatch):
    backend = _fake_backend(tmp_path, "sys.exit(0)")
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", backend)
    stale = isolated_runtime / "stale.sock"
    unix_server(stale).close()
    with pytest.raises(RuntimeError, match="exited during startup"):
        _launcher.ensure_backend(str(stale), timeout=5.0)
    assert not os.path.lexists(stale)

    plain = isolated_runtime / "notes.txt"
    plain.write_text("keep me")
    with pytest.raises(RuntimeError, match="non-socket"):
        _launcher.ensure_backend(str(plain), timeout=5.0)
    assert plain.read_text() == "keep me"


@pytest.mark.skipif(not WINDOWS, reason="elsewhere the mode of the socket file decides")
def test_a_socket_of_another_account_is_not_used(isolated_runtime, monkeypatch):
    from spectra import _windows
    from spectra._errors import ConnectionError as SpectraConnectionError
    from spectra._transport import Transport

    path = str(isolated_runtime / "spectra-5.sock")
    with unix_server(path):
        assert _launcher._discover_live_brokers() == [path]
        monkeypatch.setattr(_windows, "file_owner", lambda _path: "S-1-5-21-1-2-3-1001")
        assert _launcher._discover_live_brokers() == []
        with pytest.raises(SpectraConnectionError, match="another account"):
            Transport.connect(path)


@posix_only
def test_a_foreign_socket_in_a_shared_directory_is_ignored(isolated_runtime, monkeypatch):
    """Without XDG_RUNTIME_DIR that is /tmp, where anybody can make one."""
    path = str(isolated_runtime / "spectra-5.sock")
    with unix_server(path):
        os.chmod(isolated_runtime, 0o1777)
        assert _launcher.resolve_socket_path() == path
        uid = os.geteuid()
        monkeypatch.setattr(os, "geteuid", lambda: uid + 1)
        assert _launcher.resolve_socket_path() == ""
        assert _launcher.resolve_socket_candidates() == []
        assert _launcher.resolve_socket_path(path) == path   # named by the user
        os.chmod(isolated_runtime, 0o700)   # nobody else can write to it
        assert _launcher.resolve_socket_path() == path


def test_missing_binary_suggests_verified_download(isolated_runtime, monkeypatch):
    monkeypatch.delenv("SPECTRA_BACKEND_PATH", raising=False)
    monkeypatch.delenv("SPECTRA_NO_DOWNLOAD", raising=False)
    monkeypatch.delenv("SPECTRA_AUTO_DOWNLOAD", raising=False)
    monkeypatch.setattr(_launcher, "_find_backend_binary", lambda: None)

    import spectra._download as dl

    def _no_network(*_a, **_k):
        raise AssertionError("must not download without explicit opt-in")

    monkeypatch.setattr(dl, "download_backend", _no_network)
    with pytest.raises(RuntimeError, match="spectra-backend --download"):
        _launcher.ensure_backend("", timeout=1.0)


def test_wrong_backend_path_warns(tmp_path, monkeypatch):
    monkeypatch.setenv("SPECTRA_BACKEND_PATH", str(tmp_path / "no-such-backend"))
    with pytest.warns(RuntimeWarning, match="SPECTRA_BACKEND_PATH"):
        _launcher._find_backend_binary()


def test_only_the_first_live_broker_is_probed(isolated_runtime, monkeypatch):
    probed = []
    can_connect = _launcher._can_connect
    monkeypatch.setattr(
        _launcher, "_can_connect", lambda path: probed.append(path) or can_connect(path)
    )
    servers = [unix_server(isolated_runtime / f"spectra-{n}.sock") for n in (1, 2, 3)]
    try:
        assert [_launcher.resolve_socket_path()] == probed
    finally:
        for server in servers:
            server.close()

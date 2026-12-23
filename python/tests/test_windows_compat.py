#!/usr/bin/env python3
"""Tests for Windows compatibility in launcher, transport, and CLI modules."""
import os
import sys
import tempfile
from unittest import mock

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "python"))

from spectra._launcher import (
    resolve_socket_path,
    _runtime_socket_dir,
    _is_native_binary,
    _find_backend_binary,
    _can_connect,
)


class TestResolveSocketPath:
    """Test socket path resolution across platforms."""

    def test_explicit_path_takes_priority(self):
        assert resolve_socket_path("/custom/path.sock") == "/custom/path.sock"

    def test_env_var_takes_priority(self):
        with mock.patch.dict(os.environ, {"SPECTRA_SOCKET": "/env/path.sock"}):
            assert resolve_socket_path() == "/env/path.sock"

    @mock.patch("spectra._launcher._IS_WINDOWS", True)
    @mock.patch("spectra._launcher._discover_live_brokers", return_value=[])
    def test_windows_default_uses_temp(self, _mock_discover):
        env = {
            "TMP": r"C:\Users\test\AppData\Local\Temp",
            "TEMP": r"C:\somewhere\else",
        }
        # Remove SPECTRA_SOCKET to avoid interference
        env_clean = {k: v for k, v in os.environ.items()
                     if k not in ("SPECTRA_SOCKET",)}
        env_clean.update(env)
        with mock.patch.dict(os.environ, env_clean, clear=True):
            # When no live broker is running, resolve_socket_path returns "".
            # Platform-specific path construction is tested via _runtime_socket_dir.
            path = resolve_socket_path()
            assert path == ""
            # Verify runtime socket dir uses TEMP on Windows
            dir_ = _runtime_socket_dir()
            assert "spectra" in dir_
            assert dir_.startswith(r"C:\Users\test\AppData\Local\Temp")

    @mock.patch("spectra._launcher._IS_WINDOWS", True)
    @mock.patch("spectra._launcher._discover_live_brokers", return_value=[])
    def test_windows_uses_tmp_fallback(self, _mock_discover):
        env_clean = {k: v for k, v in os.environ.items()
                     if k not in ("SPECTRA_SOCKET", "TEMP", "TMP")}
        with mock.patch.dict(os.environ, env_clean, clear=True):
            path = resolve_socket_path()
            assert path == ""
            dir_ = _runtime_socket_dir()
            assert "spectra" in dir_

    @mock.patch("spectra._launcher._IS_WINDOWS", False)
    @mock.patch("spectra._launcher._discover_live_brokers", return_value=[])
    def test_linux_xdg_runtime_dir(self, _mock_discover):
        env = {"XDG_RUNTIME_DIR": "/run/user/1000"}
        env_clean = {k: v for k, v in os.environ.items()
                     if k not in ("SPECTRA_SOCKET",)}
        env_clean.update(env)
        with mock.patch.dict(os.environ, env_clean, clear=True):
            # No live broker → returns empty sentinel
            path = resolve_socket_path()
            assert path == ""
            # Platform dir is XDG_RUNTIME_DIR
            dir_ = _runtime_socket_dir()
            assert dir_ == "/run/user/1000"

    @mock.patch("spectra._launcher._IS_WINDOWS", False)
    @mock.patch("spectra._launcher._discover_live_brokers", return_value=[])
    def test_linux_tmp_fallback(self, _mock_discover):
        env = {"USER": "testuser"}
        # Also drop the temp-dir variables a Windows host always sets, and
        # pretend /tmp exists, so the POSIX fallback is exercised anywhere.
        env_clean = {k: v for k, v in os.environ.items()
                     if k not in ("SPECTRA_SOCKET", "XDG_RUNTIME_DIR",
                                  "TMPDIR", "TMP", "TEMP", "TEMPDIR")}
        env_clean.update(env)
        real_isdir = os.path.isdir
        isdir = mock.patch("spectra._launcher.os.path.isdir",
                           side_effect=lambda p: p == "/tmp" or real_isdir(p))
        with mock.patch.dict(os.environ, env_clean, clear=True), isdir:
            path = resolve_socket_path()
            assert path == ""
            dir_ = _runtime_socket_dir()
            assert dir_ == "/tmp"


class TestIsNativeBinary:
    """Test native binary detection including PE (Windows) format."""

    def test_elf_binary(self):
        with tempfile.NamedTemporaryFile(delete=False) as f:
            f.write(b"\x7fELF" + b"\x00" * 100)
            f.flush()
            assert _is_native_binary(f.name)
        os.unlink(f.name)

    def test_pe_binary(self):
        with tempfile.NamedTemporaryFile(delete=False) as f:
            f.write(b"MZ" + b"\x00" * 100)
            f.flush()
            assert _is_native_binary(f.name)
        os.unlink(f.name)

    def test_script_file(self):
        with tempfile.NamedTemporaryFile(delete=False, mode="w") as f:
            f.write("#!/usr/bin/env python3\nprint('hello')\n")
            f.flush()
            assert not _is_native_binary(f.name)
        os.unlink(f.name)


class TestFindBackendBinary:
    """Test binary discovery with platform-specific extensions."""

    @mock.patch("spectra._launcher._IS_WINDOWS", True)
    def test_windows_uses_exe_suffix(self):
        """On Windows, _find_backend_binary should look for .exe files."""
        with tempfile.TemporaryDirectory() as tmpdir:
            pkg_dir = os.path.join(tmpdir, "spectra")
            bin_dir = os.path.join(pkg_dir, "_bin")
            os.makedirs(bin_dir)

            # Create a fake .exe binary
            exe_path = os.path.join(bin_dir, "spectra-backend.exe")
            with open(exe_path, "wb") as f:
                f.write(b"MZ" + b"\x00" * 100)
            os.chmod(exe_path, 0o755)

            with mock.patch.dict(os.environ, {}, clear=False):
                # Remove env var to avoid short-circuit
                os.environ.pop("SPECTRA_BACKEND_PATH", None)
                with mock.patch("spectra._launcher.os.path.dirname",
                                return_value=pkg_dir):
                    result = _find_backend_binary()
                    assert result == exe_path

    @mock.patch("spectra._launcher._IS_WINDOWS", False)
    def test_unix_no_exe_suffix(self):
        """On Unix, _find_backend_binary should look for files without .exe."""
        with tempfile.TemporaryDirectory() as tmpdir:
            pkg_dir = os.path.join(tmpdir, "spectra")
            bin_dir = os.path.join(pkg_dir, "_bin")
            os.makedirs(bin_dir)

            # Create a fake binary (no .exe)
            bin_path = os.path.join(bin_dir, "spectra-backend")
            with open(bin_path, "wb") as f:
                f.write(b"\x7fELF" + b"\x00" * 100)
            os.chmod(bin_path, 0o755)

            with mock.patch.dict(os.environ, {}, clear=False):
                os.environ.pop("SPECTRA_BACKEND_PATH", None)
                with mock.patch("spectra._launcher.os.path.dirname",
                                return_value=pkg_dir):
                    result = _find_backend_binary()
                    assert result == bin_path


class TestCanConnect:
    """Test _can_connect handles missing AF_UNIX gracefully."""

    def test_no_af_unix_returns_false(self):
        """When AF_UNIX is not available, _can_connect should return False."""
        import socket as _socket
        original = getattr(_socket, "AF_UNIX", None)
        try:
            if hasattr(_socket, "AF_UNIX"):
                delattr(_socket, "AF_UNIX")
            assert _can_connect("/nonexistent/path.sock") is False
        finally:
            if original is not None:
                _socket.AF_UNIX = original

    def test_nonexistent_path_returns_false(self):
        """Connecting to a nonexistent path should return False."""
        assert _can_connect("/tmp/spectra-test-nonexistent-12345.sock") is False


class TestTransportConnect:
    """Test Transport.connect handles missing AF_UNIX."""

    def test_no_af_unix_raises_connection_error(self):
        """When AF_UNIX is not available, connect should raise ConnectionError."""
        import socket as _socket
        from spectra._transport import Transport
        from spectra._errors import ConnectionError as SpectraConnectionError

        original = getattr(_socket, "AF_UNIX", None)
        try:
            if hasattr(_socket, "AF_UNIX"):
                delattr(_socket, "AF_UNIX")
            # (Windows connects through Winsock instead.)
            with mock.patch("sys.platform", "cygwin"):
                try:
                    Transport.connect("/nonexistent/path.sock")
                    assert False, "Should have raised ConnectionError"
                except SpectraConnectionError as e:
                    assert "AF_UNIX" in str(e)
        finally:
            if original is not None:
                _socket.AF_UNIX = original


class TestCommandsOnWindows:
    def test_the_app_command_says_what_the_wheel_lacks(self):
        from spectra import _cli

        with mock.patch.object(_cli._platform, "system", return_value="Windows"):
            with pytest.raises(SystemExit, match="installer"):
                _cli.app_main()

    def test_the_backend_command_waits_for_the_backend(self):
        from spectra import _cli

        with mock.patch.object(_cli._platform, "system", return_value="Windows"), \
                mock.patch("spectra._launcher._find_backend_binary", return_value="b.exe"), \
                mock.patch.object(_cli.sys, "argv", ["spectra-backend", "--help"]), \
                mock.patch.object(_cli.subprocess, "call", return_value=3) as call:
            with pytest.raises(SystemExit) as info:
                _cli.backend_main()
        assert info.value.code == 3
        call.assert_called_once_with(["b.exe", "--help"])


@pytest.mark.skipif(sys.platform != "win32", reason="Windows accounts")
class TestFileOwner:
    def test_own_file_and_system_file(self, tmp_path):
        from spectra import _windows

        mine = tmp_path / "\u05e9\u05dc\u05d9.txt"
        mine.write_text("")
        own = {_windows.current_account(), *_windows._TRUSTED_OWNERS}
        assert _windows.current_account().startswith("S-1-5-21-")
        assert _windows.file_owner(str(mine)) in own
        program = os.path.join(os.environ["SystemRoot"], "System32", "cmd.exe")
        assert _windows.file_owner(program) not in own   # TrustedInstaller


class TestLoadLibrary:
    def test_a_pc_without_vulkan_gets_the_reason(self):
        from spectra import _embed

        with mock.patch.object(_embed, "_lib", None), \
                mock.patch.object(_embed, "_find_library", return_value="spectra_embed.dll"), \
                mock.patch.object(_embed.ctypes, "CDLL", side_effect=OSError("not found")), \
                mock.patch.object(_embed.ctypes.util, "find_library", return_value=None), \
                mock.patch.object(_embed.sys, "platform", "win32"):
            with pytest.raises(OSError, match="graphics driver"):
                _embed._load_lib()

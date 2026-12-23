"""Plot windows on Windows: spectra-window.exe opens, closes and ends as it should.

Needs SPECTRA_BACKEND_PATH and a Vulkan driver. What the window shows is not checked.
"""

import ctypes
import os
import subprocess
import sys
import tempfile
import threading
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

pytestmark = [
    pytest.mark.skipif(sys.platform != "win32", reason="Windows only"),
    pytest.mark.skipif(
        not os.path.isfile(os.environ.get("SPECTRA_BACKEND_PATH", "")),
        reason="SPECTRA_BACKEND_PATH is not set",
    ),
]

WM_CLOSE = 0x0010


def _pids(program):
    text = subprocess.run(
        ["tasklist", "/FO", "CSV", "/NH", "/FI", f"IMAGENAME eq {program}"],
        capture_output=True, text=True,
    ).stdout
    return {int(line.split('","')[1]) for line in text.splitlines() if line.startswith('"')}


def _wait(what, seconds=20.0):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = what()
        if value:
            return value
        time.sleep(0.1)
    return None


class _Programs:
    """The backends and windows started since the test began."""

    def __init__(self):
        self._before = _pids("spectra-backend.exe") | _pids("spectra-window.exe")

    def backends(self):
        return _pids("spectra-backend.exe") - self._before

    def agents(self):
        return _pids("spectra-window.exe") - self._before

    def windows(self, owners=None):
        """Handles of the visible windows of those agents, or of the processes `owners`."""
        from ctypes import wintypes as w

        user32, found = ctypes.WinDLL("user32"), []
        owners = self.agents() if owners is None else owners

        @ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
        def visit(hwnd, _):
            pid = w.DWORD()
            user32.GetWindowThreadProcessId(w.HWND(hwnd), ctypes.byref(pid))
            if pid.value in owners and user32.IsWindowVisible(w.HWND(hwnd)):
                found.append(hwnd)
            return True

        user32.EnumWindows(visit, 0)
        return found

    def close_windows(self, owners=None):
        from ctypes import wintypes as w

        for hwnd in self.windows(owners):
            ctypes.WinDLL("user32").PostMessageW(w.HWND(hwnd), WM_CLOSE, 0, 0)

    def end(self):
        for pid in self.agents() | self.backends():
            subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True)


@pytest.fixture
def programs(monkeypatch):
    base = tempfile.mkdtemp(prefix="spx")
    for name in ("TMP", "TEMP"):
        monkeypatch.setenv(name, base)
    monkeypatch.setattr(tempfile, "tempdir", base)
    for name in ("SPECTRA_SOCKET", "SPECTRA_TRANSPORT", "SPECTRA_DISPLAY"):
        monkeypatch.delenv(name, raising=False)
    started = _Programs()
    yield started
    started.end()


def _figure(session):
    fig = session.figure(title="window test")
    fig.subplot(1, 1, 1).line([0.0, 1.0, 2.0], [1.0, 3.0, 2.0])
    return fig


def test_show_opens_a_window_and_waits_until_it_is_closed(programs):
    from spectra._session import Session

    with Session() as session:
        fig = _figure(session)
        start = time.monotonic()
        fig.show()
        assert time.monotonic() - start < 10.0   # it does not wait for the user
        assert _wait(programs.windows), "no window opened"

        threading.Timer(1.0, programs.close_windows).start()
        start = time.monotonic()
        session.show()
        assert time.monotonic() - start > 0.8, "show() did not wait for the window"
        assert _wait(lambda: not programs.agents()), "spectra-window.exe did not end"

        fig.show()
        assert _wait(programs.windows), "the window did not open again"
        programs.close_windows()
    assert _wait(lambda: not programs.backends()), "the backend did not end"


def test_a_window_ends_with_its_backend_and_the_next_session_works(programs, tmp_path):
    from spectra._session import Session

    session = Session()
    _figure(session).show()
    assert _wait(programs.windows), "no window opened"
    for pid in programs.backends():
        subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True)
    assert _wait(lambda: not programs.agents()), "the window outlived its backend"

    # The killed backend left its socket file; a new session must not trip over it.
    with Session() as after:
        _figure(after).savefig(str(tmp_path / "after.png"))
    assert (tmp_path / "after.png").read_bytes().startswith(b"\x89PNG")


def _program(name):
    """A program of the build that SPECTRA_BACKEND_PATH is in."""
    path = os.path.join(os.path.dirname(os.environ["SPECTRA_BACKEND_PATH"]), name)
    if not os.path.isfile(path):
        pytest.skip(f"{name} is not built")
    return path


@pytest.fixture
def start():
    started = []

    def run(*args, **env):
        environ = {**os.environ, "SPECTRA_NO_NATIVE_DIALOGS": "1", **env}
        started.append(subprocess.Popen(args, env=environ))
        return started[-1]

    yield run
    for process in started:
        process.kill()
        process.wait()


def test_a_cpp_app_starts_a_backend_and_ends_with_its_window(programs, start):
    app = _program(os.path.join("examples", "basic_line.exe"))
    process = start(app, SPECTRA_SOCKET=os.path.join(tempfile.gettempdir(), "app.sock"))
    assert _wait(programs.windows), "no window opened"
    assert len(programs.backends()) == 1
    assert process.poll() is None

    programs.close_windows()
    assert process.wait(20) == 0
    assert _wait(lambda: not programs.backends()), "the backend did not end"


@pytest.mark.parametrize("name", [os.path.join("examples", "basic_line.exe"), "spectra.exe"])
def test_a_program_with_its_own_window_ends_cleanly(programs, start, name):
    """It used the UI of the closed window once more and crashed (0xC0000005)."""
    process = start(_program(name), SPECTRA_NO_DAEMON_DISCOVERY="1")
    assert _wait(lambda: programs.windows({process.pid})), "no window opened"
    assert not programs.backends() and not programs.agents()

    time.sleep(1.0)   # some frames
    programs.close_windows({process.pid})
    assert process.wait(20) == 0


def test_the_app_attaches_to_a_running_backend(programs, start):
    from spectra._session import Session

    app = _program("spectra.exe")
    with Session() as session:
        _figure(session)   # not shown, so the only window is the one of the app
        assert not programs.agents()
        process = start(app)
        assert _wait(programs.windows), "no window of the backend opened"
        assert process.poll() is None
        programs.close_windows()
        assert process.wait(20) == 0

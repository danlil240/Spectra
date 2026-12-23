"""A plot window stops drawing when a live plot ends.

It showed in nothing but the CPU time of spectra-window, so that is what is measured
here.  Needs SPECTRA_BACKEND_PATH, a display and a Vulkan driver.
"""

import glob
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

pytestmark = [
    pytest.mark.skipif(sys.platform not in ("linux", "win32"), reason="Linux and Windows only"),
    pytest.mark.skipif(
        not os.path.isfile(os.environ.get("SPECTRA_BACKEND_PATH", "")),
        reason="SPECTRA_BACKEND_PATH is not set",
    ),
    pytest.mark.skipif(
        sys.platform == "linux"
        and not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")),
        reason="no display",
    ),
]


def _wait(what, seconds=30.0):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = what()
        if value:
            return value
        time.sleep(0.1)
    return None


def _window_programs():
    if sys.platform == "win32":
        text = subprocess.run(
            ["tasklist", "/FO", "CSV", "/NH", "/FI", "IMAGENAME eq spectra-window.exe"],
            capture_output=True, text=True,
        ).stdout
        return {int(line.split('","')[1]) for line in text.splitlines() if line.startswith('"')}
    found, own = set(), os.fsencode(os.environ["XDG_RUNTIME_DIR"])   # of the easy fixture
    for path in glob.glob("/proc/[0-9]*/cmdline"):
        try:
            with open(path, "rb") as f:
                command = f.read()
        except OSError:
            continue
        if os.path.basename(command.split(b"\0")[0]) == b"spectra-window" and own in command:
            found.add(int(path.split("/")[2]))
    return found


def _cpu_seconds(pid):
    """The CPU time that the process has used."""
    if sys.platform == "win32":
        import ctypes
        from ctypes import wintypes as w

        kernel = ctypes.WinDLL("kernel32")
        kernel.OpenProcess.restype = w.HANDLE
        kernel.GetProcessTimes.argtypes = [w.HANDLE] + [ctypes.POINTER(w.FILETIME)] * 4
        kernel.CloseHandle.argtypes = [w.HANDLE]
        process = kernel.OpenProcess(0x1000, False, pid)   # QUERY_LIMITED_INFORMATION
        times = [w.FILETIME() for _ in range(4)]
        ok = kernel.GetProcessTimes(process, *[ctypes.byref(t) for t in times])
        kernel.CloseHandle(process)
        assert ok, "spectra-window has ended"
        return sum(t.dwHighDateTime << 32 | t.dwLowDateTime for t in times[2:]) / 1e7
    with open(f"/proc/{pid}/stat") as f:
        fields = f.read().rpartition(")")[2].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def _load(pid, seconds=1.0):
    """How many cores the process keeps busy."""
    cpu, start = _cpu_seconds(pid), time.perf_counter()
    time.sleep(seconds)
    return (_cpu_seconds(pid) - cpu) / (time.perf_counter() - start)


@pytest.fixture
def easy(monkeypatch):
    """The easy API with a backend of its own."""
    from spectra import _easy

    base = tempfile.mkdtemp(prefix="spx")
    for name in ("TMP", "TEMP", "XDG_RUNTIME_DIR"):
        monkeypatch.setenv(name, base)
    monkeypatch.setattr(tempfile, "tempdir", base)
    monkeypatch.setenv("SPECTRA_CONFIG_DIR", os.path.join(base, "config"))
    monkeypatch.setenv("SPECTRA_NO_NATIVE_DIALOGS", "1")
    for name in ("SPECTRA_SOCKET", "SPECTRA_TRANSPORT", "SPECTRA_DISPLAY"):
        monkeypatch.delenv(name, raising=False)
    _easy._state.shutdown()
    yield _easy
    _easy._state.shutdown()
    shutil.rmtree(base, ignore_errors=True)


@pytest.mark.parametrize("window_first", [False, True])
def test_the_window_rests_when_a_live_plot_ends(easy, window_first):
    before = _window_programs()
    xs = [i / 50 for i in range(500)]
    line = easy.plot(xs, [math.sin(x) for x in xs])

    def program():
        return next(iter(_window_programs() - before), None)

    if window_first:   # else the figure is animated already when the window is made
        assert _wait(program), "no window opened"
        time.sleep(2.0)
    easy.live(lambda t: line.set_data(xs, [math.sin(x + 3 * t) for x in xs]), fps=60)
    pid = _wait(program)
    assert pid, "no window opened"
    time.sleep(2.0)
    running = _wait(lambda: (load := _load(pid)) > 0.02 and load)
    assert running, "the window does not draw the live plot"

    easy.stop_live()
    loads = []
    assert _wait(lambda: loads.append(_load(pid)) or loads[-1] < running / 5, 8.0), (
        f"it goes on drawing: {running:.2f} cores before, then {loads}"
    )

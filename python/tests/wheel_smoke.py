#!/usr/bin/env python3
"""Smoke test for an *installed* spectra-plot wheel (not collected by pytest).

Run it from outside the source tree with an isolated interpreter so the repo
is never on sys.path, e.g.:

    cd /tmp && SPECTRA_NO_DOWNLOAD=1 xvfb-run -a python -I /path/to/wheel_smoke.py

It checks that:
  * the package imports (runtime deps such as flatbuffers are installed),
  * the bundled spectra-backend, spectra-window and (not on Windows) spectra are
    present and executable,
  * the launcher resolves the bundled backend (no download fallback),
  * a figure can be created, plotted and shown through the bundled daemon,
  * the bundled library renders a frame in this process, and a session without a
    backend saves PNG, SVG, PDF and HTML files.

``--library`` runs only the last check.
"""
import os
import signal
import subprocess
import sys
import tempfile
import time

WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""


def window_agent_runs(agent: str) -> bool:
    if WINDOWS:
        command = ["tasklist", "/fi", "imagename eq spectra-window.exe", "/nh"]
        return b"spectra-window.exe" in subprocess.check_output(command)
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            if os.path.realpath(f"/proc/{pid}/exe") == os.path.realpath(agent):
                return True
        except OSError:
            continue
    return False


def check_programs(sp, pkg_dir: str) -> str:
    """The daemon and its windows. Returns what is wrong, or ""."""
    from spectra import _launcher

    bin_dir = os.path.join(pkg_dir, "_bin")
    for name in ("spectra-backend", "spectra-window") + (() if WINDOWS else ("spectra",)):
        path = os.path.join(bin_dir, name + EXE)
        if not (os.path.isfile(path) and os.access(path, os.X_OK)):
            return f"bundled {name} missing or not executable: {path}"

    os.environ.pop("SPECTRA_BACKEND_PATH", None)
    found = _launcher._find_backend_binary()
    expected = os.path.join(bin_dir, "spectra-backend" + EXE)
    if found != expected:
        return f"launcher resolved {found!r}, expected bundled {expected!r}"
    print(f"bundled backend: {found}")

    s = sp.Session()
    fig = s.figure("wheel smoke")
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0, 2.0, 3.0], [0.0, 1.0, 4.0, 9.0], label="smoke")
    fig.show()
    if fig.id not in s.list_figures():
        return f"figure {fig.id} not known to backend: {s.list_figures()}"

    # The daemon must have spawned the *bundled* window agent.
    agent = os.path.join(bin_dir, "spectra-window" + EXE)
    if WINDOWS or sys.platform.startswith("linux"):
        deadline = time.monotonic() + 15.0
        while not (seen := window_agent_runs(agent)) and time.monotonic() < deadline:
            time.sleep(0.25)
        if not seen:
            return f"bundled window agent never started: {agent}"
        print(f"window agent running: {agent}")
    time.sleep(1.0)
    s.close()
    return ""


def check_library(sp, pkg_dir: str) -> str:
    """Drawing in this process. Returns what is wrong, or ""."""
    from spectra import _embed

    os.environ.pop("SPECTRA_EMBED_LIB", None)
    lib = _embed._find_library()
    if os.path.dirname(lib) != os.path.join(pkg_dir, "_lib"):
        return f"embed library resolved to {lib!r}, not the bundled copy"
    surface = _embed.EmbedSurface(64, 48)
    ax = surface.figure().subplot(1, 1, 1)
    ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 4.0])
    pixels = surface.render()
    surface.close()
    if len(pixels) != 64 * 48 * 4:
        return f"embed render returned {len(pixels)} bytes"
    print(f"bundled embed library renders: {lib}")

    local = sp.Session(transport="local")
    fig = local.figure("local")
    fig.subplot(1, 1, 1).line([0.0, 1.0, 2.0], [0.0, 1.0, 4.0])
    with tempfile.TemporaryDirectory() as tmp:
        for ext, start in (
            ("png", b"\x89PNG\r\n\x1a\n"),
            ("svg", b"<"),
            ("pdf", b"%PDF"),
            ("html", b"<!DOCTYP"),
        ):
            # A Hebrew name: python.exe's code page has no such letters.
            path = os.path.join(tmp, "\u05d2\u05e8\u05e3." + ext)
            fig.savefig(path)
            with open(path, "rb") as f:
                if not f.read(8).startswith(start):
                    return f"a session without a backend saved a bad {ext} file"
    print("a session without a backend saves figures")

    # An export runs an App, which must leave Python's Ctrl+C handler alone.
    try:
        signal.raise_signal(signal.SIGINT)
        time.sleep(1.0)
        return "Ctrl+C no longer reaches Python after savefig()"
    except KeyboardInterrupt:
        print("Ctrl+C still reaches Python")

    try:
        fig.show()
        return "a session without a backend opened a window"
    except sp.BackendError as e:
        print(f"show(): {e}")
    local.close()
    return ""


def main() -> int:
    import spectra as sp

    pkg_dir = os.path.dirname(os.path.abspath(sp.__file__))
    if "site-packages" not in pkg_dir and "dist-packages" not in pkg_dir:
        print(f"FAIL: spectra imported from source tree, not an install: {pkg_dir}")
        return 1
    print(f"spectra {sp.__version__} from {pkg_dir}")

    problem = ""
    if "--library" not in sys.argv[1:]:
        problem = check_programs(sp, pkg_dir)
    problem = problem or check_library(sp, pkg_dir)
    print(f"FAIL: {problem}" if problem else "SMOKE OK")
    return 1 if problem else 0


if __name__ == "__main__":
    sys.exit(main())

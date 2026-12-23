"""Smoke test run by cibuildwheel (CIBW_TEST_COMMAND) against an installed wheel.

Wheel test environments have no GPU, so this only checks that the package
imports, reports the expected version, and ships the native parts: the programs
(not on Windows) and the library that draws in the Python process, which must
load and hold a figure (that needs no GPU).

usage: python check_wheel.py <path/to/version.txt>
"""

import os
import re
import subprocess
import sys
import sysconfig

import spectra

EXE = ".exe" if os.name == "nt" else ""
PROGRAMS = () if os.name == "nt" else ("spectra", "spectra-backend", "spectra-window")
LIBRARY = {"win32": "spectra_embed.dll", "darwin": "libspectra_embed.dylib"}.get(
    sys.platform, "libspectra_wheel.so"
)


def check_library(path: str) -> list:
    """What is wrong with the bundled library, or []."""
    if not os.path.isfile(path):
        return [f"missing bundled library: {path}"]
    print(f"found {path} ({os.path.getsize(path)} bytes)")
    if os.name == "nt":
        # python.exe comes without the C++ runtime, and so may a PC.
        with open(path, "rb") as fh:
            needs = set(re.findall(rb"(?i)(?:msvcp|vcruntime|concrt)\d+\w*\.dll", fh.read()))
        if needs:
            return [f"{path} needs {sorted(needs)}, which a PC may not have"]
    return []


def check_session() -> list:
    """What goes wrong with a figure in this process, or []."""
    try:
        with spectra.Session(transport="local") as session:
            fig = session.figure("check")
            ax = fig.subplot(1, 1, 1)
            ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 4.0]).set(width=3)
            ax.set(tick_length=8)
            if session.list_figures() != [fig.id]:
                return [f"a session in this process holds {session.list_figures()}, not {fig.id}"]
    except Exception as exc:
        return [f"a session in this process fails: {type(exc).__name__}: {exc}"]
    print("a session in this process holds a figure")
    return []


def main() -> int:
    errors = []

    version = spectra.__version__
    print(f"spectra {version} from {spectra.__file__}")

    if len(sys.argv) > 1:
        with open(sys.argv[1], encoding="utf-8") as fh:
            m = re.search(r"\d+\.\d+\.\d+", fh.read())
        expected = m.group(0) if m else None
        if expected != version:
            errors.append(f"spectra.__version__ is {version!r}, version.txt says {expected!r}")

    pkg_dir = os.path.dirname(os.path.abspath(spectra.__file__))
    for name in PROGRAMS:
        path = os.path.join(pkg_dir, "_bin", name + EXE)
        if not os.path.isfile(path):
            errors.append(f"missing bundled binary: {path}")
        elif not os.access(path, os.X_OK):
            errors.append(f"bundled binary is not executable: {path}")
        else:
            print(f"found {path} ({os.path.getsize(path)} bytes)")

    # Resolve the installed entry point explicitly so a system install cannot mask it.
    cli = os.path.join(sysconfig.get_path("scripts"), "spectra" + EXE)
    if PROGRAMS:
        output = subprocess.check_output([cli, "--version"], text=True, timeout=15).strip()
        if output != f"spectra {version}":
            errors.append(f"desktop version mismatch: {output!r}")

    errors += check_library(os.path.join(pkg_dir, "_lib", LIBRARY)) or check_session()

    for err in errors:
        print(f"ERROR: {err}", file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

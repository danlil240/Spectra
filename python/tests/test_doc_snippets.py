"""The Python snippets in the docs must not rot.

Always: every snippet compiles, uses only public names, and every
``sp.<name>`` / ``plt.<name>`` it mentions exists.  With a backend binary
(``SPECTRA_BACKEND_PATH`` or ``build/spectra-backend``) the snippets are also
run, headless (``SPECTRA_DISPLAY=inline``, no ``DISPLAY``), each in its own process.
"""

import os
import re
import subprocess
import sys
import textwrap

import pytest

_HERE = os.path.dirname(os.path.abspath(__file__))
_PY_ROOT = os.path.abspath(os.path.join(_HERE, ".."))
_REPO = os.path.abspath(os.path.join(_PY_ROOT, ".."))
sys.path.insert(0, _PY_ROOT)

# Files whose ```python blocks are complete scripts (or fragments made
# complete by _PREAMBLE).  docs/easy_embed_guide.md holds signature listings
# and needs the embed library, so it only gets the public-names check.
_RUN_FILES = ["README.md", "docs/getting_started.md", "docs/topics.md"]
_ALL_FILES = _RUN_FILES + ["docs/easy_embed_guide.md"]

# Names a fragment may use without defining them.
_PREAMBLE = textwrap.dedent(
    """
    import os, sys, tempfile
    os.chdir(tempfile.mkdtemp())
    import spectra as sp
    t, a, t0, t1, a0, a1 = 0.0, 1.0, 1.0, 2.0, 0.5, 0.25
    if {needs_axes!r}:
        session = sp.Session()
        ax = session.figure("doc").subplot(1, 1, 1)
    if {needs_topic!r}:
        _pub = sp.Publisher("imu/accel_x")
        _pub.publish(0.0, 0.0)
    """
)

# Snippets that cannot run in a test: they talk to something that is not there.
_NO_RUN = ("socket.socket(",)


def _snippets(rel_path):
    path = os.path.join(_REPO, rel_path)
    if not os.path.isfile(path):
        return []
    out, block, start = [], None, 0
    with open(path, encoding="utf-8") as f:
        for lineno, line in enumerate(f, 1):
            if block is None:
                if line.strip() == "```python":
                    block, start = [], lineno
            elif line.strip() == "```":
                out.append((f"{rel_path}:{start}", "".join(block)))
                block = None
            else:
                block.append(line)
    return out


def _params(files):
    items = [s for f in files for s in _snippets(f)]
    return [pytest.param(code, id=name) for name, code in items]


def _backend():
    for cand in (
        os.environ.get("SPECTRA_BACKEND_PATH", ""),
        os.path.join(_REPO, "build", "spectra-backend"),
    ):
        if cand and os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def test_docs_have_python_snippets():
    if not os.path.isfile(os.path.join(_REPO, "README.md")):
        pytest.skip("docs are not part of this install")
    assert len(_params(_RUN_FILES)) >= 10


@pytest.mark.parametrize("code", _params(_RUN_FILES))
def test_snippet_compiles(code):
    compile(code, "<doc snippet>", "exec")


@pytest.mark.parametrize("code", _params(_ALL_FILES))
def test_snippet_uses_public_names(code):
    import spectra as sp
    import spectra.pyplot as plt

    private = re.findall(r"spectra\._\w+|\bsp\._\w+|\bfrom spectra import _\w+", code)
    assert not private, f"private names in a doc snippet: {private}"
    for alias, module in (("sp", sp), ("plt", plt)):
        for name in set(re.findall(rf"\b{alias}\.([A-Za-z]\w*)", code)):
            if name == "EmbedSurface":   # loads the native embed library on access
                assert name in module.__all__
                continue
            assert hasattr(module, name), f"{alias}.{name} does not exist"
    for name in set(re.findall(r"from spectra import ([\w, ]+)", code)):
        for part in name.split(","):
            assert part.strip() in sp.__all__, f"spectra.{part.strip()} is not public"


@pytest.mark.parametrize("code", _params(_RUN_FILES))
def test_snippet_runs_headless(code, tmp_path):
    backend = _backend()
    if backend is None:
        pytest.skip("no spectra-backend binary (set SPECTRA_BACKEND_PATH)")
    if any(marker in code for marker in _NO_RUN):
        pytest.skip("needs an external peer")
    try:
        import numpy  # noqa: F401
    except ImportError:
        if "numpy" in code:
            pytest.skip("numpy not installed")
    preamble = _PREAMBLE.format(
        needs_axes="ax." in code and not re.search(r"^ax =", code, re.M),
        needs_topic="subscribe_topic(" in code,
    )
    if "save_session(" in code and not re.search(r"^session =", code, re.M):
        preamble += "session = sp.Session()\n"
    script = tmp_path / "snippet.py"
    script.write_text(preamble + code, encoding="utf-8")
    env = dict(os.environ)
    env["SPECTRA_DISPLAY"] = "inline"
    # No display at all: a snippet that shows a Session figure and loops
    # "while fig.is_visible" would otherwise open a real window (CI runs under
    # xvfb) and never end.  Without one the window is reported closed at once.
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env["SPECTRA_BACKEND_PATH"] = backend
    env["SPECTRA_SOCKET"] = str(tmp_path / "doc.sock")
    env["PYTHONPATH"] = os.pathsep.join(
        [p for p in (env.get("PYTHONPATH", ""), _PY_ROOT) if p]
    )
    try:
        proc = subprocess.run(
            [sys.executable, str(script)],
            env=env,
            capture_output=True,
            text=True,
            timeout=60,
        )
    finally:
        subprocess.run(
            ["pkill", "-f", f"--socket {tmp_path / 'doc.sock'}"],
            check=False,
            capture_output=True,
        )
    assert proc.returncode == 0, proc.stderr[-2000:]

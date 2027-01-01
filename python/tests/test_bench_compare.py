"""Which Spectra tools/bench_compare/bench_compare.py measures."""

import os
import subprocess
import sys
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT = REPO_ROOT / "tools" / "bench_compare" / "bench_compare.py"


@pytest.mark.parametrize("library_from_checkout", [False, True])
def test_installed_package_comes_first_unless_a_library_is_named(tmp_path, library_from_checkout):
    installed = tmp_path / "site" / "spectra"
    installed.mkdir(parents=True)
    (installed / "__init__.py").write_text("")
    env = {k: v for k, v in os.environ.items() if k != "SPECTRA_EMBED_LIB"}
    env["PYTHONPATH"] = str(installed.parent)
    if library_from_checkout:
        env["SPECTRA_EMBED_LIB"] = str(tmp_path / "libspectra_embed.so")
    code = (
        "import importlib.util, runpy, sys;"
        # An editable install of this checkout (as in CI) would come before the package made here.
        "sys.meta_path[:] = [f for f in sys.meta_path if not type(f).__module__.startswith('_editable')];"
        "runpy.run_path(sys.argv[1], run_name='bench');"
        "print(importlib.util.find_spec('spectra').origin)"
    )
    out = subprocess.run(
        [sys.executable, "-c", code, str(SCRIPT)],
        env=env, capture_output=True, text=True, timeout=60, check=True,
    ).stdout.strip()
    expected = REPO_ROOT / "python" / "spectra" if library_from_checkout else installed
    assert Path(out).resolve().parent == expected.resolve()

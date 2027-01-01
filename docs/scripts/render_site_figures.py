#!/usr/bin/env python3
"""Draw the figures of the home page with Spectra's own Python package.

Each figure is made by the code that the page shows beside it: the script reads
it from the data-figure elements of docs/index.html and runs it.  Run it again
after changing that code:

    pip install spectra-plot numpy
    python docs/scripts/render_site_figures.py [NAME ...]

The PNG files have no background and twice the size they are shown at.
"""

import html
import os
import re
import sys
import tempfile
from pathlib import Path

os.environ.setdefault("SPECTRA_NO_NATIVE_DIALOGS", "1")
os.environ.setdefault("SPECTRA_NO_DAEMON_DISCOVERY", "1")
os.environ.setdefault("SPECTRA_DISPLAY", "inline")
os.environ.setdefault("SPECTRA_CONFIG_DIR", tempfile.mkdtemp(prefix="spectra-site-"))

import numpy as np  # noqa: E402
import spectra as sp  # noqa: E402

DOCS = Path(__file__).resolve().parent.parent
# Figure: (code of, width, height) as shown on the page
SIZES = {
    "hero": ("hero", 1200, 320),
    "hero-small": ("hero", 420, 300),
    "lines": ("lines", 560, 390),
    "heatmap": ("heatmap", 360, 290),
    "imshow": ("imshow", 360, 290),
    "surface": ("surface", 360, 290),
    "contour": ("contour", 560, 300),
}


def data() -> dict:
    """The arrays that the code on the page takes as given."""
    t = np.linspace(0, 10, 400)
    x = np.linspace(0, 10, 23)
    X, Y = np.meshgrid(np.linspace(-3, 3, 60), np.linspace(-3, 3, 60))
    r = np.hypot(X, Y) + 1e-9
    hill = np.exp(-((X - 0.9) ** 2 + (Y - 0.6) ** 2) / 1.1)
    dip = np.exp(-((X + 1.1) ** 2 + (Y + 0.7) ** 2) / 1.4)
    return {
        "sp": sp, "np": np,
        "t": t, "a": np.sin(t), "b": 0.6 * np.cos(1.5 * t),
        "x": x, "y": np.sin(1.05 * x) * (0.55 + 0.45 * np.cos(0.34 * x)),
        "X": X, "Y": Y, "Z": np.sin(2.2 * r) / (2.2 * r), "z": hill - 0.8 * dip,
        "v": [[0.90, 0.20, 0.40, 0.70, 0.10], [0.50, 0.80, 0.30, 0.60, 0.00],
              [1.00, 0.45, 0.25, 0.65, 0.85], [0.35, 0.15, 0.55, 0.95, 0.75]],
        "days": ["Mon", "Tue", "Wed", "Thu", "Fri"], "rows": ["A", "B", "C", "D"],
    }


def shown_code() -> dict:
    page = (DOCS / "index.html").read_text(encoding="utf-8")
    found = re.findall(r'<(pre|div)[^>]* data-figure="(\w+)">(.*?)</\1>', page, re.S)
    return {name: html.unescape(re.sub(r"<[^>]+>", "", code)) for _, name, code in found}


def main() -> None:
    code = shown_code()
    out = DOCS / "images" / "site"
    out.mkdir(parents=True, exist_ok=True)
    os.chdir(tempfile.mkdtemp())  # for the files that the code itself saves
    for name in sys.argv[1:] or SIZES:
        source, width, height = SIZES[name]
        sp.figure(width=width, height=height, show=False)
        exec(code[source], data())
        if "legend" not in code[source]:
            sp.legend(False)
        sp.savefig(out / f"{name}.png", dpi=192, theme="dark", transparent=True)
        sp.close()
        print(f"{name}.png")


if __name__ == "__main__":
    main()

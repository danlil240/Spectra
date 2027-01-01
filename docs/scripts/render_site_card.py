#!/usr/bin/env python3
"""Draw the picture that chats and social sites show with a link to Spectra.

Spectra draws the figure: a signal that rises into a surface. Chrome or Edge
puts the name beside it (site_card.html).

    pip install spectra-plot numpy
    python docs/scripts/render_site_card.py                       # for the web site
    python docs/scripts/render_site_card.py 1280 640 preview.png  # for GitHub's repository settings
"""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

os.environ.setdefault("SPECTRA_NO_NATIVE_DIALOGS", "1")
os.environ.setdefault("SPECTRA_NO_DAEMON_DISCOVERY", "1")
os.environ.setdefault("SPECTRA_DISPLAY", "inline")
os.environ.setdefault("SPECTRA_CONFIG_DIR", tempfile.mkdtemp(prefix="spectra-card-"))

import numpy as np  # noqa: E402
import spectra as sp  # noqa: E402

SCRIPTS = Path(__file__).resolve().parent
CARD = SCRIPTS.parent / "images" / "site" / "card.png"
FIGURE = SCRIPTS / "site_card_figure.png"  # deleted again at the end
BROWSERS = ("google-chrome", "chromium", "chrome", "msedge",
            r"C:\Program Files\Google\Chrome\Application\chrome.exe",
            r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe")
CORAL, CREAM = "#ec967d", "#f3efe0"
HEIGHTS = ["#31362d", "#4f5846", "#7d8768", "#b5b78f", "#eec3a4", "#f5a68d", "#f5a68d"]


def draw_figure(width: int, height: int) -> None:
    x, y = np.linspace(-6, 6, 700), np.linspace(0, 5, 161)
    X, Y = np.meshgrid(x, y)
    signal = (0.5 * np.sin(2.15 * X + 0.4) * (0.35 + 0.65 * np.exp(-((X + 0.6) / 2.9) ** 2))
              + 0.12 * np.sin(5.3 * X + 1))
    r = np.hypot((X - 3.0) * 0.55, (Y - 3.2) * 0.9)
    hill = 3.3 * np.exp(-((r / 0.9) ** 2)) + 0.4 * np.cos(3 * r) * np.exp(-r / 3.5)
    lift = 1 / (1 + np.exp(-(Y - 1.3) * 2.4))  # 0 at the front edge, 1 at the back
    Z = signal * (1 - lift) + hill * lift

    sp.figure(width=width, height=height, show=False)
    sp.surf(X, Y, Z, cmap=HEIGHTS, vmin=-0.8, vmax=3.2)
    ax = sp.gca()
    ax.series[0].set(ambient=0.55)
    inside = np.abs(x) < 5.86
    for row in range(8, len(y), 8):
        sp.plot3(x[inside], np.full(inside.sum(), y[row]), Z[row][inside] + 0.015, color=CREAM, width=1.3)
    sp.plot3(x, np.zeros_like(x), Z[0] + 0.02, color=CORAL, width=7)
    ax.show_axes(False)
    sp.legend(False)
    ax.set_zlim(-2, 8.4)
    ax.set(camera_azimuth=-90, camera_elevation=8, camera_distance=7, camera_target=(0, 0, -1.32), camera_fov=26)
    sp.savefig(FIGURE, width=2 * width, height=2 * height, theme="dark", transparent=True)
    sp.close()


def main() -> None:
    width, height = (int(sys.argv[1]), int(sys.argv[2])) if len(sys.argv) > 2 else (1200, 630)
    out = Path(sys.argv[3] if len(sys.argv) > 3 else CARD).resolve()
    browser = next((found for name in BROWSERS if (found := shutil.which(name))), None)
    if not browser:
        sys.exit("This needs Chrome or Edge.")
    draw_figure(width, height)
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as profile:
        subprocess.run([browser, "--headless=new", "--hide-scrollbars", "--allow-file-access-from-files",
                        "--force-device-scale-factor=1", f"--window-size={width},{height}",
                        "--virtual-time-budget=3000", f"--user-data-dir={profile}", f"--screenshot={out}",
                        (SCRIPTS / "site_card.html").as_uri()], check=True, timeout=60, capture_output=True)
    FIGURE.unlink()
    print(out)


if __name__ == "__main__":
    main()

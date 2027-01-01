#!/usr/bin/env python3
"""Draw the diagrams of the web site and the guides: docs/images/diagrams/*.png

Every diagram is a function below that returns SVG in a 1120 px wide drawing.
A Chromium browser turns it into a PNG at twice that size, with the fonts of
the site.  The names in the drawings are those of the code: check them there
when it changes.

Usage:  python3 docs/scripts/render_diagrams.py [--browser PATH] [name ...]
"""

from __future__ import annotations

import argparse
import html
import math
import shutil
import subprocess
import tempfile
from pathlib import Path

DOCS = Path(__file__).resolve().parent.parent
OUT = DOCS / "images" / "diagrams"
BROWSERS = ("chromium", "google-chrome", "chrome", "msedge",
            "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe",
            "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")

# Not "Serif": that is a word of CSS, for any serif font.
STYLE = """
@font-face { font-family: Sans; src: url(FONTS/ibm-plex-sans-latin-400-normal.woff2); }
@font-face { font-family: Sans; font-weight: 600; src: url(FONTS/ibm-plex-sans-latin-600-normal.woff2); }
@font-face { font-family: Mono; src: url(FONTS/ibm-plex-mono-latin-400-normal.woff2); }
@font-face { font-family: Stix; src: url(FONTS/stix-two-text-latin-400-normal.woff2); }
body { margin: 0; background: #262824; }
svg { display: block; }
text { font: 17px Sans; fill: #e4e4d9; }
.h { font: 24px Stix; }
.b { font-weight: 600; }
.m { font: 15.5px Mono; }
.n { font-size: 16px; fill: #b4b6a8; }
.e { text-anchor: end; } .c { text-anchor: middle; }
.box { fill: #33362f; stroke: #7d8072; }
.area { fill: none; stroke: #5d6054; }
.hot { stroke: #ec967d; }
.line { fill: none; stroke: #b4b6a8; stroke-width: 1.5; }
.lead { fill: none; stroke: #8b8e7f; }
.dash { stroke-dasharray: 5 5; }
.thin { fill: none; stroke: #4b4e44; }
"""


def text(x, y, words, cls=""):
    return f'<text x="{x}" y="{y}" class="{cls}">{html.escape(words)}</text>'


def rect(x, y, w, h, cls="box"):
    return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="3" class="{cls}"/>'


def path(d, cls="line"):
    return f'<path d="{d}" class="{cls}"/>'


def arrow(*points, cls="line"):
    """A line through the points with a head at the last one."""
    (x0, y0), (x, y) = points[-2], points[-1]
    a = math.atan2(y - y0, x - x0)
    head = [(x - 9 * math.cos(a + s), y - 9 * math.sin(a + s)) for s in (0.5, -0.5)]
    body = "M" + " L".join(f"{px} {py}" for px, py in points)
    return path(body, cls) + path(f"M{head[0][0]:.1f} {head[0][1]:.1f} L{x} {y} "
                                  f"L{head[1][0]:.1f} {head[1][1]:.1f}", "line")


def node(x, y, w, title, *notes, cls="box", mono=True):
    """A box with a name and lines of explanation."""
    h = 44 + 23 * len(notes)
    out = rect(x, y, w, h, cls) + text(x + 16, y + 28, title, "m" if mono else "b")
    return out + "".join(text(x + 16, y + 51 + 23 * i, n, "n") for i, n in enumerate(notes))


def dot(x, y, r=3.5, color="#8b8e7f"):
    return f'<circle cx="{x}" cy="{y}" r="{r}" fill="{color}"/>'


def label(x, y, title, note, to, side="left", mono=False):
    """A name beside a drawing, with a line to the part that it names."""
    end = "e" if side == "left" else ""
    start = x + 12 if side == "left" else x - 12
    return (text(x, y, title, f"b {end}") + text(x, y + 23, note, f"{'m' if mono else 'n'} {end}")
            + path(f"M{start} {y - 6} L{to[0]} {to[1]}", "lead") + dot(*to))


def curve(x, y, w, h, f, n=80, color="#59c3d0", width=2.2):
    pts = " ".join(f"{x + w * i / n:.1f},{y + h * (1 - f(i / n)):.1f}" for i in range(n + 1))
    return f'<polyline points="{pts}" fill="none" stroke="{color}" stroke-width="{width}"/>'


def grid(x, y, w, h, nx=4, ny=4):
    lines = [f"M{x + w * i / nx:.1f} {y} v{h}" for i in range(1, nx)]
    lines += [f"M{x} {y + h * i / ny:.1f} h{w}" for i in range(1, ny)]
    return path(" ".join(lines), "thin") + rect(x, y, w, h, "area")


def data_model():
    def wave(t):
        return 0.5 + 0.36 * math.sin(7 * t) * (1 - 0.45 * t)

    out = rect(310, 24, 500, 452, "box") + path("M310 62 H810", "area")
    out += text(330, 49, "flight 27", "n") + path("M322 62 V34 h92 V62", "area")
    out += rect(328, 80, 464, 378, "area dash")
    out += grid(352, 130, 200, 270) + curve(352, 130, 200, 270, wave)
    out += "".join(dot(round(352 + 200 * t, 1), round(130 + 270 * (1 - wave(t) - 0.03 * math.sin(40 * t)), 1), 4, "#ec967d")
                   for t in (0.06, 0.2, 0.34, 0.48, 0.62, 0.76, 0.9))

    def view(u, v):
        z = math.exp(-5 * (u * u + v * v)) * 1.25
        return 676 + 46 * (u - v), 322 + 24 * (u + v) - 104 * z

    out += "<!--walls-->"
    steps = [i / 6 - 1 for i in range(13)]
    for a in steps:
        for line in ([view(a, b) for b in steps], [view(b, a) for b in steps]):
            points = " ".join(f"{px:.1f},{py:.1f}" for px, py in line)
            out += f'<polyline points="{points}" fill="none" stroke="#a7c98b" stroke-width="1.1"/>'
    # The box behind it: the floor and the two far walls.
    (bx, by), (lx, ly), (rx, ry), (fx, fy) = ((676 + 50 * (u - v), 336 + 26 * (u + v))
                                              for u, v in ((-1, -1), (-1, 1), (1, -1), (1, 1)))
    out = out.replace("<!--walls-->", path(
        f"M{bx} {by} L{lx} {ly} L{fx} {fy} L{rx} {ry} Z M{lx} {ly} v-170 L{bx} {by - 170} L{rx} {ry - 170} v170 "
        f"M{bx} {by} v-170", "area"))
    out += label(280, 52, "App", "spectra::App app;", (310, 46), mono=True)
    out += label(280, 124, "Figure, a tab", "app.figure()", (328, 118), mono=True)
    out += label(280, 206, "Axes, one plot of it", "fig.subplot(1, 2, 1)", (352, 200), mono=True)
    out += label(280, 290, "LineSeries", "ax.line(t, altitude)", (426, 222), mono=True)
    out += label(280, 374, "ScatterSeries", "ax.scatter(t, gps)", (476, 324), mono=True)
    out += label(840, 124, "Axes3D", "fig.subplot3d(1, 2, 2)", (700, 130), "right", True)
    out += label(840, 262, "SurfaceSeries", "ax3.surface(x, y, z)", (700, 262), "right", True)
    return 500, out


def render_pipeline():
    out = text(20, 40, "Your data", "h") + text(300, 40, "What to draw", "h")
    out += text(640, 40, "Drawing it", "h") + text(960, 40, "Result", "h")
    out += node(20, 176, 210, "Figure", "axes, limits, labels", "series with samples")
    out += node(300, 118, 260, "src/draw/", "each series type lists its", "fills, lines, markers, image",
                "", "axes frame, ticks, labels,", "legend: laid out once", cls="box hot")
    out += node(640, 96, 250, "Renderer", "GPU buffers and shaders,", "Vulkan, or WebGPU for 2D")
    out += node(640, 262, 250, "vector_scene", "the same shapes as paths,", "computed on the CPU")
    out += text(960, 124, "Window") + text(960, 149, "PNG, video")
    out += text(960, 302, "SVG, PDF")
    out += arrow((230, 221), (300, 221))
    out += arrow((560, 180), (600, 180), (600, 141), (640, 141))
    out += arrow((560, 250), (600, 250), (600, 307), (640, 307))
    out += arrow((890, 141), (946, 141)) + arrow((890, 297), (946, 297))
    return 380, out


def processes():
    out = text(20, 40, "One process", "h") + text(20, 68, "The default, and the Spectra app", "n")
    out += rect(20, 96, 300, 300, "area")
    out += text(36, 126, "Your C++ program, or spectra", "b")
    for i, (a, b) in enumerate((("Figures and topics", "the plots and their data"),
                                ("Interface", "panels, mouse, menus"),
                                ("Renderer", "draws every window"))):
        out += rect(36, 146 + 80 * i, 268, 66) + text(52, 174 + 80 * i, a) + text(52, 197 + 80 * i, b, "n")
    out += path("M380 24 V470", "thin")
    out += text(440, 40, "Several processes", "h")
    out += text(440, 68, "Python, Rust, and C++ with SPECTRA_SOCKET set", "n")
    out += rect(440, 96, 170, 300, "area") + text(456, 126, "Your script", "b")
    out += text(456, 158, "sp.plot(x, y)", "m") + text(456, 181, "sp.show()", "m")
    out += text(456, 220, "It can end while", "n") + text(456, 243, "the windows stay", "n") + text(456, 266, "open.", "n")
    out += rect(690, 96, 190, 300, "area hot") + text(706, 126, "spectra-backend", "m")
    out += rect(706, 146, 158, 66) + text(722, 174, "Figures") + text(722, 197, "the one copy", "n")
    out += rect(706, 226, 158, 66) + text(722, 254, "Topics") + text(722, 277, "live samples", "n")
    for y in (96, 256):
        out += rect(960, y, 140, 140, "area") + text(974, y + 30, "spectra-", "m") + text(974, y + 51, "window", "m")
        out += text(974, y + 88, "Interface") + text(974, y + 113, "Renderer")
    out += arrow((610, 179), (690, 179)) + text(650, 168, "socket", "n c")
    for y in (166, 326):
        out += arrow((880, y - 8), (960, y - 8)) + arrow((960, y + 12), (880, y + 12))
    out += text(920, 146, "changes", "n c") + text(920, 202, "edits", "n c")
    out += text(20, 440, "An App runs this way unless it is given", "n") + text(20, 463, "the socket of a backend.", "n")
    out += text(440, 440, "The Python and Rust clients start the backend, and the backend starts one", "n")
    out += text(440, 463, "spectra-window per window. All of them talk over local sockets.", "n")
    return 486, out


def python_ipc_sequence():
    rows = (("s = sp.Session()", "HELLO", "WELCOME"),
            ('fig = s.figure("My Plot")', "REQ_CREATE_FIGURE", "RESP_FIGURE_CREATED"),
            ("ax = fig.subplot(1, 1, 1)", "REQ_CREATE_AXES", "RESP_AXES_CREATED"),
            ("line = ax.line(x, y)", "REQ_ADD_SERIES", "RESP_SERIES_ADDED"),
            ("fig.show()", "REQ_SHOW", "RESP_OK"),
            ("line.append(x, y)", "REQ_APPEND_DATA", "RESP_OK"))
    left, mid, right = 330, 700, 1070
    out = text(20, 36, "Your script", "h") + text(mid, 36, "spectra-backend", "h c") + text(1100, 36, "spectra-window", "h e")
    bottom = 76 + 92 * len(rows)
    out += path(f"M{left} 56 V{bottom} M{mid} 56 V{bottom}", "area")
    for i, (code, ask, answer) in enumerate(rows):
        y = 92 + 92 * i
        out += text(20, y + 5, code, "m")
        out += text((left + mid) / 2, y - 9, ask, "m c") + arrow((left, y), (mid, y))
        out += text((left + mid) / 2, y + 25, answer, "m n c") + arrow((mid, y + 34), (left, y + 34), cls="line dash")
    y = 92 + 92 * 4
    out += path(f"M{right} {y + 14} V{bottom}", "area")
    out += text((mid + right) / 2, y - 9, "starts the process", "n c") + arrow((mid, y), (right - 4, y))
    out += text((mid + right) / 2, y + 25, "the figure and its samples", "n c") + arrow((mid, y + 34), (right, y + 34))
    y += 92
    out += text((mid + right) / 2, y - 9, "only the new samples", "n c") + arrow((mid, y), (right, y))
    return bottom + 14, out


def topics_flow():
    out = text(20, 40, "Anyone publishes", "h") + text(420, 40, "Spectra keeps the newest samples", "h") + text(850, 40, "Any plot shows them", "h")
    sources = (("C++", "spectra::Publisher"), ("Python", "sp.Publisher"), ("Rust", "Publisher"),
               ("Any program", "JSON or CSV over UDP"), ("A plugin", "a data source"))
    for i, (who, how) in enumerate(sources):
        y = 86 + 52 * i
        out += text(20, y, who) + text(140, y, how, "n" if i > 2 else "m")
        out += path(f"M340 {y - 6} H372 V190", "line")
    out += arrow((372, 190), (420, 190))
    out += rect(420, 66, 340, 252, "box hot")
    for i, name in enumerate(("imu/accel_x", "imu/accel_y", "motor/rpm")):
        y = 104 + 48 * i
        out += text(440, y, name, "m")
        out += curve(590, y - 20, 150, 26, lambda t, k=i: 0.5 + 0.42 * math.sin((9 + 5 * k) * t + k), color="#59c3d0", width=1.6)
    out += text(440, 250, "4096 samples per topic by default.", "n")
    out += text(440, 273, "In spectra-backend, or in the app", "n") + text(440, 296, "itself when it runs alone.", "n")
    for y, k in ((66, 0), (200, 2)):
        out += grid(850, y, 250, 118) + curve(850, y, 250, 118, lambda t, k=k: 0.5 + 0.38 * math.sin((9 + 5 * k) * t + k))
        out += arrow((760, y + 59), (846, y + 59))
    out += text(20, 372, "A topic stays when its publisher leaves. A plot subscribes when you drop the topic on it, or with ax.subscribe_topic().", "n")
    return 392, out


def ros2_data_path():
    out = text(20, 40, "ROS thread", "h") + text(20, 68, "runs when a message arrives", "n")
    out += text(790, 40, "Main thread", "h") + text(790, 68, "runs once per frame", "n")
    out += path("M745 20 V404", "area dash")
    out += text(20, 196, "/imu/data", "m") + arrow((112, 190), (150, 190))
    out += node(150, 122, 240, "TopicSubscriptionHub", "one subscription per topic,", "one decode per message,", "whoever reads it")
    out += node(450, 100, 214, "GenericSubscriber", "takes the numeric field", "that is plotted")
    out += node(450, 236, 214, "Echo, rates, formulas", "use the same message", mono=False)
    out += arrow((390, 178), (420, 178), (420, 145), (450, 145)) + arrow((390, 178), (420, 178), (420, 270), (450, 270))
    out += text(790, 112, "ring buffer per field,", "n") + text(790, 135, "10,000 samples, no locks", "n")
    out += rect(698, 156, 94, 22, "box hot") + path("M717 156 v22 M736 156 v22 M755 156 v22 M774 156 v22", "area")
    out += arrow((664, 167), (698, 167))
    out += arrow((792, 167), (822, 167), (822, 196))
    out += node(790, 196, 300, "RosLivePlots", "appends the new samples to the", "LineSeries and drops old ones")
    out += arrow((940, 286), (940, 312))
    out += grid(790, 312, 300, 92, 6, 3) + curve(790, 312, 300, 92, lambda t: 0.5 + 0.33 * math.sin(15 * t) + 0.08 * math.sin(61 * t))
    out += text(20, 372, "Services, parameters and the node graph use a second", "n")
    out += text(20, 395, "ROS thread, so a burst of data does not delay them.", "n")
    return 424, out


def plugin_extension_points():
    x0, x1 = 330, 790
    out = rect(x0, 40, x1 - x0, 420) + path(f"M{x0} 76 H{x1}", "area")
    for x, name in ((346, "File"), (396, "View"), (450, "Transforms"), (552, "My Plugin")):
        out += text(x, 64, name, "n")
    out += path(f"M436 76 V460 M680 76 V460", "area")
    out += text(346, 104, "Topics", "n") + text(346, 140, "sine", "m") + text(346, 166, "motor", "m")
    out += text(694, 104, "Stats", "n")
    out += "".join(path(f"M694 {y} h{w}", "area") for y, w in ((128, 80), (146, 60), (164, 72), (182, 46)))
    out += grid(456, 100, 204, 330)
    for i in range(6):
        for j in range(4):
            shade = 0.15 + 0.75 * math.exp(-((i - 2.4) ** 2 + (j - 1.6) ** 2) / 4)
            out += f'<rect x="{474 + 28 * i}" y="{286 + 28 * j}" width="27" height="27" fill="#a7c98b" opacity="{shade:.2f}"/>'
    out += path("M456 232 H660 M590 100 V430", "line dash")
    out += rect(470, 122, 176, 62, "box") + text(482, 148, "> reset", "m") + path("M470 158 H646", "area") + text(482, 177, "Stats: Reset", "n")
    left, right = 300, 820
    out += label(left, 60, "Export formats, 1.3", "at the end of File > Export", (350, 70))
    out += label(left, 142, "Data sources, 1.3", "topics that you can plot", (340, 136))
    out += label(left, 224, "Commands and shortcuts, 1.0", "in the command palette", (470, 170))
    out += label(left, 306, "Custom series, 2.0", "with shaders of your own", (474, 330))
    out += text(right, 28, "Transforms, 1.1", "b") + text(right, 51, "in the Transforms menu", "n")
    out += path(f"M{right - 12} 22 H490 V44", "lead") + dot(490, 46)
    out += label(right, 142, "Panels and menu items, 2.3", "docked in the window", (760, 146), "right")
    out += label(right, 242, "Overlays, 1.2", "drawn over the plot", (590, 232), "right")
    return 484, out


DIAGRAMS = {f.__name__.replace("_", "-"): f for f in (
    data_model, render_pipeline, processes, python_ipc_sequence, topics_flow, ros2_data_path,
    plugin_extension_points)}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("names", nargs="*", help="only these")
    parser.add_argument("--browser", help="a Chromium browser, if it is not found")
    args = parser.parse_args()
    browser = args.browser or next(filter(None, map(shutil.which, BROWSERS)), None)
    if not browser:
        parser.error("no Chromium browser found: pass --browser")
    style = STYLE.replace("FONTS", (DOCS / "fonts").as_uri())
    for name in args.names or DIAGRAMS:
        height, body = DIAGRAMS[name]()
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            page = Path(tmp) / "page.html"
            page.write_text(f'<!doctype html><meta charset="utf-8"><style>{style}</style>'
                            f'<svg width="1120" height="{height}">{body}</svg>', encoding="utf-8")
            subprocess.run([browser, "--headless", "--disable-gpu", "--hide-scrollbars",
                            "--allow-file-access-from-files", f"--user-data-dir={tmp}/profile",
                            "--force-device-scale-factor=2", f"--window-size=1120,{height}",
                            f"--screenshot={OUT / name}.png", page.as_uri()],
                           check=True, capture_output=True)
        print(f"{name}.png  1120x{height}")


if __name__ == "__main__":
    main()

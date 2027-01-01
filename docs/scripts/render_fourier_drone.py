#!/usr/bin/env python3
"""Draw the clip docs/images/hero/fourier-drone.webp.

A Fourier series draws a quadcopter: each circle turns at its own speed, and the
tip of the last one is the pen. Then the camera comes down, the rotors start, and
the drone takes off over a surface that ripples below it. Every frame is a Spectra
figure; only the encoding is done by Pillow.

    pip install spectra-plot numpy pillow
    python docs/scripts/render_fourier_drone.py [OUT.webp]
"""

import os
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

os.environ.setdefault("SPECTRA_NO_NATIVE_DIALOGS", "1")
os.environ.setdefault("SPECTRA_NO_DAEMON_DISCOVERY", "1")
os.environ.setdefault("SPECTRA_DISPLAY", "inline")
os.environ.setdefault("SPECTRA_CONFIG_DIR", tempfile.mkdtemp(prefix="spectra-clip-"))

import numpy as np  # noqa: E402
import spectra as sp  # noqa: E402
from PIL import Image  # noqa: E402

OUT = Path(__file__).resolve().parents[1] / "images" / "hero" / "fourier-drone.webp"
WIDTH, HEIGHT, FPS, SECONDS = 1000, 560, 25, 10
FIRST = 172  # the loop starts while the drone hovers, for viewers that show only the first frame

PAGE = "#262824"
CORAL, CREAM, SAGE = (0.925, 0.588, 0.490), (0.953, 0.937, 0.878), (0.66, 0.74, 0.56)
HEIGHTS = [PAGE, "#2b2f29", "#3c4338", "#5d6853", "#8d9676", "#cdbf9c", "#f0b596", "#f5a68d"]
BOX = 12.0  # half the size of the axes, the same for x, y and z
GROUND = 11.0  # radius of the ground
FLOOR = -3.3
ARM = 2.05  # from the middle of the drone to a rotor
ROTORS = [ARM * np.exp(1j * (np.pi / 4 + k * np.pi / 2)) for k in range(4)]


def ease(t):
    t = np.clip(t, 0, 1)
    return t * t * t * (t * (6 * t - 15) + 10)


def ramp(t, start, end):
    return ease((t - start) / (end - start))


def outline(samples=4096, rotor=0.86, body=0.62, half_arm=0.13):
    """A quadcopter from above as one closed curve, at equal steps along it."""
    points = []
    for k in range(4):
        angle = np.pi / 4 + k * np.pi / 2
        a, b = np.arcsin(half_arm / body), np.arcsin(half_arm / rotor)
        points.append(body * np.exp(1j * np.linspace(angle - np.pi / 2 + a, angle - a, 40)))
        points.append(np.exp(1j * angle) * (ARM + rotor * np.exp(1j * np.linspace(np.pi + b, 3 * np.pi - b, 160))))
    points = np.concatenate(points)
    points = np.append(points, points[0])
    length = np.r_[0, np.cumsum(abs(np.diff(points)))]
    steps = np.linspace(0, length[-1], samples, endpoint=False)
    return np.interp(steps, length, points.real) + 1j * np.interp(steps, length, points.imag)


SHAPE = outline()
FACTORS, SPEEDS = np.fft.fft(SHAPE) / len(SHAPE), np.fft.fftfreq(len(SHAPE), 1 / len(SHAPE))
LARGEST = np.argsort(-abs(FACTORS))[:90]
FACTORS, SPEEDS = FACTORS[LARGEST], SPEEDS[LARGEST]


def series(s):
    """The sum of the Fourier series at s, from 0 to 1 for one turn round the shape."""
    return (FACTORS * np.exp(2j * np.pi * np.asarray(s)[:, None] * SPEEDS)).sum(1)


def draw_ground(t, shown, up, away, drone):
    g = np.linspace(-GROUND, GROUND, 241)
    X, Y = np.meshgrid(g, g)
    r = np.sqrt((X - drone.real * 0.25) ** 2 + (Y - drone.imag * 0.25) ** 2 + 0.6)
    front = 1 / (1 + np.exp((r - 1.0 - 4.2 * max(0, t - 4.9)) * 1.6))  # the first wave runs outwards
    rings = 0.5 * np.cos(2.1 * r - 2.2 * np.pi * t) * np.exp(-r / 7.5) * front * up * (1 - 0.6 * away)
    swell = 0.3 * np.sin(0.55 * X + 0.9 * t) * np.cos(0.5 * Y - 0.6 * t)
    dent = 0.5 * np.exp(-((r / 1.5) ** 2)) * up
    rim = ease((GROUND * 0.97 - np.hypot(X, Y)) / 6)  # the ground fades into the page
    Z = FLOOR + (rings + swell + 0.75 - dent) * rim * shown

    sp.surf(X, Y, Z, cmap=HEIGHTS, vmin=FLOOR, vmax=FLOOR + 1.5)
    sp.gca().series[-1].set(ambient=0.62, specular=0.0, opacity=float(min(1, shown * 1.6)))
    for row in range(0, len(g), 5):
        for part, alpha in ((0.86, 0.10), (0.74, 0.14), (0.60, 0.18), (0.45, 0.2)):
            inside = np.hypot(g, g[row]) < GROUND * part
            if inside.sum() > 2:
                sp.plot3(g[inside], np.full(inside.sum(), g[row]), Z[row][inside] + 0.02,
                         color=(*CREAM, alpha * shown), width=1.3)


def draw_frame(job):
    index, path = job
    t = index / FPS
    drawn = 0.35 * ramp(t, 0.3, 4.6) + 0.65 * float(np.clip((t - 0.3) / 4.3, 0, 1))
    circles = ramp(t, 0.0, 0.5) * (1 - ramp(t, 4.5, 5.1))
    swoop, up = ramp(t, 3.9, 6.3), ramp(t, 4.6, 6.2)
    away = float(np.clip((t - 8.0) / 1.6, 0, 1)) ** 2.2
    shown = ramp(t, 4.1, 6.0) * (1 - ramp(t, 8.9, 9.9))
    spin = max(0, t - 4.7)

    # The drone leaves past the camera, so it needs to know where the camera is.
    azimuth = np.radians(-90 + 10 * np.sin(0.5 * t) * (1 - swoop) + swoop * (28 + 7 * (t - 6)))
    drone = away * (13 + 5j) * np.exp(1j * azimuth)
    height = -1.0 + 1.7 * up + 0.14 * np.sin(2.4 * t) * up + 4.2 * away
    tilt = np.sin(0.5 * ramp(t, 7.7, 8.5))
    heading = np.exp(0.35j * up * np.sin(0.8 * (t - 5)))

    def place(points):
        p = np.atleast_1d(points) * heading
        nod = p.real * np.cos(azimuth) + p.imag * np.sin(azimuth)
        return p.real + drone.real, p.imag + drone.imag, height - tilt * nod

    def line(points, color, alpha, width):
        sp.plot3(*place(points), color=(*color, alpha), width=width)

    sp.figure(width=WIDTH, height=HEIGHT, show=False)
    sp.plot3([0, 0.001], [0, 0], [0, 0], color=(0, 0, 0, 0), width=0.1)  # 3D axes, also in an empty frame
    if shown > 0.002:
        draw_ground(t, shown, up, away, drone)
    if circles > 0.01:
        joints = np.r_[0, np.cumsum(FACTORS * np.exp(2j * np.pi * drawn * SPEEDS))]
        turn = np.exp(1j * np.linspace(0, 2 * np.pi, 90))
        for i in range(26):
            if abs(FACTORS[i]) > 0.012:
                line(joints[i] + abs(FACTORS[i]) * turn, CREAM, circles * (0.75 if i < 6 else 0.5), 1.8)
        line(joints, CREAM, 0.95 * circles, 2.4)
    if circles > 0.01 and drawn > 0:  # the height of the pen as a wave
        back = np.linspace(0, min(drawn, 0.62), 900)
        wave = 3.9 + 5.5 * back / 0.62 + 1j * series(drawn - back).imag
        for part, alpha in ((1, 0.25), (0.8, 0.3), (0.55, 0.45)):
            line(wave[back <= 0.62 * part], SAGE, alpha * circles, 3.0)
        line(np.array([series([drawn])[0], wave[0]]), CREAM, 0.45 * circles, 1.4)
        line(np.array([wave[0], wave[0] + 0.01]), SAGE, circles, 9)
    if drawn > 0:
        shape = series(np.linspace(0, drawn, max(8, int(1800 * drawn))))
        for alpha, width in ((0.10, 16), (0.20, 8), (1.0, 3.6)):  # a glow, then the line
            line(shape, CORAL, alpha, width)
        if circles > 0.01:
            sp.scatter3(*place(shape[-1:]), color=(1, 0.97, 0.93, circles), size=17, depthshade=False)
    if spin > 0:
        for k, rotor in enumerate(ROTORS):
            for j, alpha in enumerate((0.9, 0.5, 0.3, 0.18, 0.1)):  # the blades and their trail
                angle = 9 * min(spin, 1.2) ** 2 + 21.6 * max(0, spin - 1.2) - 0.16 * j * min(spin, 1)
                blade = 0.76 * np.exp(1j * angle * (1 if k % 2 else -1))
                line(rotor + blade * np.array([-1, 1]), CREAM, alpha * ramp(spin, 0, 0.4), 3.2)

    ax = sp.gca()
    ax.show_axes(False)
    sp.legend(False)
    ax.set_xlim(-BOX, BOX)
    ax.set_ylim(-BOX, BOX)
    ax.set_zlim(-BOX, BOX)
    ax.set(camera_azimuth=float(np.degrees(azimuth)), camera_elevation=74 - 54 * swoop,
           camera_distance=2.275 + 1.167 * swoop, camera_fov=34,
           camera_target=(0.6125 * (1 - swoop), 0, -0.117 - 0.07 * swoop))
    sp.savefig(path, width=2 * WIDTH, height=2 * HEIGHT, theme="dark", transparent=True)
    sp.close()


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else OUT
    count = FPS * SECONDS
    with tempfile.TemporaryDirectory() as folder:
        paths = [os.path.join(folder, f"{i:04d}.png") for i in range(count)]
        with ProcessPoolExecutor(4) as pool:
            list(pool.map(draw_frame, enumerate(paths), chunksize=8))
        frames = []
        for path in paths[FIRST:] + paths[:FIRST]:
            frame = Image.new("RGBA", (WIDTH, HEIGHT), PAGE)
            frame.alpha_composite(Image.open(path).convert("RGBA").resize(frame.size, Image.Resampling.LANCZOS))
            frames.append(frame.convert("RGB"))
    # kmax=1: every frame is complete. Frames that only hold the changes leave blocks in the dark parts.
    frames[0].save(out, save_all=True, append_images=frames[1:], duration=1000 // FPS, loop=0,
                   quality=84, method=4, kmin=0, kmax=1)
    print(f"{out}: {len(frames)} frames, {out.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()

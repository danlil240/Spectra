#!/usr/bin/env python3
"""
Spectra Example — Save an Animation as a Video

sp.record() calls your function before each frame and writes the frames to a video.
No window opens.  The ending of the name picks the format: .mp4, .webm, .gif, ...

Needs ffmpeg on the PATH, or: pip install "spectra-plot[video]"

Usage:
    python examples/easy_record.py [ripple.mp4]
"""

import os
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra as sp

DURATION = 6.0   # seconds; both the waves and the camera end where they began

sp.use_inline()   # draw without a window

x, y = np.meshgrid(np.linspace(-6, 6, 120), np.linspace(-6, 6, 120))
r = np.hypot(x, y)


def height(t):
    return np.cos(2 * r - 2 * np.pi * t / DURATION * 4) * np.exp(-0.25 * r)


surface = sp.surf(x, y, height(0), cmap="viridis")


def update(t, dt, ax):
    surface.set_data_xyz(x.ravel(), y.ravel(), height(t).ravel())
    ax.set(camera_azimuth=45 + 360 * t / DURATION)


out = sys.argv[1] if len(sys.argv) > 1 else "ripple.mp4"
print("Saved", sp.record(out, update, duration=DURATION, width=1280, height=720, theme="dark"))

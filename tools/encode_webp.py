#!/usr/bin/env python3
"""Encode PNG frames as an animated WebP: encode_webp.py DIR/%03d.png OUT.webp [--window RADIUS]

For clips with more colours and motion than a GIF can hold at a small size
(tools/encode_gif.py is for the others).  Every frame is stored complete: frames
that hold only the changes leave blocks behind in dark, still parts.
Needs ffmpeg, numpy and Pillow.
"""

import argparse
import os

import numpy as np
from PIL import Image

from encode_gif import draw_outline, read_frames


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("frames", help="ffmpeg's pattern of the frames: DIR/%%03d.png")
    ap.add_argument("webp")
    ap.add_argument("--fps", type=float, default=25)
    ap.add_argument("--size", default="1000x564")
    ap.add_argument("--quality", type=int, default=80)
    ap.add_argument("--window", type=float, metavar="RADIUS", help="outline with round corners")
    args = ap.parse_args()

    frames = read_frames(args.frames, *map(int, args.size.split("x")))
    images = list(frames)
    if args.window:
        outside = draw_outline(frames, args.window)
        alpha = np.where(outside, 0, 255).astype(np.uint8)
        images = [np.dstack([frame, alpha]) for frame in frames]
    first, *others = map(Image.fromarray, images)
    first.save(args.webp, save_all=True, append_images=others, duration=round(1000 / args.fps),
               loop=0, quality=args.quality, method=4, kmin=0, kmax=1)
    print(f"{args.webp}: {len(images)} frames, {os.path.getsize(args.webp) / 1e6:.2f} MB")


if __name__ == "__main__":
    main()

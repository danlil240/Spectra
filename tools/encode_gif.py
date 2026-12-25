#!/usr/bin/env python3
"""Encode PNG frames as a small, smooth GIF: encode_gif.py DIR/%03d.png OUT.gif [--fps 50/3]

Made for clips on a plain dark background (tools/make_readme_gif.sh).  GIF has
256 colours and stores what changed between frames, so this
  - keeps a pixel as it was while its change is too small to see,
  - picks the palette by how different colours look (k-means in OKLab), and
  - blends the two palette colours around each pixel in a fixed 4x4 pattern,
    which hides colour steps without the crawling noise of error diffusion.
--window RADIUS draws a thin outline with round corners, transparent outside, so
that a screenshot of a window looks like one on light and dark pages.
Needs ffmpeg and numpy.  Frames of a compressed video work badly: its noise costs megabytes.
"""

import argparse
import os
import subprocess

import numpy as np

BITS = 6  # per channel, of the colour histogram and the lookup table
OUTLINE = np.array([58.0, 84.0, 116.0])
BAYER = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]])


def oklab(rgb8):
    c = np.asarray(rgb8, np.float64) / 255.0
    c = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    lms = np.cbrt(c @ np.array([[0.4122, 0.2119, 0.0883], [0.5363, 0.6807, 0.2817],
                                [0.0514, 0.1074, 0.6300]]))
    return lms @ np.array([[0.2105, 1.9780, 0.0259], [0.7936, -2.4286, 0.7828],
                           [-0.0041, 0.4506, -0.8087]])


def read_frames(pattern, width, height):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-threads", "4", "-i", pattern, "-vf",
                          f"scale={width}:{height}:flags=lanczos", "-f", "rawvideo", "-pix_fmt",
                          "rgb24", "-"], capture_output=True, check=True)
    return np.frombuffer(raw.stdout, np.uint8).reshape(-1, height, width, 3).copy()


def draw_outline(frames, radius):
    """Outline the frames as a window with round corners; returns the pixels outside it."""
    _, h, w, _ = frames.shape
    y, x = np.mgrid[0:h, 0:w] + 0.5
    x, y = np.abs(x - w / 2) - (w / 2 - radius), np.abs(y - h / 2) - (h / 2 - radius)
    # Distance to the window's edge, negative inside.
    edge = np.hypot(np.maximum(x, 0), np.maximum(y, 0)) + np.minimum(np.maximum(x, y), 0) - radius
    share = np.clip(1.5 - np.abs(edge + 0.75), 0, 1)[..., None]
    share[edge > 0] = 1
    for frame in frames:
        frame[:] = np.rint(frame * (1 - share) + OUTLINE * share)
    return edge > 0


def write_gif(gif, frames, palette, fps, loop=True):
    """Write frames that hold only colours of the palette: 256 rows of RGBA."""
    n, h, w, channels = frames.shape
    pal_file = gif + ".palette"
    with open(pal_file, "wb") as f:
        f.write(palette.tobytes())
    try:
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt",
                        "rgba" if channels == 4 else "rgb24", "-s", f"{w}x{h}", "-r", fps,
                        "-i", "-",
                        "-f", "rawvideo", "-pix_fmt", "rgba", "-s", "16x16", "-i", pal_file,
                        "-filter_complex", "[0][1]paletteuse=dither=none:diff_mode=rectangle",
                        "-loop", "0" if loop else "-1", "-f", "gif", gif],
                       input=frames.tobytes(), check=True)
    finally:
        os.remove(pal_file)


def gif_images(data):
    """Where the parts of each image of a GIF are: control block, descriptor, pixels, end."""
    def skip_blocks(at):
        while data[at]:
            at += data[at] + 1
        return at + 1

    def colors(flags):
        return 3 << ((flags & 7) + 1) if flags & 0x80 else 0

    at, control = 13 + colors(data[10]), None
    while data[at] != 0x3B:  # the trailer
        if data[at] == 0x21:  # an extension
            control = at if data[at + 1] == 0xF9 else control
            at = skip_blocks(at + 2)
        else:
            pixels = at + 10 + colors(data[at + 9])
            end = skip_blocks(pixels + 1)
            yield control, at, pixels, end
            at = end


def paints_nothing(data, control, descriptor, pixels, end):
    """Whether an image is one transparent pixel: ffmpeg's way to keep the last frame."""
    if data[descriptor + 5 : descriptor + 9] != b"\1\0\1\0" or not data[control + 3] & 1:
        return False
    codes = int.from_bytes(data[pixels + 2 : end - 1], "little")  # clear, the pixel, end
    bits = data[pixels] + 1
    return codes >> bits & (1 << bits) - 1 == data[control + 6]


def cut_corners(gif, first_frame, outside, palette, fps):
    """Make the pixels outside the window transparent.

    Only the first image needs it, as the others leave these pixels alone.  ffmpeg
    would store every frame in full if they had transparent pixels, so it writes
    the first one as a file of its own, which takes the place of the image here.
    """
    data = open(gif, "rb").read()
    images = list(gif_images(data))
    for image in images[1:]:
        x, y, w, h = np.frombuffer(data, "<u2", 4, image[1] + 1)
        if outside[y : y + h, x : x + w].any() and not paints_nothing(data, *image):
            raise SystemExit(f"{gif}: something moves at the window's corners")

    single = gif + ".first"
    pixels = np.dstack([first_frame, np.where(outside, 0, 255).astype(np.uint8)])
    clear = palette.copy()
    clear[-1] = 0
    try:
        write_gif(single, pixels[None], clear, fps, loop=False)
        first = open(single, "rb").read()
    finally:
        os.remove(single)
    (control, descriptor, start, end), = gif_images(first)
    (old_control, _, _, old_end), *_ = images
    settings = bytearray(first[control : control + 8])
    settings[3] = 1 << 2 | 1  # the next image goes on top; has a transparent colour
    settings[4:6] = data[old_control + 4 : old_control + 6]  # the delay
    table = first[13 : 13 + 768] if start == descriptor + 10 else first[descriptor + 10 : start]
    with open(gif, "wb") as f:
        f.write(data[:old_control] + settings + first[descriptor : descriptor + 9] + b"\x87" + table
                + first[start:end] + data[old_end:])


def hold_still(frames, threshold):
    """Drop changes of at most `threshold` (of 255), and near-background noise."""
    background = np.median(frames[0].reshape(-1, 3), axis=0).astype(np.int16)
    held = None
    for frame in frames:
        new = frame.astype(np.int16)
        new[np.abs(new - background).max(axis=2) <= 4] = background
        if held is not None:
            keep = (np.abs(new - held).max(axis=2) <= threshold) & (new != background).any(axis=2)
            new[keep] = held[keep]
        held = new
        frame[:] = new
    return background


def bins_of(frame):
    q = (frame >> (8 - BITS)).astype(np.int32)
    return q[..., 0] << (2 * BITS) | q[..., 1] << BITS | q[..., 2]


def squared_distances(a, b):
    return np.maximum((a * a).sum(1)[:, None] + (b * b).sum(1) - 2.0 * a @ b.T, 0.0)


def pick_palette(colors, counts, background, size):
    """`size` colours, the background's first and exact."""
    lab, weight = oklab(colors), counts**0.25  # colours of short moments count too
    centers = [oklab(background)]
    nearest = ((lab - centers[0]) ** 2).sum(1)
    for _ in range(size - 1):  # the colour that would gain the most
        centers.append(lab[np.argmax(nearest * weight)])
        nearest = np.minimum(nearest, ((lab - centers[-1]) ** 2).sum(1))
    centers = np.array(centers)
    mean = np.tile(np.asarray(background, np.float64), (size, 1))
    for _ in range(24):
        owner = squared_distances(lab, centers).argmin(1)
        total = np.bincount(owner, weight, size)
        used = total > 0
        used[0] = False
        for k in range(3):
            centers[used, k] = np.bincount(owner, weight * lab[:, k], size)[used] / total[used]
            mean[used, k] = np.bincount(owner, weight * colors[:, k], size)[used] / total[used]
    return np.clip(np.rint(mean), 0, 255).astype(np.uint8)


def blend_table(bins, colors, palette, levels):
    """Per colour bin: its palette colour, the one to blend in, and how much (of 16)."""
    lab, pal = oklab(colors), oklab(palette)
    d2 = squared_distances(lab, pal)
    near = np.argsort(d2, axis=1)[:, :10]
    a = pal[near[:, 0]]
    b = pal[near[:, 1:]]
    ab = b - a[:, None]
    length2 = np.maximum((ab * ab).sum(2), 1e-12)
    share = np.clip(((lab - a)[:, None] * ab).sum(2) / length2, 0.0, 0.5)
    share = np.rint(share * 2 * levels) / (2 * levels)
    left = a[:, None] + share[..., None] * ab - lab[:, None]
    # A pair far apart shows as dots: it must gain more than a close one.
    cost = (left * left).sum(2) + 0.12 * length2 * (share > 0)
    best = cost.argmin(1)
    row = np.arange(len(lab))
    first = np.zeros(1 << (3 * BITS), np.uint8)
    second, amount = first.copy(), first.copy()
    first[bins], second[bins] = near[:, 0], near[row, best + 1]
    amount[bins] = np.rint(share[row, best] * 16)
    amount[bins[near[:, 0] == 0]] = 0  # the background stays plain
    return first, second, amount


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("frames", help="ffmpeg's pattern of the frames: DIR/%%03d.png")
    ap.add_argument("gif")
    ap.add_argument("--fps", default="50/3", help="GIF delays are whole 1/100 s: 50/3, 20, 25 ...")
    ap.add_argument("--size", default="800x450")
    ap.add_argument("--threshold", type=int, default=5, help="largest change (of 255) to drop")
    ap.add_argument("--colors", type=int, default=255)
    ap.add_argument("--levels", type=int, default=2, help="blend steps; 0 = no blending")
    ap.add_argument("--window", type=float, metavar="RADIUS", help="outline with round corners")
    args = ap.parse_args()

    frames = read_frames(args.frames, *map(int, args.size.split("x")))
    outside = draw_outline(frames, args.window) if args.window else None
    background = hold_still(frames, args.threshold)
    counts = np.zeros(1 << (3 * BITS), np.int64)
    sums = np.zeros((3, counts.size))
    for frame in frames:
        b = bins_of(frame).ravel()
        counts += np.bincount(b, minlength=counts.size)
        for k in range(3):
            sums[k] += np.bincount(b, frame[..., k].ravel(), counts.size)
    bins = np.flatnonzero(counts)
    colors = (sums[:, bins] / counts[bins]).T
    palette = pick_palette(colors, counts[bins], background, args.colors)
    first, second, amount = blend_table(bins, colors, palette, max(args.levels, 1))
    if args.levels == 0:
        amount[:] = 0
    n, h, w, _ = frames.shape
    pattern = np.tile(BAYER, (h // 4 + 1, w // 4 + 1))[:h, :w]
    for frame in frames:
        b = bins_of(frame)
        frame[:] = palette[np.where(pattern < amount[b], second[b], first[b])]

    # The frames hold palette colours only, so ffmpeg just writes them.
    swatch = np.full((256, 4), 255, np.uint8)
    swatch[:, :3] = background
    swatch[: len(palette), :3] = palette
    write_gif(args.gif, frames, swatch, args.fps)
    if args.window:
        cut_corners(args.gif, frames[0], outside, swatch, args.fps)
    print(f"{args.gif}: {n} frames, {w}x{h}, {os.path.getsize(args.gif) / 1e6:.2f} MB")


if __name__ == "__main__":
    main()

"""Easy offscreen rendering — one call to render a plot to pixels or file.

No daemon, no IPC, no windows. Uses the Vulkan GPU directly in-process.
Requires ``libspectra_embed.so`` (build with ``-DSPECTRA_BUILD_EMBED_SHARED=ON``).

Usage::

    import spectra.embed as spe

    # Render to pixels (bytes, RGBA)
    img = spe.render(x, y)
    img.width, img.height, img.data  # 800, 600, bytes(800*600*4)

    # Save to PNG
    spe.render(x, y, save="plot.png")

    # Scatter
    spe.scatter(x, y, save="scatter.png")

    # Custom size + title
    spe.render(x, y, width=1920, height=1080, title="My Plot", save="hd.png")

    # Multiple series
    spe.render_multi([
        (x, y1, "sin"),
        (x, y2, "cos"),
    ], title="Comparison", save="multi.png")

    # Histogram
    spe.histogram(values, bins=50, save="hist.png")
"""

from __future__ import annotations

import os
from typing import List, Optional, Sequence, Tuple, Union

from ._embed import _png_bytes

# Type alias
ArrayLike = Union[List[float], Tuple[float, ...], Sequence[float]]


# ─── Rendered Image ──────────────────────────────────────────────────────────


class Image:
    """Container for rendered RGBA pixel data."""

    __slots__ = ("data", "width", "height")

    def __init__(self, data: bytes, width: int, height: int) -> None:
        self.data = data
        self.width = width
        self.height = height

    @property
    def stride(self) -> int:
        return self.width * 4

    @property
    def size_bytes(self) -> int:
        return len(self.data)

    def __len__(self) -> int:
        return len(self.data)

    def __bool__(self) -> bool:
        return len(self.data) > 0

    def save(self, path: str) -> bool:
        """Save to a PNG file (other formats need Pillow). Returns True."""
        return _save_png_raw(self.data, self.width, self.height, path)


def _save_png_raw(data: bytes, width: int, height: int, path) -> bool:
    """Save raw RGBA bytes to PNG, or to another format when Pillow is installed."""
    path = os.fspath(path)
    suffix = os.path.splitext(path)[1].lower()
    if suffix not in ("", ".png"):
        try:
            from PIL import Image as PILImage
        except ImportError:
            raise ValueError(f"cannot save {path!r}: only .png works without Pillow "
                             "(pip install Pillow)") from None
        PILImage.frombytes("RGBA", (width, height), data).save(path)
        return True
    with open(path, "wb") as f:
        f.write(_png_bytes(data, width, height))
    return True


# ─── Public API ──────────────────────────────────────────────────────────────


def render(
    x,
    y,
    *,
    width: int = 800,
    height: int = 600,
    save: Optional[str] = None,
    title: Optional[str] = None,
    xlabel: Optional[str] = None,
    ylabel: Optional[str] = None,
    theme: Optional[str] = None,
    fmt: str = "-",
    grid: bool = True,
) -> Image:
    """Render a line plot to pixels.

    Args:
        x: X data (list, tuple, or numpy array).
        y: Y data (list, tuple, or numpy array).
        width: Image width in pixels (default 800).
        height: Image height in pixels (default 600).
        save: If provided, save PNG to this path.
        title: Plot title.
        xlabel: X axis label.
        ylabel: Y axis label.
        theme: Theme name ("dark", "night", or "light").
        fmt: MATLAB-style format string (default "-").
        grid: Whether to show the grid (default True).

    Returns:
        Image with .data (bytes), .width, .height attributes.

    Example::

        import spectra.embed as spe
        img = spe.render([0,1,2,3], [0,1,4,9])
        spe.render([0,1,2,3], [0,1,4,9], save="plot.png", title="My Plot")
    """
    return _render_with_options(x, y, width=width, height=height, save=save,
                                title=title, xlabel=xlabel, ylabel=ylabel,
                                theme=theme, fmt=fmt, grid=grid, scatter=False)


def scatter(
    x,
    y,
    *,
    width: int = 800,
    height: int = 600,
    save: Optional[str] = None,
    title: Optional[str] = None,
    xlabel: Optional[str] = None,
    ylabel: Optional[str] = None,
    theme: Optional[str] = None,
    grid: bool = True,
) -> Image:
    """Render a scatter plot to pixels.

    Same arguments as render() (except no ``fmt``). Returns Image.

    Example::

        import spectra.embed as spe
        spe.scatter([1,2,3,4], [1,4,2,8], save="scatter.png")
    """
    return _render_with_options(x, y, width=width, height=height, save=save,
                                title=title, xlabel=xlabel, ylabel=ylabel,
                                theme=theme, fmt="-", grid=grid, scatter=True)


def render_multi(
    series_list: List[Tuple],
    *,
    width: int = 800,
    height: int = 600,
    save: Optional[str] = None,
    title: Optional[str] = None,
    xlabel: Optional[str] = None,
    ylabel: Optional[str] = None,
    theme: Optional[str] = None,
    grid: bool = True,
) -> Image:
    """Render multiple series on a single plot.

    Args:
        series_list: List of (x, y), (x, y, label) or (x, y, fmt, label)
            tuples; fmt is a format string such as "r--" or "bo".
        width: Image width.
        height: Image height.
        save: Save path (PNG).
        title: Plot title.
        xlabel: X axis label.
        ylabel: Y axis label.
        theme: Theme name ("dark", "night", or "light").
        grid: Whether to show the grid (default True).

    Example::

        spe.render_multi([
            ([0,1,2,3], [0,1,4,9], "quadratic"),
            ([0,1,2,3], [0,1,2,3], "linear"),
        ], title="Comparison", save="multi.png")
    """
    return _render_with_options_multi(series_list, width=width, height=height,
                                      save=save, title=title, xlabel=xlabel,
                                      ylabel=ylabel, theme=theme, grid=grid)


def histogram(
    values,
    *,
    bins: int = 30,
    width: int = 800,
    height: int = 600,
    save: Optional[str] = None,
    title: Optional[str] = None,
    xlabel: Optional[str] = None,
    ylabel: Optional[str] = None,
    theme: Optional[str] = None,
) -> Image:
    """Render a histogram to pixels.

    Uses the native Axes.histogram() series for accurate rendering.

    Example::

        import numpy as np
        spe.histogram(np.random.randn(10000), bins=50, save="hist.png")
    """
    return _render_histogram_impl(values, bins=bins, width=width, height=height,
                                   save=save, title=title, xlabel=xlabel,
                                   ylabel=ylabel, theme=theme)


def render_bar(
    positions,
    heights,
    *,
    width: int = 800,
    height: int = 600,
    save: Optional[str] = None,
    title: Optional[str] = None,
    xlabel: Optional[str] = None,
    ylabel: Optional[str] = None,
    theme: Optional[str] = None,
    label: Optional[str] = None,
    grid: bool = True,
) -> Image:
    """Render a bar chart to pixels.

    Args:
        positions: X positions of the bars.
        heights: Height of each bar.
        width: Image width in pixels (default 800).
        height: Image height in pixels (default 600).
        save: Save path (PNG).
        title: Plot title.
        xlabel: X axis label.
        ylabel: Y axis label.
        theme: Theme name ("dark", "night", or "light").
        label: Series label for legend.
        grid: Whether to show the grid (default True).

    Returns:
        Image with .data (bytes), .width, .height attributes.

    Example::

        spe.render_bar([1,2,3,4,5], [10,25,15,30,20], title="Sales", save="bar.png")
    """
    return _render_bar_impl(positions, heights, width=width, height=height,
                             save=save, title=title, xlabel=xlabel,
                             ylabel=ylabel, theme=theme, label=label, grid=grid)


# ─── Full-surface path (supports titles, labels, multi-series) ───────────────

def _render_with_options(
    x, y, *, width, height, save, title, xlabel, ylabel,
    theme=None, fmt="-", grid=True, scatter_mode=False, scatter=False
) -> Image:
    """Use the full EmbedSurface for richer rendering with titles/labels/theme.

    dpi_scale and msaa intentionally use defaults (1.0 and 1) since the
    high-level render API targets pixel-exact offscreen output.
    """
    from ._embed import EmbedSurface

    surface = EmbedSurface(width, height, theme=theme)
    fig = surface.figure()
    ax = fig.subplot(1, 1, 1)

    if scatter:
        ax.scatter(x, y)
    else:
        _apply_fmt(ax.line(x, y), fmt)

    if title:
        ax.set_title(title)
    if xlabel:
        ax.set_xlabel(xlabel)
    if ylabel:
        ax.set_ylabel(ylabel)
    ax.set_grid(grid)
    ax.auto_fit()

    pixels = surface.render()
    img = Image(pixels, surface.width, surface.height)

    if save:
        img.save(save)

    return img


_FMT_LINE_STYLES = (
    ("--", "dashed"),
    ("-..", "dashdotdot"),
    ("-.", "dashdot"),
    ("-", "solid"),
    (":", "dotted"),
)
_FMT_COLOR_CHARS = "bgrcmykw"


def _apply_fmt(series, fmt: Optional[str]) -> None:
    """Apply a MATLAB/matplotlib format string ("r--o") to an embed series."""
    if not fmt or fmt == "-":
        return
    from ._colors import SPECTRA_NAMED
    from ._embed import _MARKER_STYLES

    color = marker = line = None
    rest = fmt
    while rest:
        for token, style in _FMT_LINE_STYLES:
            if rest.startswith(token):
                if line is not None:
                    raise ValueError(f"unrecognised format string {fmt!r}")
                line, rest = style, rest[len(token):]
                break
        else:
            ch, rest = rest[0], rest[1:]
            if ch in _FMT_COLOR_CHARS and color is None:
                color = ch
            elif ch.lower() in _MARKER_STYLES and marker is None:
                marker = ch
            else:
                raise ValueError(f"unrecognised format string {fmt!r}")
    if color is not None:
        series.set_color(*SPECTRA_NAMED[color])
    if marker is not None:
        series.set_marker_style(marker)
    if line is not None:
        series.set_line_style(line)
    elif marker is not None:
        series.set_line_style("none")   # "o" alone: markers only, as in matplotlib


def _split_multi_entry(entry):
    """render_multi entry -> (x, y, fmt, label).

    Accepts (x, y), (x, y, label) and (x, y, fmt, label).
    """
    n = len(entry)
    if n == 2:
        return entry[0], entry[1], None, None
    if n == 3:
        return entry[0], entry[1], None, entry[2]
    if n == 4:
        return entry[0], entry[1], entry[2], entry[3]
    raise ValueError(
        f"render_multi entries are (x, y), (x, y, label) or (x, y, fmt, label); got {n} items"
    )


def _render_with_options_multi(
    series_list, *, width, height, save, title, xlabel, ylabel, theme=None, grid=True
) -> Image:
    """Multi-series render using full EmbedSurface."""
    from ._embed import EmbedSurface

    surface = EmbedSurface(width, height, theme=theme)
    fig = surface.figure()
    ax = fig.subplot(1, 1, 1)

    for entry in series_list:
        x, y, fmt, label = _split_multi_entry(entry)
        _apply_fmt(ax.line(x, y, label=label), fmt)

    if title:
        ax.set_title(title)
    if xlabel:
        ax.set_xlabel(xlabel)
    if ylabel:
        ax.set_ylabel(ylabel)
    ax.set_grid(grid)
    ax.auto_fit()

    pixels = surface.render()
    img = Image(pixels, surface.width, surface.height)

    if save:
        img.save(save)

    return img


def _render_histogram_impl(values, *, bins, width, height, save, title,
                             xlabel=None, ylabel=None, theme=None) -> Image:
    """Histogram render using native Axes.histogram() series."""
    from ._embed import EmbedSurface

    surface = EmbedSurface(width, height, theme=theme)
    fig = surface.figure()
    ax = fig.subplot(1, 1, 1)
    ax.histogram(values, bins=bins)

    if title:
        ax.set_title(title)
    if xlabel:
        ax.set_xlabel(xlabel)
    if ylabel:
        ax.set_ylabel(ylabel)
    ax.auto_fit()

    pixels = surface.render()
    img = Image(pixels, surface.width, surface.height)

    if save:
        img.save(save)

    return img


def _render_bar_impl(positions, heights, *, width, height, save, title,
                      xlabel=None, ylabel=None, theme=None, label=None, grid=True) -> Image:
    """Bar chart render using native Axes.bar() series."""
    from ._embed import EmbedSurface

    surface = EmbedSurface(width, height, theme=theme)
    fig = surface.figure()
    ax = fig.subplot(1, 1, 1)
    ax.bar(positions, heights, label=label)

    if title:
        ax.set_title(title)
    if xlabel:
        ax.set_xlabel(xlabel)
    if ylabel:
        ax.set_ylabel(ylabel)
    ax.set_grid(grid)
    ax.auto_fit()

    pixels = surface.render()
    img = Image(pixels, surface.width, surface.height)

    if save:
        img.save(save)

    return img

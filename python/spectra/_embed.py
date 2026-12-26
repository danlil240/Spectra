"""EmbedSurface — in-process GPU-accelerated plotting for embedding in Qt/GTK/etc.

Unlike the IPC-based Session/Figure API, EmbedSurface runs the Vulkan renderer
directly inside the host process and renders plots to a CPU pixel buffer that
can be painted into any widget.

Uses the Linux wheel runtime or ``libspectra_embed.so`` (build with ``-DSPECTRA_BUILD_EMBED_SHARED=ON``).

Usage::

    from spectra._embed import EmbedSurface
    surface = EmbedSurface(800, 600)
    fig = surface.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0,1,2,3], [0,1,4,9])
    pixels = surface.render()  # returns bytes (RGBA, width*height*4)
"""

from __future__ import annotations

import ctypes
import ctypes.util
import os
import sys
from pathlib import Path
from typing import Optional, Tuple

from ._series import _unmasked

# ─── Library loading ─────────────────────────────────────────────────────────

_lib: Optional[ctypes.CDLL] = None

# Callback prototypes. Keep references to installed callbacks alive
# on the owning Python object so they are not garbage-collected while the C
# side still holds the function pointer.
SpectraFrameCb = ctypes.CFUNCTYPE(
    None, ctypes.c_void_p, ctypes.c_float, ctypes.c_float, ctypes.c_void_p
)
SpectraRedrawCb = ctypes.CFUNCTYPE(None, ctypes.c_void_p)

# Interactive event callback prototypes.
SpectraPointSelectedCb = ctypes.CFUNCTYPE(
    None,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_size_t,
    ctypes.c_double,
    ctypes.c_double,
    ctypes.c_void_p,
)
SpectraSeriesSelectedCb = ctypes.CFUNCTYPE(
    None, ctypes.c_int, ctypes.c_int, ctypes.c_void_p
)
SpectraHoverCb = ctypes.CFUNCTYPE(
    None,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_size_t,
    ctypes.c_double,
    ctypes.c_double,
    ctypes.c_void_p,
)
SpectraViewChangedCb = ctypes.CFUNCTYPE(
    None,
    ctypes.c_double,
    ctypes.c_double,
    ctypes.c_double,
    ctypes.c_double,
    ctypes.c_void_p,
)


def _in_jupyter_kernel() -> bool:
    """True inside a Jupyter kernel (where widgets can render), not plain IPython."""
    try:
        from IPython import get_ipython
    except ImportError:
        return False
    ip = get_ipython()
    return ip is not None and getattr(ip, "kernel", None) is not None


_LIBRARY_NAMES = ("libspectra_embed.so", "spectra_embed.dll", "libspectra_embed.dylib")


def _find_library() -> str:
    """Locate the embed library, searching common paths."""
    # 1. Explicit env var
    env_path = os.environ.get("SPECTRA_EMBED_LIB")
    if env_path and os.path.isfile(env_path):
        return env_path

    # 2. Inside the installed package: spectra/_lib/ (wheels), or next to this file
    pkg_dir = Path(__file__).resolve().parent
    runtime = pkg_dir / "_lib" / "libspectra_wheel.so"
    if runtime.is_file():
        return str(runtime)
    for directory in (pkg_dir / "_lib", pkg_dir):
        for name in _LIBRARY_NAMES:
            candidate = directory / name
            if candidate.is_file():
                return str(candidate)

    # 3. Build directory (development)
    # Walk up from python/spectra/ to project root, then check build/
    project_root = pkg_dir.parent.parent
    for build_dir in ["build", "cmake-build-debug", "cmake-build-release"]:
        for name in _LIBRARY_NAMES:
            candidate = project_root / build_dir / name
            if candidate.is_file():
                return str(candidate)

    # 4. System search (only accept resolvable absolute paths)
    found = ctypes.util.find_library("spectra_embed")
    if found and os.path.isabs(found) and os.path.isfile(found):
        return found

    raise FileNotFoundError(
        "Cannot find libspectra_embed (the spectra-plot wheels contain it). Build with:\n"
        "  cmake -B build -DSPECTRA_BUILD_EMBED_SHARED=ON\n"
        "  cmake --build build --target spectra_embed\n"
        "Or set SPECTRA_EMBED_LIB to the library's path"
    )


class _SpectraEmbedConfig(ctypes.Structure):
    """Mirrors SpectraEmbedConfig from spectra_embed_c.h."""

    _fields_ = [
        ("width", ctypes.c_uint32),
        ("height", ctypes.c_uint32),
        ("msaa", ctypes.c_uint32),
        ("dpi_scale", ctypes.c_float),
        ("background_alpha", ctypes.c_float),
        ("theme", ctypes.c_char_p),
        ("show_imgui_chrome", ctypes.c_int),
        ("show_command_bar", ctypes.c_int),
        ("show_status_bar", ctypes.c_int),
        ("show_nav_rail", ctypes.c_int),
        ("show_inspector", ctypes.c_int),
        ("show_legend", ctypes.c_int),
        ("show_crosshair", ctypes.c_int),
    ]


def _load_lib() -> ctypes.CDLL:
    global _lib
    if _lib is not None:
        return _lib

    path = _find_library()
    try:
        _lib = ctypes.CDLL(path)
    except OSError as e:
        if sys.platform == "win32" and not ctypes.util.find_library("vulkan-1"):
            raise OSError(
                f"Cannot load {path}: this PC has no Vulkan (vulkan-1.dll). It comes with "
                "the graphics driver; install or update that."
            ) from e
        raise

    # ── Declare function signatures ──────────────────────────────────────

    # Lifecycle
    _lib.spectra_embed_create.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    _lib.spectra_embed_create.restype = ctypes.c_void_p

    _lib.spectra_embed_create_ex.argtypes = [
        ctypes.c_uint32,  # width
        ctypes.c_uint32,  # height
        ctypes.c_char_p,  # theme
        ctypes.c_float,  # dpi_scale
        ctypes.c_uint32,  # msaa
        ctypes.c_float,  # bg_alpha
    ]
    _lib.spectra_embed_create_ex.restype = ctypes.c_void_p

    _lib.spectra_embed_config_default.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_config_default.restype = None

    _lib.spectra_embed_create_config.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_create_config.restype = ctypes.c_void_p

    _lib.spectra_embed_destroy.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_destroy.restype = None

    _lib.spectra_embed_is_valid.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_is_valid.restype = ctypes.c_int

    # Figure
    _lib.spectra_embed_figure.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_figure.restype = ctypes.c_void_p

    _lib.spectra_embed_active_figure.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_active_figure.restype = ctypes.c_void_p

    # Optional: older libraries do not export it.
    if hasattr(_lib, "spectra_embed_set_active_figure"):
        _lib.spectra_embed_set_active_figure.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        _lib.spectra_embed_set_active_figure.restype = ctypes.c_int

    # Axes
    _lib.spectra_figure_subplot.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    _lib.spectra_figure_subplot.restype = ctypes.c_void_p

    _lib.spectra_figure_subplot3d.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    _lib.spectra_figure_subplot3d.restype = ctypes.c_void_p

    # Series
    _lib.spectra_axes_line_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes_line_f64.restype = ctypes.c_void_p
    _lib.spectra_axes_line.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes_line.restype = ctypes.c_void_p

    _lib.spectra_axes_scatter_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes_scatter_f64.restype = ctypes.c_void_p
    _lib.spectra_axes_scatter.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes_scatter.restype = ctypes.c_void_p

    _lib.spectra_series_set_x_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_x_f64.restype = None
    _lib.spectra_series_set_x.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_x.restype = None

    _lib.spectra_series_set_y_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_y_f64.restype = None
    _lib.spectra_series_set_y.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_y.restype = None

    _lib.spectra_series_set_data_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_data_f64.restype = None
    _lib.spectra_series_set_data.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_data.restype = None

    # Rendering
    _lib.spectra_embed_render.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_uint8),
    ]
    _lib.spectra_embed_render.restype = ctypes.c_int

    _lib.spectra_embed_resize.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint32,
        ctypes.c_uint32,
    ]
    _lib.spectra_embed_resize.restype = ctypes.c_int

    _lib.spectra_embed_width.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_width.restype = ctypes.c_uint32

    _lib.spectra_embed_height.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_height.restype = ctypes.c_uint32

    # Input
    _lib.spectra_embed_mouse_move.argtypes = [
        ctypes.c_void_p,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_embed_mouse_move.restype = None

    _lib.spectra_embed_mouse_button.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_embed_mouse_button.restype = None

    _lib.spectra_embed_scroll.argtypes = [
        ctypes.c_void_p,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_embed_scroll.restype = None

    _lib.spectra_embed_key.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    _lib.spectra_embed_key.restype = None

    if hasattr(_lib, "spectra_embed_char"):
        _lib.spectra_embed_char.argtypes = [ctypes.c_void_p, ctypes.c_uint]
        _lib.spectra_embed_char.restype = None

    _lib.spectra_embed_update.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_embed_update.restype = None

    # Display configuration
    _lib.spectra_embed_set_dpi_scale.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_embed_set_dpi_scale.restype = None

    _lib.spectra_embed_get_dpi_scale.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_get_dpi_scale.restype = ctypes.c_float

    # Optional: older libraries do not export it (cursor_data() then returns None).
    if hasattr(_lib, "spectra_embed_get_cursor_data"):
        _lib.spectra_embed_get_cursor_data.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_double),
            ctypes.POINTER(ctypes.c_double),
        ]
        _lib.spectra_embed_get_cursor_data.restype = ctypes.c_int

    _lib.spectra_embed_set_background_alpha.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_embed_set_background_alpha.restype = None

    _lib.spectra_embed_get_background_alpha.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_get_background_alpha.restype = ctypes.c_float

    # Theme & UI chrome
    _lib.spectra_embed_set_theme.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_embed_set_theme.restype = None

    _lib.spectra_embed_set_show_command_bar.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_embed_set_show_command_bar.restype = None

    _lib.spectra_embed_set_show_status_bar.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_embed_set_show_status_bar.restype = None

    _lib.spectra_embed_set_show_nav_rail.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_embed_set_show_nav_rail.restype = None

    _lib.spectra_embed_set_show_inspector.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_embed_set_show_inspector.restype = None

    # Text annotations (absent from libraries built before they existed)
    if hasattr(_lib, "spectra_axes_text"):
        _lib.spectra_axes_text.argtypes = [
            ctypes.c_void_p,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_char_p,
        ]
        _lib.spectra_axes_text.restype = ctypes.c_int
        _lib.spectra_axes_annotate.argtypes = [
            ctypes.c_void_p,
            ctypes.c_char_p,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
        ]
        _lib.spectra_axes_annotate.restype = ctypes.c_int
        _lib.spectra_axes_annotation_count.argtypes = [ctypes.c_void_p]
        _lib.spectra_axes_annotation_count.restype = ctypes.c_int
        _lib.spectra_axes_annotation_set_color.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
            ctypes.c_float,
        ]
        _lib.spectra_axes_annotation_set_color.restype = None
        _lib.spectra_axes_annotation_set_font_size.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_float,
        ]
        _lib.spectra_axes_annotation_set_font_size.restype = None
        _lib.spectra_axes_annotation_set_align.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
        ]
        _lib.spectra_axes_annotation_set_align.restype = None
        _lib.spectra_axes_annotation_set_visible.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_int,
        ]
        _lib.spectra_axes_annotation_set_visible.restype = None
        _lib.spectra_axes_clear_annotations.argtypes = [ctypes.c_void_p]
        _lib.spectra_axes_clear_annotations.restype = None

    # Axes configuration
    _lib.spectra_axes_set_xlabel.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_axes_set_xlabel.restype = None

    _lib.spectra_axes_set_ylabel.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_axes_set_ylabel.restype = None

    _lib.spectra_axes_set_title.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_axes_set_title.restype = None

    _lib.spectra_axes_set_xlim_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.c_double,
        ctypes.c_double,
    ]
    _lib.spectra_axes_set_xlim_f64.restype = None

    _lib.spectra_axes_set_ylim_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.c_double,
        ctypes.c_double,
    ]
    _lib.spectra_axes_set_ylim_f64.restype = None

    if hasattr(_lib, "spectra_axes_get_xlim"):
        _lib.spectra_axes_get_xlim.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_double),
            ctypes.POINTER(ctypes.c_double),
        ]
        _lib.spectra_axes_get_xlim.restype = ctypes.c_int
    if hasattr(_lib, "spectra_axes_get_ylim"):
        _lib.spectra_axes_get_ylim.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_double),
            ctypes.POINTER(ctypes.c_double),
        ]
        _lib.spectra_axes_get_ylim.restype = ctypes.c_int

    _lib.spectra_axes_set_grid.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_axes_set_grid.restype = None

    _lib.spectra_axes_show_border.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_axes_show_border.restype = None

    _lib.spectra_axes_auto_fit.argtypes = [ctypes.c_void_p]
    _lib.spectra_axes_auto_fit.restype = None

    _lib.spectra_axes_histogram.argtypes = [
        ctypes.c_void_p,  # ax
        ctypes.POINTER(ctypes.c_float),  # values
        ctypes.c_uint32,  # count
        ctypes.c_int,  # bins
        ctypes.c_char_p,  # label
    ]
    _lib.spectra_axes_histogram.restype = ctypes.c_void_p

    _lib.spectra_axes_bar.argtypes = [
        ctypes.c_void_p,  # ax
        ctypes.POINTER(ctypes.c_float),  # positions
        ctypes.POINTER(ctypes.c_float),  # heights
        ctypes.c_uint32,  # count
        ctypes.c_char_p,  # label
    ]
    _lib.spectra_axes_bar.restype = ctypes.c_void_p

    _lib.spectra_axes_stem.argtypes = [
        ctypes.c_void_p,  # ax
        ctypes.POINTER(ctypes.c_float),  # x
        ctypes.POINTER(ctypes.c_float),  # y
        ctypes.c_uint32,  # count
        ctypes.c_char_p,  # label
    ]
    _lib.spectra_axes_stem.restype = ctypes.c_void_p

    # ── Stem ────────────────────────────────────────────────────────────────
    _lib.spectra_axes_stem.argtypes = [
        ctypes.c_void_p,  # ax
        ctypes.POINTER(ctypes.c_float),  # x
        ctypes.POINTER(ctypes.c_float),  # y
        ctypes.c_uint32,  # count
        ctypes.c_char_p,  # label
    ]
    _lib.spectra_axes_stem.restype = ctypes.c_void_p

    # ── Scatter colormap ───────────────────────────────────────────────────
    _lib.spectra_series_set_scatter_colors.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_scatter_colors.restype = None
    _lib.spectra_series_set_scatter_colormap.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_scatter_colormap.restype = None
    _lib.spectra_series_set_scatter_colormap_range.argtypes = [
        ctypes.c_void_p,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_series_set_scatter_colormap_range.restype = None

    # Figure configuration
    _lib.spectra_figure_set_title.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_figure_set_title.restype = None

    # ── Series styling ────────────────────────────────────────────────────
    _lib.spectra_series_set_color.argtypes = [
        ctypes.c_void_p,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_series_set_color.restype = None
    _lib.spectra_series_set_opacity.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_series_set_opacity.restype = None
    _lib.spectra_series_set_line_width.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_series_set_line_width.restype = None
    _lib.spectra_series_set_marker_size.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_series_set_marker_size.restype = None
    _lib.spectra_series_set_marker_style.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_marker_style.restype = None
    _lib.spectra_series_set_line_style.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_line_style.restype = None
    _lib.spectra_series_set_label.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_series_set_label.restype = None

    # ── Series streaming ──────────────────────────────────────────────────
    _lib.spectra_series_append_xy_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.c_double,
        ctypes.c_double,
    ]
    _lib.spectra_series_append_xy_f64.restype = None
    _lib.spectra_series_append_data_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_append_data_f64.restype = None
    _lib.spectra_series_append_data.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_append_data.restype = None
    _lib.spectra_series_set_capacity.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    _lib.spectra_series_set_capacity.restype = None
    _lib.spectra_series_clear.argtypes = [ctypes.c_void_p]
    _lib.spectra_series_clear.restype = None

    # ── Bar options ───────────────────────────────────────────────────────
    _lib.spectra_series_set_bar_width.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_series_set_bar_width.restype = None
    _lib.spectra_series_set_bar_baseline.argtypes = [ctypes.c_void_p, ctypes.c_float]
    _lib.spectra_series_set_bar_baseline.restype = None
    _lib.spectra_series_set_bar_orientation.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_bar_orientation.restype = None
    _lib.spectra_series_set_bar_gradient.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_bar_gradient.restype = None

    # ── Histogram options ─────────────────────────────────────────────────
    _lib.spectra_series_set_histogram_bins.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_histogram_bins.restype = None
    _lib.spectra_series_set_histogram_cumulative.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
    ]
    _lib.spectra_series_set_histogram_cumulative.restype = None
    _lib.spectra_series_set_histogram_density.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_histogram_density.restype = None
    _lib.spectra_series_set_histogram_gradient.argtypes = [
        ctypes.c_void_p,
        ctypes.c_int,
    ]
    _lib.spectra_series_set_histogram_gradient.restype = None

    # ── 3D series ─────────────────────────────────────────────────────────
    _lib.spectra_axes3d_line_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes3d_line_f64.restype = ctypes.c_void_p
    _lib.spectra_axes3d_line.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes3d_line.restype = ctypes.c_void_p
    _lib.spectra_axes3d_scatter_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes3d_scatter_f64.restype = ctypes.c_void_p
    _lib.spectra_axes3d_scatter.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
        ctypes.c_char_p,
    ]
    _lib.spectra_axes3d_scatter.restype = ctypes.c_void_p
    _lib.spectra_axes3d_surf_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_char_p,
    ]
    _lib.spectra_axes3d_surf_f64.restype = ctypes.c_void_p
    _lib.spectra_axes3d_surf.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_char_p,
    ]
    _lib.spectra_axes3d_surf.restype = ctypes.c_void_p
    _lib.spectra_series_set_z_f64.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_double),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_z_f64.restype = None
    _lib.spectra_series_set_z.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_uint32,
    ]
    _lib.spectra_series_set_z.restype = None
    _lib.spectra_series_set_colormap.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_colormap.restype = None
    _lib.spectra_series_set_colormap_range.argtypes = [
        ctypes.c_void_p,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_series_set_colormap_range.restype = None
    _lib.spectra_series_set_colormap_name.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_series_set_colormap_name.restype = ctypes.c_int
    _lib.spectra_series_set_colormap_reversed.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_series_set_colormap_reversed.restype = None

    # ── Legend control ────────────────────────────────────────────────────
    _lib.spectra_axes_show_legend.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_axes_show_legend.restype = None
    _lib.spectra_axes_set_legend_position.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_axes_set_legend_position.restype = None

    # ── Axis scale ────────────────────────────────────────────────────────
    _lib.spectra_axes_set_xscale.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_axes_set_xscale.restype = None
    _lib.spectra_axes_set_yscale.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_axes_set_yscale.restype = None

    # ── PNG render ────────────────────────────────────────────────────────
    _lib.spectra_embed_render_png.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
    _lib.spectra_embed_render_png.restype = ctypes.c_int

    # ── Extra chrome setters + getters ────────────────────────────────────
    _lib.spectra_embed_set_show_legend.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_embed_set_show_legend.restype = None
    _lib.spectra_embed_set_show_crosshair.argtypes = [ctypes.c_void_p, ctypes.c_int]
    _lib.spectra_embed_set_show_crosshair.restype = None
    for _getter in (
        "spectra_embed_is_command_bar_visible",
        "spectra_embed_is_status_bar_visible",
        "spectra_embed_is_nav_rail_visible",
        "spectra_embed_is_inspector_visible",
        "spectra_embed_is_legend_visible",
        "spectra_embed_is_crosshair_visible",
    ):
        fn = getattr(_lib, _getter)
        fn.argtypes = [ctypes.c_void_p]
        fn.restype = ctypes.c_int

    # ── Animation & frame callbacks ───────────────────────────────────────
    _lib.spectra_embed_set_on_frame.argtypes = [
        ctypes.c_void_p,
        SpectraFrameCb,
        ctypes.c_void_p,
    ]
    _lib.spectra_embed_set_on_frame.restype = None
    _lib.spectra_embed_clear_on_frame.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_clear_on_frame.restype = None
    _lib.spectra_embed_set_redraw_callback.argtypes = [
        ctypes.c_void_p,
        SpectraRedrawCb,
        ctypes.c_void_p,
    ]
    _lib.spectra_embed_set_redraw_callback.restype = None
    _lib.spectra_embed_animation_play.argtypes = [
        ctypes.c_void_p,
        ctypes.c_float,
        ctypes.c_float,
    ]
    _lib.spectra_embed_animation_play.restype = ctypes.c_int
    _lib.spectra_embed_animation_stop.argtypes = [ctypes.c_void_p]
    _lib.spectra_embed_animation_stop.restype = None

    # ── Interactive event callbacks ───────────────────────────────────────
    _lib.spectra_embed_set_on_point_selected.argtypes = [
        ctypes.c_void_p,
        SpectraPointSelectedCb,
        ctypes.c_void_p,
    ]
    _lib.spectra_embed_set_on_point_selected.restype = None
    _lib.spectra_embed_set_on_series_selected.argtypes = [
        ctypes.c_void_p,
        SpectraSeriesSelectedCb,
        ctypes.c_void_p,
    ]
    _lib.spectra_embed_set_on_series_selected.restype = None
    _lib.spectra_embed_set_on_hover.argtypes = [
        ctypes.c_void_p,
        SpectraHoverCb,
        ctypes.c_void_p,
    ]
    _lib.spectra_embed_set_on_hover.restype = None
    _lib.spectra_embed_set_on_view_changed.argtypes = [
        ctypes.c_void_p,
        SpectraViewChangedCb,
        ctypes.c_void_p,
    ]
    _lib.spectra_embed_set_on_view_changed.restype = None

    _declare_nodes(_lib)

    return _lib


# ─── Helper: convert Python list/numpy array to ctypes pointers ──────────────


def _to_cvalues(data, ctype) -> Tuple[object, int]:
    """Convert a sequence/ndarray to (pointer to @p ctype, count).

    The pointer keeps the memory alive.  A contiguous numpy array of the same
    type is not copied.
    """
    try:
        import numpy as np

        if isinstance(data, np.ndarray):
            if data.dtype.kind in "Mm":
                from ._easy import _numpy_to_array

                data = _numpy_to_array(np, data)
            arr = np.ascontiguousarray(_unmasked(np, data), dtype=ctype)
            return arr.ctypes.data_as(ctypes.POINTER(ctype)), arr.size
    except ImportError:
        pass

    n = len(data)
    arr = (ctype * n)(*data)
    return ctypes.cast(arr, ctypes.POINTER(ctype)), n


def _png_bytes(data: bytes, width: int, height: int) -> bytes:
    """RGBA pixels as a PNG file."""
    import struct
    import zlib

    def chunk(kind: bytes, body: bytes) -> bytes:
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", zlib.crc32(kind + body)))

    row = width * 4
    # Each row starts with its filter type (0: none).
    rows = b"".join(b"\0" + data[i:i + row] for i in range(0, row * height, row))
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 6)) + chunk(b"IEND", b""))


def _to_float_ptr(data) -> Tuple[ctypes.POINTER(ctypes.c_float), int]:
    """Convert a sequence of floats to (ctypes float pointer, count)."""
    return _to_cvalues(data, ctypes.c_float)


def _to_double_ptr(data) -> Tuple[ctypes.POINTER(ctypes.c_double), int]:
    """Convert a sequence of floats to (ctypes double pointer, count)."""
    return _to_cvalues(data, ctypes.c_double)


def _samples(lib, name: str, *arrays):
    """The function @p name of the library that takes these arrays, and a
    (pointer, count) for each of them.

    Arrays that are all float32 go to it as they are.  Anything else goes to
    its ``_f64`` version, which keeps the precision of doubles.  Converting
    float32 would gain nothing, and for a long array costs more than drawing it.
    """
    if all(str(getattr(data, "dtype", "")) == "float32" for data in arrays):
        return (getattr(lib, name), *map(_to_float_ptr, arrays))
    return (getattr(lib, name + "_f64"), *map(_to_double_ptr, arrays))


# ─── Constants ───────────────────────────────────────────────────────────────

MOUSE_LEFT = 0
MOUSE_RIGHT = 1
MOUSE_MIDDLE = 2

ACTION_RELEASE = 0
ACTION_PRESS = 1

MOD_SHIFT = 0x0001
MOD_CONTROL = 0x0002
MOD_ALT = 0x0004

KEY_ESCAPE = 256
KEY_R = 82
KEY_G = 71
KEY_A = 65
KEY_S = 83

# Line styles (spectra::LineStyle)
LINE_NONE = 0
LINE_SOLID = 1
LINE_DASHED = 2
LINE_DOTTED = 3
LINE_DASH_DOT = 4
LINE_DASH_DOT_DOT = 5
_LINE_STYLES = {
    "none": 0,
    "solid": 1,
    "-": 1,
    "dashed": 2,
    "--": 2,
    "dotted": 3,
    ":": 3,
    "dashdot": 4,
    "-.": 4,
    "dashdotdot": 5,
    "-..": 5,
}

# Marker styles (spectra::MarkerStyle)
_MARKER_STYLES = {
    "none": 0,
    "circle": 1,
    "o": 1,
    "plus": 2,
    "+": 2,
    "cross": 3,
    "x": 3,
    "star": 4,
    "*": 4,
    "square": 5,
    "s": 5,
    "diamond": 6,
    "d": 6,
    "triangle_up": 7,
    "^": 7,
    "triangle_down": 8,
    "v": 8,
    "triangle_left": 9,
    "<": 9,
    "triangle_right": 10,
    ">": 10,
}

# Bar orientation
BAR_VERTICAL = 0
BAR_HORIZONTAL = 1

# Colormaps (spectra::ColormapType / SPECTRA_CMAP_*).  Names are resolved by
# the library (spectra::Colormap::from_name), which also accepts a "_r" suffix.
_COLORMAPS = {
    "none": 0,
    "viridis": 1,
    "plasma": 2,
    "inferno": 3,
    "magma": 4,
    "jet": 5,
    "coolwarm": 6,
    "grayscale": 7,
    "gray": 7,
    "grey": 7,
    "cividis": 8,
    "turbo": 9,
    "twilight": 10,
    "rdbu": 11,
    "puor": 12,
    "hot": 13,
}

# Colormap names for docs / completion (each also has a "<name>_r" reversed form).
COLORMAP_NAMES = (
    "viridis",
    "plasma",
    "inferno",
    "magma",
    "cividis",
    "gray",
    "coolwarm",
    "RdBu",
    "PuOr",
    "twilight",
    "turbo",
    "jet",
    "hot",
)

# Legend positions (spectra::LegendPosition)
_LEGEND_POSITIONS = {
    "top_right": 0,
    "upper right": 0,
    "top_left": 1,
    "upper left": 1,
    "bottom_right": 2,
    "lower right": 2,
    "bottom_left": 3,
    "lower left": 3,
    "none": 4,
    "best": 5,
    "outside_right": 6,
    "outside right": 6,
}

# Axis scale types (spectra::ScaleType)
SCALE_LINEAR = 0
SCALE_LOG10 = 1
SCALE_LOG2 = 2
SCALE_SQRT = 3
_SCALE_TYPES = {"linear": 0, "log10": 1, "log": 1, "log2": 2, "sqrt": 3}


def _resolve(value, mapping, kind: str) -> int:
    """Resolve a style name (str) or int code to an integer enum value."""
    if isinstance(value, str):
        key = value.strip().lower()
        if key not in mapping:
            raise ValueError(f"Unknown {kind}: {value!r}")
        return mapping[key]
    return int(value)


# ─── High-level Python wrappers ─────────────────────────────────────────────


class _SpectraNode(ctypes.Structure):
    """Mirrors ``SpectraNode``: what a property belongs to."""

    _fields_ = [("handle", ctypes.c_void_p), ("type", ctypes.c_int), ("index", ctypes.c_int)]


def _declare_nodes(lib) -> None:
    """argtypes of the "any property" functions."""
    ptr, node, text = ctypes.c_void_p, _SpectraNode, ctypes.c_char_p
    for name, res, args in (
        ("spectra_figure_node", node, [ptr]),
        ("spectra_axes_node", node, [ptr]),
        ("spectra_annotation_node", node, [ptr, ctypes.c_int]),
        ("spectra_series_node", node, [ptr]),
        ("spectra_node_table", text, [node, ctypes.c_int]),
        ("spectra_set_state", ctypes.c_int,
         [node, ctypes.c_int, ctypes.POINTER(ctypes.c_uint16), ctypes.c_size_t,
          text, ctypes.c_size_t]),
        ("spectra_figure_document", ptr, [ptr, ctypes.POINTER(ctypes.c_size_t)]),
        ("spectra_client_free_reply", None, [ptr]),
        ("spectra_last_error", text, []),
    ):
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = args, res


def _node_tables(lib, node) -> tuple:
    """The state tables of @p node: a series has its type's own one too."""
    tables = [lib.spectra_node_table(node, 0)]
    if not tables[0]:
        raise ValueError((lib.spectra_last_error() or b"").decode("utf-8", "replace"))
    if tables[0] == b"SeriesState":
        tables.append(lib.spectra_node_table(node, 1))
    return tuple(t.decode("ascii") for t in tables)


def _node_properties(lib, node) -> dict:
    from . import _props

    return _props.properties(_node_tables(lib, node))


def _set_node(lib, node, what: str, properties: dict) -> None:
    from . import _props
    from ._doc_encode import state_and_ids

    tables = _node_tables(lib, node)
    changes = _props.resolve(tables, properties, what)
    for table, values in changes.items():
        ids, state = state_and_ids(table, values)
        own = 1 if table != tables[0] else 0
        if not lib.spectra_set_state(node, own, (ctypes.c_uint16 * len(ids))(*ids), len(ids),
                                     state, len(state)):
            raise RuntimeError((lib.spectra_last_error() or b"").decode("utf-8", "replace"))


def _handle_of_open_surface(owner: str) -> property:
    """The C handle ``_pointer`` of a figure, axes or series.  It is freed with the
    surface (the attribute ``owner``): using it then would crash the process."""

    def handle(self):
        surface = getattr(self, owner)
        if surface is not None and not surface._handle:
            raise RuntimeError("the surface is closed")
        return self._pointer

    return property(handle)


class EmbedSeries:
    """Proxy for a series in an embedded plot."""

    __slots__ = ("_pointer", "_lib", "_surface")

    _handle = _handle_of_open_surface("_surface")

    def __init__(
        self, handle: ctypes.c_void_p, surface: "Optional[EmbedSurface]" = None
    ) -> None:
        self._pointer = handle
        self._lib = _load_lib()
        # Owning surface, told about every change so live notebook canvases
        # can re-render (see EmbedSurface.add_change_listener).
        self._surface = surface

    def set_x(self, data) -> None:
        set_x, (ptr, n) = _samples(self._lib, "spectra_series_set_x", data)
        set_x(self._handle, ptr, n)

    def set_y(self, data) -> None:
        set_y, (ptr, n) = _samples(self._lib, "spectra_series_set_y", data)
        set_y(self._handle, ptr, n)

    def set_data(self, x, y) -> None:
        """Update both X and Y data atomically (no intermediate mismatch)."""
        set_data, (xp, xn), (yp, yn) = _samples(self._lib, "spectra_series_set_data", x, y)
        assert xn == yn, f"x and y must have same length ({xn} vs {yn})"
        set_data(self._handle, xp, yp, xn)

    def _node(self) -> "_SpectraNode":
        return self._lib.spectra_series_node(self._handle)

    def set(self, **properties) -> "EmbedSeries":
        """Set any properties of the series, as :meth:`spectra.Series.set` does::

            line.set(width=3, line_style="--", color="C1", show_in_legend=False)

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything changes.
        """
        _set_node(self._lib, self._node(), "this series", properties)
        return self

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes."""
        return _node_properties(self._lib, self._node())

    # ── Styling ──────────────────────────────────────────────────────────

    def set_color(self, r: float, g: float, b: float, a: float = 1.0) -> "EmbedSeries":
        """Set the series color (RGBA components in [0, 1])."""
        self._lib.spectra_series_set_color(self._handle, r, g, b, a)
        return self

    def set_opacity(self, value: float) -> "EmbedSeries":
        """Set the series opacity (0 = transparent, 1 = opaque)."""
        self._lib.spectra_series_set_opacity(self._handle, value)
        return self

    def set_line_width(self, value: float) -> "EmbedSeries":
        """Set the line width in pixels (line series only)."""
        self._lib.spectra_series_set_line_width(self._handle, value)
        return self

    def set_marker_size(self, value: float) -> "EmbedSeries":
        """Set the marker size in pixels."""
        self._lib.spectra_series_set_marker_size(self._handle, value)
        return self

    def set_marker_style(self, style) -> "EmbedSeries":
        """Set the marker style (name like 'circle'/'square' or int code)."""
        self._lib.spectra_series_set_marker_style(
            self._handle, _resolve(style, _MARKER_STYLES, "marker style")
        )
        return self

    def set_line_style(self, style) -> "EmbedSeries":
        """Set the line style (name like 'solid'/'dashed'/'dotted' or int code)."""
        self._lib.spectra_series_set_line_style(
            self._handle, _resolve(style, _LINE_STYLES, "line style")
        )
        return self

    def set_label(self, label: str) -> "EmbedSeries":
        """Set the legend label for this series."""
        self._lib.spectra_series_set_label(self._handle, label.encode("utf-8"))
        return self

    # ── Streaming ────────────────────────────────────────────────────────

    def append_xy(self, x: float, y: float) -> None:
        """Append a single (x, y) sample to the series."""
        self._lib.spectra_series_append_xy_f64(self._handle, x, y)

    def append_data(self, x, y) -> None:
        """Append a batch of (x, y) samples to the series."""
        append, (xp, xn), (yp, yn) = _samples(self._lib, "spectra_series_append_data", x, y)
        assert xn == yn, f"x and y must have same length ({xn} vs {yn})"
        append(self._handle, xp, yp, xn)

    def set_capacity(self, max_points: int) -> None:
        """Cap the number of retained points (ring buffer; 0 = unbounded)."""
        self._lib.spectra_series_set_capacity(self._handle, max_points)

    def clear(self) -> None:
        """Remove all data points from the series."""
        self._lib.spectra_series_clear(self._handle)

    # ── Bar options ──────────────────────────────────────────────────────

    def set_bar_width(self, width: float) -> "EmbedSeries":
        """Set the bar width (bar series only)."""
        self._lib.spectra_series_set_bar_width(self._handle, width)
        return self

    def set_bar_baseline(self, baseline: float) -> "EmbedSeries":
        """Set the bar baseline value (bar series only)."""
        self._lib.spectra_series_set_bar_baseline(self._handle, baseline)
        return self

    def set_bar_orientation(self, orientation) -> "EmbedSeries":
        """Set the bar orientation ('vertical'/'horizontal' or int code)."""
        code = orientation
        if isinstance(orientation, str):
            code = (
                BAR_HORIZONTAL if orientation.lower().startswith("h") else BAR_VERTICAL
            )
        self._lib.spectra_series_set_bar_orientation(self._handle, int(code))
        return self

    def set_bar_gradient(self, enabled: bool = True) -> "EmbedSeries":
        """Enable/disable the bar gradient fill (bar series only)."""
        self._lib.spectra_series_set_bar_gradient(self._handle, 1 if enabled else 0)
        return self

    # ── Histogram options ────────────────────────────────────────────────

    def set_histogram_bins(self, bins: int) -> "EmbedSeries":
        """Set the number of histogram bins."""
        self._lib.spectra_series_set_histogram_bins(self._handle, bins)
        return self

    def set_histogram_cumulative(self, enabled: bool = True) -> "EmbedSeries":
        """Enable/disable cumulative histogram mode."""
        self._lib.spectra_series_set_histogram_cumulative(
            self._handle, 1 if enabled else 0
        )
        return self

    def set_histogram_density(self, enabled: bool = True) -> "EmbedSeries":
        """Enable/disable density-normalized histogram mode."""
        self._lib.spectra_series_set_histogram_density(
            self._handle, 1 if enabled else 0
        )
        return self

    def set_histogram_gradient(self, enabled: bool = True) -> "EmbedSeries":
        """Enable/disable the histogram gradient fill."""
        self._lib.spectra_series_set_histogram_gradient(
            self._handle, 1 if enabled else 0
        )
        return self

    # ── 3D / colormap ────────────────────────────────────────────────────

    def set_z(self, z) -> None:
        """Update the Z data for a 3D line/scatter series."""
        set_z, (zp, zn) = _samples(self._lib, "spectra_series_set_z", z)
        set_z(self._handle, zp, zn)

    def _set_colormap_name(self, name: str) -> None:
        if not self._lib.spectra_series_set_colormap_name(
            self._handle, name.strip().encode("utf-8")
        ):
            raise ValueError(f"Unknown colormap: {name!r}")

    def set_colormap(self, colormap) -> "EmbedSeries":
        """Set the colormap: a matplotlib name ('viridis', 'cividis', 'turbo',
        'twilight', 'RdBu', 'PuOr', ...; '<name>_r' reverses) or an int code."""
        if isinstance(colormap, str):
            self._set_colormap_name(colormap)
        else:
            self._lib.spectra_series_set_colormap(self._handle, int(colormap))
        return self

    def set_colormap_reversed(self, reversed_: bool = True) -> "EmbedSeries":
        """Reverse the colormap (high values take the low end), like '<name>_r'."""
        self._lib.spectra_series_set_colormap_reversed(self._handle, 1 if reversed_ else 0)
        return self

    def set_colormap_range(self, min_val: float, max_val: float) -> "EmbedSeries":
        """Set the colormap value range."""
        self._lib.spectra_series_set_colormap_range(self._handle, min_val, max_val)
        return self

    # ── Scatter colormap ──────────────────────────────────────────────────

    def set_scatter_colors(self, values) -> "EmbedSeries":
        """Set per-point color values for a scatter series.

        Each value is mapped through the active colormap to produce per-point
        colors. Call ``set_colormap()`` first to choose a colormap, then call
        this with a float array whose length matches the scatter points.
        """
        vp, vn = _to_float_ptr(values)
        self._lib.spectra_series_set_scatter_colors(self._handle, vp, vn)
        return self

    def set_scatter_colormap(self, colormap) -> "EmbedSeries":
        """Set the colormap for scatter per-point colors (name such as
        'viridis' or 'RdBu_r', or an int code)."""
        if isinstance(colormap, str):
            self._set_colormap_name(colormap)
        else:
            self._lib.spectra_series_set_scatter_colormap(self._handle, int(colormap))
        return self

    def set_scatter_colormap_range(
        self, min_val: float, max_val: float
    ) -> "EmbedSeries":
        """Set the scatter colormap value range."""
        self._lib.spectra_series_set_scatter_colormap_range(
            self._handle, min_val, max_val
        )
        return self


class EmbedAxes:
    """Proxy for axes in an embedded plot."""

    __slots__ = ("_pointer", "_lib", "_surface")

    _handle = _handle_of_open_surface("_surface")

    def __init__(
        self, handle: ctypes.c_void_p, surface: "Optional[EmbedSurface]" = None
    ) -> None:
        self._pointer = handle
        self._lib = _load_lib()
        # Owning surface, told about every change so live notebook canvases
        # can re-render (see EmbedSurface.add_change_listener).
        self._surface = surface

    def _node(self) -> "_SpectraNode":
        return self._lib.spectra_axes_node(self._handle)

    def set(self, **properties) -> "EmbedAxes":
        """Set any properties of the axes, as :meth:`spectra.Axes.set` does::

            ax.set(minor_grid=False, tick_length=8, x_limits=(0, 10))

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything changes.
        """
        _set_node(self._lib, self._node(), "this axes", properties)
        return self

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes."""
        return _node_properties(self._lib, self._node())

    def set_annotation(self, index: int, **properties) -> None:
        """Set any properties of the text annotation with @p index (what
        :meth:`text` and :meth:`annotate` return)::

            ax.set_annotation(i, rotation=30, box={"fill": "white"}, halo=True)
        """
        node = self._lib.spectra_annotation_node(self._handle, index)
        _set_node(self._lib, node, "a text annotation", properties)

    def line(self, x, y, label: Optional[str] = None) -> EmbedSeries:
        add, (xp, n), (yp, yn) = _samples(self._lib, "spectra_axes_line", x, y)
        assert n == yn, f"x and y must have same length ({n} vs {yn})"
        lbl = label.encode("utf-8") if label else None
        h = add(self._handle, xp, yp, n, lbl)
        if not h:
            raise RuntimeError("Failed to create line series")
        return EmbedSeries(h, self._surface)

    def scatter(
        self, x, y, label: Optional[str] = None, c=None, cmap: Optional[str] = None
    ) -> EmbedSeries:
        """Add a scatter series.

        Args:
            x, y: Data arrays (lists, numpy arrays).
            label: Optional legend label.
            c: Optional per-point color values for colormap coloring.
            cmap: Colormap name (e.g., 'viridis', 'cividis', 'RdBu_r'). Default: 'viridis'.
        """
        add, (xp, n), (yp, yn) = _samples(self._lib, "spectra_axes_scatter", x, y)
        assert n == yn, f"x and y must have same length ({n} vs {yn})"
        lbl = label.encode("utf-8") if label else None
        h = add(self._handle, xp, yp, n, lbl)
        if not h:
            raise RuntimeError("Failed to create scatter series")
        series = EmbedSeries(h, self._surface)
        if c is not None:
            series.set_scatter_colormap(cmap or "viridis")
            series.set_scatter_colors(c)
        return series

    def text(
        self,
        x: float,
        y: float,
        s: str,
        color: Optional[Tuple[float, float, float, float]] = None,
        fontsize: float = 0.0,
        ha: str = "left",
        va: str = "bottom",
    ) -> int:
        """Place text at data coordinates (x, y). Returns the annotation index."""
        idx = self._lib.spectra_axes_text(self._handle, x, y, s.encode("utf-8"))
        if idx < 0:
            raise RuntimeError("Failed to add text annotation")
        self._style_annotation(idx, color, fontsize, ha, va)
        return idx

    def annotate(
        self,
        s: str,
        xy: Tuple[float, float],
        xytext: Tuple[float, float],
        color: Optional[Tuple[float, float, float, float]] = None,
        fontsize: float = 0.0,
    ) -> int:
        """Place text centred at ``xytext`` with an arrow to ``xy``. Returns its index."""
        idx = self._lib.spectra_axes_annotate(
            self._handle, s.encode("utf-8"), xy[0], xy[1], xytext[0], xytext[1]
        )
        if idx < 0:
            raise RuntimeError("Failed to add annotation")
        self._style_annotation(idx, color, fontsize, None, None)
        return idx

    def _style_annotation(self, idx, color, fontsize, ha, va) -> None:
        if color is not None:
            c = tuple(color) + (1.0,) * (4 - len(color))
            self._lib.spectra_axes_annotation_set_color(self._handle, idx, *c[:4])
        if fontsize:
            self._lib.spectra_axes_annotation_set_font_size(self._handle, idx, fontsize)
        if ha is not None or va is not None:
            h = {"left": 0, "center": 1, "right": 2}[ha or "left"]
            v = {"top": 0, "middle": 1, "center": 1, "bottom": 2}[va or "bottom"]
            self._lib.spectra_axes_annotation_set_align(self._handle, idx, h, v)

    def annotation_count(self) -> int:
        return int(self._lib.spectra_axes_annotation_count(self._handle))

    def clear_annotations(self) -> None:
        self._lib.spectra_axes_clear_annotations(self._handle)

    def set_xlabel(self, label: str) -> None:
        """Set the X-axis label."""
        self._lib.spectra_axes_set_xlabel(self._handle, label.encode("utf-8"))

    def set_ylabel(self, label: str) -> None:
        """Set the Y-axis label."""
        self._lib.spectra_axes_set_ylabel(self._handle, label.encode("utf-8"))

    def set_title(self, title: str) -> None:
        """Set the axes title."""
        self._lib.spectra_axes_set_title(self._handle, title.encode("utf-8"))

    def set_xlim(self, min_val: float, max_val: float) -> None:
        """Set X-axis limits."""
        self._lib.spectra_axes_set_xlim_f64(self._handle, min_val, max_val)

    def set_ylim(self, min_val: float, max_val: float) -> None:
        """Set Y-axis limits."""
        self._lib.spectra_axes_set_ylim_f64(self._handle, min_val, max_val)

    def get_xlim(self) -> tuple[float, float]:
        """Get current X-axis limits (xmin, xmax)."""
        if not hasattr(self._lib, "spectra_axes_get_xlim"):
            return (0.0, 1.0)
        lo = ctypes.c_double(0.0)
        hi = ctypes.c_double(1.0)
        self._lib.spectra_axes_get_xlim(self._handle, ctypes.byref(lo), ctypes.byref(hi))
        return (lo.value, hi.value)

    def get_ylim(self) -> tuple[float, float]:
        """Get current Y-axis limits (ymin, ymax)."""
        if not hasattr(self._lib, "spectra_axes_get_ylim"):
            return (0.0, 1.0)
        lo = ctypes.c_double(0.0)
        hi = ctypes.c_double(1.0)
        self._lib.spectra_axes_get_ylim(self._handle, ctypes.byref(lo), ctypes.byref(hi))
        return (lo.value, hi.value)

    def set_grid(self, enabled: bool = True) -> None:
        """Enable or disable grid lines."""
        self._lib.spectra_axes_set_grid(self._handle, 1 if enabled else 0)

    def show_border(self, enabled: bool = True) -> None:
        """Show or hide the axes border rectangle."""
        self._lib.spectra_axes_show_border(self._handle, 1 if enabled else 0)

    def auto_fit(self) -> None:
        """Reset axis limits to encompass all series data."""
        self._lib.spectra_axes_auto_fit(self._handle)

    def histogram(
        self, values, bins: int = 30, label: Optional[str] = None
    ) -> EmbedSeries:
        """Add a histogram series.

        Args:
            values: Data values (list, tuple, or numpy array).
            bins: Number of histogram bins (default 30).
            label: Optional series label for legend.

        Returns:
            EmbedSeries handle.
        """
        vp, n = _to_float_ptr(values)
        lbl = label.encode("utf-8") if label else None
        h = self._lib.spectra_axes_histogram(self._handle, vp, n, bins, lbl)
        if not h:
            raise RuntimeError("Failed to create histogram series")
        return EmbedSeries(h, self._surface)

    def bar(self, positions, heights, label: Optional[str] = None) -> EmbedSeries:
        """Add a bar series.

        Args:
            positions: X positions of bars (list, tuple, or numpy array).
            heights: Height of each bar (list, tuple, or numpy array).
            label: Optional series label for legend.

        Returns:
            EmbedSeries handle.
        """
        pp, pn = _to_float_ptr(positions)
        hp, hn = _to_float_ptr(heights)
        assert pn == hn, f"positions and heights must have same length ({pn} vs {hn})"
        lbl = label.encode("utf-8") if label else None
        h = self._lib.spectra_axes_bar(self._handle, pp, hp, pn, lbl)
        if not h:
            raise RuntimeError("Failed to create bar series")
        return EmbedSeries(h, self._surface)

    # ── Stem ──────────────────────────────────────────────────────────────

    def stem(self, x, y, label: Optional[str] = None) -> EmbedSeries:
        """Add a stem series — vertical lines from baseline to each point with
        a filled circle head.

        Args:
            x: X positions of stems (list, tuple, or numpy array).
            y: Y heights of stems (list, tuple, or numpy array).
            label: Optional series label for legend.

        Returns:
            EmbedSeries handle.
        """
        xp, xn = _to_float_ptr(x)
        yp, yn = _to_float_ptr(y)
        assert xn == yn, f"x and y must have same length ({xn} vs {yn})"
        lbl = label.encode("utf-8") if label else None
        h = self._lib.spectra_axes_stem(self._handle, xp, yp, xn, lbl)
        if not h:
            raise RuntimeError("Failed to create stem series")
        return EmbedSeries(h, self._surface)

    # ── 3D series ────────────────────────────────────────────────────────

    def line3d(self, x, y, z, label: Optional[str] = None) -> EmbedSeries:
        """Add a 3D line series (requires a 3D subplot)."""
        add, (xp, n), (yp, yn), (zp, zn) = _samples(
            self._lib, "spectra_axes3d_line", x, y, z
        )
        assert n == yn == zn, f"x, y, z must have same length ({n}, {yn}, {zn})"
        lbl = label.encode("utf-8") if label else None
        h = add(self._handle, xp, yp, zp, n, lbl)
        if not h:
            raise RuntimeError("Failed to create 3D line series")
        return EmbedSeries(h, self._surface)

    def scatter3d(self, x, y, z, label: Optional[str] = None) -> EmbedSeries:
        """Add a 3D scatter series (requires a 3D subplot)."""
        add, (xp, n), (yp, yn), (zp, zn) = _samples(
            self._lib, "spectra_axes3d_scatter", x, y, z
        )
        assert n == yn == zn, f"x, y, z must have same length ({n}, {yn}, {zn})"
        lbl = label.encode("utf-8") if label else None
        h = add(self._handle, xp, yp, zp, n, lbl)
        if not h:
            raise RuntimeError("Failed to create 3D scatter series")
        return EmbedSeries(h, self._surface)

    def surf(
        self, x_grid, y_grid, z_values, label: Optional[str] = None
    ) -> EmbedSeries:
        """Add a 3D surface from grid vectors.

        ``z_values`` is row-major with ``len(x_grid) * len(y_grid)`` entries.
        """
        add, (xp, nx), (yp, ny), (zp, nz) = _samples(
            self._lib, "spectra_axes3d_surf", x_grid, y_grid, z_values
        )
        assert nz == nx * ny, f"z_values must have nx*ny entries ({nz} vs {nx*ny})"
        lbl = label.encode("utf-8") if label else None
        h = add(self._handle, xp, nx, yp, ny, zp, lbl)
        if not h:
            raise RuntimeError("Failed to create 3D surface series")
        return EmbedSeries(h, self._surface)

    # ── Legend control ───────────────────────────────────────────────────

    def show_legend(self, visible: bool = True) -> None:
        """Show or hide the legend for this axes' figure."""
        self._lib.spectra_axes_show_legend(self._handle, 1 if visible else 0)

    def set_legend_position(self, position) -> None:
        """Set the legend position (name like 'top_right' or int code)."""
        self._lib.spectra_axes_set_legend_position(
            self._handle, _resolve(position, _LEGEND_POSITIONS, "legend position")
        )

    # ── Axis scale ───────────────────────────────────────────────────────

    def xscale(self, scale) -> None:
        """Set the X-axis scale ('linear', 'log10'/'log', 'log2', 'sqrt')."""
        self._lib.spectra_axes_set_xscale(
            self._handle, _resolve(scale, _SCALE_TYPES, "axis scale")
        )

    def yscale(self, scale) -> None:
        """Set the Y-axis scale ('linear', 'log10'/'log', 'log2', 'sqrt')."""
        self._lib.spectra_axes_set_yscale(
            self._handle, _resolve(scale, _SCALE_TYPES, "axis scale")
        )


class EmbedFigure:
    """Proxy for a figure in an embedded plot."""

    __slots__ = ("_pointer", "_lib", "surface", "_subplots")

    _handle = _handle_of_open_surface("surface")

    def __init__(self, handle: ctypes.c_void_p, surface: "Optional[EmbedSurface]" = None) -> None:
        self._pointer = handle
        self._lib = _load_lib()
        # The surface that owns this figure (used by spectra.notebook.show()).
        self.surface = surface
        self._subplots: dict = {}   # the 2D axes handed out, by their C handle

    def subplot(self, rows: int = 1, cols: int = 1, index: int = 1) -> EmbedAxes:
        h = self._lib.spectra_figure_subplot(self._handle, rows, cols, index)
        if not h:
            raise RuntimeError("Failed to create subplot")
        return self._subplots.setdefault(h, EmbedAxes(h, self.surface))

    def subplot3d(self, rows: int = 1, cols: int = 1, index: int = 1) -> EmbedAxes:
        h = self._lib.spectra_figure_subplot3d(self._handle, rows, cols, index)
        if not h:
            raise RuntimeError("Failed to create 3D subplot")
        return EmbedAxes(h, self.surface)

    def _node(self) -> "_SpectraNode":
        return self._lib.spectra_figure_node(self._handle)

    def set(self, **properties) -> "EmbedFigure":
        """Set any properties of the figure, as :meth:`spectra.Figure.set` does::

            fig.set(legend_position="TopLeft", margin_left=90)

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything changes.  The size is the surface's (its ``resize``).
        """
        _set_node(self._lib, self._node(), "a figure", properties)
        return self

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes."""
        return _node_properties(self._lib, self._node())

    def _document(self) -> bytes:
        """The figure's properties as a FigureDoc buffer (for the tests)."""
        size = ctypes.c_size_t(0)
        buf = self._lib.spectra_figure_document(self._handle, ctypes.byref(size))
        if not buf:
            raise RuntimeError((self._lib.spectra_last_error() or b"").decode("utf-8", "replace"))
        try:
            return ctypes.string_at(buf, size.value)
        finally:
            self._lib.spectra_client_free_reply(buf)

    def set_title(self, title: str) -> None:
        """Set the figure title (sets first axes title)."""
        self._lib.spectra_figure_set_title(self._handle, title.encode("utf-8"))


def _notify_surface_after_calls(cls, skip=()) -> None:
    """Wrap ``cls``'s public methods so each call tells the owning surface.

    Every public method of the series / axes / figure proxies changes the plot
    (data, style, limits, new series), except the names in ``skip``.
    """
    import functools

    for name, fn in list(vars(cls).items()):
        if name.startswith("_") or name in skip or not callable(fn):
            continue

        def make(fn):
            @functools.wraps(fn)
            def wrapper(self, *args, **kwargs):
                result = fn(self, *args, **kwargs)
                surface = self._surface if hasattr(self, "_surface") else self.surface
                if surface is not None:
                    surface._notify_changed()
                return result

            return wrapper

        setattr(cls, name, make(fn))


_notify_surface_after_calls(EmbedSeries, skip=("properties",))
_notify_surface_after_calls(EmbedAxes, skip=("annotation_count", "properties"))
_notify_surface_after_calls(EmbedFigure, skip=("properties",))


class EmbedSurface:
    """In-process GPU-accelerated plot renderer for embedding in GUI frameworks.

    Usage::

        surface = EmbedSurface(800, 600)
        fig = surface.figure()
        ax = fig.subplot(1, 1, 1)
        ax.line([0,1,2,3], [0,1,4,9], label="data")
        pixels = surface.render()  # bytes, RGBA, 800*600*4

    Extended creation::

        surface = EmbedSurface(800, 600, theme="dark", dpi_scale=2.0, msaa=4)
        surface = EmbedSurface(800, 600, background_alpha=0.0)  # transparent bg
    """

    def __init__(
        self,
        width: int = 800,
        height: int = 600,
        *,
        theme: Optional[str] = None,
        dpi_scale: float = 1.0,
        msaa: int = 1,
        background_alpha: float = 1.0,
        show_legend: bool = True,
        imgui_chrome: bool = False,
    ) -> None:
        self._lib = _load_lib()
        needs_config = (
            imgui_chrome
            or theme
            or dpi_scale != 1.0
            or msaa != 1
            or background_alpha != 1.0
        )
        if needs_config:
            cfg = _SpectraEmbedConfig()
            self._lib.spectra_embed_config_default(ctypes.byref(cfg))
            cfg.width = width
            cfg.height = height
            if theme:
                cfg.theme = theme.encode("utf-8")
            cfg.dpi_scale = dpi_scale
            cfg.msaa = msaa
            cfg.background_alpha = background_alpha
            cfg.show_legend = 1 if show_legend else 0
            if imgui_chrome:
                cfg.show_imgui_chrome = 1
            self._handle = self._lib.spectra_embed_create_config(ctypes.byref(cfg))
        else:
            self._handle = self._lib.spectra_embed_create(width, height)
            if self._handle and not show_legend:
                self._lib.spectra_embed_set_show_legend(self._handle, 0)
        if not self._handle:
            why = (self._lib.spectra_last_error() or b"").decode("utf-8", "replace")
            raise RuntimeError(f"Failed to create EmbedSurface: {why}")
        self._width = width
        self._height = height
        # Pre-allocate pixel buffer
        self._buf = (ctypes.c_uint8 * (width * height * 4))()
        # Keep installed C callbacks alive.
        self._frame_cb = None
        self._redraw_cb = None
        self._point_cb = None
        self._series_cb = None
        self._hover_cb = None
        self._view_cb = None
        self._widget = None
        self._change_listeners = []
        # True once the user picked a theme (constructor or set_theme()).
        self._explicit_theme = bool(theme)

    def __del__(self) -> None:
        if hasattr(self, "_handle") and self._handle:
            self._lib.spectra_embed_destroy(self._handle)
            self._handle = None

    def __enter__(self) -> "EmbedSurface":
        return self

    def __exit__(self, exc_type, exc_val, exc_tb) -> bool:
        self.close()
        return False

    def close(self) -> None:
        """Destroy the underlying surface and release GPU resources."""
        if getattr(self, "_handle", None):
            self._lib.spectra_embed_destroy(self._handle)
            self._handle = None

    @property
    def width(self) -> int:
        return self._lib.spectra_embed_width(self._handle)

    @property
    def height(self) -> int:
        return self._lib.spectra_embed_height(self._handle)

    @property
    def is_valid(self) -> bool:
        return bool(self._lib.spectra_embed_is_valid(self._handle))

    def figure(self) -> EmbedFigure:
        """Create a new figure on this surface.

        The first one is shown; show a later one with :meth:`set_active_figure`.
        """
        h = self._lib.spectra_embed_figure(self._handle)
        if not h:
            raise RuntimeError("Failed to create figure")
        return EmbedFigure(h, self)

    def set_active_figure(self, figure: EmbedFigure) -> None:
        """Show another figure of this surface."""
        if not self._lib.spectra_embed_set_active_figure(self._handle, figure._handle):
            raise ValueError((self._lib.spectra_last_error() or b"").decode("utf-8", "replace"))
        self._notify_changed()

    def resize(self, width: int, height: int) -> bool:
        """Resize the offscreen framebuffer."""
        ok = self._lib.spectra_embed_resize(self._handle, width, height)
        if ok:
            self._width = width
            self._height = height
            self._buf = (ctypes.c_uint8 * (width * height * 4))()
        return bool(ok)

    def render(self) -> bytes:
        """Render one frame and return RGBA pixel data as bytes."""
        if not self._handle:
            raise RuntimeError("the surface is closed")
        w = self.width
        h = self.height
        buf_size = w * h * 4
        if len(self._buf) != buf_size:
            self._buf = (ctypes.c_uint8 * buf_size)()
        ok = self._lib.spectra_embed_render(self._handle, self._buf)
        if not ok:
            raise RuntimeError("render_to_buffer failed")
        return bytes(self._buf)

    def render_into(self, buf: ctypes.Array) -> bool:
        """Render directly into a pre-allocated ctypes buffer (zero-copy)."""
        return bool(self._lib.spectra_embed_render(self._handle, buf))

    # ── Rich output helpers ──────────────────────────────────────────────

    def render_numpy(self):
        """Render one frame and return an (H, W, 4) uint8 RGBA numpy array."""
        import numpy as np

        w = self.width
        h = self.height
        buf_size = w * h * 4
        if len(self._buf) != buf_size:
            self._buf = (ctypes.c_uint8 * buf_size)()
        ok = self._lib.spectra_embed_render(self._handle, self._buf)
        if not ok:
            raise RuntimeError("render failed")
        arr = np.frombuffer(self._buf, dtype=np.uint8, count=buf_size)
        return arr.reshape(h, w, 4).copy()

    def render_pil(self):
        """Render one frame and return a PIL.Image (RGBA)."""
        from PIL import Image

        return Image.frombytes("RGBA", (self.width, self.height), self.render())

    def render_png(self, path) -> None:
        """Render the current frame directly to a PNG file."""
        ok = self._lib.spectra_embed_render_png(self._handle, str(path).encode("utf-8"))
        if not ok:
            raise RuntimeError(f"Failed to write PNG to {path!r}")

    def _repr_png_(self) -> Optional[bytes]:
        """Return PNG bytes for inline display in Jupyter notebooks."""
        try:
            return _png_bytes(self.render(), self.width, self.height)
        except Exception:
            return None

    # ── Change notification ──────────────────────────────────────────────

    def add_change_listener(self, fn) -> None:
        """Call ``fn()`` after each change made through this surface's figures,
        axes or series (new data, styles, limits). Used by live notebook canvases.
        """
        if fn not in self._change_listeners:
            self._change_listeners.append(fn)

    def remove_change_listener(self, fn) -> None:
        """Stop calling ``fn`` (no-op when it is not registered)."""
        try:
            self._change_listeners.remove(fn)
        except ValueError:
            pass

    def _notify_changed(self) -> None:
        for fn in list(getattr(self, "_change_listeners", ())):
            fn()

    def widget(self, **kwargs):
        """Return a live, pannable, zoomable Jupyter widget for this surface.

        Needs the ``notebook`` extra (``pip install "spectra-plot[notebook]"``).
        Keyword arguments go to :class:`spectra.notebook.Canvas`; with none, the
        same widget is returned on every call.
        """
        from .notebook import Canvas

        cached = getattr(self, "_widget", None)
        if not kwargs and cached is not None and cached.comm is not None:
            return cached
        w = Canvas(self, **kwargs)
        if not kwargs:
            self._widget = w
        return w

    def _ipython_display_(self) -> None:
        """Show a live widget in a Jupyter kernel when anywidget is installed.

        Falls back to a static PNG elsewhere (terminal IPython, or without the
        ``notebook`` extra). The widget's output also carries a PNG, so
        nbconvert and GitHub still show the plot.
        """
        from IPython.display import display

        if _in_jupyter_kernel():
            from . import notebook

            if notebook.available():
                display(self.widget())
                return
        import base64

        bundle = {"text/plain": repr(self)}
        png = self._repr_png_()
        if png is not None:
            bundle["image/png"] = base64.b64encode(png).decode("ascii")
        display(bundle, raw=True)

    # ── Input forwarding ─────────────────────────────────────────────────

    def mouse_move(self, x: float, y: float) -> None:
        self._lib.spectra_embed_mouse_move(self._handle, x, y)

    def mouse_button(
        self, button: int, action: int, mods: int, x: float, y: float
    ) -> None:
        self._lib.spectra_embed_mouse_button(self._handle, button, action, mods, x, y)

    def scroll(self, dx: float, dy: float, cx: float, cy: float) -> None:
        self._lib.spectra_embed_scroll(self._handle, dx, dy, cx, cy)

    def key(self, key: int, action: int, mods: int) -> None:
        self._lib.spectra_embed_key(self._handle, key, action, mods)

    def char(self, codepoint: int) -> None:
        if hasattr(self._lib, "spectra_embed_char"):
            self._lib.spectra_embed_char(self._handle, codepoint)

    def update(self, dt: float) -> None:
        """Advance internal animations by dt seconds."""
        self._lib.spectra_embed_update(self._handle, dt)

    # ── Display configuration ────────────────────────────────────────────

    def set_dpi_scale(self, scale: float) -> None:
        """Set DPI scale factor (1.0 = 96 DPI, 2.0 = Retina/HiDPI).

        Framebuffer pixels per logical pixel: the plot is laid out at
        ``width / scale`` x ``height / scale`` and drawn ``scale`` times larger,
        so text, ticks and lines keep their apparent size and stay sharp when
        the image is shown at ``1 / scale`` of its pixel size. Input
        coordinates stay in surface pixels.
        """
        self._lib.spectra_embed_set_dpi_scale(self._handle, scale)

    def cursor_data(self) -> Optional[Tuple[float, float]]:
        """Data ``(x, y)`` under the pointer (last :meth:`mouse_move`), or None.

        None when the pointer is not over a 2D axes, or the library is too old
        to report it.
        """
        fn = getattr(self._lib, "spectra_embed_get_cursor_data", None)
        if fn is None:
            return None
        x = ctypes.c_double()
        y = ctypes.c_double()
        if not fn(self._handle, ctypes.byref(x), ctypes.byref(y)):
            return None
        return x.value, y.value

    @property
    def dpi_scale(self) -> float:
        """Get current DPI scale factor."""
        return self._lib.spectra_embed_get_dpi_scale(self._handle)

    @property
    def background_alpha(self) -> float:
        """Get background alpha (1.0 = opaque, 0.0 = transparent)."""
        return self._lib.spectra_embed_get_background_alpha(self._handle)

    @background_alpha.setter
    def background_alpha(self, alpha: float) -> None:
        """Set background alpha (1.0 = opaque, 0.0 = transparent)."""
        self._lib.spectra_embed_set_background_alpha(self._handle, alpha)

    # ── Theme & UI chrome ─────────────────────────────────────────────────

    def set_theme(self, theme: str) -> None:
        """Set theme ('light', 'dark' or 'night')."""
        self._explicit_theme = True
        self._apply_theme(theme)
        self._notify_changed()

    def _apply_theme(self, theme: str) -> None:
        # Without marking the theme as chosen by the user (notebook canvases
        # use this to follow the notebook's colours).
        self._lib.spectra_embed_set_theme(self._handle, theme.encode("utf-8"))

    def set_show_command_bar(self, visible: bool) -> None:
        """Show/hide the top command bar (requires ImGui build)."""
        self._lib.spectra_embed_set_show_command_bar(self._handle, 1 if visible else 0)

    def set_show_status_bar(self, visible: bool) -> None:
        """Show/hide the bottom status bar (requires ImGui build)."""
        self._lib.spectra_embed_set_show_status_bar(self._handle, 1 if visible else 0)

    def set_show_nav_rail(self, visible: bool) -> None:
        """Show/hide the left navigation rail (requires ImGui build)."""
        self._lib.spectra_embed_set_show_nav_rail(self._handle, 1 if visible else 0)

    def set_show_inspector(self, visible: bool) -> None:
        """Show/hide the right inspector panel (requires ImGui build)."""
        self._lib.spectra_embed_set_show_inspector(self._handle, 1 if visible else 0)

    def set_show_legend(self, visible: bool) -> None:
        """Show/hide the plot legend."""
        self._lib.spectra_embed_set_show_legend(self._handle, 1 if visible else 0)

    def set_show_crosshair(self, visible: bool) -> None:
        """Show/hide the data crosshair overlay."""
        self._lib.spectra_embed_set_show_crosshair(self._handle, 1 if visible else 0)

    @property
    def command_bar_visible(self) -> bool:
        return bool(self._lib.spectra_embed_is_command_bar_visible(self._handle))

    @property
    def status_bar_visible(self) -> bool:
        return bool(self._lib.spectra_embed_is_status_bar_visible(self._handle))

    @property
    def nav_rail_visible(self) -> bool:
        return bool(self._lib.spectra_embed_is_nav_rail_visible(self._handle))

    @property
    def inspector_visible(self) -> bool:
        return bool(self._lib.spectra_embed_is_inspector_visible(self._handle))

    @property
    def legend_visible(self) -> bool:
        return bool(self._lib.spectra_embed_is_legend_visible(self._handle))

    @property
    def crosshair_visible(self) -> bool:
        return bool(self._lib.spectra_embed_is_crosshair_visible(self._handle))

    # ── Animation & frame callbacks ──────────────────────────────────────

    def set_on_frame(self, callback) -> None:
        """Register a per-frame callback ``callback(surface, time_sec, dt_sec)``.

        Invoked from within :meth:`update` (and :meth:`animation_play`).
        Pass ``None`` to clear the callback.
        """
        if callback is None:
            self.clear_on_frame()
            return

        def _trampoline(_handle, time_sec, dt_sec, _user):
            callback(self, time_sec, dt_sec)

        self._frame_cb = SpectraFrameCb(_trampoline)
        self._lib.spectra_embed_set_on_frame(self._handle, self._frame_cb, None)

    def clear_on_frame(self) -> None:
        """Remove any installed per-frame callback."""
        self._lib.spectra_embed_clear_on_frame(self._handle)
        self._frame_cb = None

    def set_redraw_callback(self, callback) -> None:
        """Register a redraw callback ``callback()`` invoked on repaint requests."""
        if callback is None:
            self._redraw_cb = None
            self._lib.spectra_embed_set_redraw_callback(
                self._handle, ctypes.cast(None, SpectraRedrawCb), None
            )
            return

        def _trampoline(_user):
            callback()

        self._redraw_cb = SpectraRedrawCb(_trampoline)
        self._lib.spectra_embed_set_redraw_callback(self._handle, self._redraw_cb, None)

    def animation_play(self, fps: float = 60.0, duration: float = 0.0) -> int:
        """Drive the frame callback for ``duration`` seconds at ``fps``.

        Returns the number of frames stepped. Pass ``duration <= 0`` for a
        single step.
        """
        return int(self._lib.spectra_embed_animation_play(self._handle, fps, duration))

    def animation_stop(self) -> None:
        """Stop the animation loop and reset the elapsed timeline."""
        self._lib.spectra_embed_animation_stop(self._handle)

    # ── Interactive event callbacks ──────────────────────────────────────

    def set_on_point_selected(self, callback) -> None:
        """Register ``callback(axes_index, series_index, point_index, x, y)``.

        Fired when the user selects a concrete data point. Requires the ImGui
        chrome build. Pass ``None`` to clear.
        """
        if callback is None:
            self._point_cb = None
            self._lib.spectra_embed_set_on_point_selected(
                self._handle, ctypes.cast(None, SpectraPointSelectedCb), None
            )
            return

        def _trampoline(ai, si, pi, x, y, _user):
            callback(ai, si, pi, x, y)

        self._point_cb = SpectraPointSelectedCb(_trampoline)
        self._lib.spectra_embed_set_on_point_selected(
            self._handle, self._point_cb, None
        )

    def set_on_series_selected(self, callback) -> None:
        """Register ``callback(axes_index, series_index)``.

        Fired when the user selects a series. Requires the ImGui chrome build.
        Pass ``None`` to clear.
        """
        if callback is None:
            self._series_cb = None
            self._lib.spectra_embed_set_on_series_selected(
                self._handle, ctypes.cast(None, SpectraSeriesSelectedCb), None
            )
            return

        def _trampoline(ai, si, _user):
            callback(ai, si)

        self._series_cb = SpectraSeriesSelectedCb(_trampoline)
        self._lib.spectra_embed_set_on_series_selected(
            self._handle, self._series_cb, None
        )

    def set_on_hover(self, callback) -> None:
        """Register ``callback(axes_index, series_index, point_index, x, y)``.

        Fired when the hovered/nearest data point changes; ``series_index < 0``
        means the cursor moved away from any series. Pass ``None`` to clear.
        """
        if callback is None:
            self._hover_cb = None
            self._lib.spectra_embed_set_on_hover(
                self._handle, ctypes.cast(None, SpectraHoverCb), None
            )
            return

        def _trampoline(ai, si, pi, x, y, _user):
            callback(ai, si, pi, x, y)

        self._hover_cb = SpectraHoverCb(_trampoline)
        self._lib.spectra_embed_set_on_hover(self._handle, self._hover_cb, None)

    def set_on_view_changed(self, callback) -> None:
        """Register ``callback(xmin, xmax, ymin, ymax)``.

        Fired when the visible data range of the active axes changes via
        pan/zoom/auto-fit. Pass ``None`` to clear.
        """
        if callback is None:
            self._view_cb = None
            self._lib.spectra_embed_set_on_view_changed(
                self._handle, ctypes.cast(None, SpectraViewChangedCb), None
            )
            return

        def _trampoline(xmin, xmax, ymin, ymax, _user):
            callback(xmin, xmax, ymin, ymax)

        self._view_cb = SpectraViewChangedCb(_trampoline)
        self._lib.spectra_embed_set_on_view_changed(self._handle, self._view_cb, None)

    # ── Builder ──────────────────────────────────────────────────────────

    @staticmethod
    def builder() -> "EmbedSurfaceBuilder":
        """Return a fluent builder for configuring an :class:`EmbedSurface`."""
        return EmbedSurfaceBuilder()


class EmbedSurfaceBuilder:
    """Fluent builder for :class:`EmbedSurface`.

    Example::

        surface = (EmbedSurface.builder()
                   .size(1024, 768)
                   .theme("dark")
                   .with_inspector()
                   .build())
    """

    def __init__(self) -> None:
        self._width = 800
        self._height = 600
        self._theme: Optional[str] = None
        self._dpi_scale = 1.0
        self._msaa = 1
        self._background_alpha = 1.0
        self._chrome: dict = {}

    def size(self, width: int, height: int) -> "EmbedSurfaceBuilder":
        self._width = width
        self._height = height
        return self

    def theme(self, name: str) -> "EmbedSurfaceBuilder":
        self._theme = name
        return self

    def dpi_scale(self, scale: float) -> "EmbedSurfaceBuilder":
        self._dpi_scale = scale
        return self

    def msaa(self, samples: int) -> "EmbedSurfaceBuilder":
        self._msaa = samples
        return self

    def background_alpha(self, alpha: float) -> "EmbedSurfaceBuilder":
        self._background_alpha = alpha
        return self

    def transparent(self) -> "EmbedSurfaceBuilder":
        self._background_alpha = 0.0
        return self

    def with_inspector(self, visible: bool = True) -> "EmbedSurfaceBuilder":
        self._chrome["inspector"] = visible
        return self

    def with_command_bar(self, visible: bool = True) -> "EmbedSurfaceBuilder":
        self._chrome["command_bar"] = visible
        return self

    def with_status_bar(self, visible: bool = True) -> "EmbedSurfaceBuilder":
        self._chrome["status_bar"] = visible
        return self

    def with_nav_rail(self, visible: bool = True) -> "EmbedSurfaceBuilder":
        self._chrome["nav_rail"] = visible
        return self

    def without_legend(self) -> "EmbedSurfaceBuilder":
        self._chrome["legend"] = False
        return self

    def with_legend(self, visible: bool = True) -> "EmbedSurfaceBuilder":
        self._chrome["legend"] = visible
        return self

    def with_crosshair(self, visible: bool = True) -> "EmbedSurfaceBuilder":
        self._chrome["crosshair"] = visible
        return self

    def build(self) -> EmbedSurface:
        # Any chrome panel request requires ImGui to be initialized at creation time.
        _imgui_keys = {"inspector", "command_bar", "status_bar", "nav_rail"}
        needs_imgui = any(self._chrome.get(k) for k in _imgui_keys)
        show_legend = self._chrome.get("legend", True)
        surface = EmbedSurface(
            self._width,
            self._height,
            theme=self._theme,
            dpi_scale=self._dpi_scale,
            msaa=self._msaa,
            background_alpha=self._background_alpha,
            show_legend=show_legend,
            imgui_chrome=needs_imgui,
        )
        # Apply remaining chrome settings (crosshair, etc.) after creation.
        post_setters = {
            "inspector": surface.set_show_inspector,
            "command_bar": surface.set_show_command_bar,
            "status_bar": surface.set_show_status_bar,
            "nav_rail": surface.set_show_nav_rail,
            "crosshair": surface.set_show_crosshair,
        }
        for key, visible in self._chrome.items():
            if key in post_setters:
                post_setters[key](visible)
        return surface

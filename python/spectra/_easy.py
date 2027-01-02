"""Ultra-simple plotting API — one line to plot, everything in background.

Usage::

    import spectra as sp

    # One-liner: just pass data
    sp.plot([1, 2, 3, 4])
    sp.plot([0, 1, 2, 3], [1, 4, 9, 16])
    sp.scatter(x, y)

    # Styling with chaining
    sp.plot(x, y, color="red", width=2, label="my data")

    # Titles and labels
    sp.title("My Plot")
    sp.xlabel("X axis")
    sp.ylabel("Y axis")

    # Subplots
    sp.subplot(2, 1, 1)
    sp.plot(x, y1)
    sp.subplot(2, 1, 2)
    sp.plot(x, y2)

    # New window
    sp.figure()
    sp.plot(x, y3)

    # Live streaming: the returned value is appended at time t
    sp.live(lambda t: math.sin(t), fps=30)

    # 3D
    sp.plot3(x, y, z)
    sp.scatter3(x, y, z)

    # Wait for the windows to close (optional: they stay open after the
    # script exits anyway, but live updates stop with the Python process)
    sp.show()

Everything runs in the background. Windows appear instantly.
No Session(), no figure(), no subplot(), no show() needed.

When windows open
-----------------
* Easy API (``sp.plot`` ...): the window opens on the first plot call.
* ``spectra.pyplot``: like matplotlib, on ``show()`` / ``draw()`` / ``pause()``,
  or on every plot call after ``ion()``.  A savefig-only script opens none.
* Jupyter, or ``SPECTRA_DISPLAY=inline`` (headless): never; figures are
  rendered offscreen (inline images, ``savefig``).
* C++ and Rust: on ``show()``.
"""

from __future__ import annotations

import atexit
import datetime
import math
import numbers
import os
import sys
import threading
import time
import traceback
from typing import (
    Any,
    Callable,
    List,
    Optional,
    Sequence,
    Tuple,
    Union,
)

from . import _colors
from . import _transport  # noqa: F401  (registers its fork hook first)
from ._axes import _removed_on_error
from ._errors import BackendError
from ._protocol import DEFAULT_WINDOW_HEIGHT, DEFAULT_WINDOW_WIDTH
from ._series import (
    _refuse_loose_points, _surface_grid, _surface_mesh, _unmasked, _validate_1d_lengths)

# Type alias for data that can be list, tuple, or numpy array
ArrayLike = Union[List[float], Tuple[float, ...], Sequence[float], Any]


def _is_dataframe(data: Any) -> bool:
    """True for pandas/polars-style 2-D tables (have columns and an index or schema)."""
    return hasattr(data, "columns") and (hasattr(data, "index") or hasattr(data, "schema")) \
        and hasattr(data, "__getitem__") and not isinstance(data, (list, tuple, dict))


def _numpy_to_array(np: Any, arr: Any) -> Any:
    """Flatten a NumPy array to float64; datetimes become Unix epoch seconds,
    masked values NaN."""
    arr = np.atleast_1d(_unmasked(np, arr))
    kind = arr.dtype.kind
    if kind == "M":  # datetime64 -> epoch seconds (NaT -> NaN)
        ns = arr.astype("datetime64[ns]")
        out = ns.astype(np.int64).astype(np.float64) / 1e9
        out[np.isnat(ns)] = np.nan
        return out.ravel()
    if kind == "m":  # timedelta64 -> seconds
        td = arr.astype("timedelta64[ns]")
        out = td.astype(np.int64).astype(np.float64) / 1e9
        out[np.isnat(td)] = np.nan
        return out.ravel()
    if kind == "O":
        # Object arrays (e.g. pandas nullable ints with pd.NA, Timestamps).
        return np.array([_scalar_to_float(v) for v in arr.ravel().tolist()], dtype=np.float64)
    return np.asarray(arr, dtype=np.float64).ravel()


def _numpy_to_list(np: Any, arr: Any) -> List[float]:
    """Flatten a NumPy array to floats; datetimes become Unix epoch seconds."""
    return _numpy_to_array(np, arr).tolist()


def _scalar_to_float(v: Any) -> float:
    if v is None:
        return float("nan")
    if isinstance(v, datetime.date):
        if not isinstance(v, datetime.datetime):
            v = datetime.datetime(v.year, v.month, v.day)
        if v.tzinfo is None:
            # Shown as given, like a datetime64: timestamp() would take it as
            # the local time of this PC, and the axis is in UTC.
            v = v.replace(tzinfo=datetime.timezone.utc)
    ts = getattr(v, "timestamp", None)
    if callable(ts):  # datetime / pandas.Timestamp
        try:
            return float(ts())
        except (ValueError, OverflowError):  # NaT
            return float("nan")
    dtype = getattr(v, "dtype", None)
    if getattr(dtype, "kind", "") in ("M", "m"):   # a NumPy date or duration
        import numpy as np

        return float(_numpy_to_array(np, np.asarray(v))[0])
    seconds = getattr(v, "total_seconds", None)
    if callable(seconds):  # datetime.timedelta
        return float(seconds())
    try:
        return float(v)
    except (TypeError, ValueError):
        if str(v) in ("<NA>", "NaT", "nan"):
            return float("nan")
        raise


def _coord(v: Any) -> float:
    """One position on an axis: a number, or a date as in the data (Unix seconds)."""
    return float(v) if v is None else _scalar_to_float(v)   # None is a TypeError


def _list_to_floats(values: list) -> List[float]:
    # float() takes some NumPy dates, and gives them in their own unit.
    if not any(getattr(getattr(v, "dtype", None), "kind", "") in ("M", "m") for v in values):
        try:
            return [float(v) for v in values]
        except (TypeError, ValueError):
            pass
    return [_scalar_to_float(v) for v in values]


def _to_list(data: ArrayLike) -> List[float]:
    """Convert any array-like to list of floats.

    Accepts lists, tuples, generators, NumPy arrays, pandas Series/Index,
    polars Series and anything implementing ``__array__`` (xarray, CPU
    tensors).  Datetime values become Unix epoch seconds.
    """
    if isinstance(data, list):
        return _list_to_floats(data)
    if _is_dataframe(data):
        raise TypeError(
            "pass one column (df['name']) or call sp.plot(df) to plot every column"
        )
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        if isinstance(data, np.ndarray):
            return _numpy_to_list(np, data)
        to_numpy = getattr(data, "to_numpy", None)
        if callable(to_numpy):  # pandas Series/Index, polars Series
            try:
                return _numpy_to_list(np, np.asarray(to_numpy()))
            except (TypeError, ValueError):
                pass
        if hasattr(data, "__array__"):
            return _numpy_to_list(np, np.asarray(data))
    return _list_to_floats(list(data))


def _index_to_list(index: Any, n: int) -> List[float]:
    """x values from a pandas index: numeric or datetime as-is, else 0..n-1."""
    try:
        x = _to_list(index)
        if len(x) == n:
            return x
    except (TypeError, ValueError):
        pass
    return [float(i) for i in range(n)]


def _to_values(data: ArrayLike) -> Any:
    """Like :func:`_to_list` but returns a float64 NumPy array when NumPy is installed.

    Used on the plot()/scatter() hot path: large arrays stay vectorised all the
    way to the IPC payload instead of becoming millions of Python floats.
    Falls back to a list when NumPy is missing.
    """
    try:
        import numpy as np
    except ImportError:
        return _to_list(data)
    if _is_dataframe(data):
        raise TypeError(
            "pass one column (df['name']) or call sp.plot(df) to plot every column"
        )
    if isinstance(data, np.ndarray):
        return _numpy_to_array(np, data)
    to_numpy = getattr(data, "to_numpy", None)
    if callable(to_numpy):  # pandas Series/Index, polars Series
        try:
            return _numpy_to_array(np, np.asarray(to_numpy()))
        except (TypeError, ValueError):
            pass
    if hasattr(data, "__array__"):
        return _numpy_to_array(np, np.asarray(data))
    if isinstance(data, (list, tuple)):
        try:
            return _numpy_to_array(np, np.asarray(data))
        except (TypeError, ValueError):
            pass  # None, datetimes, pd.NA ... handled value by value below
    return np.asarray(_to_list(data), dtype=np.float64)


def _index_values(index: Any, n: int) -> Any:
    """x values from a pandas index (array form of :func:`_index_to_list`)."""
    try:
        x = _to_values(index)
        if len(x) == n:
            return x
    except (TypeError, ValueError):
        pass
    return _arange(n)


def _arange(n: int) -> Any:
    """0, 1, ..., n-1 as float64 (NumPy array when available)."""
    try:
        import numpy as np
    except ImportError:
        return [float(i) for i in range(n)]
    return np.arange(n, dtype=np.float64)


def _is_datetime_like(data: Any) -> bool:
    """True when ``data`` holds dates/times (converted to epoch seconds by _to_list)."""
    if data is None or isinstance(data, (str, bytes, int, float)):
        return False
    dtype = getattr(data, "dtype", None)
    objects = getattr(dtype, "kind", "") == "O" and getattr(data, "ndim", 1) == 1
    if dtype is not None and not objects:
        return getattr(dtype, "kind", "") == "M"
    if objects or isinstance(data, (list, tuple)):
        import datetime as _dt

        for v in data:
            if v is None:
                continue
            return isinstance(v, _dt.date) or type(v).__name__ in ("Timestamp", "datetime64")
    return False


def _xy_args_datetime(args) -> bool:
    """True when the x values that _parse_xy_args() derives from ``args`` are datetimes."""
    if len(args) >= 2:
        return _is_datetime_like(args[0])
    if len(args) == 1 and hasattr(args[0], "to_numpy"):
        index = getattr(args[0], "index", None)
        if index is not None and not callable(index):
            return _is_datetime_like(index)
    return False


def _mark_datetime_x(ax, is_datetime: bool) -> None:
    """Switch the axes to date-time x tick labels the first time datetime x data arrive."""
    if not is_datetime:
        return
    key = (getattr(ax, "_figure_id", 0), getattr(ax, "_index", 0))
    if key in _state._datetime_axes:
        return
    setter = getattr(ax, "set_xaxis_datetime", None)
    if setter is not None:
        setter(True)
    _state._datetime_axes.add(key)


def _parse_color(color: Union[str, Tuple, List, None]) -> Optional[Tuple[float, float, float, float]]:
    """Parse a colour (name, ``C<n>``, ``tab:*``, hex, CSS4, grey level or tuple) to RGBA.

    ``None`` stays ``None``; an unknown or malformed colour raises ValueError
    with a "did you mean" suggestion.  See spectra._colors for the full list.
    """
    return _colors.to_rgba(color)


# Named colours that map to a MATLAB colour letter.  These are sent as the
# letter so the window draws the shade tuned for its theme ('k' stays visible
# on a dark plot, 'y' on a light one) instead of a fixed RGB.
_LETTER_NAMES = {
    "r": "r", "red": "r",
    "g": "g", "green": "g",
    "b": "b", "blue": "b",
    "c": "c", "cyan": "c",
    "m": "m", "magenta": "m",
    "y": "y", "yellow": "y",
    "k": "k", "black": "k",
    "w": "w", "white": "w",
}


def _color_letter(color: Union[str, Tuple, List, None]) -> Optional[str]:
    """Return the theme-aware colour letter for a named colour, else None."""
    if isinstance(color, str):
        return _LETTER_NAMES.get(color.lower().strip())
    return None


def _edge_rgba(color: Union[str, Tuple, List, None]) -> Optional[Tuple[float, ...]]:
    """RGBA of an edge colour argument (None keeps the theme-aware default)."""
    if color is None:
        return None
    c = _parse_color(color)
    if not c:
        raise ValueError(f"unknown edge colour {color!r}")
    return tuple(c)


def _stat_style_kwargs(fill_alpha: Optional[float], edge_width: Optional[float],
                       edge_color: Union[str, Tuple, List, None]) -> dict:
    """Fill-style keywords for Axes.bar / Axes.histogram (only those given)."""
    out: dict = {}
    if fill_alpha is not None:
        out["fill_alpha"] = float(fill_alpha)
    if edge_width is not None:
        out["edge_width"] = float(edge_width)
    if edge_color is not None:
        out["edge_color"] = _edge_rgba(edge_color)
    return out


def _check_color(color: Any) -> None:
    """Raise ValueError for an invalid colour before anything is created."""
    if color is not None and _color_letter(color) is None:
        _parse_color(color)


def _apply_color(series: Any, color: Union[str, Tuple, List, None]) -> None:
    """Colour a series: named letter colours stay theme-aware, others are RGB."""
    if series is None or color is None:
        return
    letter = _color_letter(color)
    if letter is not None and hasattr(series, "set_color_letter"):
        series.set_color_letter(letter)
        return
    slot = _colors.palette_index(color)
    if slot is not None and hasattr(series, "set_palette_index"):
        # "C<n>": the window resolves palette slot n for its theme and palette.
        series.set_palette_index(slot)
        return
    c = _parse_color(color)
    if c:
        series.set_color(*c)


# ─── Global State ─────────────────────────────────────────────────────────────

class _EasyState:
    """Singleton managing the background session and current figure/axes."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._session = None  # type: Optional[Session]
        self._current_fig = None
        self._current_axes = None
        self._current_axes3d = None
        self._drew_3d = False   # with both kinds of axes: the last plot call was a 3D one
        self._current_axes_key = (1, 1, 1)  # (rows, cols, index)
        self._figures: List = []
        self._pending_show: set = set()  # figure ids needing show()
        # Figures whose window opens only on show()/draw()/pause()/live()
        # (spectra.pyplot outside interactive mode), never on a plot call.
        self._deferred: set = set()
        # Figures of earlier notebook cells: spectra.pyplot no longer finds them by number.
        self._detached: set = set()
        self._defer_new = 0  # > 0 while a pyplot call runs: new figures are deferred
        self._saved: set = set()  # ids of the figures a script saved while a plot call's window was open
        self._warned_no_display = False
        self._live_threads: List[threading.Thread] = []
        self._live_stop_events: List[threading.Event] = []
        self._shutting_down = False
        self._axes_made = lambda ax: None   # pyplot's rcParams for a new axes
        self._axes_bounds: dict = {}  # id(axes) -> [xmin, xmax, ymin, ymax]
        # (figure_id, axes_index, "x" | "y") whose limits the user set with
        # xlim() / ylim(): plot calls no longer refit that axis (like matplotlib).
        self._manual_limits: set = set()
        # (fig, axes) -> [sx_lo, sx_hi, sy_lo, sy_hi]: sticky edges (bar baselines)
        self._axes_sticky: dict = {}
        # (figure_id, axes_index, "x" | "y") -> the limits _apply_fit() sent last.
        self._fitted_limits: dict = {}
        self._axes_scales: dict = {}  # (figure_id, axes_index) -> [xscale, yscale]
        self._axes_bars: dict = {}  # (figure_id, axes_index) -> [(x, h, bottom, horiz, width, starts)]
        self._datetime_axes: set = set()  # (figure_id, axes_index) with date-time x ticks
        self._subplot_cache: dict = {}  # (figure_id, rows, cols, index) -> Axes
        # sharex / sharey groups: (figure_id, axes_index) -> {"x": key, "y": key}
        # and key -> member Axes proxies (limits are fitted to the whole group).
        self._share_groups: dict = {}
        self._share_members: dict = {}
        self._pending_knobs: List[dict] = []
        self._interactive_bindings: List = []
        self._interactive_started = False
        self._knob_values: dict = {}   # (figure id, name) → value
        self._knob_specs: dict = {}   # (figure id, name) → the (value, min, max) it began with

    def _ensure_session(self):
        """Lazily create the backend session, again when its backend has ended."""
        from ._session import Session

        if isinstance(self._session, Session) and self._session._is_lost():
            closed = self._session._closed
            self.shutdown()
            if not closed:
                import warnings

                warnings.warn("the Spectra backend ended; its figures are gone, and a new "
                              "session starts", RuntimeWarning, stacklevel=4)
        if self._session is None:
            self._session = Session()
        return self._session

    def _ensure_figure(self):
        """Lazily create a figure (show is deferred until data is ready)."""
        s = self._ensure_session()
        if self._current_fig is None:
            self._current_fig = s.figure()
            self._current_axes = None
            self._current_axes_key = (1, 1, 1)
            self._track_new(self._current_fig)
        return self._current_fig

    def _track_new(self, fig) -> None:
        """Keep a new figure until something opens its window."""
        self._figures.append(fig)
        self._pending_show.add(id(fig))
        if self._defer_new > 0 or len(self._saved) > 1:
            self._deferred.add(id(fig))

    def _show_if_pending(self):
        """Open the current figure's window if it has none yet.

        Called by every easy-API plot call (windows open on the first plot).
        Figures made through ``spectra.pyplot`` outside interactive mode are
        deferred: they wait for ``show()`` / ``draw()`` / ``pause()``.
        """
        fig = self._current_fig
        if fig is None:
            return
        self._show_figure(fig, explicit=False)

    def _show_figure(self, fig, explicit: bool) -> None:
        """Open ``fig``'s window; ``explicit`` is a show()/draw()/pause()/live() call."""
        from . import _inline

        if _inline.is_inline():
            # Inline / headless mode: no window; the figure is rendered as a
            # PNG under the cell (post_run_cell hook), by show() or by savefig().
            _inline.track(fig)
            return
        if explicit:
            fig._opened_by_plot = False
        if id(fig) not in self._pending_show:
            return
        if getattr(fig, "_shown_once", False):   # Figure.show() came first
            self._pending_show.discard(id(fig))
            self._deferred.discard(id(fig))
            _ensure_interactive_loop()
            return
        if not explicit and id(fig) in self._deferred:
            return
        problem = _display_problem()
        if problem:
            if explicit:
                raise RuntimeError(problem)
            if not self._warned_no_display:
                self._warned_no_display = True
                import warnings

                warnings.warn(problem, RuntimeWarning, stacklevel=4)
            return
        self._flush_pending_knobs()
        self._pending_show.discard(id(fig))
        self._deferred.discard(id(fig))
        fig.show()
        fig._opened_by_plot = not explicit
        _ensure_interactive_loop()

    def _show_all_pending(self) -> None:
        """Open the window of every figure that has none yet (show(), draw(), pause())."""
        for fig in list(self._figures):
            self._show_figure(fig, explicit=True)

    def _ensure_axes(self):
        """The 2D axes to draw on, made if there is none. It becomes the current axes."""
        self._ensure_session()
        self._drew_3d = False
        if self._current_axes is None:
            fig = self._ensure_figure()
            r, c, i = self._current_axes_key
            self._current_axes = fig.subplot(r, c, i)
            self._axes_made(self._current_axes)
        return self._current_axes

    def _axes_to_set(self):
        """The 2D axes for a setting such as ``xscale()``, or a note: the current axes stays."""
        drew_3d = self._drew_3d
        ax = self._ensure_axes()
        self._drew_3d = drew_3d
        return ax

    def _ensure_axes3d(self):
        """Lazily create a 3D axes on the current figure."""
        self._ensure_session()
        self._drew_3d = True
        if self._current_axes3d is None:
            fig = self._ensure_figure()
            self._current_axes3d = fig.subplot3d(1, 1, 1)
            self._axes_made(self._current_axes3d)
        return self._current_axes3d

    def _flush_pending_knobs(self) -> None:
        """Push queued knob definitions to the backend before the window opens."""
        if not self._pending_knobs:
            return
        session = self._ensure_session()
        pending, self._pending_knobs = self._pending_knobs, []
        for spec in pending:
            _send_knob(session, spec)

    def shutdown(self):
        """Clean shutdown — stop live threads, close session."""
        self._shutting_down = True
        for evt in self._live_stop_events:
            evt.set()
        for t in self._live_threads:
            if t is not threading.current_thread():
                t.join(timeout=2.0)
        self._live_threads.clear()
        self._live_stop_events.clear()
        self._pending_knobs.clear()
        self._interactive_bindings.clear()
        self._interactive_started = False
        from . import _inline

        _inline._settings.pending.clear()
        _inline._settings.cell_touched = False
        self._knob_values.clear()
        self._knob_specs.clear()
        if self._session is not None:
            try:
                self._session.close()
            except Exception:
                pass
            self._session = None
        self._current_fig = None
        self._current_axes = None
        self._current_axes3d = None
        self._figures.clear()
        self._pending_show.clear()
        self._deferred.clear()
        self._saved.clear()
        self._detached.clear()
        self._manual_limits.clear()
        self._axes_bounds.clear()
        self._fitted_limits.clear()
        self._axes_sticky.clear()
        self._axes_scales.clear()
        self._axes_bars.clear()
        self._datetime_axes.clear()
        self._subplot_cache.clear()
        self._share_groups.clear()
        self._share_members.clear()
        self._shutting_down = False


_state = _EasyState()


class _target_axes:
    """Run easy-API plot functions on *ax* (an axes of any session): the
    current figure / axes are untouched and no window is opened.  Used by the
    plot methods of :class:`spectra.Axes` (``ax.plot``, ``ax.errorbar``, ...)."""

    def __init__(self, ax) -> None:
        self._ax = ax
        self._saved = None

    def __enter__(self):
        self._saved = (_state._current_fig, _state._current_axes, _state._drew_3d)
        _state._current_fig = None      # _show_if_pending() then does nothing
        _state._current_axes = self._ax
        return self._ax

    def __exit__(self, *exc) -> None:
        _state._current_fig, _state._current_axes, _state._drew_3d = self._saved


def _close_saved() -> None:
    """At exit: close the windows of a script that only saved its figures (two or more)."""
    if len(_state._saved) > 1:
        for fig in list(_state._figures):
            if fig.id in _state._saved and fig._opened_by_plot:
                _destroy_figure(fig)


atexit.register(_state.shutdown)
atexit.register(_close_saved)   # runs before the shutdown
if hasattr(os, "register_at_fork"):
    # After _transport's: the session of the parent is no longer connected here.
    os.register_at_fork(after_in_child=_state.shutdown)


def _no_windows() -> str:
    """Why the easy API's session opens no windows ("" when it does)."""
    from ._launcher import LOCAL_HAS_NO_WINDOWS, default_transport

    session = _state._session
    if session is None:
        local = default_transport() == "local"
    else:
        local = getattr(session, "_local", False)
    return LOCAL_HAS_NO_WINDOWS if local else ""


def _display_problem() -> str:
    """Why no window can open on this machine ("" when one can).

    Linux and the BSDs need an X11 or Wayland display; without one the window
    process cannot start, so say so instead of silently showing nothing.
    """
    import os
    import sys

    no_windows = _no_windows()
    if no_windows:
        return no_windows
    if sys.platform.startswith(("win", "cygwin", "darwin")):
        return ""
    if os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        return ""
    return (
        "spectra: cannot open a window: no display found (DISPLAY and WAYLAND_DISPLAY "
        "are not set). Set DISPLAY, or run headless with SPECTRA_DISPLAY=inline "
        "(or sp.use_inline()) and write files with savefig()."
    )


def _detach_current_figure() -> None:
    """Make the next plot call start a new figure (inline mode, after each cell).

    The figure stays in the backend and its handle keeps working.
    """
    _state._detached.update(id(fig) for fig in _state._figures)
    _state._current_fig = None
    _state._current_axes = None
    _state._current_axes3d = None
    _state._current_axes_key = (1, 1, 1)


# ─── Figure / Axes Management ────────────────────────────────────────────────

def figure(title: str = "", width: int = DEFAULT_WINDOW_WIDTH, height: int = DEFAULT_WINDOW_HEIGHT,
           show: bool = True):
    """Create a new figure window. All subsequent plots go here.

    ``show=False``: plot calls open no window for it, only :func:`show` does; for
    a figure that is only saved to a file.

    Returns the Figure object for advanced use.
    """
    s = _state._ensure_session()
    # Show any pending previous figure before creating a new one
    _state._show_if_pending()
    fig = s.figure(title=title, width=width, height=height)
    _state._current_fig = fig
    _state._current_axes = None
    _state._current_axes3d = None
    _state._current_axes_key = (1, 1, 1)
    _state._track_new(fig)
    if not show:
        _state._deferred.add(id(fig))
    return fig


def tab(title: str = ""):
    """Create a new tab in the current window. All subsequent plots go here.

    Unlike ``figure()``, which creates a new OS window, ``tab()`` adds a new
    figure as a tab inside the same window.

    Usage::

        sp.plot(x, y1)           # first tab (auto-created)
        sp.tab()                 # new tab in same window
        sp.plot(x, y2)           # plots in second tab
        sp.tab("Analysis")       # named tab
        sp.plot(x, y3)

    Returns the new Figure object.
    """
    s = _state._ensure_session()
    # Need at least one figure shown to have a window to add tabs to
    prev_fig = _state._current_fig
    _state._show_if_pending()

    fig = s.figure(title=title)

    from . import _inline

    if _inline.is_inline():
        _inline.track(fig)  # no windows (or tabs) inline: shown as its own image
    elif _no_windows():
        _state._pending_show.add(id(fig))   # a figure to save; sp.show() says why
    # If previous figure has a window_id, show new figure in that window (as tab)
    elif prev_fig is not None and prev_fig._window_id != 0:
        fig.show(window_id=prev_fig._window_id)
    else:
        fig.show()

    _state._current_fig = fig
    _state._current_axes = None
    _state._current_axes3d = None
    _state._current_axes_key = (1, 1, 1)
    _state._figures.append(fig)
    # Already shown — don't add to pending
    return fig


def subplot(rows: int, cols: Optional[int] = None, index: Optional[int] = None):
    """Select a subplot. Creates the figure if needed.

    Uses 1-based indexing: subplot(2, 1, 1) = top of 2-row layout.  The short
    form subplot(211) is the same.
    """
    if cols is None and index is None and 111 <= rows <= 999:
        rows, cols, index = rows // 100, rows // 10 % 10, rows % 10
    if cols is None or index is None:
        raise TypeError("subplot() takes rows, cols and index, or one number such as 211")
    fig = _state._ensure_figure()
    cache_key = (fig.id, rows, cols, index)
    cached = _state._subplot_cache.get(cache_key)
    if cached is not None:
        _state._current_axes_key = (rows, cols, index)
        _state._current_axes = cached
        _state._current_axes3d = None
        return cached
    _state._current_axes = fig.subplot(rows, cols, index)
    _state._axes_made(_state._current_axes)
    _state._current_axes_key = (rows, cols, index)
    _state._current_axes3d = None
    _state._subplot_cache[cache_key] = _state._current_axes
    return _state._current_axes


def subplot3d(rows: int = 1, cols: int = 1, index: int = 1):
    """Select a 3D subplot. Creates the figure if needed.

    Uses 1-based indexing: subplot3d(2, 1, 1) = top of 2-row layout.
    """
    fig = _state._ensure_figure()
    cache_key = (fig.id, rows, cols, index, '3d')
    cached = _state._subplot_cache.get(cache_key)
    if cached is not None:
        _state._current_axes3d = cached
        _state._current_axes = None
        return cached
    _state._current_axes3d = fig.subplot3d(rows, cols, index)
    _state._axes_made(_state._current_axes3d)
    _state._current_axes = None
    _state._subplot_cache[cache_key] = _state._current_axes3d
    return _state._current_axes3d


def gcf():
    """Get current figure."""
    return _state._ensure_figure()


def gca():
    """Get current axes: the 3D axes after a 3D plot or ``subplot3d()``."""
    return _current_axes_any()


def twinx(ax=None):
    """A second y axis on the right of ``ax`` (default: the current axes).

    The new axes shares the x axis (limits, pan and zoom) and plot area of
    ``ax`` and becomes the current axes, so the next ``plot()`` uses the
    right-hand y axis.  Its series join the legend of ``ax``.

    Usage::

        sp.plot(t, temperature, label="temperature")
        sp.ylabel("temperature (C)")
        sp.twinx()
        sp.plot(t, rainfall, "--", label="rainfall")
        sp.ylabel("rainfall (mm)")
    """
    host = ax if ax is not None else _state._ensure_axes()
    if getattr(host, "_twin_host", None) is not None:
        host = host._twin_host
    twin = host.twinx()
    _link_twin_x(host, twin)
    _state._current_axes = twin
    _state._current_axes3d = None
    _apply_fit(host)
    return twin


def _link_twin_x(host, twin) -> None:
    """Fit the x axis of a twin and its host (and the host's share group) together."""
    host_key = (host._figure_id, host._index)
    groups = _state._share_groups.setdefault(host_key, {})
    gk = groups.get("x")
    if gk is None:
        gk = ("twin", host._figure_id, host._index)
        groups["x"] = gk
        _state._share_members.setdefault(gk, []).append(host)
    members = _state._share_members.setdefault(gk, [])
    if not any(m is twin for m in members):
        members.append(twin)
    _state._share_groups.setdefault((twin._figure_id, twin._index), {})["x"] = gk


# ─── 2D Plotting ─────────────────────────────────────────────────────────────

def _split_plot_args(args) -> List[Tuple[Any, Any, str]]:
    """plot() positional args -> [(x or None, y, fmt), ...]."""
    groups = []
    args = list(args)
    while args:
        if len(args) >= 3 and isinstance(args[2], str):
            groups.append((args[0], args[1], args[2]))
            args = args[3:]
        elif len(args) >= 2 and isinstance(args[1], str):
            groups.append((None, args[0], args[1]))
            args = args[2:]
        elif len(args) >= 2:
            groups.append((args[0], args[1], ""))
            args = args[2:]
        else:
            groups.append((None, args[0], ""))
            args = args[1:]
    return groups


def _xy_columns(x: Any, y: Any) -> Optional[List[Tuple[Any, Any]]]:
    """2-D x or y as in matplotlib: (x, y) of each line, one for every column.

    None when there is nothing to split: 1-D data, one row or one column."""
    data = [v for v in (x, y) if v is not None]
    if any(_is_dataframe(v) for v in data):
        return None
    shapes = [_shape(v) for v in data]
    if any(len(s) > 2 for s in shapes):
        raise ValueError(f"plot() takes 1-D or 2-D data, got the shape {_shape_text(data)}")
    if not any(len(s) == 2 and min(s) > 1 for s in shapes):
        return None
    columns = [_columns(v) if len(s) == 2 else [v] for v, s in zip(data, shapes)]
    n = max(len(c) for c in columns)
    if any(s[0] != shapes[0][0] for s in shapes) or any(len(c) not in (1, n) for c in columns):
        raise ValueError("x and y need the same number of rows, and as many columns or one; "
                         f"got the shapes {_shape_text(data)}")
    if x is None:
        return [(None, c) for c in columns[0]]
    return [(columns[0][i % len(columns[0])], columns[1][i % len(columns[1])]) for i in range(n)]


def _columns(data: Any) -> List[Any]:
    if isinstance(data, (list, tuple)):
        return [list(c) for c in zip(*data)]
    return [data[:, i] for i in range(data.shape[1])]


def _shape(data: Any) -> Tuple[int, ...]:
    """The shape of an array or of nested lists."""
    shape = getattr(data, "shape", None)
    if shape is not None:
        return tuple(shape)
    if isinstance(data, (list, tuple)) and data and all(
            isinstance(row, (list, tuple)) or getattr(row, "ndim", 0) for row in data):
        if len({len(row) for row in data}) == 1:
            return (len(data), *_shape(data[0]))
        raise ValueError("the rows of 2-D data must have the same length")
    return (len(data),) if hasattr(data, "__len__") else ()


def _shape_text(data: Sequence[Any]) -> str:
    return " and ".join(str(_shape(v)) for v in data)


def _split_fmt(args: tuple) -> Tuple[tuple, Optional[str]]:
    """Split a trailing MATLAB/matplotlib format string off plot()'s positional args."""
    if len(args) in (2, 3) and isinstance(args[-1], str):
        return args[:-1], args[-1]
    return args, None


def plot(
    *args,
    color: Union[str, Tuple, List, None] = None,
    width: Optional[float] = None,
    label: str = "",
    linestyle: Optional[str] = None,
    marker: Optional[str] = None,
    **kwargs,
):
    """Plot a line. The simplest possible API.

    Usage::

        sp.plot([1, 4, 9, 16])           # y only, x = 0,1,2,...
        sp.plot(x, y)                     # x and y
        sp.plot(x, y, "r--o")             # format string: red, dashed, circles
        sp.plot(y, "g^")                  # green triangles, no line
        sp.plot(x, y, color="red")        # with color
        sp.plot(x, y, linestyle=":", marker="s")
        sp.plot(x, y, label="sin(x)")     # with legend label
        sp.plot(x, y, width=2)            # line width (also linewidth=, lw=)
        sp.plot(x, y, alpha=0.5)          # half transparent
        a, b = sp.plot(x, y1, "r", x, y2, "b")   # several lines
        sp.plot(x, table)                 # 2-D data: one line per column

    Format strings follow MATLAB/matplotlib: ``[colour][marker][line]`` with
    colours ``b g r c m y k w``, markers ``. o + x * s d D ^ v < > p h`` and
    line styles ``- -- : -.``.  ``color=``, ``linestyle=`` (``ls=``) and
    ``marker=`` override the format string.  NumPy arrays are sent as one
    float32 block, so millions of points take well under a second.

    Returns the Series object for further customization (a list of them for
    several lines).  ``label`` may be a list for 2-D data, one per column.
    """
    from ._style import resolve_style

    if "kind" in kwargs and len(args) == 1 and hasattr(args[0], "index"):
        # pandas calls spectra.plot(data, kind=...) when the plotting backend
        # is named "spectra" and the package entry point is not installed.
        from ._pandas_backend import plot as _pandas_plot

        extra = {k: v for k, v in (("color", color), ("label", label)) if v}
        return _pandas_plot(args[0], **extra, **kwargs)

    _check_style_kwargs("plot", kwargs)
    groups = _split_plot_args(args)
    if len(groups) > 1:
        for x, y, _ in groups:   # before anything is drawn
            if x is not None and _xy_columns(x, y) is None:
                _validate_1d_lengths(("x", x), ("y", y))
        made = [plot(*(g for g in group if g is not None and not (isinstance(g, str) and g == "")),
                     color=color, width=width, label=label, linestyle=linestyle, marker=marker,
                     **kwargs) for group in groups]
        return [s for m in made for s in (m if isinstance(m, list) else [m])]
    columns = _xy_columns(*groups[0][:2]) if groups else None
    if columns is not None:
        labels = _column_labels(label, len(columns))
        fmt = groups[0][2]
        return [plot(*(v for v in (x, y, fmt or None) if v is not None), color=color, width=width,
                     label=name, linestyle=linestyle, marker=marker, **kwargs)
                for (x, y), name in zip(columns, labels)]
    args, fmt = _split_fmt(args)
    if linestyle is None and "ls" in kwargs:
        linestyle = kwargs.pop("ls")
    fmt_color, line_token, marker_token = resolve_style(fmt, linestyle, marker)
    if color is None:
        color = fmt_color
    _check_color(color)
    if len(args) == 1 and _is_dataframe(args[0]):
        return _plot_dataframe(args[0], color=color, width=width, label=label,
                               linestyle=line_token, marker=marker_token, **kwargs)
    x, y = _parse_xy_args(args, as_array=True)
    _validate_1d_lengths(("x", x), ("y", y))
    if not label and len(args) == 1:
        label = _series_name(args[0])
    ax = _state._ensure_axes()
    series = ax.line(x, y, label=label)
    series._fitted_axes = ax
    _apply_series_style(series, color=color, width=width, linestyle=line_token,
                        marker=marker_token, **kwargs)
    _mark_datetime_x(ax, _xy_args_datetime(args))
    _auto_fit_axes(ax, x, y)
    _state._show_if_pending()
    return series


def _column_labels(label: Any, n: int) -> List[Any]:
    """The label of each of @p n columns: one for all, or a list."""
    if label is None or isinstance(label, str):
        return [label] * n
    labels = list(label)
    if len(labels) != n:
        raise ValueError(f"label has {len(labels)} names for {n} columns")
    return labels


def step(
    *args,
    where: str = "pre",
    color: Union[str, Tuple, List, None] = None,
    width: Optional[float] = None,
    label: str = "",
    **kwargs,
):
    """Step plot, like ``matplotlib.pyplot.step``: the value changes in steps.

    ``where`` is ``"pre"`` (default: each y holds over the interval ending at
    its x), ``"post"`` (each y holds until the next x) or ``"mid"``.

    Usage::

        sp.step(t, mode, where="post", label="flight mode")
    """
    kwargs.pop("drawstyle", None)
    kwargs.pop("ds", None)
    return plot(*args, color=color, width=width, label=label, where=where, **kwargs)


def stairs(
    values,
    edges=None,
    color: Union[str, Tuple, List, None] = None,
    width: Optional[float] = None,
    label: str = "",
    **kwargs,
):
    """Stairs, like ``matplotlib.pyplot.stairs``: ``values[i]`` holds from
    ``edges[i]`` to ``edges[i + 1]`` (``edges`` defaults to ``0..len(values)``).

    Usage::

        counts = [3, 5, 2]
        sp.stairs(counts, [0.0, 1.0, 2.0, 3.0])
    """
    vals = _to_list(values)
    if not vals:
        raise ValueError("stairs() needs at least one value")
    e = list(range(len(vals) + 1)) if edges is None else _to_list(edges)
    if len(e) != len(vals) + 1:
        raise ValueError("stairs() needs len(edges) == len(values) + 1")
    x = [float(v) for v in e]
    y = [float(v) for v in vals] + [float(vals[-1])]
    return plot(x, y, color=color, width=width, label=label, drawstyle="steps-post", **kwargs)


def _series_name(data: Any) -> str:
    """The ``name`` of a pandas/polars Series, used as the default legend label."""
    if isinstance(data, (list, tuple)) or not hasattr(data, "to_numpy"):
        return ""
    name = getattr(data, "name", None)
    return "" if name is None else str(name)


def _dataframe_columns(df: Any) -> List[Any]:
    cols = list(df.columns)
    numeric = []
    for c in cols:
        try:
            _to_list(df[c])
        except (TypeError, ValueError):
            continue  # skip text / category columns
        numeric.append(c)
    return numeric


def _plot_dataframe(df: Any, color=None, width=None, label: str = "", **kwargs):
    """One line per numeric column against the index (pandas) or row number."""
    cols = _dataframe_columns(df)
    if not cols:
        raise ValueError("DataFrame has no numeric columns to plot")
    n = len(df)
    index = getattr(df, "index", None)
    x = _index_values(index, n) if index is not None else _arange(n)
    ax = _state._ensure_axes()
    _mark_datetime_x(ax, index is not None and _is_datetime_like(index))
    series_list = []
    for c in cols:
        y = _to_values(df[c])
        lbl = f"{label}{c}" if label else str(c)
        s = ax.line(x, y, label=lbl)
        s._fitted_axes = ax
        _apply_series_style(s, color=color, width=width, **kwargs)
        _auto_fit_axes(ax, x, y)
        series_list.append(s)
    _state._show_if_pending()
    return series_list


def scatter(
    *args,
    color: Union[str, Tuple, List, None] = None,
    size: Optional[float] = None,
    label: str = "",
    marker: Optional[str] = None,
    c: Any = None,
    cmap: Any = None,
    vmin: Optional[float] = None,
    vmax: Optional[float] = None,
    **kwargs,
):
    """Plot scatter points.

    Usage::

        sp.scatter([1, 4, 9, 16])        # y only
        sp.scatter(x, y)                  # x and y
        sp.scatter(x, y, color="blue")    # with color
        sp.scatter(x, y, size=5)          # marker size
        sp.scatter(x, y, marker="s")      # marker shape (also "r^" format)
        sp.scatter(x, y, c=z, cmap="plasma")  # colour each point by value

    ``c`` gives one value per point, coloured through ``cmap`` (default
    "viridis"); ``vmin`` / ``vmax`` fix the values mapped onto its ends.

    Returns the Series object.
    """
    from ._style import parse_fmt

    if len(args) in (2, 3) and isinstance(args[-1], str):
        fcolor, fmarker, _ = parse_fmt(args[-1])
        args = args[:-1]
        color = fcolor if color is None else color
        marker = fmarker if marker is None else marker
    _check_style_kwargs("scatter", kwargs)
    _check_color(color)
    if (vmin is None) != (vmax is None):
        raise ValueError("give both vmin and vmax, or neither")
    x, y = _parse_xy_args(args, as_array=True)
    values = None
    if c is not None:
        values = _to_list(c)
        if len(values) != len(x):
            raise ValueError(f"c has {len(values)} values but there are {len(x)} points")
    ax = _state._ensure_axes()
    series = ax.scatter(x, y, label=label)
    series._fitted_axes = ax
    with _removed_on_error(ax, series):
        _apply_series_style(series, color=color, size=size, marker=marker, **kwargs)
        if values is not None:
            series.set_color_values(values)
            series.set_colormap("viridis" if cmap is None else cmap)
            if vmin is not None:
                series.set_colormap_range(vmin, vmax)
    _mark_datetime_x(ax, _xy_args_datetime(args))
    _auto_fit_axes(ax, x, y)
    _state._show_if_pending()
    return series


def stem(
    *args,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    baseline: float = 0.0,
    show_heads: bool = True,
    width: Optional[float] = None,
):
    """Stem plot: a vertical line from ``baseline`` to each point, with a head.

    Drawn by the native stem series (one legend entry, round heads).

    Usage::

        sp.stem(y)
        sp.stem(x, y, color="r", baseline=0.5)
    """
    _check_color(color)
    x, y = _parse_xy_args(args)
    ax = _state._ensure_axes()
    series = ax.stem(x, y, baseline=float(baseline),
                     stem_width=1.5 if width is None else float(width),
                     show_heads=show_heads, label=label)
    _apply_color(series, color)
    _mark_datetime_x(ax, _xy_args_datetime(args))
    _auto_fit_axes(ax, x, y + [float(baseline)], sticky_y=[float(baseline)])
    _state._show_if_pending()
    return series


def _expand_err(err: Any, n: int, name: str) -> Tuple[List[float], List[float]]:
    """Normalise an error spec to (lower, upper) lists of length n.

    Accepts a scalar, a length-n array (symmetric) or a 2 x n pair
    ``(lower, upper)`` like matplotlib.
    """
    if isinstance(err, (int, float)):
        v = abs(float(err))
        return [v] * n, [v] * n
    shape = getattr(err, "shape", None)
    if shape is not None and len(shape) == 2:
        if shape[0] != 2:
            raise ValueError(f"{name} must have shape (n,) or (2, n), got {tuple(shape)}")
        lower, upper = _to_list(err[0]), _to_list(err[1])
    elif isinstance(err, (list, tuple)) and len(err) == 2 \
            and all(hasattr(e, "__len__") for e in err):
        lower, upper = _to_list(err[0]), _to_list(err[1])
    else:
        lower = _to_list(err)
        upper = lower
    if len(lower) != n or len(upper) != n:
        raise ValueError(f"{name} has {len(lower)} values but the data has {n}")
    return [abs(v) for v in lower], [abs(v) for v in upper]


def errorbar(
    x: ArrayLike,
    y: ArrayLike,
    yerr: Any = None,
    xerr: Any = None,
    fmt: str = "-",
    color: Union[str, Tuple, List, None] = None,
    capsize: float = 0.0,
    label: str = "",
    width: Optional[float] = None,
    size: Optional[float] = None,
    ecolor: Union[str, Tuple, List, None] = None,
):
    """Line or markers with error bars, like ``matplotlib.pyplot.errorbar``.

    ``yerr`` / ``xerr`` may be a scalar, an array (symmetric) or a pair
    ``(lower, upper)``.  ``fmt`` is a format string as in :func:`plot`
    (``"-"``, the default, ``"o"``, ``"r--s"``) or ``"none"`` (error bars
    only).  ``capsize`` is the full cap width in data units (0 = no caps, the
    matplotlib default).  ``ecolor`` colours the error bars alone.

    Usage::

        sp.errorbar(x, y, yerr=0.1)
        sp.errorbar(x, y, yerr=(lo, hi), fmt="o", capsize=0.2)
        sp.errorbar(x, y, yerr=0.1, fmt="-o", ecolor="red")

    Returns ``(data_series, bar_series)``; ``data_series`` is ``None`` when
    ``fmt="none"``.
    """
    from ._style import resolve_style

    if fmt in ("none", ""):
        line = marker = "none"
    else:
        fmt_color, line, marker = resolve_style(fmt)
        color = fmt_color if color is None else color
    data, bars = _errorbar(x, y, yerr, xerr, line, marker, color=color, capsize=capsize,
                           label=label, width=width, size=size, ecolor=ecolor)
    return data, bars[0] if bars else None


def _next_palette_color(ax) -> str:
    """The colour that the next series of @p ax gets by itself: Axes::add_series in C++."""
    twin = getattr(ax, "twin_host", None) or getattr(ax, "twin", None)
    return f"C{len(ax.series) + (len(twin.series) if twin is not None else 0)}"


def _errorbar(x, y, yerr, xerr, line, marker, color=None, capsize=0.0, cap_pixels=0.0, label="",
              width=None, size=None, ecolor=None, elinewidth=None, opacity=None):
    """errorbar() with the line style and marker tokens of _style.resolve_style().

    ``cap_pixels`` draws caps that long on the screen instead of ``capsize``.
    Returns the data series (None without line and marker) and the error-bar
    series: one, or one per direction when both have ``cap_pixels``.
    """
    _check_color(color)
    _check_color(ecolor)
    xv = _to_list(x)
    yv = _to_list(y)
    if len(xv) != len(yv):
        raise ValueError(f"x has {len(xv)} values but y has {len(yv)}")
    n = len(xv)
    nan = float("nan")
    bx: List[float] = []
    by: List[float] = []
    half_cap = abs(float(capsize)) / 2.0
    if yerr is not None:
        lo, hi = _expand_err(yerr, n, "yerr")
        for xi, yi, l, h in zip(xv, yv, lo, hi):
            bx.extend([xi, xi, nan])
            by.extend([yi - l, yi + h, nan])
            if half_cap > 0:
                for yc in (yi - l, yi + h):
                    bx.extend([xi - half_cap, xi + half_cap, nan])
                    by.extend([yc, yc, nan])
    n_vertical = len(bx)
    if xerr is not None:
        lo, hi = _expand_err(xerr, n, "xerr")
        for xi, yi, l, h in zip(xv, yv, lo, hi):
            bx.extend([xi - l, xi + h, nan])
            by.extend([yi, yi, nan])
            if half_cap > 0:
                for xc in (xi - l, xi + h):
                    bx.extend([xc, xc, nan])
                    by.extend([yi - half_cap, yi + half_cap, nan])

    ax = _state._ensure_axes()
    if color is None:
        color = _next_palette_color(ax)   # the bars and the data share one colour

    data_series = None
    if line != "none":
        data_series = ax.line(xv, yv, label=label)
        _apply_series_style(data_series, color=color, width=width, size=size, linestyle=line,
                            marker=marker, opacity=opacity)
    elif marker not in (None, "none"):
        data_series = ax.scatter(xv, yv, label=label)
        if size is None:
            size = 3.0 if marker == "." else 6.0
        _apply_series_style(data_series, color=color, size=size, opacity=opacity,
                            marker=None if marker in ("o", ".") else marker)

    parts = [(0, len(bx), None)]
    if cap_pixels > 0:
        # A marker at each end of every bar keeps its size when zoomed.
        parts = [(0, n_vertical, "_"), (n_vertical, len(bx), "|")]
    bar_series = []
    for first, last, cap in parts:
        if first == last:
            continue
        s = ax.line(bx[first:last], by[first:last],
                    label="" if data_series is not None or bar_series else label)
        _apply_series_style(s, color=color if ecolor is None else ecolor,
                            width=width if elinewidth is None else elinewidth, opacity=opacity,
                            marker=cap, size=None if cap is None else cap_pixels)
        bar_series.append(s)
    _mark_datetime_x(ax, _is_datetime_like(x))
    _auto_fit_axes(ax, xv + bx, yv + by)
    _state._show_if_pending()
    return data_series, bar_series


def _finite_values(data: ArrayLike) -> Any:
    """The finite ones of @p data: a NumPy array, or a list without NumPy."""
    shape = () if _is_dataframe(data) else _shape(data)
    if len(shape) > 1 and sorted(shape)[-2] > 1:
        raise ValueError(f"a histogram takes 1-D data, got the shape {shape}: call it once for "
                         "each column, or pass data.ravel() to count all values together")
    values = _to_values(data)
    if isinstance(values, list):
        return [v for v in values if math.isfinite(v)]
    import numpy as np

    return values[np.isfinite(values)]


def _histogram_counts(values: Any, bins: int, density: bool,
                      cumulative: bool) -> Tuple[float, float, List[float]]:
    """(lo, hi, per-bin heights) as the native HistogramSeries computes them."""
    lo, hi, _ = _finite_bounds(values)
    if lo == hi:
        hi = lo + max(1.0, abs(lo) * 1e-6)
    bin_width = (hi - lo) / bins
    if isinstance(values, list):
        counts = [0.0] * bins
        for v in values:
            t = (v - lo) / bin_width
            idx = bins - 1 if not (t < bins) else (0 if t <= 0 else int(t))
            counts[min(idx, bins - 1)] += 1.0
    else:
        import numpy as np

        t = (values - lo) / bin_width
        idx = np.where(t < bins, np.maximum(t, 0), bins - 1).astype(np.int64)
        counts = np.bincount(np.minimum(idx, bins - 1), minlength=bins).astype(float).tolist()
    if cumulative:
        for i in range(1, bins):
            counts[i] += counts[i - 1]
    if density:
        divisor = len(values) if cumulative else len(values) * bin_width
        counts = [c / divisor for c in counts]
    return lo, hi, counts


def hist(
    data: ArrayLike,
    bins: int = 30,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    density: bool = False,
    cumulative: bool = False,
    fill_alpha: Optional[float] = None,
    edge_width: Optional[float] = None,
    edge_color: Union[str, Tuple, List, None] = None,
):
    """Histogram of ``data`` with ``bins`` equal-width bins over its range.

    Drawn by the native histogram series (flat filled bins with thin edges,
    legend swatch).  ``density=True`` normalises to a probability density;
    ``cumulative=True`` accumulates the bins (a CDF when combined with
    ``density``).  ``fill_alpha`` (default 0.88), ``edge_width`` (pixels,
    default 1) and ``edge_color`` (default: a shade of the fill) style the bins.

    Usage::

        sp.hist(data)
        sp.hist(data, bins=50, color="orange", density=True)
    """
    _check_color(color)
    if not isinstance(bins, int) or isinstance(bins, bool):
        raise TypeError("bins must be an int (number of equal-width bins)")
    if bins < 1:
        raise ValueError("bins must be >= 1")
    values = _finite_values(data)
    if len(values) == 0:
        return None
    lo, hi, counts = _histogram_counts(values, bins, density, cumulative)

    ax = _state._ensure_axes()
    series = ax.histogram(values, bins=bins, density=density, cumulative=cumulative,
                          label=label, **_stat_style_kwargs(fill_alpha, edge_width, edge_color))
    _apply_color(series, color)
    _mark_datetime_x(ax, _is_datetime_like(data))
    _auto_fit_axes(ax, [lo, hi], [0.0, max(counts)], sticky_y=[0.0])
    _state._show_if_pending()
    return series


def bar(
    x: ArrayLike,
    heights: ArrayLike,
    bar_width: float = 0.8,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    bottom: float = 0.0,
    horizontal: bool = False,
    width: Optional[float] = None,
    fill_alpha: Optional[float] = None,
    edge_width: Optional[float] = None,
    edge_color: Union[str, Tuple, List, None] = None,
    stacked: Optional[bool] = None,
    bottoms: Optional[ArrayLike] = None,
    corner_radius: Optional[float] = None,
):
    """Bar chart drawn by the native bar series (filled bars, legend swatch).

    ``x`` holds bar centres, or category names (strings): bar ``i`` then sits
    at x = i and the axis shows the names.  ``width`` is an alias of
    ``bar_width`` (matplotlib's name); ``bottom`` is the bars' baseline and
    ``horizontal=True`` draws bars along x (like ``barh``).  ``fill_alpha``
    (default 0.88), ``edge_width`` (pixels, default 1) and ``edge_color``
    (default: a shade of the fill) style the bars.

    Several bar series at the same positions are drawn side by side
    (grouped).  ``stacked=True`` stacks them on top of each other instead
    (negative values stack downwards); it applies to the whole axes.

    ``bottoms`` gives each bar a start of its own (a waterfall or Gantt chart):
    bar ``i`` then runs from ``bottoms[i]`` to ``bottoms[i] + heights[i]`` and
    stays in its place beside other bar series.

    ``corner_radius`` (pixels, default 0) rounds the corners at the end of each
    bar, away from the baseline.  Of stacked bars only the outermost one is
    rounded, and a bar with a start of its own is at both ends.

    Usage::

        sp.bar([1, 2, 3], [10, 20, 15])
        sp.bar(["a", "b", "c"], [3, 5, 2], color="g")
        sp.bar(["a", "b", "c"], [1, 2, 1], stacked=True)
        sp.bar(["start", "sales", "costs"], [5, 3, -2], bottoms=[0, 5, 8])
        sp.bar(["a", "b", "c"], [3, 5, 2], corner_radius=6)
    """
    _check_color(color)
    bw = float(width) if width is not None else float(bar_width)
    names = None
    if not isinstance(x, str):
        items = list(x.tolist()) if hasattr(x, "tolist") else list(x)
        if items and all(isinstance(v, str) for v in items):
            names = [str(v) for v in items]
    xv = [float(i) for i in range(len(names))] if names is not None else _to_list(x)
    hv = _to_list(heights)
    if len(xv) != len(hv):
        raise ValueError(f"x has {len(xv)} values but heights has {len(hv)}")
    starts = None if bottoms is None else _to_list(bottoms)
    if starts is not None and len(starts) != len(hv):
        raise ValueError(f"bottoms has {len(starts)} values but heights has {len(hv)}")

    ax = _state._ensure_axes()
    own = {} if starts is None else {"bottoms": starts}
    if corner_radius is not None:
        own["corner_radius"] = float(corner_radius)
    series = ax.bar(names if names is not None else xv, hv, width=bw, bottom=float(bottom),
                    horizontal=horizontal, label=label, stacked=stacked, **own,
                    **_stat_style_kwargs(fill_alpha, edge_width, edge_color))
    _apply_color(series, color)
    ax_key = (ax._figure_id, ax._index)
    _state._axes_bars.setdefault(ax_key, []).append(
        (xv, hv, float(bottom), bool(horizontal), bw, starts))
    _mark_datetime_x(ax, _is_datetime_like(bottoms) if horizontal
                     else names is None and _is_datetime_like(x))
    _refit_bars(ax)
    _state._show_if_pending()
    return series


def _bar_value_extent(same, mode: str):
    """Values the bars of one orientation must show, and their baselines.

    Mirrors Axes::sync_bar_layout(): stacked bars (two or more series of one
    orientation) stack from the first series' bottom, positives and
    negatives separately; otherwise each bar spans bottom .. height.
    """
    if mode != "stacked" or len(same) < 2:
        ext = [v for b in same for v in b[1]] + [b[2] for b in same]
        return ext, sorted({b[2] for b in same})
    origin = same[0][2]
    tops: dict = {}
    ext = [origin]
    for xv, hv, *_ in same:
        for p, h in zip(xv, hv):
            if not (math.isfinite(p) and math.isfinite(h)):
                continue
            pos_top, neg_top = tops.get(p, (origin, origin))
            if h >= 0:
                pos_top += h
                ext.append(pos_top)
            else:
                neg_top += h
                ext.append(neg_top)
            tops[p] = (pos_top, neg_top)
    return ext, [origin]


def _refit_bars(ax) -> None:
    """Fit the axes limits to its bars (both orientations) in its bar mode.

    Called after each bar() and whenever the axes' bar mode changes, since
    the mode is axes-wide: switching to stacked grows the stacks of every
    orientation, not only the new bar's.  Limits only ever grow (bounds
    accumulate across calls).  Bar baselines become sticky edges.
    """
    ax_key = (ax._figure_id, ax._index)
    bars = _state._axes_bars.get(ax_key)
    if not bars:
        return
    mode = getattr(ax, "bar_mode", "grouped")
    for horizontal in (False, True):
        same = [b for b in bars if b[3] == horizontal]
        if not same:
            continue
        ext, origins = _bar_value_extent([b for b in same if b[5] is None], mode)
        for _, heights, _, _, _, starts in same:
            if starts is not None:   # these bars stand where they were put
                ext += starts + [s + h for s, h in zip(starts, heights)]
                origins += starts
        pos = [p + d * b[4] / 2.0 for b in same for p in b[0] for d in (-1.0, 1.0)]
        if horizontal:
            _auto_fit_axes(ax, ext, pos, sticky_x=origins)
        else:
            _auto_fit_axes(ax, pos, ext, sticky_y=origins)


def barh(
    y: ArrayLike,
    widths: ArrayLike,
    height: float = 0.8,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    left: float = 0.0,
    stacked: Optional[bool] = None,
    **style,
):
    """Horizontal bar chart (``bar(..., horizontal=True)``).

    ``style`` takes ``fill_alpha``, ``edge_width``, ``edge_color``,
    ``corner_radius`` and ``bottoms`` (where each bar starts) as in :func:`bar`.
    """
    return bar(y, widths, bar_width=height, color=color, label=label, bottom=left,
               horizontal=True, stacked=stacked, **style)


def fill_between(
    x: ArrayLike,
    y1: Union[ArrayLike, float],
    y2: Union[ArrayLike, float] = 0.0,
    color: Union[str, Tuple, List, None] = None,
    alpha: float = 0.25,
    label: str = "",
    edges: bool = True,
    edge_width: float = 1.0,
    where: Any = None,
    interpolate: bool = False,
):
    """Fill the area between ``y1`` and ``y2`` (scalars or arrays) over ``x``.

    Drawn by the native band series: a translucent fill with optional edge
    lines.  ``alpha`` is the fill opacity.  ``where`` (one bool per point)
    fills only between neighbouring points that are both true;
    ``interpolate=True`` goes on to where the curves cross.

    Usage::

        sp.fill_between(x, lower, upper, alpha=0.3)
        sp.fill_between(x, y)          # down to 0
        sp.fill_between(x, a, b, where=a > b, color="green")
    """
    _check_color(color)
    xv = _to_values(x)
    a, b = (_to_values([float(y)] * len(xv) if isinstance(y, numbers.Real) else y)
            for y in (y1, y2))
    if not len(xv) == len(a) == len(b):
        raise ValueError(f"x, y1 and y2 must have the same length ({len(xv)}, {len(a)}, {len(b)})")
    # A constant edge (fill down to a baseline) is sticky, like a bar baseline.
    sticky = [float(e[0]) for e in (a, b) if len(e) and all(v == e[0] for v in e)]
    if where is not None:
        xv, a, b = _fill_where(xv, a, b, [bool(w) for w in where], interpolate)
    if isinstance(a, list):
        lower = [min(p, q) for p, q in zip(a, b)]
        upper = [max(p, q) for p, q in zip(a, b)]
        ys = lower + upper
    else:
        import numpy as np

        lower, upper = np.where(b < a, b, a), np.where(b > a, b, a)
        ys = np.concatenate([lower, upper])
    ax = _state._ensure_axes()
    series = ax.band(xv, lower, upper, fill_opacity=float(alpha), edge_width=float(edge_width),
                     show_edges=edges, label=label)
    _apply_color(series, color)
    _mark_datetime_x(ax, _is_datetime_like(x))
    _auto_fit_axes(ax, xv, ys, sticky_y=sticky)
    _state._show_if_pending()
    return series


def _fill_where(x, a, b, where: List[bool], interpolate: bool):
    """The edges @p a and @p b with NaN, where a band ends, for each point not in @p where."""
    if len(where) != len(x):
        raise ValueError(f"where has {len(where)} values but the data has {len(x)}")
    nan = float("nan")
    xs: List[float] = []
    lo: List[float] = []
    hi: List[float] = []
    for i, on in enumerate(where):
        if interpolate and i > 0 and on != where[i - 1]:
            d0, d1 = a[i - 1] - b[i - 1], a[i] - b[i]
            if d0 * d1 < 0:   # the curves cross between the two points
                t = d0 / (d0 - d1)
                y = a[i - 1] + (a[i] - a[i - 1]) * t
                xs.append(x[i - 1] + (x[i] - x[i - 1]) * t)
                lo.append(y)
                hi.append(y)
        xs.append(x[i])
        lo.append(a[i] if on else nan)
        hi.append(b[i] if on else nan)
    return xs, lo, hi


def boxplot(
    datasets: List[ArrayLike],
    positions: Optional[List[float]] = None,
    widths: float = 0.6,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    show_outliers: bool = True,
    whis: Union[float, Tuple[float, float]] = 1.5,
):
    """Box-and-whisker plot from one or more datasets.

    Usage::

        sp.boxplot([data1, data2, data3])
        sp.boxplot([data1, data2], positions=[1, 3], color="blue")

    Each dataset is a list/array of values. Statistics (median, Q1, Q3,
    whiskers, outliers) are computed automatically.  The whiskers reach to the
    last value within ``whis`` times the box height, or with a pair of
    percentiles, ``whis=(5, 95)``, to those; what is beyond is an outlier.
    """
    _check_color(color)
    import math

    if positions is None:
        positions = [float(i + 1) for i in range(len(datasets))]

    hw = widths / 2.0
    all_x: List[float] = []
    all_y: List[float] = []
    out_x: List[float] = []
    out_y: List[float] = []

    for pos, data in zip(positions, datasets):
        values = sorted([float(v) for v in _to_list(data) if not math.isnan(float(v))])
        if not values:
            continue

        def _percentile(sorted_vals, p):
            idx = p * (len(sorted_vals) - 1)
            lo = int(math.floor(idx))
            hi = int(math.ceil(idx))
            if lo == hi:
                return sorted_vals[lo]
            frac = idx - lo
            return sorted_vals[lo] * (1 - frac) + sorted_vals[hi] * frac

        q1 = _percentile(values, 0.25)
        median = _percentile(values, 0.5)
        q3 = _percentile(values, 0.75)
        if isinstance(whis, (int, float)):
            low_fence = q1 - whis * (q3 - q1)
            high_fence = q3 + whis * (q3 - q1)
        else:
            low_fence, high_fence = (_percentile(values, float(p) / 100.0) for p in whis)

        wlo = values[0]
        whi = values[-1]
        for v in values:
            if v >= low_fence:
                wlo = v
                break
        for v in reversed(values):
            if v <= high_fence:
                whi = v
                break

        nan = float("nan")
        cap_hw = hw * 0.5

        # Box
        all_x.extend([pos - hw, pos - hw, pos + hw, pos + hw, pos - hw, nan])
        all_y.extend([q1, q3, q3, q1, q1, nan])
        # Median
        all_x.extend([pos - hw, pos + hw, nan])
        all_y.extend([median, median, nan])
        # Lower whisker
        all_x.extend([pos, pos, nan])
        all_y.extend([q1, wlo, nan])
        all_x.extend([pos - cap_hw, pos + cap_hw, nan])
        all_y.extend([wlo, wlo, nan])
        # Upper whisker
        all_x.extend([pos, pos, nan])
        all_y.extend([q3, whi, nan])
        all_x.extend([pos - cap_hw, pos + cap_hw, nan])
        all_y.extend([whi, whi, nan])

        # Outliers
        if show_outliers:
            for v in values:
                if v < low_fence or v > high_fence:
                    out_x.append(pos)
                    out_y.append(v)

    ax = _state._ensure_axes()
    series = ax.line(all_x, all_y, label=label)
    _apply_color(series, color)
    series.set_line_width(2.0)

    if out_x:
        dots = ax.scatter(out_x, out_y, label="")
        _apply_color(dots, color)

    _auto_fit_axes(ax, all_x, all_y)
    if out_y:
        _auto_fit_axes(ax, out_x, out_y)
    _state._show_if_pending()
    return series


def violin_plot(
    datasets: List[ArrayLike],
    positions: Optional[List[float]] = None,
    widths: float = 0.8,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    show_box: bool = True,
    resolution: int = 50,
):
    """Violin plot from one or more datasets.

    Usage::

        sp.violin_plot([data1, data2, data3])
        sp.violin_plot([data1, data2], positions=[1, 3])

    Draws a mirrored kernel density estimate for each dataset.
    """
    _check_color(color)
    import math

    if positions is None:
        positions = [float(i + 1) for i in range(len(datasets))]

    hw = widths / 2.0
    all_x: List[float] = []
    all_y: List[float] = []

    for pos, data in zip(positions, datasets):
        values = sorted([float(v) for v in _to_list(data) if not math.isnan(float(v))])
        if not values:
            continue
        n = len(values)
        data_min, data_max = values[0], values[-1]
        data_range = data_max - data_min
        if data_range == 0:
            data_range = 1.0

        # Silverman's rule
        mean = sum(values) / n
        std_dev = math.sqrt(sum((v - mean) ** 2 for v in values) / n)
        if std_dev == 0:
            std_dev = 1.0
        bandwidth = 1.06 * std_dev * (n ** -0.2)

        def _kde(x):
            s = 0.0
            for d in values:
                z = (x - d) / bandwidth
                s += math.exp(-0.5 * z * z)
            return s * 0.3989422804014327 / (n * bandwidth)

        y_vals = [data_min + (i / (resolution - 1)) * data_range for i in range(resolution)]
        kde_vals = [_kde(y) for y in y_vals]
        max_kde = max(kde_vals) if kde_vals else 1.0
        if max_kde > 0:
            kde_vals = [k / max_kde for k in kde_vals]

        nan = float("nan")

        # Right half (going up)
        for i in range(resolution):
            all_x.append(pos + kde_vals[i] * hw)
            all_y.append(y_vals[i])
        # Left half (going down)
        for i in range(resolution - 1, -1, -1):
            all_x.append(pos - kde_vals[i] * hw)
            all_y.append(y_vals[i])
        # Close
        all_x.append(pos + kde_vals[0] * hw)
        all_y.append(y_vals[0])
        all_x.append(nan)
        all_y.append(nan)

        # Inner box
        if show_box:
            def _percentile(sorted_vals, p):
                idx = p * (len(sorted_vals) - 1)
                lo = int(math.floor(idx))
                hi = int(math.ceil(idx))
                if lo == hi:
                    return sorted_vals[lo]
                frac = idx - lo
                return sorted_vals[lo] * (1 - frac) + sorted_vals[hi] * frac

            q1 = _percentile(values, 0.25)
            median = _percentile(values, 0.5)
            q3 = _percentile(values, 0.75)
            bw = hw * 0.15
            all_x.extend([pos - bw, pos - bw, pos + bw, pos + bw, pos - bw, nan])
            all_y.extend([q1, q3, q3, q1, q1, nan])
            all_x.extend([pos - bw, pos + bw, nan])
            all_y.extend([median, median, nan])

    ax = _state._ensure_axes()
    series = ax.line(all_x, all_y, label=label)
    _apply_color(series, color)
    _auto_fit_axes(ax, all_x, all_y)
    _state._show_if_pending()
    return series


def hline(
    y: float,
    color: Union[str, Tuple, List, None] = "gray",
    label: str = "",
    *,
    interactive: bool = False,
    ymin: float = -10.0,
    ymax: float = 10.0,
    knob_name: str = "Y line",
):
    """Draw a horizontal reference line at y (e.g. ``hline(0)`` for the x-axis).

    Set ``interactive=True`` (or use ``ihline``) to drag a slider that moves the line.
    """
    _check_color(color)
    if interactive:
        return ihline(y, ymin, ymax, color=color, label=label, knob_name=knob_name)
    ax = _state._ensure_axes()
    series = ax.line([-1e12, 1e12], [y, y], label=label)
    _apply_color(series, color)
    series.set_line_width(1.0)
    if hasattr(series, "_mark_reference_line"):
        series._mark_reference_line()
    return series


def vline(
    x: float,
    color: Union[str, Tuple, List, None] = "gray",
    label: str = "",
    *,
    interactive: bool = False,
    xmin: float = -10.0,
    xmax: float = 10.0,
    knob_name: str = "X line",
):
    """Draw a vertical reference line at x (e.g. ``vline(0)`` for the y-axis).

    Set ``interactive=True`` (or use ``ivline``) to drag a slider that moves the line.
    """
    _check_color(color)
    if interactive:
        return ivline(x, xmin, xmax, color=color, label=label, knob_name=knob_name)
    ax = _state._ensure_axes()
    series = ax.line([x, x], [-1e12, 1e12], label=label)
    _apply_color(series, color)
    series.set_line_width(1.0)
    if hasattr(series, "_mark_reference_line"):
        series._mark_reference_line()
    return series


def fplot(
    func,
    xmin: Optional[float] = None,
    xmax: Optional[float] = None,
    n: int = 200,
    color: Union[str, Tuple, List, None] = None,
    width: Optional[float] = None,
    label: str = "",
    *,
    interactive: bool = False,
    params: Optional[List[Tuple[str, float, float, float]]] = None,
    **kwargs,
):
    """Plot y = func(x) over an x range.

    Usage::

        sp.fplot(lambda x: x ** 2, -2, 2)
        sp.fplot(math.sin)                    # uses current axes x-range or [-1, 1]
        sp.fplot(lambda x: x ** 2, color="red", label="parabola")
        sp.ifplot(lambda x, a, b: a * x * x + b, -3, 3, params=[("a", 0.2, -1, 1)])

  If *xmin* / *xmax* are omitted, uses accumulated axes bounds from prior plots
  on the same axes, otherwise ``[-1, 1]``.

  Set ``interactive=True`` with *params* ``[(name, value, min, max), ...]`` to
  expose sliders for each coefficient (or use ``ifplot``).
    """
    _check_style_kwargs("fplot", kwargs)
    _check_color(color)
    if interactive:
        return ifplot(func, xmin, xmax, n=n, color=color, width=width, label=label,
                      params=params or [], **kwargs)

    ax = _state._ensure_axes()

    if xmin is None or xmax is None:
        ax_key = (ax._figure_id, ax._index)
        if ax_key in _state._axes_bounds:
            bounds = _state._axes_bounds[ax_key]
            if xmin is None:
                xmin = bounds[0]
            if xmax is None:
                xmax = bounds[1]
        else:
            if xmin is None:
                xmin = -1.0
            if xmax is None:
                xmax = 1.0

    if xmin == xmax:
        xmax = xmin + 1.0

    n = max(int(n), 2)
    step = (xmax - xmin) / (n - 1)
    xs = [xmin + i * step for i in range(n)]
    ys = [float(func(x)) for x in xs]

    series = ax.line(xs, ys, label=label)
    _apply_series_style(series, color=color, width=width, **kwargs)
    _auto_fit_axes(ax, xs, ys)
    _state._show_if_pending()
    return series


# ─── Interactive reference lines & function plots ─────────────────────────────

_REF_SPAN = 1e12


def _knob_list(knobs: dict, keys: List[Tuple[int, str]]) -> Optional[List[float]]:
    """The values of the sliders ``keys``; None while one is not in the backend yet."""
    if any(k not in knobs for k in keys):
        return None
    return [float(knobs[k]) for k in keys]


class _InteractiveHLine:
    __slots__ = ("series", "knob")

    def __init__(self, series, knob: Tuple[int, str]) -> None:
        self.series = series
        self.knob = knob

    def values(self, knobs: dict) -> Optional[List[float]]:
        return _knob_list(knobs, [self.knob])

    def apply(self, values: List[float]) -> None:
        y = values[0]
        self.series.set_data([-_REF_SPAN, _REF_SPAN], [y, y])


class _InteractiveVLine:
    __slots__ = ("series", "knob")

    def __init__(self, series, knob: Tuple[int, str]) -> None:
        self.series = series
        self.knob = knob

    def values(self, knobs: dict) -> Optional[List[float]]:
        return _knob_list(knobs, [self.knob])

    def apply(self, values: List[float]) -> None:
        x = values[0]
        self.series.set_data([x, x], [-_REF_SPAN, _REF_SPAN])


class _InteractiveFplot:
    __slots__ = ("series", "func", "xs", "params")

    def __init__(self, series, func, xs: List[float], params: List[Tuple[int, str]]) -> None:
        self.series = series
        self.func = func
        self.xs = xs
        self.params = params

    def values(self, knobs: dict) -> Optional[List[float]]:
        return _knob_list(knobs, self.params)

    def apply(self, values: List[float]) -> None:
        ys = [float(self.func(x, *values)) for x in self.xs]
        self.series.set_data(self.xs, ys)


def _send_knob(session, spec: dict) -> None:
    try:
        session._add_knob(spec["figure_id"], spec["name"], spec["value"], spec["min"], spec["max"])
    except BackendError as e:   # the plot is there all the same
        import warnings

        warnings.warn(f"no slider {spec['name']!r}: {e}", UserWarning, stacklevel=2)


def _queue_knob(
    ax, name: str, value: float, vmin: float, vmax: float, numbered: bool = False
) -> Tuple[int, str]:
    """Add a slider to the figure of @p ax; its key in the backend's knob values.

    A figure has one slider of a name.  Another use of the name shares it, or,
    if @p numbered, gets the next free number: "Y line 2".
    """
    specs = _state._knob_specs
    if numbered:
        base, n = name, 1
        while (ax._figure_id, name) in specs:
            n += 1
            name = f"{base} {n}"
    key = (ax._figure_id, name)
    wanted = (float(value), float(vmin), float(vmax))
    if key in specs:
        if specs[key] != wanted:
            import warnings

            warnings.warn(
                f"this figure has a slider {name!r} already ({specs[key][1]:g} to "
                f"{specs[key][2]:g}, from {specs[key][0]:g}): it moves this one too, and the new "
                "value and range are ignored. Another name gives a slider of its own",
                UserWarning, stacklevel=3)
        return key
    specs[key] = wanted
    _state._knob_values[key] = wanted[0]
    spec = {
        "figure_id": ax._figure_id,
        "name": name,
        "value": wanted[0],
        "min": wanted[1],
        "max": wanted[2],
    }
    fig = _state._current_fig
    if fig is not None and id(fig) not in _state._pending_show:
        _send_knob(_state._ensure_session(), spec)
    else:
        _state._pending_knobs.append(spec)
    return key


def _poll_knob_values(session) -> dict:
    from . import _protocol as P
    from . import _codec as codec

    try:
        resp = session._request(P.REQ_GET_SNAPSHOT, b"")
        payload = resp["payload"]
        if payload and payload[0] == P.PAYLOAD_FORMAT_FLATBUFFERS:
            from . import _codec_fb as fb_codec
            return fb_codec.decode_fb_snapshot_knobs(payload)
    except ConnectionError:
        raise
    except Exception:
        pass
    return dict(_state._knob_values)


def _bind_knobs(binding) -> None:
    """Keep a series in step with its sliders, opening the figure's window if needed."""
    _state._interactive_bindings.append(binding)
    _state._show_if_pending()
    fig = _state._current_fig
    if fig is not None and id(fig) not in _state._pending_show:
        _ensure_interactive_loop()   # the window was open already


def _knob_poll_interval(since_moved: float) -> float:
    """Seconds until the sliders are read again: at the display's rate while one
    moves, seldom when none has for a second."""
    return 1.0 / 60.0 if since_moved < 1.0 else 0.05


def _ensure_interactive_loop() -> None:
    if _state._interactive_started or not _state._interactive_bindings:
        return
    _state._interactive_started = True
    from ._animation import ipc_sleep
    from ._log import log

    stop_event = threading.Event()
    _state._live_stop_events.append(stop_event)

    def _loop() -> None:
        session = _state._ensure_session()
        session._live_thread_count += 1
        applied: dict = {}   # binding -> the slider values its series shows
        moved = float("-inf")
        try:
            while not stop_event.is_set():
                ipc_sleep(session, _knob_poll_interval(time.monotonic() - moved))
                if session._transport is None or not session._transport.is_open:
                    break
                try:
                    knobs = _poll_knob_values(session)
                except ConnectionError:
                    break   # the backend is gone
                _state._knob_values.update(knobs)
                for binding in list(_state._interactive_bindings):
                    values = binding.values(knobs)
                    # Send data only when a slider moved.
                    if values is None or values == applied.get(binding):
                        continue
                    applied[binding] = values
                    moved = time.monotonic()
                    try:
                        binding.apply(values)
                    except Exception as e:
                        log.warning("interactive update error: %s", e)
        finally:
            session._live_thread_count -= 1

    thread = threading.Thread(target=_loop, daemon=True, name="spectra-interactive")
    thread.start()
    _state._live_threads.append(thread)


def ihline(
    y: float,
    ymin: float = -10.0,
    ymax: float = 10.0,
    color: Union[str, Tuple, List, None] = "gray",
    label: str = "",
    knob_name: str = "Y line",
):
    """Interactive horizontal line — drag the PARAMETERS slider to move y.

    Lines with the same *knob_name* in one figure share a slider.
    """
    series = hline(y, color=color, label=label)
    ax = _state._ensure_axes()
    knob = _queue_knob(ax, knob_name, y, ymin, ymax, numbered=knob_name == "Y line")
    _bind_knobs(_InteractiveHLine(series, knob))
    return series


def ivline(
    x: float,
    xmin: float = -10.0,
    xmax: float = 10.0,
    color: Union[str, Tuple, List, None] = "gray",
    label: str = "",
    knob_name: str = "X line",
):
    """Interactive vertical line — drag the PARAMETERS slider to move x.

    Lines with the same *knob_name* in one figure share a slider.
    """
    series = vline(x, color=color, label=label)
    ax = _state._ensure_axes()
    knob = _queue_knob(ax, knob_name, x, xmin, xmax, numbered=knob_name == "X line")
    _bind_knobs(_InteractiveVLine(series, knob))
    return series


def ifplot(
    func,
    xmin: Optional[float] = None,
    xmax: Optional[float] = None,
    n: int = 200,
    color: Union[str, Tuple, List, None] = None,
    width: Optional[float] = None,
    label: str = "",
    params: Optional[List[Tuple[str, float, float, float]]] = None,
    **kwargs,
):
    """Interactive function plot — sliders retune each entry in *params*.

    *func* signature: ``func(x, *param_values)`` matching *params* order::

        sp.ifplot(lambda x, a, b: a * x * x + b, -3, 3,
                  params=[("a", 0.2, -1, 1), ("b", 0, -2, 2)])
    """
    _check_style_kwargs("ifplot", kwargs)
    _check_color(color)
    param_specs = params or []
    ax = _state._ensure_axes()

    if xmin is None or xmax is None:
        ax_key = (ax._figure_id, ax._index)
        if ax_key in _state._axes_bounds:
            bounds = _state._axes_bounds[ax_key]
            xmin = xmin if xmin is not None else bounds[0]
            xmax = xmax if xmax is not None else bounds[1]
        else:
            xmin = xmin if xmin is not None else -1.0
            xmax = xmax if xmax is not None else 1.0
    if xmin == xmax:
        xmax = xmin + 1.0

    n = max(int(n), 2)
    step = (xmax - xmin) / (n - 1)
    xs = [xmin + i * step for i in range(n)]
    pvals = [p[1] for p in param_specs]
    ys = [float(func(x, *pvals)) for x in xs]

    series = ax.line(xs, ys, label=label)
    _apply_series_style(series, color=color, width=width, **kwargs)
    _auto_fit_axes(ax, xs, ys)

    knobs = [_queue_knob(ax, name, value, vmin, vmax) for name, value, vmin, vmax in param_specs]
    _bind_knobs(_InteractiveFplot(series, func, xs, knobs))
    return series


# ─── Auto-fit helper ─────────────────────────────────────────────────────────

def _fit_range(lo: float, hi: float, pos_lo: float, scale: str):
    """Padded (min, max) limits for data spanning [lo, hi] on a ``scale`` axis.

    Linear axes get 5% padding.  Log axes pad by 5% of the decades spanned and
    start at the smallest positive value (``pos_lo``); None when there is none.
    Sqrt axes never go below 0.
    """
    if scale in ("log", "log10", "log2"):
        if pos_lo is None or not hi > 0:
            return None
        lo = pos_lo
        span = math.log10(hi) - math.log10(lo)
        f = 10 ** (span * 0.05) if span > 0 else 2.0
        return lo / f, hi * f
    pad = (hi - lo) * 0.05 if hi != lo else 0.5
    lo_out, hi_out = lo - pad, hi + pad
    if scale == "sqrt":
        lo_out = max(0.0, lo_out)
    return lo_out, hi_out


def _shared_bounds(ax_key, axis: str):
    """(lo, hi, pos_lo) of ``axis`` over the share group of ``ax_key`` and its members.

    Returns (None, ()) when the axes is not shared on that axis.
    """
    gk = _state._share_groups.get(ax_key, {}).get(axis)
    if gk is None:
        return None, ()
    members = _state._share_members.get(gk, ())
    i0, i1, ip = (0, 1, 4) if axis == "x" else (2, 3, 5)
    lo = hi = pos = None
    for m in members:
        b = _state._axes_bounds.get((m._figure_id, m._index))
        if b is None:
            continue
        lo = b[i0] if lo is None else min(lo, b[i0])
        hi = b[i1] if hi is None else max(hi, b[i1])
        if b[ip] is not None:
            pos = b[ip] if pos is None else min(pos, b[ip])
    if lo is None:
        return None, members
    return (lo, hi, pos), members


def _shared_sticky(targets, i: int):
    """(lo, hi) of the sticky edges on one axis (i=0: x, 2: y) over ``targets``."""
    lo = hi = None
    for t in targets:
        st = _state._axes_sticky.get((t._figure_id, t._index))
        if st is None or st[i] is None:
            continue
        lo = st[i] if lo is None else min(lo, st[i])
        hi = st[i + 1] if hi is None else max(hi, st[i + 1])
    return lo, hi


def _stick(rng, lo: float, hi: float, s_lo, s_hi, scale: str):
    """Stop linear padding at a sticky edge (bar baseline) that bounds the data.

    Matches the native autoscale (src/core/axes.cpp): bars and histograms
    stand on their baseline instead of floating above it.
    """
    if rng is None or scale != "linear" or s_lo is None:
        return rng
    r_lo, r_hi = rng
    if lo >= s_lo and r_lo < s_lo:
        r_lo = s_lo
    # Data constant at the sticky value (e.g. all-zero bars): sticking both
    # sides would collapse the range, so only the lower side sticks.
    if hi <= s_hi and r_hi > s_hi and s_hi > r_lo:
        r_hi = s_hi
    return r_lo, r_hi


def _apply_fit(ax) -> None:
    """Set the axes limits from the accumulated data bounds and its scales.

    Shared axes (``subplots(sharex=...)``) fit the data of their whole group
    and the limits go to every member.
    """
    ax_key = (ax._figure_id, ax._index)
    b = _state._axes_bounds.get(ax_key)
    if b is None:
        return
    xscale, yscale = _state._axes_scales.get(ax_key, ("linear", "linear"))
    xb, x_targets = (b[0], b[1], b[4]), (ax,)
    yb, y_targets = (b[2], b[3], b[5]), (ax,)
    gx, mx = _shared_bounds(ax_key, "x")
    if gx is not None:
        xb, x_targets = gx, mx
    gy, my = _shared_bounds(ax_key, "y")
    if gy is not None:
        yb, y_targets = gy, my
    xr = _fit_range(xb[0], xb[1], xb[2], xscale)
    yr = _fit_range(yb[0], yb[1], yb[2], yscale)
    sx = _shared_sticky(x_targets, 0)
    sy = _shared_sticky(y_targets, 2)
    xr = _stick(xr, xb[0], xb[1], sx[0], sx[1], xscale)
    yr = _stick(yr, yb[0], yb[1], sy[0], sy[1], yscale)
    try:
        for axis, targets, lim in (("x", x_targets, xr), ("y", y_targets, yr)):
            if lim is not None:
                backwards = any(_runs_backwards(_state._fitted_limits.get(_limits_key(t, axis)))
                                for t in targets)
                _send_fitted(targets, axis, lim[::-1] if backwards else lim)
    except Exception:
        pass


def _limits_key(ax, axis: str) -> tuple:
    """The key of ``ax`` in ``_fitted_limits``; a twin has the x axis of its host."""
    if axis == "x":
        ax = getattr(ax, "_twin_host", None) or ax
    return ax._figure_id, ax._index, axis


def _runs_backwards(limits) -> bool:
    """Whether fitted limits run downwards or to the left (:func:`_fit_image`)."""
    return limits is not None and limits[0] > limits[1]


def _send_fitted(targets, axis: str, lim) -> None:
    """Set limits that follow from the data, where the user has set none."""
    for t in targets:
        if (t._figure_id, t._index, axis) not in _state._manual_limits:
            (t.set_xlim if axis == "x" else t.set_ylim)(*lim)
            _state._fitted_limits[_limits_key(t, axis)] = tuple(lim)


def _follow_data(ax) -> None:
    """Hand the limits plot() fitted to the window, which fits them to the data
    from now on: for a series whose data changes (``Series._fitted_axes``).

    Limits the user set stay, and so does a view the user zoomed in the window.
    """
    key = (ax._figure_id, ax._index)
    for axis, attr in (("x", "_xlim"), ("y", "_ylim")):
        _, members = _shared_bounds(key, axis)
        for t in members or (ax,):
            if axis == "x":
                t = t._twin_host or t
            if _runs_backwards(_state._fitted_limits.get(_limits_key(t, axis))):
                continue   # the window would turn the axis, and the image with it
            fitted = _state._fitted_limits.pop((t._figure_id, t._index, axis), None)
            if fitted is not None and fitted == getattr(t, attr):
                t.set(**{axis + "_limits": None})


def _share_axes(fig, axes_list, cols: int, sharex=False, sharey=False) -> None:
    """Link the limits of a subplot grid like matplotlib's ``subplots(sharex=...)``.

    ``axes_list`` is the grid in row-major order.  Modes: True/"all", "row",
    "col", False/"none".  The windows link the axes too (pan / zoom one, all
    follow) and hide the inner tick labels.
    """
    from ._figure import share_mode

    modes = (("x", share_mode(sharex)), ("y", share_mode(sharey)))
    fig.set_layout(sharex=sharex, sharey=sharey)
    cols = max(1, int(cols))
    for axis, mode in modes:
        for i, ax in enumerate(axes_list):
            ax_key = (ax._figure_id, ax._index)
            groups = _state._share_groups.setdefault(ax_key, {})
            old = groups.pop(axis, None)
            if old is not None and ax in _state._share_members.get(old, []):
                _state._share_members[old].remove(ax)
            if mode == 0:
                continue
            r, c = divmod(i, cols)
            part = 0 if mode == 1 else (r if mode == 2 else c)
            gk = (id(fig), axis, mode, part)
            groups[axis] = gk
            _state._share_members.setdefault(gk, []).append(ax)
    for ax in axes_list:
        _apply_fit(ax)


def suptitle(text: str):
    """Set the title of the current figure, centred above all its subplots."""
    _state._ensure_figure().suptitle(text)


def tight_layout():
    """Size the subplot spacing from the labels (constrained layout, on by default)."""
    _state._ensure_figure().tight_layout()


def _finite_bounds(values: Any):
    """(min, max, smallest positive or None) of the finite values, or None.

    NaN and +/-inf are skipped; any finite magnitude counts (hline/vline do not
    feed their +/-1e12 spans into the fit).  Uses NumPy (vectorised) when installed.
    """
    try:
        import numpy as np
    except ImportError:
        np = None
    if np is not None:
        arr = np.asarray(values, dtype=np.float64).ravel()
        arr = arr[np.isfinite(arr)]
        if arr.size == 0:
            return None
        pos = arr[arr > 0]
        return float(arr.min()), float(arr.max()), (float(pos.min()) if pos.size else None)
    finite = [float(v) for v in values if math.isfinite(v)]
    if not finite:
        return None
    pos = [v for v in finite if v > 0]
    return min(finite), max(finite), (min(pos) if pos else None)


def _auto_fit_axes(ax, x: Any, y: Any,
                   sticky_x: Optional[List[float]] = None,
                   sticky_y: Optional[List[float]] = None) -> None:
    """Set axis limits to fit ALL series data with 5% padding, ignoring NaN values.

    Accumulates bounds across multiple plot() calls on the same axes so that
    earlier series are not pushed out of frame by later ones.  Log-scaled
    axes fit the positive data only.  ``sticky_x`` / ``sticky_y`` are sticky
    edges (bar baselines, which are part of the data): padding never grows the
    limits past one that is also the edge of all the data.
    """
    ax_key = (ax._figure_id, ax._index)
    if sticky_x or sticky_y:
        st = _state._axes_sticky.setdefault(ax_key, [None, None, None, None])
        for vals, i in ((sticky_x, 0), (sticky_y, 2)):
            vals = [float(v) for v in (vals or []) if math.isfinite(v)]
            if vals:
                st[i] = min(vals) if st[i] is None else min(st[i], min(vals))
                st[i + 1] = max(vals) if st[i + 1] is None else max(st[i + 1], max(vals))
    bx = _finite_bounds(x)
    by = _finite_bounds(y)
    if bx is None or by is None:
        return
    if max(abs(v) for v in bx[:2] + by[:2]) > 3.4e38:
        import warnings

        warnings.warn("values beyond 3.4e38 are too large to draw", stacklevel=3)
    new = [bx[0], bx[1], by[0], by[1], bx[2], by[2]]

    # Accumulate with existing bounds for this axes
    prev = _state._axes_bounds.get(ax_key)
    if prev is not None:
        def _min_opt(a, b):
            return b if a is None else (a if b is None else min(a, b))

        new = [min(prev[0], new[0]), max(prev[1], new[1]), min(prev[2], new[2]),
               max(prev[3], new[3]), _min_opt(prev[4], new[4]), _min_opt(prev[5], new[5])]
    _state._axes_bounds[ax_key] = new
    _apply_fit(ax)


def _auto_fit_axes3d(ax, x: List[float], y: List[float], z: List[float]) -> None:
    """Fit the 3D limits to what the axes shows and this data, with 5% padding,
    ignoring NaN values.  Limits set by hand stay."""
    key = (ax._figure_id, ax._index)
    bounds = _state._axes_bounds.setdefault(key, [None] * 6)
    for i, (name, values) in enumerate((("x", x), ("y", y), ("z", z))):
        b = _finite_bounds(values)
        if b is None:
            continue
        lo, hi = b[0], b[1]
        if bounds[2 * i] is not None:
            lo, hi = min(lo, bounds[2 * i]), max(hi, bounds[2 * i + 1])
        bounds[2 * i:2 * i + 2] = lo, hi
        if key + (name,) in _state._manual_limits:
            continue
        pad = (hi - lo) * 0.05 if hi != lo else 0.5
        try:
            getattr(ax, f"set_{name}lim")(lo - pad, hi + pad)
        except Exception:
            pass


# ─── 3D Plotting ─────────────────────────────────────────────────────────────

def _xyz_lists(x: ArrayLike, y: ArrayLike, z: ArrayLike):
    lists = _to_list(x), _to_list(y), _to_list(z)
    _validate_1d_lengths(*zip("xyz", lists))
    return lists


def _flat(data: Any) -> Any:
    """The values of a 2-D grid row after row, also of nested lists."""
    if isinstance(data, (list, tuple)) and data and isinstance(data[0], (list, tuple)):
        return [v for row in data for v in row]
    return data


def _shape_2d(data: Any) -> Optional[Tuple[int, int]]:
    """(rows, columns) of a 2-D array or of nested lists, else None."""
    shape = getattr(data, "shape", None)
    if shape is None and _flat(data) is not data:
        shape = len(data), len(data[0])
    return tuple(shape) if shape is not None and len(shape) == 2 else None


def _surface_lists(x: ArrayLike, y: ArrayLike, z: ArrayLike):
    """x, y and z of every point of a surface, from meshgrids or from the x of
    each column and the y of each row."""
    xv, yv, zv = _to_list(_flat(x)), _to_list(_flat(y)), _to_list(_flat(z))
    if len(xv) != len(zv) or len(yv) != len(zv):
        if len(xv) * len(yv) != len(zv):
            raise ValueError(
                "surf(x, y, z): z needs one value for each x and y of a meshgrid, or "
                "len(y) rows of len(x) values; got "
                f"{len(xv)} x, {len(yv)} y and {len(zv)} z values")
        cols, rows = xv, yv
        xv = cols * len(rows)
        yv = [v for v in rows for _ in cols]
    return xv, yv, zv


def plot3(
    x: ArrayLike,
    y: ArrayLike,
    z: ArrayLike,
    color: Union[str, Tuple, List, None] = None,
    width: Optional[float] = None,
    label: str = "",
    depthshade: Optional[bool] = None,
):
    """3D line plot — rendered with GPU-accelerated Axes3D.

    ``depthshade=True`` fades the far parts of the line towards the background.

    Usage::

        sp.plot3(x, y, z)
        sp.plot3(x, y, z, color="red", label="helix", depthshade=True)
    """
    _check_color(color)
    xv, yv, zv = _xyz_lists(x, y, z)
    ax = _state._ensure_axes3d()
    series = ax._add_series_3d("line3d", xv, yv, zv, label=label)
    _apply_series_style(series, color=color, width=width)
    if depthshade is not None:
        series.set_depth_shade(depthshade)
    _auto_fit_axes3d(ax, xv, yv, zv)
    _state._show_if_pending()
    return series


def scatter3(
    x: ArrayLike,
    y: ArrayLike,
    z: ArrayLike,
    color: Union[str, Tuple, List, None] = None,
    size: Optional[float] = None,
    label: str = "",
    depthshade: Optional[bool] = None,
):
    """3D scatter plot — rendered with GPU-accelerated Axes3D.

    Points fade with depth by default (matplotlib's ``depthshade``);
    ``depthshade=False`` draws them all in full colour.

    Usage::

        sp.scatter3(x, y, z)
        sp.scatter3(x, y, z, color="blue", size=3, depthshade=False)
    """
    _check_color(color)
    xv, yv, zv = _xyz_lists(x, y, z)
    ax = _state._ensure_axes3d()
    series = ax._add_series_3d("scatter3d", xv, yv, zv, label=label)
    _apply_series_style(series, color=color, size=size)
    if depthshade is not None:
        series.set_depth_shade(depthshade)
    _auto_fit_axes3d(ax, xv, yv, zv)
    _state._show_if_pending()
    return series


def surf(
    x: ArrayLike,
    y: ArrayLike,
    z: ArrayLike,
    color: Union[str, Tuple, List, None] = None,
    label: str = "",
    edges: bool = False,
    contours: Union[bool, int] = False,
    cmap: Any = None,
    vmin: Optional[float] = None,
    vmax: Optional[float] = None,
):
    """Surface plot — rendered with GPU-accelerated Axes3D.

    ``edges=True`` draws the grid lines over the faces; ``contours=True`` (or
    a level count) projects contour lines onto the floor of the box, like
    MATLAB's ``surfc``.  ``cmap`` colours the faces by height through a
    colormap (a name such as "viridis" or "RdBu_r", or a list of colours);
    ``vmin`` / ``vmax`` fix the heights mapped onto its ends.

    ``x`` and ``y`` are the 2-D arrays of a meshgrid, their raveled values, or
    the x of each column and the y of each row.  2-D arrays of a curved grid
    (polar, rotated, parametric) give a mesh in one colour, without ``edges``,
    ``contours`` and ``cmap``.  Loose points are refused: see :func:`scatter3`.

    Usage::

        x = y = np.linspace(-3, 3, 50)
        X, Y = np.meshgrid(x, y)
        Z = np.sin(X) * np.cos(Y)
        sp.surf(X, Y, Z)
        sp.surf(x, y, Z)   # the same: Z[row][col] is at (x[col], y[row])
        sp.surf(X, Y, Z, edges=True, contours=12)
        sp.surf(X, Y, Z, cmap="plasma", vmin=-1, vmax=1)
    """
    _check_color(color)
    if (vmin is None) != (vmax is None):
        raise ValueError("give both vmin and vmax, or neither")
    xv, yv, zv = _surface_lists(x, y, z)
    shapes = [_shape_2d(v) for v in (x, y, z)]
    if None not in shapes and shapes[0] == shapes[1] != shapes[2]:
        raise ValueError(f"surf(x, y, z): x, y and z must have the same shape, got {shapes[0]}, "
                         f"{shapes[1]} and {shapes[2]}")
    label = label or "surface"
    cols, rows = _surface_grid(xv, yv)
    if shapes[0] and shapes[0] == shapes[1] and min(shapes[0]) > 1 \
            and len(cols) * len(rows) != len(zv):
        refused = [name for name, given in (("cmap", cmap is not None), ("edges", edges),
                                            ("contours", contours is not False
                                             and contours is not None)) if given]
        samples = _surface_mesh(xv, yv, zv, *shapes[0])
        if refused:
            import warnings

            warnings.warn(
                f"surf: {' and '.join(refused)} not drawn: a surface over a curved grid has "
                "one colour", UserWarning, stacklevel=2)
        ax = _state._ensure_axes3d()
        series = ax._add_mesh(samples, label)
        edges, contours, cmap, vmin = False, False, None, None
    else:
        _refuse_loose_points(cols, rows, len(zv))
        ax = _state._ensure_axes3d()
        series = ax._add_series_3d("surface", xv, yv, zv, label=label)
    with _removed_on_error(ax, series):
        _apply_color(series, color)
        if edges:
            series.set_show_edges(True)
        if contours is not False and contours is not None:
            series.set_contour_projection(True, 10 if contours is True else int(contours))
        if cmap is not None:
            series.set_colormap(cmap)
        if vmin is not None:
            series.set_colormap_range(vmin, vmax)
    _auto_fit_axes3d(ax, xv, yv, zv)
    _state._show_if_pending()
    return series


# ─── Axes Configuration ──────────────────────────────────────────────────────

def _current_axes_any():
    """Return the current axes (2D or 3D): the one of the last plot call."""
    if _state._current_axes3d is not None and (_state._current_axes is None or _state._drew_3d):
        return _state._current_axes3d
    return _state._ensure_axes()


def xticks(ticks=None, labels=None):
    """Fixed x ticks of the current axes at ``ticks`` with optional
    ``labels``; ``[]`` hides them and ``None`` restores automatic ticks."""
    _state._axes_to_set().set_xticks(ticks, labels)


def yticks(ticks=None, labels=None):
    """Fixed y ticks of the current axes; see :func:`xticks`."""
    _state._axes_to_set().set_yticks(ticks, labels)


def _fit_grid(ax, x0: float, x1: float, y0: float, y1: float) -> None:
    """Fit the axes to a grid's extent, tight (the extent edges are sticky)."""
    xs, ys = [min(x0, x1), max(x0, x1)], [min(y0, y1), max(y0, y1)]
    _auto_fit_axes(ax, xs, ys, sticky_x=xs, sticky_y=ys)


def _fit_image(ax, x0: float, x1: float, y0: float, y1: float) -> None:
    """Fit the axes to an image as matplotlib does: from its first edge to its
    last, so downwards when ``y0 > y1``, whatever else the axes hold."""
    _fit_grid(ax, x0, x1, y0, y1)
    key = (ax._figure_id, ax._index)
    scales = _state._axes_scales.get(key, ("linear", "linear"))
    for axis, scale, lim in (("x", scales[0], (x0, x1)), ("y", scales[1], (y0, y1))):
        if x0 != x1 and y0 != y1 and (scale != "log" or min(lim) > 0):
            _send_fitted(_shared_bounds(key, axis)[1] or (ax,), axis, lim)


def imshow(values: Any, cmap: Any = None, vmin: Optional[float] = None,
           vmax: Optional[float] = None, extent: Optional[Sequence[float]] = None,
           origin: str = "upper", interpolation: str = "nearest", label: str = "",
           alpha: Optional[float] = None):
    """Show a 2D grid as an image (``values[row][col]``, row 0 at the top).

    Scalar grids are coloured through ``cmap`` (default "viridis"; ``vmin`` /
    ``vmax`` fix its ends); ``(rows, cols, 3|4)`` arrays are drawn as RGB(A).
    ``extent=(x0, x1, y0, y1)`` places the outer cell edges.  The axes fit the
    image tightly; :func:`colorbar` adds its colour scale.

    The y axis points up, so row 0 is at ``y = rows - 1`` and row ``i`` at
    ``y = rows - 1 - i``: use that for points and texts on the image.  With
    ``origin="lower"`` row ``i`` is at ``y = i``, row 0 at the bottom.
    (``spectra.pyplot.imshow`` turns the y axis instead, like matplotlib.)

    Usage::

        sp.imshow(np.random.rand(32, 48), cmap="magma")
        sp.colorbar()
    """
    ax = _state._ensure_axes()
    series = ax.imshow(values, cmap=cmap, vmin=vmin, vmax=vmax, extent=extent, origin=origin,
                       interpolation=interpolation, label=label, alpha=alpha)
    rows, cols, _, _ = series._grid
    x0, x1, y0, y1 = extent if extent is not None else (-0.5, cols - 0.5, -0.5, rows - 0.5)
    _fit_grid(ax, _coord(x0), _coord(x1), _coord(y0), _coord(y1))
    _state._show_if_pending()
    return series


def heatmap(values: Any, col_names: Optional[Sequence[str]] = None,
            row_names: Optional[Sequence[str]] = None, decimals: int = 2, cmap: Any = None,
            vmin: Optional[float] = None, vmax: Optional[float] = None, label: str = ""):
    """Heatmap: :func:`imshow` with each cell's value printed in it.

    ``col_names`` / ``row_names`` label the columns / rows (row 0 at the top).

    Usage::

        sp.heatmap([[1, 2], [3, 4]], col_names=["a", "b"], row_names=["x", "y"])
    """
    ax = _state._ensure_axes()
    series = ax.heatmap(values, col_names=col_names, row_names=row_names, decimals=decimals,
                        cmap=cmap, vmin=vmin, vmax=vmax, label=label)
    rows, cols, _, _ = series._grid
    _fit_grid(ax, -0.5, cols - 0.5, -0.5, rows - 0.5)
    _state._show_if_pending()
    return series


def _contour_extent(x: Any, y: Any, values: Any):
    from ._axes import _node_coords

    rows, cols, _, _ = _grid_shape(values)
    xs, ys = _node_coords(x, y, cols, rows)
    if xs is None:
        return 0.0, float(cols - 1), 0.0, float(rows - 1)
    fx = [v for v in xs if math.isfinite(v)] or [0.0]
    fy = [v for v in ys if math.isfinite(v)] or [0.0]
    return min(fx), max(fx), min(fy), max(fy)


def contour(*args: Any, levels: Any = 8, cmap: Any = None, vmin: Optional[float] = None,
            vmax: Optional[float] = None, color: Union[str, Tuple, List, None] = None,
            linewidth: float = 1.5, label: str = ""):
    """Contour lines: ``contour(Z)`` or ``contour(X, Y, Z)``.

    ``Z[row][col]`` is the value at ``(X[col], Y[row])`` (row 0 at the
    bottom; ``X`` / ``Y`` 1D or meshgrids).  ``levels`` is about that many nice
    levels or the level values.  Lines are coloured per level through
    ``cmap`` unless ``color`` draws them all in one colour.

    Usage::

        X, Y = np.meshgrid(x, y)
        sp.contour(X, Y, np.sin(X) * np.cos(Y), levels=10)
    """
    _check_color(color)
    x, y, z = _contour_args("contour", args)
    ax = _state._ensure_axes()
    series = ax.contour(z, x, y, levels=levels, cmap=cmap, vmin=vmin, vmax=vmax,
                        linewidth=linewidth, label=label)
    _apply_color(series, color)
    _fit_grid(ax, *_contour_extent(x, y, z))
    _state._show_if_pending()
    return series


def contourf(*args: Any, levels: Any = 8, cmap: Any = None, vmin: Optional[float] = None,
             vmax: Optional[float] = None, label: str = ""):
    """Filled contours: ``contourf(Z)`` or ``contourf(X, Y, Z)`` (layout as
    :func:`contour`), colour bands between about ``levels`` nice levels or
    between the given level values."""
    x, y, z = _contour_args("contourf", args)
    ax = _state._ensure_axes()
    series = ax.contourf(z, x, y, levels=levels, cmap=cmap, vmin=vmin, vmax=vmax, label=label)
    _fit_grid(ax, *_contour_extent(x, y, z))
    _state._show_if_pending()
    return series


def _contour_args(name: str, args: Tuple[Any, ...]):
    if len(args) == 1:
        return None, None, args[0]
    if len(args) == 3:
        return args[0], args[1], args[2]
    raise TypeError(f"{name}() takes Z or X, Y, Z ({len(args)} positional arguments given)")


def _grid_shape(values: Any):
    from ._axes import _grid

    return _grid(values, allow_rgb=True)


def colorbar(visible: bool = True, label: Optional[str] = None):
    """Show (or hide) a colorbar for the current axes' colormapped series,
    e.g. after ``scatter(x, y, c=z)`` or ``surf(..., cmap=...)``.
    ``label`` is the text along the bar: ``sp.colorbar(label="Temperature (K)")``."""
    if label is None:
        _current_axes_any().colorbar(visible)
    else:
        _current_axes_any().colorbar(visible, label=str(label))


def title(text: str, bold: Optional[bool] = None):
    """Set the title of the current axes; ``bold=True`` sets it in bold."""
    _current_axes_any().set_title(text, **({} if bold is None else {"bold": bool(bold)}))


def xlabel(text: str):
    """Set the x-axis label."""
    _current_axes_any().set_xlabel(text)


def ylabel(text: str):
    """Set the y-axis label."""
    _current_axes_any().set_ylabel(text)


def xlim(xmin: float, xmax: Optional[float] = None):
    """Set x-axis limits: ``xlim(0, 5)`` or ``xlim((0, 5))``.  They stay until :func:`clear` (later plot calls on
    this axes no longer refit the x axis to the data)."""
    ax = _current_axes_any()
    ax.set_xlim(xmin, xmax)
    _mark_manual_limits(ax, "x")


def ylim(ymin: float, ymax: Optional[float] = None):
    """Set y-axis limits: ``ylim(0, 5)`` or ``ylim((0, 5))``.  They stay until :func:`clear` (later plot calls on
    this axes no longer refit the y axis to the data)."""
    ax = _current_axes_any()
    ax.set_ylim(ymin, ymax)
    _mark_manual_limits(ax, "y")


def _mark_manual_limits(ax, axis: str) -> None:
    host = getattr(ax, "_twin_host", None)
    if axis == "x" and host is not None:
        ax = host   # a twin's x axis is its host's
    key = (getattr(ax, "_figure_id", 0), getattr(ax, "_index", 0))
    _state._manual_limits.add(key + (axis,))


def _auto_limits(ax, axis: str = "both") -> None:
    """Let plot calls fit the limits of ``ax`` to the data again."""
    key = (getattr(ax, "_figure_id", 0), getattr(ax, "_index", 0))
    for a in ("x", "y", "z"):
        if axis in (a, "both"):
            _state._manual_limits.discard(key + (a,))


def grid(visible: bool = True):
    """Toggle grid visibility."""
    _current_axes_any().grid(visible)


def xscale(scale: str):
    """Set the x axis scale of the current axes: "linear", "log", "log2" or "sqrt"."""
    _set_scale(0, scale)


def yscale(scale: str):
    """Set the y axis scale of the current axes: "linear", "log", "log2" or "sqrt"."""
    _set_scale(1, scale)


def _set_scale(which: int, scale: str) -> None:
    from ._axes import scale_to_wire

    scale_to_wire(scale)  # validate before touching the backend
    ax = _state._axes_to_set()
    (ax.set_xscale if which == 0 else ax.set_yscale)(scale)
    key = (getattr(ax, "_figure_id", 0), getattr(ax, "_index", 0))
    scales = list(_state._axes_scales.get(key, ("linear", "linear")))
    scales[which] = str(scale).lower()
    _state._axes_scales[key] = tuple(scales)
    _apply_fit(ax)  # e.g. log axes must not start at 0


def semilogx(*args, **kwargs):
    """``plot()`` with a log10 x axis."""
    series = plot(*args, **kwargs)
    xscale("log")
    return series


def semilogy(*args, **kwargs):
    """``plot()`` with a log10 y axis."""
    series = plot(*args, **kwargs)
    yscale("log")
    return series


def loglog(*args, **kwargs):
    """``plot()`` with log10 x and y axes."""
    series = plot(*args, **kwargs)
    xscale("log")
    yscale("log")
    return series


def savefig(path, width: int = 0, height: int = 0, format: Optional[str] = None,
            theme: Optional[str] = None, dpi=None, transparent: bool = False,
            vectors_only: bool = False, embed_font: bool = False):
    """Save the current figure to a PNG, SVG, PDF or HTML file; returns the absolute path.

    The backend renders it offscreen (works before or without a window).
    ``width`` / ``height`` set the PNG size in pixels (0 = figure size); the
    format follows the extension unless ``format`` is given.  Files use the
    light theme unless ``theme`` is given ("dark", ...; "" = the theme saved
    in the Spectra settings) or a plot style was applied to the figure.
    ``transparent`` leaves the background out; ``vectors_only`` writes also a
    very large series into an SVG or PDF as shapes, not as a picture.
    ``embed_font`` puts the letters it uses into an SVG, so that the text looks
    the same where the Inter font is not installed.

    Usage::

        sp.plot(x, y)
        sp.savefig("plot.png")
        sp.savefig("plot.svg")
        sp.savefig("big.png", width=3000, height=1800)

    A script that saves several figures and never calls :func:`show` opens windows for
    the first two at most, and they close when it ends.
    """
    fig = _state._current_fig
    if fig is None:
        raise RuntimeError("no figure to save: plot something first")
    _state._flush_pending_knobs()
    written = fig.savefig(path, width=width, height=height, format=format, theme=theme, dpi=dpi,
                          transparent=transparent, vectors_only=vectors_only,
                          embed_font=embed_font)
    if getattr(fig, "_opened_by_plot", False) and fig.id not in _state._saved \
            and not hasattr(sys, "ps1"):
        _state._saved.add(fig.id)
        if len(_state._saved) == 2:
            import warnings

            warnings.warn(
                "this script saves its figures: new ones open no window until sp.show(), and "
                "the windows of the saved ones close when it ends. To open none at all, call "
                "sp.use_inline() first or set SPECTRA_DISPLAY=inline.",
                UserWarning, stacklevel=2)
    return written


def legend(visible: bool = True):
    """Show the legends of the current figure, or hide them with ``legend(False)``.

    They are shown from the start: every series with a ``label`` has an entry."""
    _current_axes_any().legend(visible)


def text(
    x: float,
    y: float,
    s: str,
    color: Union[str, Tuple, List, None] = None,
    fontsize: float = 0.0,
    ha: str = "left",
    va: str = "bottom",
    bbox=None,
    halo=None,
    rotation: float = 0.0,
    clip: bool = True,
    bold: bool = False,
):
    """Place text at data coordinates (x, y) on the current 2D axes.

    ``bbox=True`` draws a background box (theme colours) so the text stays
    readable over data; a dict sets ``pad`` (pixels), ``facecolor``,
    ``edgecolor`` and ``linewidth``.  ``halo=True`` (or a colour) outlines the
    glyphs instead.  ``rotation`` is in degrees, counter-clockwise.  What lies
    outside the plot area is cut off, unless ``clip=False``.  ``bold=True`` sets
    the text in bold.

    Usage::

        sp.text(2.0, 0.5, "peak", color="red", fontsize=16)
        sp.text(2.0, 0.5, "peak", bbox=True, rotation=30)
        sp.text(0.0, 1.08, "a subtitle above the plot", clip=False)
        sp.text(2.0, 0.5, "42%", bold=True)
    """
    ax = _state._axes_to_set()
    ann = ax.text(x, y, s, color=_parse_color(color), fontsize=fontsize, ha=ha, va=va,
                  bbox=bbox, halo=halo, rotation=rotation, clip=clip, bold=bold)
    _state._show_if_pending()
    return ann


def annotate(
    s: str,
    xy: Tuple[float, float],
    xytext: Optional[Tuple[float, float]] = None,
    color: Union[str, Tuple, List, None] = None,
    fontsize: float = 0.0,
    bbox=None,
    halo=None,
    rotation: float = 0.0,
    clip: bool = True,
    bold: bool = False,
):
    """Label the point ``xy``; with ``xytext`` the text sits there with an arrow to ``xy``.

    ``bbox``, ``halo``, ``rotation``, ``clip`` and ``bold`` are as in :func:`text`.

    Usage::

        sp.annotate("local max", xy=(3.1, 0.9), xytext=(4.0, 1.2), bbox=True)
    """
    ax = _state._axes_to_set()
    ann = ax.annotate(s, xy, xytext, color=_parse_color(color), fontsize=fontsize, bbox=bbox,
                      halo=halo, rotation=rotation, clip=clip, bold=bold)
    _state._show_if_pending()
    return ann


# ─── Live Streaming / Animation ──────────────────────────────────────────────

class _LiveLine:
    """The line that :func:`live` appends returned values to, made with the first."""

    MAX_POINTS = 1_000_000   # what is left to scroll back to

    def __init__(self, ax, label: str, window: Optional[float], fps: float):
        self._ax, self._label, self._window = ax, label, window
        self._tail = max(2, int(fps * (window or 0)))
        self._series = None
        self._newest = -math.inf
        self._is_time = window is not None   # while x runs forward
        self._other_x = -math.inf   # of the data that was there before

    def _start(self) -> None:
        ax, key = self._ax, (self._ax._figure_id, self._ax._index)
        self._series = ax.line([], [], label=self._label)
        self._series.set_max_points(self.MAX_POINTS)
        # The view follows the data in the window, where the user can pause it:
        # limits set from here would take back every zoom and pan.
        view: dict = {}
        if key + ("y",) not in _state._manual_limits:
            view["y_limits"] = None
        if _limits_key(ax, "x") in _state._manual_limits:
            self._is_time = False
        else:
            view["live_window"] = self._window or 0.0
            view["x_limits"] = None
        if view:
            ax.set(**view)
        self._other_x = (_state._axes_bounds.get(key) or (0.0, -math.inf))[1]

    def append(self, x: List[float], y: List[float]) -> None:
        if self._series is None:
            self._start()
        self._series.append(x, y)
        if not x or not self._is_time:
            return
        if any(b < a for a, b in zip([self._newest] + x, x)):
            # No time, but a curve in the plane: all of its newest part.
            self._is_time = False
            self._series.set_max_points(self._tail)
            self._ax.set(live_window=0.0, x_limits=None)
            return
        self._newest = x[-1]
        if self._newest < self._other_x:
            self._ax.set(live_window_edge=self._newest)
        elif self._other_x > -math.inf:
            self._ax.set(live_window_edge=None)
            self._other_x = -math.inf


def _check_window(name: str, window: Optional[float]) -> None:
    if window is not None and not (window > 0 and math.isfinite(window)):
        raise ValueError(f"{name}(): window must be greater than 0 seconds or None, got {window!r}")


def _frame_step(callback: Callable, ax, is_3d: bool, line: _LiveLine) -> Callable:
    """A function (t, dt) that calls @p callback and appends what it returns to @p line."""
    from ._record import frame_callback

    call = frame_callback(callback)

    def is_real(val) -> bool:
        return isinstance(val, numbers.Real) and not isinstance(val, bool)

    def step(t: float, dt: float) -> None:
        result = call(t, dt, ax)
        if result is None or not (is_real(result) or isinstance(result, (tuple, list))):
            return
        if is_3d:
            raise TypeError(
                "returned values are appended to a 2D line; on a 3D plot update "
                "the series in the callback (series.set_data_xyz) and return None")
        if is_real(result):   # it belongs to the time t
            line.append([t], [float(result)])
        elif len(result) == 2:
            xv, yv = result
            if is_real(xv) and is_real(yv):
                line.append([float(xv)], [float(yv)])
            else:
                line.append(_to_list(xv), _to_list(yv))

    return step


def live(
    callback: Callable,
    fps: float = 30.0,
    duration: float = 0.0,
    title: str = "",
    label: str = "",
    window: Optional[float] = 10.0,
):
    """Start a live-updating plot. The callback runs on a background thread.

    The callback signature can be:
        callback(t)           — receives elapsed time
        callback(t, dt)       — receives time and delta
        callback(t, dt, ax)   — receives time, delta, and the axes

    Usage::

        # Return a number: it is appended to a line at time t
        sp.live(lambda t: math.sin(t), fps=30, title="Sine wave", label="sin(t)")

        # Return (x, y) to append a point (or arrays of points)
        sp.live(lambda t: (t, math.sin(t)))

        # Or update series yourself
        line = sp.plot([0.0], [0.0])
        sp.live(lambda t: line.set_data(xs, [math.sin(x + t) for x in xs]))

        sp.show()   # keep the script (and so the updates) running

    ``title`` is the axes title and ``label`` the legend entry of the line that
    the returned values are appended to.  The view shows the newest ``window``
    seconds of that line and follows it until you zoom or pan in the window; its
    Following button takes it back.  ``window=None`` shows all of it.  Limits
    set with :func:`xlim` / :func:`ylim` stay.  ``duration`` (seconds, 0 =
    endless) ends the updates.  If the callback raises, the error is printed once and
    this live plot stops.  Returns a ``threading.Event``; ``set()`` it (or call
    :func:`stop_live`) to stop.
    """
    from . import _inline

    if not (fps > 0 and math.isfinite(fps)):
        raise ValueError(f"live(): fps must be greater than 0, got {fps!r}")
    _check_window("live", window)
    if _inline.is_inline():
        import warnings

        warnings.warn(
            "sp.live() streams into a window, but figures are shown as inline images in "
            "Jupyter; call sp.use_window() first (or use spectra.notebook for an "
            "interactive canvas)",
            UserWarning,
            stacklevel=2,
        )
    fig_obj = _state._ensure_figure()
    ax = _current_axes_any()   # a 3D plot keeps its axes: no empty 2D one on top
    is_3d = ax is _state._current_axes3d
    if title:
        ax.set_title(str(title))
    _state._show_figure(fig_obj, explicit=True)

    # Notify the backend that this figure is live-streaming at the
    # requested FPS so the render loop runs continuously.
    from . import _protocol as P
    from . import _codec as codec

    session = _state._ensure_session()
    try:
        payload = codec.encode_req_anim_start(fig_obj._id, fps=fps, duration=duration)
        session._request(P.REQ_ANIM_START, payload)
    except Exception:
        pass  # Best-effort; Python-side pacing still works as fallback

    step = _frame_step(callback, ax, is_3d, _LiveLine(ax, label, window, fps))

    stop_event = threading.Event()
    _state._live_stop_events.append(stop_event)

    def _loop():
        from ._animation import FramePacer
        from ._log import log

        pacer = FramePacer(fps=fps)
        start = time.perf_counter()
        t = 0.0
        dt = 1.0 / fps

        log.info("live thread running (count=%d, fps=%.0f)",
                 session._live_thread_count, fps)

        try:
            while not stop_event.is_set():
                if _state._shutting_down:
                    log.debug("live thread: shutting down")
                    break
                if not fig_obj._visible:
                    log.debug("live thread: figure no longer visible")
                    break

                if duration > 0 and t >= duration:
                    log.debug("live thread: duration reached")
                    break

                try:
                    step(t, dt)
                except Exception:
                    # Report once and stop: a broken callback would otherwise
                    # fail again on every frame.
                    import sys
                    import traceback

                    if not _state._shutting_down:
                        print("spectra.live: the callback raised an exception; "
                              "this live plot has stopped updating:", file=sys.stderr)
                        traceback.print_exc()
                    stop_event.set()
                    break

                pacer.pace(session)
                now = time.perf_counter() - start
                t, dt = now, now - t
        finally:
            # Else the figure's window goes on redrawing at the frame rate, also
            # one that shows it again later.
            if not _state._shutting_down:
                try:
                    session._request(P.REQ_ANIM_STOP, codec.encode_req_anim_stop(fig_obj._id))
                except Exception:
                    pass   # the figure or the session is closed
            session._live_thread_count -= 1
            log.info("live thread stopped (count=%d)", session._live_thread_count)

    # Increment before starting thread so show() sees it immediately
    session = _state._ensure_session()
    session._live_thread_count += 1

    thread = threading.Thread(target=_loop, daemon=True, name="spectra-live")
    thread.start()
    _state._live_threads.append(thread)
    return stop_event


def record(
    path,
    callback: Callable,
    duration: float = 5.0,
    fps: float = 30.0,
    width: int = 0,
    height: int = 0,
    theme: Optional[str] = None,
    title: str = "",
    label: str = "",
    window: Optional[float] = 10.0,
) -> str:
    """Save a video of the current figure while ``callback`` changes it; returns the absolute path.

    The callback is that of :func:`live`: ``callback(t)``, ``callback(t, dt)`` or
    ``callback(t, dt, ax)``, which updates series itself or returns a number, or
    ``(x, y)``, to append to a line (``title``, ``label`` and ``window`` are for
    that line).  Here ``t`` is the time in the video, 0, 1/fps, 2/fps, ...: no
    frame is lost, however long it takes to draw.

    The ending of ``path`` picks the format: .mp4, .mov, .mkv, .webm or .gif.
    ``width`` / ``height`` and ``theme`` are as in :func:`savefig`: files are
    light unless you pass ``theme="dark"``.

    Usage::

        line = sp.plot(x, np.sin(x))
        sp.record("wave.mp4", lambda t: line.set_data(x, np.sin(x + t)), duration=10)

        # A camera that goes once around a 3D plot
        sp.surf(x, y, z)
        sp.record("turn.gif", lambda t, dt, ax: ax.set(camera_azimuth=72 * t), duration=5)

    Frames are drawn offscreen.  A plot call before it opens a window as usual;
    ``sp.use_inline()`` first, or ``SPECTRA_DISPLAY=inline``, opens none.

    Needs the ffmpeg program on the ``PATH``, or the one that
    ``pip install "spectra-plot[video]"`` brings.  An error in the callback ends
    the recording and is raised; the file is written only when the video is complete.
    """
    from . import _record

    _check_window("record", window)
    _record.check_arguments(path, duration, fps, width, height)
    fig = _state._ensure_figure()
    ax = _current_axes_any()
    is_3d = ax is _state._current_axes3d
    if title:
        ax.set_title(str(title))
    _state._flush_pending_knobs()
    step = _frame_step(callback, ax, is_3d, _LiveLine(ax, label, window, fps))
    return _record.record(fig, path, step, duration, fps, int(width), int(height), theme)


def stop_live():
    """Stop all live streaming threads."""
    for evt in _state._live_stop_events:
        evt.set()


# ─── Convenience: append to existing series ──────────────────────────────────

def append(series, x_or_y, y=None):
    """Append data to an existing series.

    Usage::

        line = sp.plot([], [])
        sp.append(line, [1.0], [2.0])    # append x, y
        sp.append(line, 2.0)             # append single y (x auto-incremented)
    """
    is_real = lambda v: isinstance(v, (numbers.Real, datetime.date)) and not isinstance(v, bool)
    if y is None:
        # Single value mode — auto-increment x per series
        next_x = float(getattr(series, "_easy_auto_x", 0.0))
        if is_real(x_or_y):
            series.append([next_x], [_coord(x_or_y)])
            try:
                setattr(series, "_easy_auto_x", next_x + 1.0)
            except Exception:
                pass
        else:
            yv = _to_list(x_or_y)
            xv = [next_x + float(i) for i in range(len(yv))]
            series.append(xv, yv)
            try:
                setattr(series, "_easy_auto_x", next_x + float(len(yv)))
            except Exception:
                pass
    else:
        if is_real(x_or_y) and is_real(y):
            xf = _coord(x_or_y)
            series.append([xf], [_coord(y)])
            try:
                setattr(series, "_easy_auto_x", xf + 1.0)
            except Exception:
                pass
        else:
            xv = _to_list(x_or_y)
            yv = _to_list(y)
            series.append(xv, yv)
            if xv:
                try:
                    setattr(series, "_easy_auto_x", float(xv[-1]) + 1.0)
                except Exception:
                    pass


# ─── Show / Close ────────────────────────────────────────────────────────────

def show(block: bool = True):
    """Open every figure that has no window yet and block until all windows are closed.

    ``show(block=False)`` opens the windows and returns at once.

    Optional for the easy API (``sp.plot`` opens its window on the first plot
    call).  Windows are drawn by separate Spectra processes, so without
    ``show()`` they stay open after your script (and the Python process)
    exits, until you close them. What stops with the Python process is
    everything Python drives: :func:`live` callbacks, streaming appends and
    other updates. Call ``show()`` at the end of a script that keeps the plot
    changing, or that should wait for the user before it continues.

    In inline mode (Jupyter, :func:`use_inline`, ``SPECTRA_DISPLAY=inline``)
    it displays the pending figures as images under the cell and returns
    immediately; outside Jupyter it does nothing (headless mode).

    Raises ``RuntimeError`` when no window can open: no X11/Wayland display, or
    a session that draws in this process (``SPECTRA_TRANSPORT=local``).
    """
    from . import _inline

    if _inline.is_inline():
        _state._show_if_pending()
        _inline.flush()
        return
    # Open every figure that is still waiting for its window.
    _state._show_all_pending()
    if block and _state._session is not None:
        _state._session.show()


def close():
    """Close the current figure's window.

    The figure is removed from the backend model. If there are other
    figures open, the most recent one becomes current.

    Usage::

        sp.plot(x, y1)
        sp.figure()
        sp.plot(x, y2)
        sp.close()       # closes the second window, first stays open
    """
    fig = _state._current_fig
    if fig is None:
        return
    from . import _inline

    _inline.forget(fig)
    _destroy_figure(fig)
    # Remove from tracking
    if fig in _state._figures:
        _state._figures.remove(fig)
    for ids in (_state._pending_show, _state._deferred, _state._detached):
        ids.discard(id(fig))   # the next figure may get this id
    # Switch current to the most recent remaining figure, or None
    if _state._figures:
        _state._current_fig = _state._figures[-1]
    else:
        _state._current_fig = None
    _state._current_axes = None
    _state._current_axes3d = None
    _state._current_axes_key = (1, 1, 1)


def close_all():
    """Close all windows and clean up the session.

    Stops live threads, closes every figure, and disconnects from the
    backend. After this call you can still create new plots — the
    session will be lazily re-created.

    Usage::

        sp.plot(x, y1)
        sp.figure()
        sp.plot(x, y2)
        sp.close_all()   # everything gone
    """
    # Destroy the figures first: their windows close.  (A plain disconnect, as
    # at interpreter exit, leaves the windows open.)
    for fig in list(_state._figures):
        _destroy_figure(fig)
    _state.shutdown()


def _destroy_figure(fig) -> None:
    """Close ``fig``'s window (if any) and remove the figure from the backend."""
    try:
        if fig._visible:
            fig.close_window()
        fig.close()
    except Exception:
        pass


def clear():
    """Clear the current axes (remove all series).

    The axes forgets the data extent it fitted its limits to, so the next
    plot fits its own data only.
    """
    ax = _current_axes_any()
    ax.clear()
    _forget_axes_extent(ax)


def _forget_axes_extent(ax) -> None:
    ax_key = (ax._figure_id, ax._index)
    for d in (_state._axes_bounds, _state._axes_sticky, _state._axes_bars):
        d.pop(ax_key, None)
    for axis in ("x", "y"):
        _state._fitted_limits.pop(ax_key + (axis,), None)
    _auto_limits(ax)


# ─── Multi-plot helpers ──────────────────────────────────────────────────────

def plotn(*ys, labels: Optional[List[str]] = None):
    """Plot multiple y-arrays on the same axes.

    Usage::

        sp.plotn(y1, y2, y3)
        sp.plotn(y1, y2, labels=["sin", "cos"])
    """
    series_list = []
    for i, y_data in enumerate(ys):
        lbl = labels[i] if labels and i < len(labels) else ""
        s = plot(y_data, label=lbl)
        series_list.append(s)
    return series_list


def subplots(rows: int, cols: int, sharex=False, sharey=False):
    """Create a grid of subplots and return axes list.

    ``sharex`` / ``sharey`` link the axis limits like matplotlib: True/"all",
    "row", "col" or False.

    Usage::

        axes = sp.subplots(2, 2, sharex="col")
        # axes[0], axes[1], axes[2], axes[3]
    """
    if rows < 1 or cols < 1:
        raise ValueError(f"subplots: a grid of {rows} x {cols} has no cells")
    fig = _state._ensure_figure()
    axes_list = []
    for i in range(1, rows * cols + 1):
        ax = fig.subplot(rows, cols, i)
        axes_list.append(ax)
    if sharex or sharey:
        _share_axes(fig, axes_list, cols, sharex, sharey)
    _state._current_axes = axes_list[0] if axes_list else None
    _state._current_axes3d = None
    _state._current_axes_key = (rows, cols, 1)
    return axes_list


# ─── Internal Helpers ─────────────────────────────────────────────────────────

def _parse_xy_args(args, as_array: bool = False) -> Tuple[Any, Any]:
    """Parse positional args into (x, y) lists.

    Supports:
        (y,)        → x = [0, 1, 2, ...], y = y
        (x, y)      → x, y as given

    With ``as_array`` the values come back as float64 NumPy arrays when NumPy
    is installed (lists otherwise).
    """
    def conv(data, name):
        try:
            return _to_values(data) if as_array else _to_list(data)
        except (TypeError, ValueError) as exc:
            raise type(exc)(f"{name} must be a list or array of numbers: {exc}") from None

    shapes = [_shape(a) for a in args[:2] if not _is_dataframe(a)]
    if any(len(s) > 1 and sorted(s)[-2] > 1 for s in shapes) \
            and (len(shapes) < 2 or shapes[0] != shapes[1]):
        raise ValueError(f"{'x and y' if len(shapes) > 1 else 'y'} must be 1-D, "
                         f"got the shape {_shape_text(args[:2])}")
    if len(args) == 0:
        return [], []
    elif len(args) == 1:
        y = conv(args[0], "y")
        index = getattr(args[0], "index", None)
        if index is not None and not callable(index) and hasattr(args[0], "to_numpy"):
            # pandas Series: plot against its index
            x = _index_values(index, len(y)) if as_array else _index_to_list(index, len(y))
        else:
            x = _arange(len(y)) if as_array else [float(i) for i in range(len(y))]
        return x, y
    else:
        if len(args) > 2:
            raise TypeError(f"expected y or x, y but got {len(args)} positional arguments")
        return conv(args[0], "x"), conv(args[1], "y")


# Other names of the _apply_series_style() keywords.
_STYLE_ALIASES = {
    "lw": "width", "linewidth": "width", "ms": "size", "markersize": "size",
    "alpha": "opacity", "ls": "linestyle", "ds": "drawstyle",
}
_STYLE_KWARGS = ("width", "size", "opacity", "linestyle", "marker", "drawstyle", "where", "dense")


def _check_style_kwargs(func: str, kwargs: dict) -> None:
    """TypeError for a keyword that no style takes, before anything is drawn."""
    known = _STYLE_KWARGS + tuple(_STYLE_ALIASES)
    for name in kwargs:
        if name not in known:
            import difflib

            close = difflib.get_close_matches(name, known + ("color", "label"), n=1)
            hint = f"; did you mean {close[0]!r}?" if close else ""
            raise TypeError(f"{func}() got an unexpected keyword argument {name!r}{hint}")


def _apply_series_style(
    series,
    color=None,
    width=None,
    size=None,
    opacity=None,
    linestyle=None,
    marker=None,
    **kwargs,
):
    """Apply optional styling to a series.

    Line series also take ``drawstyle`` (alias ``ds``: ``"default"``,
    ``"steps-pre"``/``"steps"``, ``"steps-mid"``, ``"steps-post"``), ``where``
    (``"pre"``/``"mid"``/``"post"``, as in matplotlib's ``step``) and
    ``dense`` (``"auto"``, ``"exact"`` or ``"density"``).

    ``linestyle`` / ``marker`` are backend tokens or names (see _style.py).
    ``_STYLE_ALIASES`` has the other names of the keywords; the callers refuse
    unknown ones first (``_check_style_kwargs``).
    """
    try:
        _style_series(series, color, width, size, opacity, linestyle, marker, kwargs)
    except (TypeError, ValueError):
        _discard(series)   # no half-made plot after an error
        raise


def _discard(series) -> None:
    for ax in (_state._current_axes, _state._current_axes3d):
        if ax is not None and series in ax._series_list:
            ax.remove_series(ax._series_list.index(series))


def _style_series(series, color, width, size, opacity, linestyle, marker, kwargs) -> None:
    given = {_STYLE_ALIASES[k]: v for k, v in kwargs.items() if k in _STYLE_ALIASES}
    width = given.get("width") if width is None else width
    size = given.get("size") if size is None else size
    opacity = given.get("opacity") if opacity is None else opacity
    linestyle = given.get("linestyle") if linestyle is None else linestyle
    _apply_color(series, color)
    if linestyle is not None:
        series.set_line_style(linestyle)
    if marker is not None:
        series.set_marker_style(marker)
    if width is not None:
        series.set_line_width(float(width))
    if size is not None:
        series.set_marker_size(float(size))
    if opacity is not None:
        series.set_opacity(float(opacity))
    drawstyle = kwargs.pop("drawstyle", None) or given.get("drawstyle")
    where = kwargs.pop("where", None)
    if drawstyle is None and where is not None:
        drawstyle = f"steps-{where}"
    dense = kwargs.pop("dense", None)
    if (drawstyle is not None or dense is not None) and getattr(series, "_type", "") == "line":
        from ._series import parse_dense_mode, parse_drawstyle

        if drawstyle is not None:
            series._draw_style = parse_drawstyle(drawstyle)
        if dense is not None:
            series._dense_mode = parse_dense_mode(dense)
        series._send_draw_style()

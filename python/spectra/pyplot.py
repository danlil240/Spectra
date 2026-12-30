"""matplotlib.pyplot-style front end for Spectra.

Lets common matplotlib scripts run on Spectra by changing one import::

    import spectra.pyplot as plt

    fig, axs = plt.subplots(2, 1, figsize=(8, 6))
    axs[0].plot(x, y, "r--", label="signal")
    axs[0].legend()
    axs[1].hist(data, bins=40)
    plt.tight_layout()
    plt.savefig("out.png")
    plt.show()

Covered: plot, scatter, bar, barh, bar_label, hist, hist2d, errorbar,
fill_between, fill, stackplot, stem, step, stairs, boxplot, violinplot,
imshow, pcolormesh (regular grids), contour, contourf, hlines/vlines,
axhline/axvline, axhspan/axvspan, semilogx/semilogy/loglog, figure (with
numbers and names), subplot, subplots, xlabel/ylabel/title,
legend, xlim/ylim, axis, xscale/yscale, grid, text, annotate, cla/clf,
ion/ioff/draw/pause, colorbar, xticks/yticks, savefig, show, close, gcf/gca
and the matching ``Axes`` methods (``ax.set(...)``, ``ax.get_xlim()``,
``ax.invert_yaxis()``, ``ax.lines`` ...).  Format strings ("r--o"),
``linestyle=`` and ``marker=`` are honoured.  Keyword arguments Spectra
cannot honour (dash tuples, per-point colours, ``bbox_inches`` ...) are
ignored with one ``UserWarning`` per function and argument.  Whole features
Spectra does not have yet (``pie``, ``quiver``, ``spines``, polar axes ...)
raise ``NotImplementedError("not supported yet: ...")``.  Of ``rcParams`` the
figure size and dpi, line width, marker size and font size have an effect.
Axes with ``projection="3d"`` have plot, scatter and plot_surface.

Windows open like matplotlib's: plot calls only build the figure, and
``show()`` (or ``draw()`` / ``pause()``, or any plot call after ``ion()``)
opens the windows.  A script that only calls ``savefig()`` never opens one.
``show()`` blocks until the windows are closed; ``show(block=False)`` and
interactive mode return at once.  On a machine without a display set
``SPECTRA_DISPLAY=inline`` (the headless mode, matplotlib's "Agg"):
``show()`` then does nothing and ``savefig()`` renders offscreen.

Subplot spacing is fitted to the labels (constrained layout, on by default);
``tight_layout`` turns it back on and ``subplots_adjust`` is accepted and
ignored.  ``subplots(sharex=..., sharey=...)`` links axis limits and
``suptitle`` draws a title above the subplot grid.
"""

from __future__ import annotations

import contextlib
import functools
import inspect
import math
import re
import warnings
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple, TypeVar

from . import _easy as _sp
from ._axes import _removed_on_error
from ._colors import is_color_name
from . import style  # plt.style.use("paper") / plt.style.context("talk")

__all__ = [
    "plot", "scatter", "bar", "barh", "hist", "hist2d", "errorbar", "fill_between", "fill",
    "stem", "semilogx", "semilogy", "loglog", "figure", "subplot", "subplots", "xlabel",
    "ylabel", "title", "suptitle", "legend", "xlim", "ylim", "axis", "xscale", "yscale",
    "grid", "savefig", "show", "close", "gcf", "gca", "twinx", "tight_layout",
    "subplots_adjust", "style", "step", "stairs", "text", "annotate", "axhline", "axvline",
    "axhspan", "axvspan", "hlines", "vlines", "boxplot", "violinplot", "imshow",
    "pcolormesh", "contour", "contourf", "cla", "clf", "ion", "ioff", "isinteractive",
    "draw", "pause", "colorbar", "xticks", "yticks", "tick_params", "margins", "get_cmap",
    "get_fignums", "fignum_exists", "bar_label", "stackplot", "clabel", "cm", "rcParams", "rc", "rc_context", "rcdefaults",
    "axes", "Axes", "Axes3D", "Figure", "Colorbar", "Colormap",
]

builtins_range = range  # hist2d() has a ``range`` parameter, like matplotlib

# Pixels per inch for figsize (matplotlib's default dpi).
_DEFAULT_DPI = 100.0
# matplotlib gives marker sizes in points.
_PX_PER_POINT = _DEFAULT_DPI / 72.0

_warned: set = set()


def _ignore(func: str, kwargs: Dict[str, Any]) -> None:
    """Warn once per (function, keyword) that the keyword has no effect."""
    for key in kwargs:
        if (func, key) in _warned:
            continue
        _warned.add((func, key))
        warnings.warn(f"spectra.pyplot.{func}: keyword {key!r} is not supported and was ignored",
                      UserWarning, stacklevel=3)


def _drop_false(kwargs: Dict[str, Any], *names: str) -> None:
    """Drop those of ``names`` that ask for nothing (False, None): no warning for them."""
    for name in names:
        if not kwargs.get(name):
            kwargs.pop(name, None)


def _pop_alias(kwargs: Dict[str, Any], *names: str, default=None):
    """Pop the first of ``names`` present in ``kwargs`` (all of them are removed)."""
    value = default
    found = False
    for n in names:
        if n in kwargs:
            v = kwargs.pop(n)
            if not found:
                value, found = v, True
    return value


# ─── Format strings ───────────────────────────────────────────────────────────

_COLOR_CHARS = "bgrcmykw"
_MARKER_CHARS = ".,ov^<>1234sp*hH+xXDd|_"
_LINESTYLES = ("--", "-.", "-", ":")


def _parse_fmt(fmt: str) -> Tuple[Optional[str], Optional[str], Optional[str]]:
    """matplotlib fmt "[color][marker][line]" -> (colour letter or "C<n>", marker, linestyle).

    A whole colour name ("tab:red") is a format too."""
    if is_color_name(fmt):
        return fmt, None, None
    color = marker = line = None
    rest = fmt
    while rest:
        for ls in _LINESTYLES:
            if rest.startswith(ls):
                line, rest = ls, rest[len(ls):]
                break
        else:
            m = re.match(r"C\d+", rest)
            if m and color is None:
                # "C1--": palette slot colour, as in matplotlib.
                color, rest = m.group(0), rest[m.end():]
                continue
            ch, rest = rest[0], rest[1:]
            if ch in _COLOR_CHARS and color is None:
                color = ch
            elif ch in _MARKER_CHARS and marker is None:
                marker = ch
            else:
                raise ValueError(f"unrecognised format string {fmt!r}")
    return color, marker, line


_split_plot_args = _sp._split_plot_args


class _Unsupported(NotImplementedError, AttributeError):
    """A matplotlib feature Spectra does not have yet.

    Both a ``NotImplementedError`` (what it is) and an ``AttributeError`` (so
    ``hasattr(plt, "rcParams")`` is False instead of raising).
    """


def _unsupported(what: str, hint: str = "") -> _Unsupported:
    msg = f"not supported yet: {what}"
    if hint:
        msg += f" ({hint})"
    return _Unsupported(msg)


# matplotlib names that are known and deliberately missing: name -> hint.
_UNSUPPORTED = {
    "pie": "use bar() / barh()",
    "quiver": "",
    "streamplot": "",
    "polar": "polar axes",
    "hexbin": "use hist2d()",
    "table": "",
    "figtext": "use suptitle() or text()",
    "imsave": "use imshow() and savefig()",
    "subplot_mosaic": "use subplots()",
    "subplot2grid": "use subplots()",
    "twiny": "only twinx() exists",
    "ginput": "",
    "switch_backend": "set SPECTRA_DISPLAY=inline for headless use",
}


def __getattr__(name: str):
    if name in _UNSUPPORTED:
        raise _unsupported(f"pyplot.{name}", _UNSUPPORTED[name])
    raise AttributeError(f"module 'spectra.pyplot' has no attribute {name!r}")


class Figure:
    """matplotlib-like wrapper around a Spectra figure."""

    def __init__(self, fig: Any, figsize: Optional[Tuple[float, float]] = None) -> None:
        self._fig = fig
        self.figsize = figsize
        self.axes: List[Axes] = []
        self.number = 0           # as in figure(1)
        self._label = ""          # as in figure("A")
        self._current: Optional[Axes] = None

    def savefig(self, fname, **kwargs):
        prev = _sp._state._current_fig
        _sp._state._current_fig = self._fig
        try:
            return savefig(fname, **kwargs)
        finally:
            _sp._state._current_fig = prev

    def suptitle(self, t: str, **kwargs) -> None:
        """Title centred above all subplots of the figure."""
        _ignore("suptitle", kwargs)
        self._fig.suptitle(str(t))

    def colorbar(self, mappable=None, cax=None, ax=None, **kwargs) -> "Colorbar":
        return colorbar(mappable, cax=cax, ax=ax, **kwargs)

    def tight_layout(self, *args, **kwargs) -> None:
        """Fit the subplot spacing to the labels (constrained layout)."""
        _ignore("tight_layout", kwargs)
        self._fig.tight_layout()

    def autofmt_xdate(self, *args, **kwargs) -> None:
        """Accepted and ignored: the date labels never overlap."""

    def align_labels(self, *args, **kwargs) -> None:
        """Accepted and ignored: the axis labels follow the layout."""

    align_xlabels = align_ylabels = align_labels

    def show(self, *args, **kwargs) -> None:
        show(*args, **kwargs)

    def add_subplot(self, *args, **kwargs) -> "Axes":
        """add_subplot(nrows, ncols, index) or add_subplot(221); default (1, 1, 1)."""
        if _sp._state._current_fig is not self._fig:
            _activate_figure(self)
        return subplot(*(args or (1, 1, 1)), **kwargs)

    def add_axes(self, *args, **kwargs):
        raise _unsupported("Figure.add_axes", "axes sit on a subplot grid; use add_subplot()")

    def subplots_adjust(self, *args, **kwargs) -> None:
        """Accepted and ignored: the spacing is always fitted to the labels."""

    def get_axes(self) -> List["Axes"]:
        return list(self.axes)

    def gca(self) -> "Axes":
        if _sp._state._current_fig is not self._fig:
            _activate_figure(self)
        return gca()

    def clf(self) -> None:
        self.clear()

    def clear(self) -> None:
        """Remove the series of every axes of this figure."""
        for ax in self._fig.axes:
            ax.clear()
            _sp._forget_axes_extent(ax)

    def set_size_inches(self, w, h=None, **kwargs) -> None:
        """Size used by ``savefig(dpi=...)`` (an open window keeps its size)."""
        if h is None:
            w, h = w
        self.figsize = (float(w), float(h))

    def get_size_inches(self) -> Tuple[float, float]:
        if self.figsize is not None:
            return self.figsize
        size = getattr(self._fig, "_size", None) or (_sp.DEFAULT_WINDOW_WIDTH,
                                                     _sp.DEFAULT_WINDOW_HEIGHT)
        return (size[0] / _DEFAULT_DPI, size[1] / _DEFAULT_DPI)

    @property
    def canvas(self) -> "_Canvas":
        """``fig.canvas.draw()`` / ``draw_idle()`` / ``flush_events()`` for update loops."""
        return _Canvas(self)

    def _repr_png_(self):
        """Jupyter rich display: the figure as an inline PNG image."""
        return self._fig._repr_png_()

    @property
    def spectra_figure(self):
        """The underlying :class:`spectra.Figure`."""
        return self._fig


class _Canvas:
    """The part of matplotlib's ``FigureCanvas`` that update loops use."""

    def __init__(self, figure: Figure) -> None:
        self.figure = figure

    def draw(self) -> None:
        """Open the figure's window if it has none; updates reach open windows at once."""
        _sp._state._show_figure(self.figure._fig, explicit=True)

    draw_idle = draw

    def flush_events(self) -> None:
        """Process pending window events (e.g. the window being closed)."""
        _drain_events(0.0)

    def mpl_connect(self, *args, **kwargs):
        raise _unsupported("canvas.mpl_connect", "matplotlib event callbacks")


_figures: Dict[int, Figure] = {}  # id(spectra figure) -> wrapper


def _wrap_current_figure() -> Figure:
    return _wrap(_sp._state._ensure_figure())


def _wrap(fig) -> Figure:
    w = _figures.get(id(fig))
    if w is None:
        w = Figure(fig)
        w.number = max((o.number for o in _figures.values() if _is_open(o._fig)), default=0) + 1
        _figures[id(fig)] = w
    return w


def _is_open(fig) -> bool:
    """Whether pyplot still knows ``fig`` by its number: not after its window was
    closed, nor in the notebook cells after the one that showed it."""
    st = _sp._state
    if id(fig) in st._detached or not any(f is fig for f in st._figures):
        return False
    return not getattr(fig, "_shown_once", False) or fig.is_visible


def _numbered(num) -> Optional[Figure]:
    """The open figure with this number or name, or None."""
    for fig in list(_sp._state._figures):
        if _is_open(fig):
            w = _wrap(fig)
            if (w._label if isinstance(num, str) else w.number) == num:
                return w
    return None


def _activate_figure(w: Figure) -> None:
    """Make ``w`` the current figure, with the axes that was current in it."""
    if w._current is not None:
        w._current._activate()
        return
    st = _sp._state
    axes = list(getattr(w._fig, "axes", None) or [None])
    flat = not getattr(axes[-1], "is_3d", False)
    st._current_fig = w._fig
    st._current_axes = axes[-1] if flat else None
    st._current_axes3d = None if flat else axes[-1]
    st._current_axes_key = (1, 1, 1)


# ─── Figures and axes ────────────────────────────────────────────────────────

def figure(num=None, figsize: Optional[Tuple[float, float]] = None, dpi: Optional[float] = None,
           **kwargs) -> Figure:
    """Start a new figure, or go back to the one with the number or name ``num``.

    ``figsize`` is in inches (at ``dpi``, default 100); ``clear=True`` empties a
    figure that exists."""
    clear = kwargs.pop("clear", False)
    _ignore("figure", {k: v for k, v in kwargs.items() if k != "facecolor"})
    known = num if isinstance(num, Figure) else None if num is None else _numbered(num)
    if known is not None:
        if clear:
            known.clear()
        _activate_figure(known)
        return known
    title = num if isinstance(num, str) else ""
    figsize = rcParams.get("figure.figsize") if figsize is None else figsize
    if figsize is not None:
        try:
            w, h = (float(v) for v in figsize)
        except (TypeError, ValueError):
            w = h = 0.0
        if not (0 < w < math.inf and 0 < h < math.inf):
            raise ValueError(f"figsize is (width, height) in inches, both above 0, not {figsize!r}")
        figsize = (w, h)
    dpi = dpi or rcParams.get("figure.dpi")
    width, height = _sp.DEFAULT_WINDOW_WIDTH, _sp.DEFAULT_WINDOW_HEIGHT
    if figsize is not None:
        d = float(dpi) if dpi else _DEFAULT_DPI
        width, height = int(round(figsize[0] * d)), int(round(figsize[1] * d))
    fig = _sp.figure(title=title, width=width, height=height)
    w = _wrap(fig)
    w.figsize = figsize
    if isinstance(num, str):
        w._label = num
    elif num is not None:
        w.number = int(num)
    return w


def get_fignums() -> List[int]:
    """The numbers of the open figures, in order."""
    return sorted(_wrap(f).number for f in list(_sp._state._figures) if _is_open(f))


def fignum_exists(num) -> bool:
    """Whether a figure with this number or name is open."""
    return _numbered(num) is not None


def _new_axes(fig: Figure, key: Tuple[int, int, int], projection=None) -> Axes:
    """The axes in cell ``key`` of the current figure, flat or 3D."""
    if projection in (None, "rectilinear"):
        return Axes(fig, _sp.subplot(*key), key)
    if projection != "3d":
        raise _unsupported(f"projection={projection!r}", "there is \"3d\"")
    return Axes3D(fig, _sp.subplot3d(*key), key)


def subplot(*args, projection=None, **kwargs) -> Axes:
    """subplot(nrows, ncols, index) or subplot(221); ``projection="3d"`` gives an
    :class:`Axes3D`."""
    _ignore("subplot", kwargs)
    if len(args) == 1 and isinstance(args[0], int) and args[0] >= 111:
        n = args[0]
        args = (n // 100, (n // 10) % 10, n % 10)
    if len(args) != 3:
        raise TypeError("subplot() takes (nrows, ncols, index) or a 3-digit integer")
    fig = _wrap_current_figure()
    key = tuple(int(a) for a in args)
    for w in fig.axes:
        if w._key == key and getattr(w._ax, "_twin_host", None) is None \
                and (projection is None or isinstance(w, Axes3D) == (projection == "3d")):
            break   # that cell has its axes already
    else:
        w = _new_axes(fig, key, projection)
        fig.axes.append(w)
    w._activate()
    return w


def axes(arg=None, **kwargs) -> Axes:
    """axes() or axes(projection="3d"): one axes that fills the figure."""
    if arg is not None:
        raise _unsupported("axes(rect)", "axes sit on a subplot grid; use subplot()")
    return subplot(1, 1, 1, **kwargs)


def subplots(nrows: int = 1, ncols: int = 1, figsize=None, dpi=None, squeeze: bool = True,
             sharex=False, sharey=False, **kwargs):
    """New figure with a grid of axes: returns ``(fig, axs)`` like matplotlib.

    With ``squeeze`` a 1x1 grid gives one Axes, a single row/column a 1-D
    sequence and anything else a 2-D array (NumPy object array when NumPy is
    installed, else a list of rows).  ``sharex`` / ``sharey`` (True/"all",
    "row", "col", False/"none") link axis limits and keep tick labels on the
    outer axes only; ``layout="constrained"`` / ``constrained_layout`` choose
    whether the spacing is fitted to the labels (on by default).
    """
    if nrows < 1 or ncols < 1:
        raise ValueError(f"subplots: a grid of {nrows} x {ncols} has no cells")
    layout = kwargs.pop("layout", None)
    constrained = kwargs.pop("constrained_layout", None)
    num, clear = kwargs.pop("num", None), kwargs.pop("clear", False)
    subplot_kw = dict(kwargs.pop("subplot_kw", None) or {})
    projection = subplot_kw.pop("projection", None)
    _ignore("subplots", {**kwargs, **subplot_kw})
    fig = figure(num, figsize=figsize, dpi=dpi, clear=clear)
    grid = []
    for r in range(nrows):
        row = []
        for c in range(ncols):
            index = r * ncols + c + 1
            row.append(_new_axes(fig, (nrows, ncols, index), projection))
        grid.append(row)
    fig.axes = [a for row in grid for a in row]
    if sharex or sharey:
        _sp._share_axes(fig._fig, [a._ax for a in fig.axes], ncols, sharex, sharey)
    if layout is not None or constrained is not None:
        on = bool(constrained) if constrained is not None else layout in ("constrained", "tight")
        fig._fig.set_layout(constrained=on)
    # The first axes is current, like matplotlib after subplots().
    grid[0][0]._activate()
    if squeeze and nrows == 1 and ncols == 1:
        return fig, grid[0][0]
    if squeeze and (nrows == 1 or ncols == 1):
        flat = fig.axes
        try:
            import numpy as np

            arr = np.empty(len(flat), dtype=object)
            arr[:] = flat
            return fig, arr
        except ImportError:
            return fig, flat
    try:
        import numpy as np

        arr = np.empty((nrows, ncols), dtype=object)
        for r in range(nrows):
            for c in range(ncols):
                arr[r, c] = grid[r][c]
        return fig, arr
    except ImportError:
        return fig, grid


def gcf() -> Figure:
    """The current figure (created if there is none)."""
    return _wrap_current_figure()


def twinx(ax: Optional[Axes] = None) -> Axes:
    """A second y axis on the right of ``ax`` (default: the current axes).

    It shares the x axis and plot area of ``ax`` and becomes the current
    axes.  Returns the new axes (the same one on later calls).
    """
    host = ax if ax is not None else gca()
    host._activate()
    twin = _sp.twinx(host._ax)
    for w in host.figure.axes:
        if w._ax is twin:
            return w
    w = Axes(host.figure, twin, host._key)
    host.figure.axes.append(w)
    return w


def gca() -> Axes:
    """The current axes (created if there is none)."""
    fig = _wrap_current_figure()
    ax = _sp._current_axes_any()
    for w in fig.axes:
        if w._ax is ax:
            return w
    kind = Axes3D if getattr(ax, "is_3d", False) else Axes
    w = kind(fig, ax, _sp._state._current_axes_key)
    fig.axes.append(w)
    return w


def close(fig=None) -> None:
    """Close the current figure, or ``fig``: a figure, its number or name, or "all".

    A number or name that no figure has is ignored."""
    if fig == "all":
        _figures.clear()
        _sp.close_all()
        return
    st = _sp._state
    before = st._current_fig
    if fig is not None:
        w = fig if isinstance(fig, Figure) else _numbered(fig)
        if w is None:
            return
        st._current_fig = w._fig
    closed = st._current_fig
    _figures.pop(id(closed), None)
    _sp.close()
    if before is not closed:
        st._current_fig = before
    if st._current_fig is not None:
        _activate_figure(_wrap_current_figure())


def show(*args, **kwargs) -> None:
    """Open the figures' windows and block until they are closed.

    ``show(block=False)`` returns as soon as the windows are open, and so
    does ``show()`` in interactive mode (after :func:`ion`), like matplotlib.
    In inline / headless mode (Jupyter, ``SPECTRA_DISPLAY=inline``) nothing
    opens: Jupyter shows the figures under the cell and a script just goes on.
    """
    block = kwargs.pop("block", args[0] if args else None)
    _ignore("show", kwargs)
    if block is None:
        block = not _interactive
    _sp.show(block=bool(block))


def subplots_adjust(*args, **kwargs) -> None:
    """Accepted and ignored: Spectra always fits the subplot spacing to the labels."""


def tight_layout(*args, **kwargs) -> None:
    """Fit the subplot spacing of the current figure to its labels (constrained layout)."""
    gcf().tight_layout(*args, **kwargs)


def savefig(fname, dpi=None, format=None, **kwargs):
    """Save the current figure.  ``dpi`` scales a ``figsize`` figure like matplotlib.

    ``width`` / ``height`` (pixels), ``theme``, ``vectors_only`` and ``embed_font``
    are Spectra extensions.
    """
    width = int(kwargs.pop("width", 0))
    height = int(kwargs.pop("height", 0))
    theme = kwargs.pop("theme", None)   # None: light, like a matplotlib file
    transparent = bool(kwargs.pop("transparent", False))
    vectors_only = bool(kwargs.pop("vectors_only", False))
    embed_font = bool(kwargs.pop("embed_font", False))
    kwargs.pop("bbox_inches", None)  # layout is always tight
    _ignore("savefig", kwargs)
    dpi = rcParams.get("savefig.dpi") if dpi is None else dpi
    if dpi is not None and dpi != "figure" and not (width or height):
        w = _figures.get(id(_sp._state._current_fig))
        if w is not None and w.figsize is not None:
            width = int(round(w.figsize[0] * float(dpi)))
            height = int(round(w.figsize[1] * float(dpi)))
    return _sp.savefig(fname, width=width, height=height, format=format, theme=theme,
                       transparent=transparent, vectors_only=vectors_only,
                       embed_font=embed_font)


# ─── Labels and limits ───────────────────────────────────────────────────────

def xlabel(label: str, **kwargs) -> None:
    """Set the x axis label."""
    _ignore("xlabel", kwargs)
    _sp.xlabel(str(label))


def ylabel(label: str, **kwargs) -> None:
    """Set the y axis label."""
    _ignore("ylabel", kwargs)
    _sp.ylabel(str(label))


def title(label: str, fontdict=None, **kwargs) -> None:
    """Set the title of the current axes; ``fontweight="bold"`` sets it in bold."""
    if fontdict:
        kwargs = {**fontdict, **kwargs}
    bold = _pop_bold(kwargs)
    _ignore("title", kwargs)
    _sp.title(str(label), **({} if bold is None else {"bold": bold}))


def suptitle(t: str, **kwargs) -> None:
    """Title centred above all subplots of the current figure."""
    gcf().suptitle(t, **kwargs)


def legend(*args, **kwargs) -> None:
    """Show the legend (entries come from each series' ``label``).

    ``legend(["a", "b"])`` / ``legend(labels=[...])`` name the series of the
    axes in drawing order and ``legend(handles, labels)`` names those series.
    The legend's place and look follow Spectra (``loc=`` etc. warn once).
    Note that Spectra shows the legend as soon as one series has a label; use
    ``spectra.legend(False)`` to hide it.
    """
    labels = kwargs.pop("labels", None)
    handles = kwargs.pop("handles", None)
    if len(args) == 2:
        handles, labels = args
    elif len(args) == 1:
        labels = args[0]
    if labels is not None:
        if isinstance(labels, str):
            labels = [labels]
        if handles is None:
            handles = _sp._current_axes_any().series
        for handle, text_ in zip(handles, labels):
            if isinstance(handle, (list, tuple)) and handle:
                handle = handle[0]
            setter = getattr(handle, "set_label", None)
            if setter is not None:
                setter(str(text_))
    _ignore("legend", kwargs)
    _sp.legend(True)


def grid(visible: Optional[bool] = True, **kwargs) -> None:
    """Show or hide the grid."""
    _ignore("grid", {k: v for k, v in kwargs.items()
                     if k != "which" and (k, v) != ("axis", "both")})
    _sp.grid(True if visible is None else bool(visible))


def _limits(args, kwargs, lo_key: str, hi_key: str, current):
    if len(args) == 1:
        lo, hi = args[0] if hasattr(args[0], "__len__") else (args[0], None)
    elif len(args) == 2:
        lo, hi = args
    else:
        lo, hi = kwargs.pop(lo_key, None), kwargs.pop(hi_key, None)
    if lo is None or hi is None:
        cur = current()
        lo = cur[0] if lo is None else lo
        hi = cur[1] if hi is None else hi
    return _sp._coord(lo), _sp._coord(hi)


def _bounds(which: int):
    ax = _sp._current_axes_any()
    b = _sp._state._axes_bounds.get((ax._figure_id, ax._index))
    if b is None:
        return (0.0, 1.0)
    return (b[0], b[1]) if which == 0 else (b[2], b[3])


def xlim(*args, **kwargs):
    """Set (or with no arguments, return) the x limits of the current axes."""
    if not args and "left" not in kwargs and "right" not in kwargs:
        return _current_limits(0)
    lo, hi = _limits(args, kwargs, "left", "right", lambda: _current_limits(0))
    _ignore("xlim", kwargs)
    _sp.xlim(lo, hi)
    return lo, hi


def ylim(*args, **kwargs):
    """Set (or with no arguments, return) the y limits of the current axes."""
    if not args and "bottom" not in kwargs and "top" not in kwargs:
        return _current_limits(1)
    lo, hi = _limits(args, kwargs, "bottom", "top", lambda: _current_limits(1))
    _ignore("ylim", kwargs)
    _sp.ylim(lo, hi)
    return lo, hi


def xscale(value: str, **kwargs) -> None:
    """Set the x axis scale: "linear", "log" or "symlog"."""
    _ignore("xscale", kwargs)
    _sp.xscale(value)


def yscale(value: str, **kwargs) -> None:
    """Set the y axis scale: "linear", "log" or "symlog"."""
    _ignore("yscale", kwargs)
    _sp.yscale(value)


# ─── Plotting ────────────────────────────────────────────────────────────────

def _style(kwargs: Dict[str, Any]) -> Dict[str, Any]:
    """Pop the common matplotlib style keywords into easy-API keywords."""
    out: Dict[str, Any] = {}
    color = _pop_alias(kwargs, "color", "c")
    if color is not None:
        out["color"] = color
    out["label"] = _legend_text(kwargs.pop("label", None))
    return out


def _legend_text(label: Any) -> str:
    return "" if label is None else str(label)


def _style_token(func: str, kind: str, value: Any) -> Optional[str]:
    """matplotlib line style / marker -> Spectra token; warn once and drop unsupported ones."""
    if value is None:
        return None
    from ._style import normalize_linestyle, normalize_marker

    try:
        return normalize_linestyle(value) if kind == "linestyle" else normalize_marker(value)
    except ValueError:
        _ignore(func, {f"{kind} {value!r}": True})
        return None


def plot(*args, **kwargs):
    """plot([x], y, [fmt], ...): lines; a marker-only fmt ("o", ".") draws points.

    ``fmt`` colours, line styles ("-", "--", ":", "-.") and markers ("o", "s",
    "^", ...) are drawn like matplotlib, as are ``linestyle=``/``ls=`` and
    ``marker=``, which adds markers to the line.  2-D data draw one line per
    column; ``label`` may then be a list.
    """
    line_color = _pop_alias(kwargs, "color", "c")
    width = _pop_alias(kwargs, "linewidth", "lw")
    alpha = kwargs.pop("alpha", None)
    linestyle = _pop_alias(kwargs, "linestyle", "ls")
    marker = kwargs.pop("marker", None)
    markersize = _pop_alias(kwargs, "markersize", "ms")
    drawstyle = _pop_alias(kwargs, "drawstyle", "ds")
    where = kwargs.pop("where", None)
    line_kw: Dict[str, Any] = {}
    if drawstyle is not None:
        line_kw["drawstyle"] = drawstyle
    elif where is not None:
        line_kw["where"] = where
    label = kwargs.pop("label", None)
    _ignore("plot", kwargs)
    out = []
    groups = []   # (x, y, fmt, label) of each line: 2-D data have one per column
    for x, y, fmt in _split_plot_args(args):
        columns = _sp._xy_columns(x, y) or [(x, y)]
        names = _sp._column_labels(label, len(columns)) if len(columns) > 1 else [label]
        groups += [(cx, cy, fmt, _legend_text(name)) for (cx, cy), name in zip(columns, names)]
    for x, y, fmt, name in groups:
        fcolor, fmarker, fline = _parse_fmt(fmt) if fmt else (None, None, None)
        color = fcolor if line_color is None else line_color
        mk = _style_token("plot", "marker", marker if marker is not None else fmarker)
        ls = _style_token("plot", "linestyle", linestyle if linestyle is not None else fline)
        names = _category_names(x)
        if names is not None:
            # Category names on x, like matplotlib: point i sits at x = i.
            x = list(range(len(names)))
        pos = (y,) if x is None else (x, y)
        points_only = fmarker is not None and fline is None and linestyle is None
        size = float(markersize) * _PX_PER_POINT if markersize is not None else None
        if points_only:
            if size is None:
                size = (3.0 if mk == "." else 6.0) * _PX_PER_POINT
            s = _sp.scatter(*pos, color=color, size=size, label=name, opacity=alpha, marker=mk)
        else:
            s = _sp.plot(*pos, color=color, width=width, label=name, opacity=alpha,
                         linestyle=ls, marker=mk, size=size, **line_kw)
        for line in s if isinstance(s, list) else [s]:   # a list for a DataFrame
            line._fitted_axes = None   # as in matplotlib, set_data() keeps the view: see relim()
            out.append(line)
        if names is not None:
            _sp.xticks(list(range(len(names))), names)
    return out


def _category_names(x) -> Optional[List[str]]:
    """The values of ``x`` when they are all strings (category names), else None."""
    if x is None or isinstance(x, (str, bytes)):
        return None
    try:
        values = list(x)
    except TypeError:
        return None
    if values and all(isinstance(v, str) for v in values):
        return [str(v) for v in values]
    return None


def step(*args, where: str = "pre", **kwargs):
    """step([x], y, [fmt], where="pre"|"mid"|"post"): a stepwise constant line."""
    kwargs.pop("drawstyle", None)
    kwargs.pop("ds", None)
    return plot(*args, where=where, **kwargs)


def stairs(values, edges=None, *, baseline=None, fill: bool = False, **kwargs):
    """stairs(values, edges): values[i] holds from edges[i] to edges[i + 1]."""
    if baseline not in (None, 0, 0.0):
        _ignore("stairs", {"baseline": baseline})
    if fill:
        _ignore("stairs", {"fill": fill})
    style = _style(kwargs)
    width = _pop_alias(kwargs, "linewidth", "lw")
    alpha = kwargs.pop("alpha", None)
    _ignore("stairs", kwargs)
    return _sp.stairs(values, edges, color=style.get("color"), width=width,
                      label=style["label"], opacity=alpha)


# matplotlib's names of the weights drawn in bold; the numbers are 600 and up.
_BOLD_WEIGHTS = {"semibold", "demibold", "demi", "bold", "heavy", "extra bold", "black"}
_OTHER_WEIGHTS = {"ultralight", "light", "normal", "regular", "book", "medium", "roman"}


def _pop_bold(kwargs: Dict[str, Any]) -> Optional[bool]:
    """Whether ``fontweight=`` / ``weight=`` asks for bold; None when it is not given."""
    weight = _pop_alias(kwargs, "fontweight", "weight")
    if weight is None:
        return None
    if isinstance(weight, str) and not weight.isdigit():
        name = weight.lower()
        if name not in _BOLD_WEIGHTS and name not in _OTHER_WEIGHTS:
            raise ValueError(f"unknown font weight {weight!r}")
        return name in _BOLD_WEIGHTS
    return float(weight) >= 600.0


def _text_style(kwargs: Dict[str, Any], fontsize: float) -> Dict[str, Any]:
    """matplotlib text keywords -> easy-API text keywords (bbox, rotation, ...)."""
    out: Dict[str, Any] = {}
    rotation = kwargs.pop("rotation", None)
    if rotation is not None:
        out["rotation"] = (90.0 if rotation == "vertical"
                           else 0.0 if rotation == "horizontal" else float(rotation))
    bbox = kwargs.pop("bbox", None)
    if isinstance(bbox, dict):
        # matplotlib's pad is a fraction of the font size (default 0.3).
        box = dict(bbox)
        box.pop("boxstyle", None)
        box.pop("alpha", None)
        box["pad"] = float(box.get("pad", 0.3)) * (fontsize or 13.0)
        out["bbox"] = box
    elif bbox is not None:
        out["bbox"] = bool(bbox)
    clip_on = kwargs.pop("clip_on", None)
    if clip_on is not None:
        out["clip"] = bool(clip_on)
    bold = _pop_bold(kwargs)
    if bold is not None:
        out["bold"] = bold
    # Spectra extension: a halo around the glyphs (path_effects in matplotlib).
    halo = kwargs.pop("halo", None)
    if halo is not None:
        out["halo"] = halo
    return out


def text(x, y, s, fontdict=None, **kwargs):
    """text(x, y, s): text at data coordinates; bbox=, rotation=, ha=, va=, color=.

    Unlike in matplotlib, a text outside the axes is cut off unless ``clip_on=False``.
    """
    if fontdict:
        kwargs = {**fontdict, **kwargs}
    color = _pop_alias(kwargs, "color", "c")
    fontsize = float(_pop_alias(kwargs, "fontsize", "size", default=0.0) or 0.0)
    ha = _pop_alias(kwargs, "ha", "horizontalalignment", default="left")
    va = _pop_alias(kwargs, "va", "verticalalignment", default="baseline")
    extra = _text_style(kwargs, fontsize)
    _ignore("text", kwargs)
    return _sp.text(x, y, s, color=color, fontsize=fontsize, ha=ha, va=va, **extra)


def annotate(text, xy, xytext=None, **kwargs):
    """annotate(text, xy, xytext=None): label a point, with an arrow from xytext."""
    color = _pop_alias(kwargs, "color", "c")
    fontsize = float(_pop_alias(kwargs, "fontsize", "size", default=0.0) or 0.0)
    kwargs.pop("arrowprops", None)   # an arrow is always drawn when xytext is given
    extra = _text_style(kwargs, fontsize)
    _ignore("annotate", kwargs)
    return _sp.annotate(text, xy, xytext, color=color, fontsize=fontsize, **extra)


def semilogx(*args, **kwargs):
    """plot() with a logarithmic x axis."""
    lines = plot(*args, **kwargs)
    _sp.xscale("log")
    return lines


def semilogy(*args, **kwargs):
    """plot() with a logarithmic y axis."""
    lines = plot(*args, **kwargs)
    _sp.yscale("log")
    return lines


def loglog(*args, **kwargs):
    """plot() with both axes logarithmic."""
    lines = plot(*args, **kwargs)
    _sp.xscale("log")
    _sp.yscale("log")
    return lines


def _color_values(c) -> Optional[List[float]]:
    """``c`` as one number per point, or None when it is colours."""
    try:
        return _sp._to_list(c)
    except (TypeError, ValueError):
        return None


def scatter(x, y, s=None, c=None, marker=None, cmap=None, vmin=None, vmax=None, alpha=None,
            **kwargs):
    """Scatter plot; ``s`` is the marker area in points² (scalar only).

    ``c`` is one colour, or one number per point coloured through ``cmap``
    (default "viridis") with ``vmin`` / ``vmax`` as its ends.
    """
    style = _style(kwargs)
    extra: Dict[str, Any] = {}
    if c is not None and "color" not in style:
        values = None if isinstance(c, (str, tuple)) else _color_values(c)
        if isinstance(c, (str, tuple)):
            style["color"] = c
        elif values is not None:
            if (vmin is None) != (vmax is None):
                finite = [v for v in values if math.isfinite(v)] or [0.0, 1.0]
                lo, hi = min(finite), max(finite)
                vmin = lo if vmin is None else vmin
                vmax = hi if vmax is None else vmax
            extra = {"c": values, "cmap": cmap, "vmin": vmin, "vmax": vmax}
        else:
            _ignore("scatter", {"c (per-point colours)": True})
    size = None
    if s is not None:
        if isinstance(s, (int, float)):
            size = max(1.0, math.sqrt(float(s)) * _PX_PER_POINT)
        else:
            _ignore("scatter", {"s (per-point sizes)": True})
    mk = _style_token("scatter", "marker", marker)
    _ignore("scatter", kwargs)
    s = _sp.scatter(x, y, size=size, opacity=alpha, marker=mk, **style, **extra)
    s._fitted_axes = None   # as in plot()
    return s


def imshow(X, cmap=None, norm=None, aspect=None, interpolation=None, alpha=None, vmin=None,
           vmax=None, origin=None, extent=None, **kwargs):
    """Image of a 2D array (or an RGB(A) array); row 0 at the top unless
    ``origin="lower"``.  Row ``i`` is at ``y = i`` either way, as in matplotlib:
    the y axis runs downwards when row 0 is at the top.  ``interpolation`` other
    than "bilinear" draws flat cells (matplotlib's "nearest")."""
    if norm is not None:
        _ignore("imshow", {"norm": True})
    if aspect not in (None, "auto"):   # cells stretch to the axes, like "auto"
        _ignore("imshow", {"aspect": aspect})
    label = kwargs.pop("label", "")
    _ignore("imshow", kwargs)
    interp = "bilinear" if interpolation in ("bilinear", "bicubic", "antialiased") else "nearest"
    origin = origin or "upper"
    if extent is None:
        shape = getattr(X, "shape", ())
        rows, cols = shape[:2] if len(shape) > 1 else _sp._grid_shape(X)[:2]
        ys = (-0.5, rows - 0.5) if origin == "lower" else (rows - 0.5, -0.5)
        extent = (-0.5, cols - 0.5) + ys
    ax = _sp._state._ensure_axes()
    series = ax.imshow(X, cmap=cmap, vmin=vmin, vmax=vmax, extent=extent, origin=origin,
                       interpolation=interp, label=label, alpha=alpha)
    _sp._fit_image(ax, *(_sp._coord(v) for v in extent))
    _sp._state._show_if_pending()
    return series


def _contour_style(name, kwargs):
    out: Dict[str, Any] = {}
    colors = kwargs.pop("colors", None)
    if colors is not None:
        if isinstance(colors, (list, tuple)) and len(colors) > 1 \
                and not all(isinstance(c, (int, float)) for c in colors):
            _ignore(name, {"colors (one per level)": True})
            colors = colors[0]
        elif isinstance(colors, (list, tuple)) and len(colors) == 1:
            colors = colors[0]
        # White lines lie on a filled plot.  Pure white is drawn dark on a light
        # background (adapt_series_color_to_theme() in C++); this is white too.
        out["color"] = (0.999, 0.999, 0.999) if _sp._color_letter(colors) == "w" else colors
    width = _pop_alias(kwargs, "linewidths", "linewidth", "lw")
    if width is not None:
        if isinstance(width, (list, tuple)):
            width = width[0] if width else None
        if width is not None:
            out["linewidth"] = float(width)
    return out


def contour(*args, levels=None, cmap=None, vmin=None, vmax=None, **kwargs):
    """Contour lines: ``contour(Z)`` or ``contour(X, Y, Z)``; an int or
    sequence ``levels`` (also as the last positional argument)."""
    args, levels = _contour_levels(args, levels)
    style = _contour_style("contour", kwargs)
    label = kwargs.pop("label", "")
    _ignore("contour", kwargs)
    return _sp.contour(*args, levels=8 if levels is None else levels, cmap=cmap, vmin=vmin,
                       vmax=vmax, label=label, **style)


def contourf(*args, levels=None, cmap=None, vmin=None, vmax=None, **kwargs):
    """Filled contours: ``contourf(Z)`` or ``contourf(X, Y, Z)``."""
    args, levels = _contour_levels(args, levels)
    label = kwargs.pop("label", "")
    alpha = kwargs.pop("alpha", None)
    _ignore("contourf", kwargs)
    series = _sp.contourf(*args, levels=8 if levels is None else levels, cmap=cmap, vmin=vmin,
                          vmax=vmax, label=label)
    if alpha is not None:
        series.set_opacity(float(alpha))
    return series


def clabel(CS, levels=None, **kwargs) -> List[Any]:
    """Labels on contour lines are not drawn: warns once (a colorbar shows the levels)."""
    _ignore("clabel", {"labels on contour lines": True})
    return []


def _contour_levels(args, levels):
    """matplotlib allows the levels as a trailing positional argument."""
    if len(args) in (2, 4) and levels is None:
        return args[:-1], args[-1]
    return args, levels


def _bar_bottoms(bottom, lengths):
    """matplotlib's ``bottom=`` / ``left=`` as one start per bar, or None for 0."""
    if bottom is None:
        return None
    try:
        len(bottom)
    except TypeError:
        start = _sp._coord(bottom)
        return [start] * len(lengths) if start != 0.0 else None
    return bottom


def _fill_style(kwargs: Dict[str, Any]) -> Dict[str, Any]:
    """Pop matplotlib's patch style keywords (facecolor, edgecolor, linewidth, alpha)."""
    out: Dict[str, Any] = {}
    face = _pop_alias(kwargs, "facecolor", "fc")
    if face is not None:
        out["color"] = face
    edge = _pop_alias(kwargs, "edgecolor", "ec")
    if edge is not None and str(edge).lower() != "none":
        out["edge_color"] = edge
    width = _pop_alias(kwargs, "linewidth", "lw")
    if edge is not None and str(edge).lower() == "none":
        width = 0.0
    if width is not None:
        out["edge_width"] = float(width)
    alpha = kwargs.pop("alpha", None)
    if alpha is not None:
        out["fill_alpha"] = float(alpha)
    return out


def _corners(kwargs: Dict[str, Any]) -> Dict[str, Any]:
    radius = kwargs.pop("corner_radius", None)
    return {} if radius is None else {"corner_radius": radius}


def bar(x, height, width=0.8, bottom=None, align="center", **kwargs):
    """Bar chart: bars of ``height`` at positions (or category names) ``x``.

    ``bottom`` (a number, or one per bar) is where the bars start: they end at
    ``bottom + height``, so ``bar(x, b, bottom=a)`` stands on the bars ``a``.
    ``corner_radius`` (pixels) is a Spectra extension: see :func:`spectra.bar`.
    """
    style = _style(kwargs)
    style.update(_fill_style(kwargs))
    style.update(_corners(kwargs))
    if align != "center":
        _ignore("bar", {"align": align})
    _ignore("bar", kwargs)
    return _sp.bar(x, height, bar_width=float(width), bottoms=_bar_bottoms(bottom, height),
                   **style)


def barh(y, width, height=0.8, left=None, align="center", **kwargs):
    """Horizontal bar chart: bars of length ``width`` at positions (or names) ``y``.

    ``left`` (a number, or one per bar) is where the bars start, as ``bottom``
    of :func:`bar`.
    """
    style = _style(kwargs)
    style.update(_fill_style(kwargs))
    style.update(_corners(kwargs))
    if align != "center":
        _ignore("barh", {"align": align})
    _ignore("barh", kwargs)
    return _sp.bar(y, width, bar_width=float(height), bottoms=_bar_bottoms(left, width),
                   horizontal=True, **style)


def bar_label(container, labels=None, *, fmt="%g", label_type="edge", padding=0, **kwargs):
    """Write the height of each bar of ``container`` (what :func:`bar` returned) at its end.

    ``labels`` replaces the numbers, ``fmt`` is a ``"%.1f"`` or ``"{:.1f}"`` format or a
    function, and ``label_type="center"`` puts the text in the middle of the bar.
    """
    bars = getattr(container, "_bars", None)
    if bars is None:
        raise TypeError("bar_label() takes what bar() or barh() returned")
    if padding:
        _ignore("bar_label", {"padding": padding})
    ax = _axes_of(container)
    if ax is not None and ax is not _sp._state._current_axes:
        _sp._state._current_axes, _sp._state._current_axes3d = ax, None
    positions, lengths, starts, horizontal = bars
    out = []
    for i, (pos, length, start) in enumerate(zip(positions, lengths, starts)):
        if labels is not None:
            label = str(labels[i]) if i < len(labels) else ""
        elif callable(fmt):
            label = fmt(length)
        else:
            label = fmt.format(length) if "{" in fmt else fmt % length
        end = start + (length / 2.0 if label_type == "center" else length)
        inner = label_type == "center"
        if horizontal:
            align = {"ha": "center" if inner else "left" if length >= 0 else "right",
                     "va": "center"}
        else:
            align = {"ha": "center",
                     "va": "center" if inner else "bottom" if length >= 0 else "top"}
        xy = (end, pos) if horizontal else (pos, end)
        if label and math.isfinite(length):
            out.append(text(*xy, label, **{**align, **kwargs}))
    return out


def hist(x, bins=10, density=False, cumulative=False, **kwargs):
    """Histogram; returns ``(counts, bin_edges, series)`` like matplotlib.

    ``histtype="step"`` draws the outline as a line."""
    style = _style(kwargs)
    style.update(_fill_style(kwargs))
    histtype = kwargs.pop("histtype", "bar")
    if histtype not in ("bar", "step", "stepfilled"):
        _ignore("hist", {f"histtype {histtype!r}": True})
    _ignore("hist", kwargs)
    if not isinstance(bins, int) or isinstance(bins, bool):
        raise TypeError("spectra.pyplot.hist: bins must be an int (equal-width bins)")
    values = _sp._finite_values(x)
    outline = histtype == "step"
    series = None if outline else _sp.hist(x, bins=bins, density=bool(density),
                                           cumulative=bool(cumulative), **style)
    if not len(values):
        return [], [], series
    lo, hi, counts = _sp._histogram_counts(values, bins, bool(density), bool(cumulative))
    step = (hi - lo) / bins
    edges = [lo + i * step for i in range(bins)] + [hi]
    if outline:
        xs = [e for e in edges for _ in (0, 1)]
        ys = [0.0] + [c for c in counts for _ in (0, 1)] + [0.0]
        series = _sp.plot(xs, ys, color=style.get("edge_color", style.get("color")),
                          width=style.get("edge_width"), opacity=style.get("fill_alpha"),
                          label=style["label"])
        _sp._auto_fit_axes(_sp._state._ensure_axes(), xs, ys, sticky_y=[0.0])
    try:
        import numpy as np

        return np.array(counts), np.array(edges), series
    except ImportError:
        return counts, edges, series


def errorbar(x, y, yerr=None, xerr=None, fmt="", **kwargs):
    """Line or markers with error bars; ``yerr`` / ``xerr`` are scalars, arrays
    or ``(lower, upper)`` pairs.  ``fmt="none"`` draws the bars only.

    ``ecolor`` / ``elinewidth`` style the bars alone; ``capsize`` is half the
    length of a cap in pixels.  Returns ``(data, bars)``."""
    style = _style(kwargs)
    ecolor = kwargs.pop("ecolor", None)
    capsize = float(kwargs.pop("capsize", 0.0) or 0.0)
    width = _pop_alias(kwargs, "linewidth", "lw")
    elinewidth = kwargs.pop("elinewidth", None)
    linestyle = _pop_alias(kwargs, "linestyle", "ls")
    marker = kwargs.pop("marker", None)
    markersize = _pop_alias(kwargs, "markersize", "ms")
    alpha = kwargs.pop("alpha", None)
    _ignore("errorbar", kwargs)
    if fmt == "none":
        line = mk = "none"
    else:
        fcolor, fmarker, fline = _parse_fmt(fmt) if fmt else (None, None, None)
        style.setdefault("color", fcolor)
        mk = _style_token("errorbar", "marker", marker if marker is not None else fmarker) or "none"
        line = _style_token("errorbar", "linestyle", linestyle if linestyle is not None else fline)
        if fmarker is not None and fline is None and linestyle is None:
            line = "none"
    # matplotlib's capsize is half the length of a cap.
    data, bars = _sp._errorbar(x, y, yerr, xerr, line, mk, cap_pixels=2.0 * capsize, width=width,
                               size=markersize, ecolor=ecolor, elinewidth=elinewidth,
                               opacity=alpha, **style)
    return data, bars[0] if bars else None


def fill_between(x, y1, y2=0, alpha=None, **kwargs):
    """Fill the area between ``y1`` and ``y2`` (scalars or arrays) over ``x``.

    ``where`` and ``interpolate`` work as in matplotlib.  The edges are drawn
    only with an ``edgecolor``, in the colour of the fill.
    """
    style = _style(kwargs)
    face = _pop_alias(kwargs, "facecolor", "facecolors", "fc")
    if face is not None:
        style["color"] = face
    where = kwargs.pop("where", None)
    interpolate = bool(kwargs.pop("interpolate", False))
    edges, width = _band_edges("fill_between", kwargs, style.get("color"))
    _ignore("fill_between", kwargs)  # step=, ...
    return _sp.fill_between(x, y1, y2, alpha=0.25 if alpha is None else float(alpha), where=where,
                            interpolate=interpolate, edges=edges, edge_width=width, **style)


def stackplot(x, *args, labels=(), colors=None, baseline="zero", **kwargs):
    """Areas stacked on each other: ``stackplot(x, y1, y2, ...)`` or ``stackplot(x, Y)``
    with one row of ``Y`` per area.  Returns a list with the band series."""
    if baseline != "zero":
        _ignore("stackplot", {"baseline": baseline})
    rows = args[0] if len(args) == 1 and hasattr(args[0][0], "__len__") else args
    alpha = kwargs.pop("alpha", None)
    out = []
    below = None
    for i, row in enumerate(rows):
        ys = _sp._to_list(row)
        below = [0.0] * len(ys) if below is None else below
        top = [a + b for a, b in zip(below, ys)]
        style = {"color": colors[i % len(colors)]} if colors else {}
        if i < len(labels):
            style["label"] = labels[i]
        out.append(fill_between(x, below, top, alpha=1.0 if alpha is None else alpha,
                                **style, **kwargs))
        below = top
    return out


def _band_edges(func: str, kwargs: Dict[str, Any], face) -> Tuple[bool, float]:
    """Pop the edge keywords of a filled shape: (draw its edges, their width)."""
    edge = _pop_alias(kwargs, "edgecolor", "edgecolors", "ec")
    width = _pop_alias(kwargs, "linewidth", "linewidths", "lw")
    if edge is None or isinstance(edge, str) and edge.lower() == "none" or width == 0:
        return False, 1.0
    if str(edge) not in (str(face), "face"):
        _ignore(func, {"edgecolor (other than the fill's)": True})
    return True, 1.0 if width is None else float(width)


def stem(*args, linefmt=None, markerfmt=None, basefmt=None, bottom=0, **kwargs):
    """stem([x], y): a vertical line from ``bottom`` to each point, with a marker."""
    style = _style(kwargs)
    _ignore("stem", kwargs)
    if "color" not in style:
        for f in (linefmt, markerfmt):
            if f and f[0] in _COLOR_CHARS:
                style["color"] = f[0]
                break
    return _sp.stem(*args, baseline=float(bottom), **style)


def _ref_line(func: str, draw, value, lo, hi, kwargs: Dict[str, Any]):
    style = _style(kwargs)
    ls = _style_token(func, "linestyle", _pop_alias(kwargs, "linestyle", "ls"))
    width = _pop_alias(kwargs, "linewidth", "lw")
    alpha = kwargs.pop("alpha", None)
    if (lo, hi) != (0, 1):
        _ignore(func, {"xmin/xmax" if func == "axhline" else "ymin/ymax": True})
    _ignore(func, kwargs)
    series = draw(_sp._coord(value), color=style.get("color"), label=style["label"])
    if ls is not None:
        series.set_line_style(ls)
    if width is not None:
        series.set_line_width(float(width))
    if alpha is not None:
        series.set_opacity(float(alpha))
    return series


def axhline(y=0, xmin=0, xmax=1, **kwargs):
    """Horizontal line across the axes at ``y`` (full width only)."""
    return _ref_line("axhline", _sp.hline, y, xmin, xmax, kwargs)


def axvline(x=0, ymin=0, ymax=1, **kwargs):
    """Vertical line across the axes at ``x`` (full height only)."""
    return _ref_line("axvline", _sp.vline, x, ymin, ymax, kwargs)


def cla() -> None:
    """Clear the current axes: remove its series."""
    _sp.clear()


def clf() -> None:
    """Clear the current figure: remove the series of every axes in it."""
    fig = _sp._state._current_fig
    if fig is None:
        return
    for ax in fig.axes:
        ax.clear()
        _sp._forget_axes_extent(ax)


# ─── Interactive mode ────────────────────────────────────────────────────────
#
# Like matplotlib: outside interactive mode plot calls only build the figure
# and ``show()`` opens the windows (and blocks).  After ``ion()`` every plot
# call opens / updates its window at once and ``show()`` does not block.
# Spectra windows are separate processes that redraw on their own, so an open
# window always follows ``set_data`` etc.; ``draw`` and ``pause`` open any
# figure not yet on screen, and ``pause`` then waits (handling window events)
# so a plot-update loop runs at the rate the script asks for.

_interactive = False


def ion() -> None:
    """Interactive mode on: plot calls open their window at once, show() does not block."""
    global _interactive
    _interactive = True
    st = _sp._state
    st._deferred.clear()
    for fig in list(st._figures):
        st._show_figure(fig, explicit=False)


def ioff() -> None:
    """Interactive mode off: windows open on show(), which blocks."""
    global _interactive
    _interactive = False


def isinteractive() -> bool:
    return _interactive


def draw() -> None:
    """Open any figure not yet shown; updates already reach open windows."""
    _sp._state._show_all_pending()


def _drain_events(seconds: float) -> None:
    """Wait ``seconds`` while handling backend events (window closed, ...)."""
    import time

    session = _sp._state._session
    if session is None:
        if seconds > 0:
            time.sleep(seconds)
        return
    from ._animation import ipc_sleep

    ipc_sleep(session, max(float(seconds), 0.001))


def pause(interval: float) -> None:
    """Show pending figures, then wait ``interval`` seconds (window events are handled)."""
    draw()
    _drain_events(float(interval))


_fixed_ticks: Dict[Tuple[int, int], List[float]] = {}  # (id(axes), axis) -> positions


def _set_ticks(func: str, axis: int, ticks, labels, kwargs: Dict[str, Any]):
    for k in ("rotation", "fontsize", "ha", "va", "minor"):
        if k in kwargs:
            _ignore(func, {k: True})
            kwargs.pop(k)
    _ignore(func, kwargs)
    ax = _sp._state._axes_to_set()
    key = (id(ax), axis)
    if ticks is None:
        if labels is not None:
            ticks = _fixed_ticks.get(key)
            if ticks is None:
                raise TypeError(f"spectra.pyplot.{func}: labels need tick positions")
        else:
            pos = _fixed_ticks.get(key, [])
            return list(pos), []
    pos = [float(t) for t in _sp._to_list(ticks)]
    names = None if labels is None else [str(n) for n in labels]
    (ax.set_xticks if axis == 0 else ax.set_yticks)(pos, names)
    _fixed_ticks[key] = pos
    return pos, names or []


def xticks(ticks=None, labels=None, **kwargs):
    """Fixed x ticks (and labels); without arguments returns the fixed ticks set before."""
    return _set_ticks("xticks", 0, ticks, labels, kwargs)


def yticks(ticks=None, labels=None, **kwargs):
    """Fixed y ticks (and labels); without arguments returns the fixed ticks set before."""
    return _set_ticks("yticks", 1, ticks, labels, kwargs)


def _set_xticks(ticks, labels=None, **kwargs):
    """Fixed x tick positions (and labels)."""
    _set_ticks("set_xticks", 0, ticks, labels, kwargs)


def _set_yticks(ticks, labels=None, **kwargs):
    """Fixed y tick positions (and labels)."""
    _set_ticks("set_yticks", 1, ticks, labels, kwargs)


def _set_xticklabels(labels, **kwargs):
    """Labels for the x ticks set with ``set_xticks``."""
    _set_ticks("set_xticklabels", 0, None, labels, kwargs)


def _set_yticklabels(labels, **kwargs):
    """Labels for the y ticks set with ``set_yticks``."""
    _set_ticks("set_yticklabels", 1, None, labels, kwargs)


class Colorbar:
    """What :func:`colorbar` returns.  Spectra draws the bar itself:
    ``set_label`` sets the text along it; its ticks are automatic."""

    def __init__(self, ax: Any) -> None:
        self.ax = ax

    def set_label(self, label, **kwargs) -> None:
        """Text along the colorbar."""
        _ignore("colorbar.set_label", kwargs)
        self.ax.set_colorbar_label("" if label is None else str(label))

    def remove(self) -> None:
        self.ax.colorbar(False)


def _axes_of(series):
    """The :class:`spectra.Axes` that ``series`` was drawn on, or None."""
    for fig in _sp._state._figures:
        for ax in getattr(fig, "axes", ()):
            if any(s is series for s in getattr(ax, "series", ())):
                return ax
    return None


def colorbar(mappable=None, cax=None, ax=None, **kwargs) -> Colorbar:
    """Colorbar for ``mappable`` (what ``imshow``, ``scatter(c=...)``, ``contourf`` ...
    return) beside the axes it is on; without it for ``ax``, default the current axes."""
    if cax is not None:
        _ignore("colorbar", {"cax": True})
    label = kwargs.pop("label", None)
    _ignore("colorbar", kwargs)
    kind = getattr(mappable, "_type", None)
    if kind is not None and (kind not in ("image", "contour", "scatter", "scatter3d", "surface")
                             or kind == "scatter" and mappable._color_values is None):
        raise TypeError(f"colorbar(): this {kind} series has no colour scale "
                        "(pass a picture, a contour plot or a scatter(c=values))")
    if ax is not None and not isinstance(ax, Axes):   # a list or an array of axes
        ax = next(iter(getattr(ax, "flat", ax)), None)
    target = _axes_of(mappable) or (
        ax._ax if isinstance(ax, Axes) else _sp._current_axes_any())
    target.colorbar(True)
    if label:
        target.set_colorbar_label(str(label))
    return Colorbar(target)




# ─── Limits, axis state ──────────────────────────────────────────────────────

def _current_limits(which: int) -> Tuple[float, float]:
    """The limits last sent to the current axes (x: 0, y: 1); data bounds before that."""
    ax = _sp._current_axes_any()
    if which == 0 and getattr(ax, "_twin_host", None) is not None:
        ax = ax._twin_host
    lim = getattr(ax, "_xlim" if which == 0 else "_ylim", None)
    if lim is not None:
        return (float(lim[0]), float(lim[1]))
    return _bounds(which)


def _get_xlim() -> Tuple[float, float]:
    """The x limits ``(left, right)`` of the axes."""
    return _current_limits(0)


def _get_ylim() -> Tuple[float, float]:
    """The y limits ``(bottom, top)`` of the axes."""
    return _current_limits(1)


def axis(arg=None, **kwargs):
    """axis() returns ``(xmin, xmax, ymin, ymax)``; axis([xmin, xmax, ymin, ymax]) sets them.

    ``"off"`` / ``False`` hides the grid, border, ticks and axis labels, and
    ``"on"`` / ``True`` shows them again.  ``"tight"`` / ``"auto"`` refit the
    limits to the data.  Spectra has no fixed aspect ratio, so ``"equal"``,
    ``"scaled"``, ``"square"`` and ``"image"`` warn once and change nothing.
    """
    _ignore("axis", kwargs)
    if arg is None:
        return _current_limits(0) + _current_limits(1)
    if isinstance(arg, (str, bool)):
        if arg in ("on", "off", True, False):
            _show_axes(arg in ("on", True))
        elif arg in ("tight", "auto"):
            autoscale()
        else:
            _ignore("axis", {repr(arg): True})
        return _current_limits(0) + _current_limits(1)
    xmin, xmax, ymin, ymax = (_sp._coord(v) for v in arg)
    _sp.xlim(xmin, xmax)
    _sp.ylim(ymin, ymax)
    return xmin, xmax, ymin, ymax


def _set_aspect(aspect, **kwargs) -> None:
    """Only ``"auto"`` exists: the plot area always fills its subplot cell.
    Other values warn once and change nothing."""
    if aspect != "auto":
        _ignore("set_aspect", {repr(aspect): True})


def _invert_xaxis() -> None:
    """Swap the x limits, so values grow to the left.  The limits are then
    fixed (as after ``set_xlim``), so call it after plotting."""
    lo, hi = _current_limits(0)
    _sp.xlim(hi, lo)


def _invert_yaxis() -> None:
    """Swap the y limits, so values grow downwards.  The limits are then
    fixed (as after ``set_ylim``), so call it after plotting."""
    lo, hi = _current_limits(1)
    _sp.ylim(hi, lo)


def tick_params(axis="both", **kwargs) -> None:
    """Accepted for compatibility: tick length, direction, colours and label
    sizes follow the Spectra theme / style.  Each keyword warns once."""
    _ignore("tick_params", kwargs)


def margins(*args, x=None, y=None, tight=None):
    """The padding around the data is fixed at 5 %: returns ``(0.05, 0.05)``;
    values passed in warn once and change nothing."""
    if args or x is not None or y is not None:
        _ignore("margins", {"margins": True})
    return (0.05, 0.05)


def relim(visible_only: bool = False) -> None:
    """Recompute the data extent of the current axes from its line / scatter
    series (after ``set_data`` / ``set_ydata``) and refit the limits."""
    ax = _sp._state._axes_to_set()
    key = (ax._figure_id, ax._index)
    new = None
    complete = True
    for series in ax.series:
        x, y = getattr(series, "_xdata", None), getattr(series, "_ydata", None)
        if x is None or y is None:
            complete = False
            continue
        bx, by = _sp._finite_bounds(x), _sp._finite_bounds(y)
        if bx is None or by is None:
            continue
        if max(abs(bx[0]), abs(bx[1]), abs(by[0]), abs(by[1])) >= 1e11:
            continue  # axhline / axvline reference lines span "everything"
        cur = [bx[0], bx[1], by[0], by[1], bx[2], by[2]]
        new = cur if new is None else _merge_bounds(new, cur)
    prev = _sp._state._axes_bounds.get(key)
    if new is None:
        return
    if not complete and prev is not None:
        new = _merge_bounds(list(prev), new)  # bars, bands ...: keep their extent
    _sp._state._axes_bounds[key] = new
    _sp._apply_fit(ax)


def _merge_bounds(a: List[Any], b: List[Any]) -> List[Any]:
    def lo(p, q):
        return q if p is None else (p if q is None else min(p, q))

    return [min(a[0], b[0]), max(a[1], b[1]), min(a[2], b[2]), max(a[3], b[3]),
            lo(a[4], b[4]), lo(a[5], b[5])]


def _autoscale_view(*args, **kwargs) -> None:
    """Refit the limits to the data extent (see :func:`relim`)."""
    _sp._apply_fit(_sp._state._axes_to_set())


def autoscale(enable: bool = True, axis: str = "both", tight=None) -> None:
    """Recompute the data extent and refit the limits (``relim`` + ``autoscale_view``).

    Limits set with ``xlim`` / ``ylim`` / ``set_xlim`` ... are given up again."""
    if enable:
        ax = _sp._state._axes_to_set()
        _sp._auto_limits(ax, axis if axis in ("x", "y") else "both")
        relim()
        _sp._apply_fit(ax)


def _legend_handles_labels():
    """``(series, labels)`` of the labelled series of the axes."""
    handles = [s for s in _sp._current_axes_any().series if s.label]
    return handles, [s.label for s in handles]


def _set_title(label, **kwargs) -> None:
    """Set the axes title."""
    title(label, **kwargs)


def _show_axes(visible: bool) -> None:
    _sp._current_axes_any().show_axes(visible)


def _set_axis_off() -> None:
    """Hide the grid, border, ticks and axis labels; the title stays."""
    _show_axes(False)


def _set_axis_on() -> None:
    """Draw the grid, border, ticks and axis labels again."""
    _show_axes(True)


# ─── Reference lines and spans ───────────────────────────────────────────────

def _segments(func: str, fixed, lo, hi, horizontal: bool, kwargs: Dict[str, Any]):
    style = _style(kwargs)
    colors = _pop_alias(kwargs, "colors", "color")
    if colors is not None and "color" not in style:
        if not isinstance(colors, (str, tuple)) and len(colors) > 0 \
                and isinstance(colors[0], (str, tuple, list)):
            _ignore(func, {"colors (one per line)": True})
            colors = colors[0]
        style["color"] = colors
    ls = _style_token(func, "linestyle", _pop_alias(kwargs, "linestyles", "linestyle", "ls"))
    width = _pop_alias(kwargs, "linewidth", "linewidths", "lw")
    alpha = kwargs.pop("alpha", None)
    _ignore(func, kwargs)

    def seq(v, n):
        try:
            out = _sp._to_list(v)
        except TypeError:
            out = [_sp._coord(v)]
        return out * n if len(out) == 1 else out

    pos = seq(fixed, 1)
    los, his = seq(lo, len(pos)), seq(hi, len(pos))
    if not len(pos) == len(los) == len(his):
        raise ValueError(f"spectra.pyplot.{func}: positions and limits must have the same length")
    nan = float("nan")
    a: List[float] = []
    b: List[float] = []
    for p, l, h in zip(pos, los, his):
        a.extend([l, h, nan])   # along the line
        b.extend([p, p, nan])   # the fixed coordinate
    xs, ys = (a, b) if horizontal else (b, a)
    return _sp.plot(xs, ys, color=style.get("color"), width=width, label=style["label"],
                    opacity=alpha, linestyle=ls)


def hlines(y, xmin, xmax, **kwargs):
    """Horizontal lines at each ``y`` from ``xmin`` to ``xmax`` (scalars or sequences)."""
    return _segments("hlines", y, xmin, xmax, True, kwargs)


def vlines(x, ymin, ymax, **kwargs):
    """Vertical lines at each ``x`` from ``ymin`` to ``ymax`` (scalars or sequences)."""
    return _segments("vlines", x, ymin, ymax, False, kwargs)


def _span(func: str, lo, hi, across, horizontal: bool, kwargs: Dict[str, Any]):
    style = _style(kwargs)
    face = _pop_alias(kwargs, "facecolor", "fc")
    if face is not None and "color" not in style:
        style["color"] = face
    alpha = kwargs.pop("alpha", None)
    if _band_edges(func, kwargs, None)[0]:
        _ignore(func, {"edgecolor": True})
    if across != (0, 1):
        _ignore(func, {"xmin/xmax" if horizontal else "ymin/ymax": True})
    _ignore(func, kwargs)
    lo, hi = sorted((_sp._coord(lo), _sp._coord(hi)))
    ax = _sp._state._ensure_axes()
    big = _sp._REF_SPAN
    if horizontal:
        series = ax.band([-big, big], [lo, lo], [hi, hi], show_edges=False,
                         fill_opacity=0.25 if alpha is None else float(alpha),
                         label=style["label"])
    else:
        series = ax.band([lo, hi], [-big, -big], [big, big], show_edges=False,
                         fill_opacity=0.25 if alpha is None else float(alpha),
                         label=style["label"])
    _sp._apply_color(series, style.get("color"))
    _sp._state._show_if_pending()
    return series


def axhspan(ymin, ymax, xmin=0, xmax=1, **kwargs):
    """Shade the horizontal band ``ymin..ymax`` across the axes (full width only).

    Translucent by default (``alpha=0.25``) because Spectra draws it with the
    other series, not behind them."""
    return _span("axhspan", ymin, ymax, (xmin, xmax), True, kwargs)


def axvspan(xmin, xmax, ymin=0, ymax=1, **kwargs):
    """Shade the vertical band ``xmin..xmax`` across the axes (full height only).

    Translucent by default (``alpha=0.25``) because Spectra draws it with the
    other series, not behind them."""
    return _span("axvspan", xmin, xmax, (ymin, ymax), False, kwargs)


# ─── Statistics ──────────────────────────────────────────────────────────────

def _datasets(x) -> List[Any]:
    """matplotlib's boxplot / violinplot input: one 1-D dataset, a sequence of
    datasets, or a 2-D array (one dataset per column)."""
    shape = getattr(x, "shape", None)
    if shape is not None and len(shape) == 2:
        return [x[:, i] for i in range(shape[1])]
    if shape is not None and len(shape) == 1:
        return [x]
    data = list(x)
    if data and not hasattr(data[0], "__len__"):
        return [data]
    return data


def _positions(positions, n: int) -> List[float]:
    return [float(i + 1) for i in range(n)] if positions is None else _sp._to_list(positions)


def boxplot(x, positions=None, widths=0.6, labels=None, showfliers=True, **kwargs):
    """Box-and-whisker plot of one dataset, a list of datasets or the columns of a 2-D array.

    Returns ``{"boxes": [series]}``.  ``labels`` / ``tick_labels`` name the boxes on the x axis.
    """
    style = _style(kwargs)
    tick_labels = kwargs.pop("tick_labels", labels)
    sym = kwargs.pop("sym", None)
    if sym == "":
        showfliers = False
    whis = kwargs.pop("whis", None)
    _drop_false(kwargs, "notch", "patch_artist")
    if kwargs.pop("vert", True) is False or kwargs.pop("orientation", "vertical") != "vertical":
        _ignore("boxplot", {"horizontal boxes": True})
    _ignore("boxplot", kwargs)
    data = _datasets(x)
    pos = _positions(positions, len(data))
    series = _sp.boxplot(data, positions=pos, widths=float(widths), color=style.get("color"),
                         label=style["label"], show_outliers=bool(showfliers),
                         whis=1.5 if whis is None else whis)
    if tick_labels is not None:
        xticks(pos, tick_labels)
    return {"boxes": [series]}


def violinplot(dataset, positions=None, widths=0.5, **kwargs):
    """Violin plot of one dataset, a list of datasets or the columns of a 2-D array.

    Returns ``{"bodies": [series]}``.
    """
    style = _style(kwargs)
    points = kwargs.pop("points", None)
    kwargs.pop("showmedians", None)   # the box inside a violin has the median
    _drop_false(kwargs, "showmeans", "showextrema", "bw_method")
    if kwargs.pop("vert", True) is False or kwargs.pop("orientation", "vertical") != "vertical":
        _ignore("violinplot", {"horizontal violins": True})
    _ignore("violinplot", kwargs)
    data = _datasets(dataset)
    series = _sp.violin_plot(data, positions=_positions(positions, len(data)),
                             widths=float(widths), color=style.get("color"),
                             label=style["label"], resolution=int(points or 50))
    return {"bodies": [series]}


def hist2d(x, y, bins=10, range=None, density=False, cmap=None, vmin=None, vmax=None,
           **kwargs):
    """2-D histogram drawn as an image; returns ``(h, xedges, yedges, image)``.

    ``bins`` is an int or ``(nx, ny)``; ``range`` is ``[[xmin, xmax], [ymin, ymax]]``.
    ``h[i][j]`` counts the points in x bin ``i`` and y bin ``j`` (as NumPy's
    ``histogram2d``; a NumPy array when NumPy is installed).
    """
    for k in ("weights", "cmin", "cmax", "norm"):
        if k in kwargs:
            _ignore("hist2d", {k: kwargs.pop(k)})
    label = kwargs.pop("label", "")
    _ignore("hist2d", kwargs)
    xs, ys = _sp._to_list(x), _sp._to_list(y)
    if len(xs) != len(ys):
        raise ValueError(f"x and y must have same length ({len(xs)} vs {len(ys)})")
    if isinstance(bins, int):
        nx = ny = int(bins)
    else:
        nx, ny = (int(b) for b in bins)
    if nx < 1 or ny < 1:
        raise ValueError("spectra.pyplot.hist2d: bins must be >= 1")
    pts = [(a, b) for a, b in zip(xs, ys) if math.isfinite(a) and math.isfinite(b)]
    if range is not None:
        (x0, x1), (y0, y1) = ((float(v) for v in r) for r in range)
    elif pts:
        x0, x1 = min(p[0] for p in pts), max(p[0] for p in pts)
        y0, y1 = min(p[1] for p in pts), max(p[1] for p in pts)
    else:
        x0, x1, y0, y1 = 0.0, 1.0, 0.0, 1.0
    if x1 == x0:
        x0, x1 = x0 - 0.5, x1 + 0.5
    if y1 == y0:
        y0, y1 = y0 - 0.5, y1 + 0.5
    counts = [[0.0] * ny for _ in builtins_range(nx)]
    for a, b in pts:
        if not (x0 <= a <= x1 and y0 <= b <= y1):
            continue
        i = min(int((a - x0) / (x1 - x0) * nx), nx - 1)
        j = min(int((b - y0) / (y1 - y0) * ny), ny - 1)
        counts[i][j] += 1.0
    if density:
        total = sum(sum(row) for row in counts)
        cell = ((x1 - x0) / nx) * ((y1 - y0) / ny)
        if total > 0:
            counts = [[c / (total * cell) for c in row] for row in counts]
    xedges = [x0 + (x1 - x0) * i / nx for i in builtins_range(nx + 1)]
    yedges = [y0 + (y1 - y0) * j / ny for j in builtins_range(ny + 1)]
    # Image rows are y bins (bottom row first with origin="lower"), columns x bins.
    grid = [[counts[i][j] for i in builtins_range(nx)] for j in builtins_range(ny)]
    image = _sp.imshow(grid, cmap=cmap, vmin=vmin, vmax=vmax, extent=[x0, x1, y0, y1],
                       origin="lower", interpolation="nearest", label=label)
    try:
        import numpy as np

        return np.array(counts), np.array(xedges), np.array(yedges), image
    except ImportError:
        return counts, xedges, yedges, image


def _uniform_edges(v, n: int, what: str) -> Tuple[float, float]:
    """Outer edges of ``n`` cells given ``n`` centres or ``n + 1`` edges on a regular grid."""
    vals = _sp._to_list(v)
    if len(vals) not in (n, n + 1) or len(vals) < 2 and len(vals) == n and n > 1:
        raise ValueError(f"spectra.pyplot.pcolormesh: {what} has {len(vals)} values for {n} cells")
    if len(vals) == 1:
        return vals[0] - 0.5, vals[0] + 0.5
    steps = [b - a for a, b in zip(vals, vals[1:])]
    step = (vals[-1] - vals[0]) / (len(vals) - 1)
    if step == 0 or any(abs(s - step) > 1e-6 * abs(step) + 1e-12 for s in steps):
        raise _unsupported("pcolormesh on a non-uniform grid",
                           "resample to a regular grid, or use contourf()")
    if len(vals) == n + 1:
        return vals[0], vals[-1]
    return vals[0] - step / 2, vals[-1] + step / 2


def pcolormesh(*args, cmap=None, vmin=None, vmax=None, alpha=None, **kwargs):
    """pcolormesh(C) or pcolormesh(X, Y, C) on a regular (evenly spaced) grid.

    Drawn as an image with row 0 at the bottom, like matplotlib.  ``X`` / ``Y``
    are cell centres or cell edges, 1-D or 2-D (``meshgrid``).  A non-uniform
    grid raises ``NotImplementedError``.
    """
    for k in ("rasterized", "snap"):
        kwargs.pop(k, None)
    if kwargs.get("shading") in (None, "auto", "flat", "nearest"):
        kwargs.pop("shading", None)
    if str(kwargs.get("edgecolors")).lower() in ("none", "face"):
        kwargs.pop("edgecolors", None)
    label = kwargs.pop("label", "")
    _ignore("pcolormesh", kwargs)
    if len(args) == 1:
        return _sp.imshow(args[0], cmap=cmap, vmin=vmin, vmax=vmax, origin="lower",
                          interpolation="nearest", label=label, alpha=alpha)
    if len(args) != 3:
        raise TypeError("pcolormesh() takes (C) or (X, Y, C)")
    X, Y, C = args
    rows = len(C)
    cols = len(C[0]) if rows else 0
    if getattr(X, "ndim", 1) == 2:
        X = X[0]
    elif len(X) and hasattr(X[0], "__len__"):
        X = X[0]
    if getattr(Y, "ndim", 1) == 2:
        Y = Y[:, 0]
    elif len(Y) and hasattr(Y[0], "__len__"):
        Y = [r[0] for r in Y]
    x0, x1 = _uniform_edges(X, cols, "X")
    y0, y1 = _uniform_edges(Y, rows, "Y")
    return _sp.imshow(C, cmap=cmap, vmin=vmin, vmax=vmax, extent=[x0, x1, y0, y1],
                      origin="lower", interpolation="nearest", label=label, alpha=alpha)


def _polygon_envelope(xs: List[float], ys: List[float]):
    """Lowest and highest boundary point of a closed polygon at each vertex x."""
    import bisect

    n = len(xs)
    cuts = sorted(set(xs))
    lower = [math.inf] * len(cuts)
    upper = [-math.inf] * len(cuts)
    for i in builtins_range(n):
        xa, ya, xb, yb = xs[i], ys[i], xs[(i + 1) % n], ys[(i + 1) % n]
        if xa > xb:
            xa, ya, xb, yb = xb, yb, xa, ya
        first = bisect.bisect_left(cuts, xa)
        last = bisect.bisect_right(cuts, xb)
        for k in builtins_range(first, last):
            cx = cuts[k]
            if xb == xa:
                lo, hi = min(ya, yb), max(ya, yb)
            else:
                lo = hi = ya + (yb - ya) * (cx - xa) / (xb - xa)
            lower[k] = min(lower[k], lo)
            upper[k] = max(upper[k], hi)
    return cuts, lower, upper


def fill(*args, **kwargs):
    """fill(x, y, [color]): fill the polygon with corners ``(x[i], y[i])``.

    Exact for shapes that a vertical line crosses at most twice (convex
    polygons, areas under a curve); any other shape is filled between its
    lowest and highest edge.  Returns a list with the band series.
    """
    style = _style(kwargs)
    face = _pop_alias(kwargs, "facecolor", "fc")
    if face is not None and "color" not in style:
        style["color"] = face
    alpha = kwargs.pop("alpha", None)
    edges, width = _band_edges("fill", kwargs, style.get("color"))
    kwargs.pop("closed", None)
    _ignore("fill", kwargs)
    out = []
    for x, y, fmt in _split_plot_args(args):
        if x is None:
            raise TypeError("fill() needs x and y")
        color = style.get("color")
        if fmt and color is None:
            color = _parse_fmt(fmt)[0]
        xs, ys = _sp._to_list(x), _sp._to_list(y)
        if len(xs) != len(ys):
            raise ValueError(f"x and y must have same length ({len(xs)} vs {len(ys)})")
        if len(xs) < 3:
            raise ValueError("fill() needs at least 3 points")
        cuts, lower, upper = _polygon_envelope(xs, ys)
        out.append(_sp.fill_between(cuts, lower, upper, color=color,
                                    alpha=1.0 if alpha is None else float(alpha),
                                    label=style["label"], edges=edges, edge_width=width))
    return out


# ─── Colormaps ───────────────────────────────────────────────────────────────

class Colormap:
    """A built-in colormap, as returned by :func:`get_cmap`: pass it as ``cmap=``,
    or call it for colours, ``plt.cm.viridis(0.5)``."""

    N = 256

    def __init__(self, name: str) -> None:
        self.name = str(name)

    def reversed(self) -> "Colormap":
        name = self.name
        return Colormap(name[:-2] if name.endswith("_r") else name + "_r")

    def __call__(self, X, alpha=None):
        """RGBA colours for values in 0..1 (or for integers: entries 0..255 of the map).

        A number gives a tuple; an array gives an array with four columns (without
        NumPy: a list of tuples).  NaN is transparent.
        """
        entries = self._entries(1.0 if alpha is None else float(alpha))
        last = self.N - 1

        def color(v):
            if v != v:
                return (0.0, 0.0, 0.0, 0.0)
            i = v if isinstance(v, int) else math.floor(min(max(v, -1.0), 2.0) * self.N)
            return entries[min(max(int(i), 0), last)]

        try:
            import numpy as np
        except ImportError:
            return color(X) if isinstance(X, (int, float)) else [color(v) for v in X]
        x = np.asarray(X)
        if x.ndim == 0:
            return color(x.item())
        table = np.array(entries + [(0.0, 0.0, 0.0, 0.0)])
        if x.dtype.kind in "iub":
            return table[np.clip(x.astype(np.int64), 0, last)]
        x = x.astype(np.float64)
        index = np.where(np.isnan(x), 0.0, np.clip(x, -1.0, 2.0) * self.N)
        return table[np.where(np.isnan(x), last + 1,
                              np.clip(np.floor(index), 0, last)).astype(np.int64)]

    def _entries(self, alpha: float) -> List[Tuple[float, float, float, float]]:
        from ._colormap_tables import TABLES

        name = self.name.lower()
        flipped = name.endswith("_r")
        name = name[:-2] if flipped else name
        rgb = bytes.fromhex(TABLES["gray" if name in ("grey", "grayscale", "greyscale") else name])
        out = [(rgb[i] / 255.0, rgb[i + 1] / 255.0, rgb[i + 2] / 255.0, alpha)
               for i in builtins_range(0, len(rgb), 3)]
        return out[::-1] if flipped else out

    def __repr__(self) -> str:
        return f"Colormap({self.name!r})"


def get_cmap(name=None, lut=None) -> Colormap:
    """The colormap ``name`` (default "viridis") as an object to pass as ``cmap=``."""
    if lut is not None:
        _ignore("get_cmap", {"lut": lut})
    if isinstance(name, Colormap):
        return name
    return Colormap("viridis" if name is None else getattr(name, "name", name))


class _Colormaps:
    """``plt.cm``: the built-in colormaps by name, ``plt.cm.viridis``."""

    get_cmap = staticmethod(get_cmap)

    def __getattr__(self, name: str) -> Colormap:
        from ._colormap_tables import TABLES

        if name.lower().removesuffix("_r") not in TABLES:
            raise _unsupported(f"pyplot.cm.{name}", "there are " + ", ".join(sorted(TABLES)))
        return Colormap(name)


cm = _Colormaps()


# ─── Settings ────────────────────────────────────────────────────────────────

class _RcParams(dict):
    """matplotlib's settings.  Those in ``_DEFAULTS`` have an effect on what is drawn
    afterwards; any other warns once and is only stored."""

    _DEFAULTS = {
        "figure.figsize": (_sp.DEFAULT_WINDOW_WIDTH / _DEFAULT_DPI,
                           _sp.DEFAULT_WINDOW_HEIGHT / _DEFAULT_DPI),
        "figure.dpi": _DEFAULT_DPI,
        "savefig.dpi": "figure",
        "lines.linewidth": 2.0,
        "lines.markersize": 6.0,
        "font.size": 10.0,
    }

    def __missing__(self, key: str):
        return self._DEFAULTS[key]

    def __setitem__(self, key: str, value) -> None:
        if key not in self._DEFAULTS:
            _ignore("rcParams", {key: value})
        super().__setitem__(key, value)

    def update(self, *args, **kwargs) -> None:
        for key, value in dict(*args, **kwargs).items():
            self[key] = value


rcParams = _RcParams()

_RC_ALIASES = {"lw": "linewidth", "ms": "markersize"}


def rc(group, **kwargs) -> None:
    """Set several rcParams of a group: ``rc("lines", linewidth=2)``."""
    for name in (group,) if isinstance(group, str) else group:
        rcParams.update({f"{name}.{_RC_ALIASES.get(k, k)}": v for k, v in kwargs.items()})


def rcdefaults() -> None:
    """Forget the rcParams that were set."""
    rcParams.clear()


@contextlib.contextmanager
def rc_context(rc=None, fname=None):
    """rcParams that hold inside a ``with`` block."""
    if fname is not None:
        _ignore("rc_context", {"fname": fname})
    before = dict(rcParams)
    try:
        rcParams.update(rc or {})
        yield
    finally:
        rcParams.clear()
        dict.update(rcParams, before)


def _apply_rc(ax) -> None:
    """The rcParams in the look of a new axes."""
    values: Dict[str, Any] = {}
    if "lines.linewidth" in rcParams:
        values["default_line_width"] = float(rcParams["lines.linewidth"])
    if "lines.markersize" in rcParams:
        values["default_marker_size"] = float(rcParams["lines.markersize"])
    if "font.size" in rcParams:
        # Spectra's own sizes stand for matplotlib's default of 10.
        scale = float(rcParams["font.size"]) / 10.0
        values.update(label_size=15.0 * scale, title_size=18.0 * scale, tick_size=13.0 * scale)
    if values:
        ax.set(**values)


_sp._state._axes_made = _apply_rc


# ─── Window policy ───────────────────────────────────────────────────────────

_F = TypeVar("_F", bound=Callable[..., Any])


def _deferring(fn: _F) -> _F:
    """Run ``fn`` so that figures it creates open no window before show()
    (unless interactive mode is on)."""

    @functools.wraps(fn)
    def call(*args, **kwargs):
        if _interactive:
            return fn(*args, **kwargs)
        st = _sp._state
        st._defer_new += 1
        try:
            return fn(*args, **kwargs)
        finally:
            st._defer_new -= 1

    return call  # type: ignore[return-value]


_EAGER = {"show", "draw", "pause", "ion", "ioff", "isinteractive", "close", "get_cmap",
          "rc", "rc_context", "rcdefaults"}

for _name in __all__:
    _obj = globals().get(_name)
    if inspect.isfunction(_obj) and _name not in _EAGER:
        globals()[_name] = _deferring(_obj)
for _name in ("relim", "autoscale"):
    globals()[_name] = _deferring(globals()[_name])
del _name, _obj


# ─── Axes wrapper ─────────────────────────────────────────────────────────────

def _method(fn: _F, name: Optional[str] = None) -> _F:
    """``fn`` (a function acting on the current axes) as an :class:`Axes` method.

    Keeps the docstring and signature, so ``help(ax.plot)``, ``dir(ax)`` and
    editor completion work.
    """

    @functools.wraps(fn)
    def method(self, *args, **kwargs):
        self._activate()
        return fn(*args, **kwargs)

    method.__name__ = name or fn.__name__.lstrip("_")
    method.__qualname__ = f"Axes.{method.__name__}"
    try:
        sig = inspect.signature(fn)
        self_param = inspect.Parameter("self", inspect.Parameter.POSITIONAL_OR_KEYWORD)
        method.__signature__ = sig.replace(  # type: ignore[attr-defined]
            parameters=[self_param, *sig.parameters.values()])
    except (TypeError, ValueError):  # pragma: no cover
        pass
    del method.__wrapped__  # the signature above already has ``self``
    return method  # type: ignore[return-value]


def _missing(name: str, hint: str = ""):
    def method(self, *args, **kwargs):
        raise _unsupported(f"Axes.{name}", hint)

    method.__name__ = name
    method.__qualname__ = f"Axes.{name}"
    method.__doc__ = f"Not supported yet: raises ``NotImplementedError``. {hint}".rstrip()
    return method


class Axes:
    """matplotlib-like wrapper around a Spectra axes (see :func:`subplots`).

    Every method draws into this axes and makes it the current one.
    """

    def __init__(self, figure: "Figure", axes: Any, key: Tuple[int, int, int]) -> None:
        self.figure = figure
        self._ax = axes
        self._key = key

    def _activate(self) -> None:
        st = _sp._state
        self.figure._current = self
        st._current_fig = self.figure._fig
        st._current_axes = self._ax
        st._current_axes3d = None
        st._current_axes_key = self._key

    # Plotting
    plot = _method(plot)
    scatter = _method(scatter)
    step = _method(step)
    stairs = _method(stairs)
    bar = _method(bar)
    barh = _method(barh)
    hist = _method(hist)
    hist2d = _method(hist2d)
    errorbar = _method(errorbar)
    fill_between = _method(fill_between)
    fill = _method(fill)
    stem = _method(stem)
    boxplot = _method(boxplot)
    violinplot = _method(violinplot)
    bar_label = _method(bar_label)
    stackplot = _method(stackplot)
    clabel = _method(clabel)
    imshow = _method(imshow)
    pcolormesh = _method(pcolormesh)
    contour = _method(contour)
    contourf = _method(contourf)
    semilogx = _method(semilogx)
    semilogy = _method(semilogy)
    loglog = _method(loglog)
    axhline = _method(axhline)
    axvline = _method(axvline)
    axhspan = _method(axhspan)
    axvspan = _method(axvspan)
    hlines = _method(hlines)
    vlines = _method(vlines)
    text = _method(text)
    annotate = _method(annotate)

    # Labels, limits, scales, ticks
    set_xlabel = _method(xlabel, "set_xlabel")
    set_ylabel = _method(ylabel, "set_ylabel")
    set_title = _method(_set_title)
    legend = _method(legend)
    grid = _method(grid)
    set_xlim = _method(xlim, "set_xlim")
    set_ylim = _method(ylim, "set_ylim")
    get_xlim = _method(_get_xlim)
    get_ylim = _method(_get_ylim)
    axis = _method(axis)
    set_xscale = _method(xscale, "set_xscale")
    set_yscale = _method(yscale, "set_yscale")
    set_aspect = _method(_set_aspect)
    invert_xaxis = _method(_invert_xaxis)
    invert_yaxis = _method(_invert_yaxis)
    set_xticks = _method(_set_xticks)
    set_yticks = _method(_set_yticks)
    set_xticklabels = _method(_set_xticklabels)
    set_yticklabels = _method(_set_yticklabels)
    tick_params = _method(tick_params)
    margins = _method(margins)
    relim = _method(relim)
    autoscale = _method(autoscale)
    autoscale_view = _method(_autoscale_view)
    set_axis_off = _method(_set_axis_off)
    set_axis_on = _method(_set_axis_on)
    get_legend_handles_labels = _method(_legend_handles_labels, "get_legend_handles_labels")
    cla = _method(cla)
    clear = _method(cla, "clear")

    # Known matplotlib features Spectra does not have yet.
    pie = _missing("pie", "use bar() / barh()")
    quiver = _missing("quiver")
    streamplot = _missing("streamplot")
    hexbin = _missing("hexbin", "use hist2d()")
    table = _missing("table")
    twiny = _missing("twiny", "only twinx() exists")
    inset_axes = _missing("inset_axes")
    secondary_xaxis = _missing("secondary_xaxis")
    secondary_yaxis = _missing("secondary_yaxis", "use twinx()")
    add_patch = _missing("add_patch", "use fill(), axhspan() or axvspan()")
    add_artist = _missing("add_artist")

    def set(self, **kwargs) -> None:
        """Set several properties at once: ``ax.set(title=..., xlabel=..., xlim=(0, 1))``.

        Each keyword ``name`` calls ``set_<name>``; unknown ones warn once.
        """
        for key, value in kwargs.items():
            setter = getattr(self, f"set_{key}", None)
            if setter is None or key.startswith("_"):
                _ignore("Axes.set", {key: value})
            else:
                setter(value)

    def label_outer(self, *args, **kwargs) -> None:
        """Accepted and ignored: ``subplots(sharex=True, sharey=True)`` keeps the tick
        labels on the outer axes only."""

    def twinx(self) -> "Axes":
        """A second y axis on the right, sharing this axes' x axis (matplotlib's twinx)."""
        return twinx(self)

    def get_figure(self) -> "Figure":
        """The :class:`Figure` this axes belongs to."""
        return self.figure

    @property
    def lines(self) -> List[Any]:
        """The line series of this axes, in drawing order."""
        return [s for s in self._ax.series if s.series_type == "line"]

    @property
    def spines(self):
        raise _unsupported("Axes.spines", "the frame follows the Spectra theme / style")

    @property
    def xaxis(self):
        raise _unsupported("Axes.xaxis", "use set_xticks() / set_xscale()")

    @property
    def yaxis(self):
        raise _unsupported("Axes.yaxis", "use set_yticks() / set_yscale()")

    @property
    def spectra_axes(self):
        """The underlying :class:`spectra.Axes`."""
        return self._ax


# ─── 3D axes ─────────────────────────────────────────────────────────────────

class Axes3D(Axes):
    """The axes of ``subplots(subplot_kw={"projection": "3d"})``."""

    def _activate(self) -> None:
        super()._activate()
        _sp._state._current_axes = None
        _sp._state._current_axes3d = self._ax

    @_method
    def plot(xs, ys, zs=0, *fmt, **kwargs):  # noqa: N805 (_method adds self)
        """plot(x, y, z, [fmt]): a line, or markers only with a format such as "o"."""
        style = _style(kwargs)
        width = _pop_alias(kwargs, "linewidth", "lw")
        size = _pop_alias(kwargs, "markersize", "ms")
        linestyle = _pop_alias(kwargs, "linestyle", "ls")
        marker = kwargs.pop("marker", None)
        alpha = kwargs.pop("alpha", None)
        _ignore("Axes3D.plot", kwargs)
        color, fmarker, line = _parse_fmt(fmt[0]) if fmt else (None, None, None)
        style.setdefault("color", color)
        marker = _style_token("Axes3D.plot", "marker", fmarker if marker is None else marker)
        zs = _spread(zs, xs)
        if fmarker is not None and line is None and linestyle is None:
            series = _sp.scatter3(xs, ys, zs, size=6.0 if size is None else size, **style)
        else:
            line = _style_token("Axes3D.plot", "linestyle", linestyle or line or "-")
            if line != "-":
                _ignore("Axes3D.plot", {f"linestyle {line!r}": True})   # drawn solid
            if marker is not None:
                _ignore("Axes3D.plot", {"marker (on a line)": True})
                marker = None
            series = _sp.plot3(xs, ys, zs, width=width, **style)
        _sp._apply_series_style(series, opacity=alpha, marker=marker)
        return [series]

    plot3D = plot

    @_method
    def scatter(xs, ys, zs=0, zdir="z", s=20, c=None, depthshade=True, **kwargs):  # noqa: N805
        """scatter(x, y, z): markers; ``c`` is a colour or one number per point."""
        style = _style(kwargs)
        cmap, vmin, vmax = (kwargs.pop(k, None) for k in ("cmap", "vmin", "vmax"))
        marker = _style_token("Axes3D.scatter", "marker", kwargs.pop("marker", None))
        alpha = kwargs.pop("alpha", None)
        if zdir != "z":
            _ignore("Axes3D.scatter", {"zdir": zdir})
        if not isinstance(s, (int, float)):
            _ignore("Axes3D.scatter", {"s (per-point sizes)": True})
            s = 20
        _ignore("Axes3D.scatter", kwargs)
        values = None if c is None or isinstance(c, (str, tuple)) else _color_values(c)
        if values is None and c is not None:
            style.setdefault("color", c)
        series = _sp.scatter3(xs, ys, _spread(zs, xs), size=max(1.0, math.sqrt(float(s))),
                              depthshade=bool(depthshade), **style)
        with _removed_on_error(_sp._state._current_axes3d, series):
            _sp._apply_series_style(series, opacity=alpha, marker=marker)
            if values is not None:
                series.set_color_values(values)
                series.set_colormap("viridis" if cmap is None else cmap)
                if vmin is not None and vmax is not None:
                    series.set_colormap_range(vmin, vmax)
        return series

    scatter3D = scatter

    @_method
    def plot_surface(X, Y, Z, cmap=None, vmin=None, vmax=None, **kwargs):  # noqa: N805
        """plot_surface(X, Y, Z): a surface, coloured by height with ``cmap=``."""
        style = _style(kwargs)
        alpha = kwargs.pop("alpha", None)
        edges = _band_edges("Axes3D.plot_surface", kwargs, "k")[0]
        for k in ("antialiased", "rstride", "cstride", "rcount", "ccount", "shade"):
            kwargs.pop(k, None)   # the surface is drawn with every point
        _ignore("Axes3D.plot_surface", kwargs)
        if (vmin is None) != (vmax is None):
            values = _sp._finite_bounds(_sp._to_list(_sp._flat(Z))) or (0.0, 1.0)
            vmin, vmax = (values[0] if vmin is None else vmin), (values[1] if vmax is None else vmax)
        series = _sp.surf(X, Y, Z, cmap=cmap, vmin=vmin, vmax=vmax, edges=edges, **style)
        if not style.get("label"):
            series.set_label("")   # surf() calls it "surface"
        if alpha is not None:
            series.set_opacity(float(alpha))
        return series

    def set_zlabel(self, label: str, **kwargs) -> None:
        """Set the z axis label."""
        _ignore("Axes3D.set_zlabel", kwargs)
        self._ax.set(zlabel=str(label))

    def set_zlim(self, *args, **kwargs):
        """Set the z limits of the axes."""
        self._activate()
        lo, hi = _limits(args, kwargs, "bottom", "top", self.get_zlim)
        _ignore("Axes3D.set_zlim", kwargs)
        self._ax.set_zlim(lo, hi)
        _sp._mark_manual_limits(self._ax, "z")
        self._zlim = (lo, hi)
        return lo, hi

    def get_zlim(self) -> Tuple[float, float]:
        """The z limits set with ``set_zlim``, or the range of the data."""
        if getattr(self, "_zlim", None) is not None:
            return self._zlim
        b = _sp._state._axes_bounds.get((self._ax._figure_id, self._ax._index))
        return (0.0, 1.0) if b is None or b[4] is None else (b[4], b[5])

    def view_init(self, elev=None, azim=None, roll=None) -> None:
        """Turn the camera: ``elev`` and ``azim`` in degrees, as in matplotlib."""
        if roll:
            _ignore("Axes3D.view_init", {"roll": roll})
        self._ax.set(camera_elevation=30.0 if elev is None else float(elev),
                     camera_azimuth=-60.0 if azim is None else float(azim))

    def set_box_aspect(self, *args, **kwargs) -> None:
        """The box is always a cube: warns once and changes nothing."""
        _ignore("Axes3D.set_box_aspect", {"aspect": args})

    plot_wireframe = _missing("plot_wireframe", "use plot_surface(edgecolor=\"k\")")
    plot_trisurf = _missing("plot_trisurf")
    bar3d = _missing("bar3d")


def _spread(zs, xs):
    """``zs`` for each point of ``xs`` (one number stands for all)."""
    return [float(zs)] * len(xs) if isinstance(zs, (int, float)) else zs


# What only a flat axes has must not add one on top of the 3D axes.
for _name in ("step", "stairs", "bar", "barh", "hist", "hist2d", "errorbar", "fill_between",
              "fill", "stem", "boxplot", "violinplot", "bar_label", "stackplot", "clabel",
              "imshow", "pcolormesh", "contour", "contourf", "semilogx", "semilogy", "loglog",
              "axhline", "axvline", "axhspan", "axvspan", "hlines", "vlines", "text",
              "annotate", "set_xscale", "set_yscale", "set_xticks", "set_yticks",
              "set_xticklabels", "set_yticklabels", "relim", "autoscale", "autoscale_view",
              "twinx"):
    setattr(Axes3D, _name, _missing(f"{_name}", "on 3D axes"))
del _name

"""Series proxy — lightweight handle to a data series within a figure."""

from __future__ import annotations

import math
import struct
from typing import TYPE_CHECKING, List, Union

from . import _protocol as P
from . import _codec as codec
from . import _codec_fb
from . import _samples
from ._doc_schema import SERIES_TABLES

if TYPE_CHECKING:
    from ._session import Session


# Series types whose data is not interleaved x, y: they are added with their
# kind state and SeriesData samples (see _axes.Axes), so set_data / append do
# not apply to them.
STATS_SERIES_TYPES = frozenset({"bar", "histogram", "band", "stem", "box", "violin"})


def _numpy():
    """The numpy module, or None when it is not installed (numpy is optional)."""
    try:
        import numpy as np
    except ImportError:
        return None
    return np


def _to_float_list(data: Union[List[float], "object"]) -> List[float]:
    """Convert data to a list of floats, as plot() does."""
    from ._easy import _to_list

    return _to_list(data)


def _unmasked(np, arr):
    """A masked array as a plain one, with NaN (NaT) for its masked values: those
    are gaps in the data.  Any other array as it is."""
    if not isinstance(arr, np.ma.MaskedArray):
        return arr
    if arr.dtype.kind in "Mm":
        return arr.filled(np.array("NaT", dtype=arr.dtype))
    if arr.dtype.kind in "biu":
        arr = arr.astype(np.float64)
    return arr.filled(np.nan)


def _check_1d_ndarray(arr, name: str = "array"):
    """Reject multi-dimensional NumPy arrays instead of silently flattening them."""
    if arr.ndim > 1:
        raise ValueError(
            f"{name} must be 1-D, got {arr.ndim}-D array with shape {arr.shape}"
        )


def _validate_1d_lengths(*named_arrays) -> None:
    """Pre-validate 1-D shapes and matching lengths before mutating backend state."""
    np = _numpy()
    lengths = []
    for name, data in named_arrays:
        if np is not None and isinstance(data, np.ndarray):
            _check_1d_ndarray(data, name)
            lengths.append((name, data.shape[0] if data.ndim == 1 else 1))
        elif hasattr(data, "__len__"):
            lengths.append((name, len(data)))
    if len(lengths) >= 2:
        n0, l0 = lengths[0]
        for ni, li in lengths[1:]:
            if li != l0:
                raise ValueError(f"{n0} and {ni} must have same length ({l0} vs {li})")


def _as_float64(data):
    """``data`` as a 1-D float64 NumPy array, or None (no numpy / not numeric).

    Dates and durations become seconds, as in plot(): their own unit differs
    from array to array."""
    np = _numpy()
    if np is None:
        return None
    from ._easy import _numpy_to_array

    if isinstance(data, np.ndarray):
        _check_1d_ndarray(data)
        return _numpy_to_array(np, data)
    try:
        to_numpy = getattr(data, "to_numpy", None)   # pandas, polars
        arr = np.asarray(to_numpy() if callable(to_numpy) else data)
    except (TypeError, ValueError):
        return None
    _check_1d_ndarray(arr)
    try:
        return _numpy_to_array(np, arr)
    except (TypeError, ValueError):
        return None


def _as_samples(data):
    """As ``_as_float64``, but float32 arrays stay as they are: they need no
    conversion to be sent."""
    np = _numpy()
    if np is not None and isinstance(data, np.ndarray) and data.dtype == np.float32:
        _check_1d_ndarray(data)
        return _unmasked(np, data).reshape(-1)
    return _as_float64(data)


def _interleave_xy(
    x: Union[List[float], "object"],
    y: Union[List[float], "object"],
) -> List[float]:
    """Interleave x and y into [x0, y0, x1, y1, ...] (pure-Python fallback)."""
    xf = _to_float_list(x)
    yf = _to_float_list(y)
    if len(xf) != len(yf):
        raise ValueError(f"x and y must have same length ({len(xf)} vs {len(yf)})")
    result = [0.0] * (2 * len(xf))
    result[0::2] = xf
    result[1::2] = yf
    return result


def _try_interleave_numpy(
    x: Union[List[float], "object"],
    y: Union[List[float], "object"],
):
    """Two NumPy arrays interleaved into one float64 array, or None.

    None when numpy is missing, either input is not an ndarray or the lengths
    differ (the caller then falls back to the list path, which reports the
    mismatch).  Series.append() converts inputs to float64 arrays first whenever
    numpy is installed, so a multi-million-point append costs one vectorised
    copy instead of a Python loop.
    """
    np = _numpy()
    if np is None or not isinstance(x, np.ndarray) or not isinstance(y, np.ndarray):
        return None
    _check_1d_ndarray(x, "x")
    _check_1d_ndarray(y, "y")
    if x.size != y.size:
        return None
    out = np.empty((x.size, 2), dtype=np.float64)
    out[:, 0] = x.reshape(-1)
    out[:, 1] = y.reshape(-1)
    return out.ravel()


def _float32_exact(v: float) -> bool:
    try:
        return struct.unpack("<f", struct.pack("<f", v))[0] == v
    except (OverflowError, struct.error):
        return False


def _choose_data_origin(values) -> float:
    """Origin that keeps ``values`` well within float32 when stored as offsets.

    Python port of ``detail::choose_data_origin`` (src/core/data_origin.hpp):
    0 while float32 holds the values well relative to their spread, otherwise
    the centre of their range (e.g. for epoch timestamps).
    """
    lo = hi = 0.0
    found = False
    try:
        import numpy as np

        if isinstance(values, np.ndarray):
            v = values if values.dtype == np.float32 else np.asarray(values, dtype=np.float64)
            if v.size:
                lo, hi, found = float(v.min()), float(v.max()), True
                if not (math.isfinite(lo) and math.isfinite(hi)):
                    v = v[np.isfinite(v)]
                    found = v.size > 0
                    lo, hi = (float(v.min()), float(v.max())) if found else (0.0, 0.0)
            values = ()
    except ImportError:
        pass
    for v in values:
        v = float(v)
        if not math.isfinite(v):
            continue
        lo = min(lo, v) if found else v
        hi = max(hi, v) if found else v
        found = True
    if not found:
        return 0.0
    rng = hi - lo
    if max(abs(lo), abs(hi)) <= 64.0 * rng:
        return 0.0
    if rng == 0.0 and _float32_exact(lo):
        return 0.0
    return lo + 0.5 * rng


def _choose_stream_origin(first_value: float) -> float:
    """Port of ``detail::choose_stream_origin``: values >= 1000 become the origin."""
    v = float(first_value)
    if not math.isfinite(v) or abs(v) < 1000.0:
        return 0.0
    return v


def _shift(values, origin: float):
    """``values - origin`` in double precision (list or float64 numpy array)."""
    try:
        import numpy as np

        if isinstance(values, np.ndarray):
            if origin == 0.0 and values.dtype == np.float32:
                return values
            arr = np.asarray(values, dtype=np.float64)
            return arr - origin if origin != 0.0 else arr
    except ImportError:
        pass
    vals = [float(v) for v in values]
    return [v - origin for v in vals] if origin != 0.0 else vals


def _grid_lines(values, tolerance: float) -> List[float]:
    """The distinct values in order; a value that is at most @p tolerance above
    the one before it is dropped."""
    np = _numpy()
    if np is not None:
        lines = np.unique(np.asarray(values, dtype=np.float64))
        return lines[np.append([True] * bool(lines.size), np.diff(lines) > tolerance)].tolist()
    out: List[float] = []
    last = 0.0
    for v in sorted(map(float, values)):
        if not out or v - last > tolerance:
            out.append(v)
        last = v
    return out


def _surface_grid(x, y):
    """The x of the columns and the y of the rows of the grid that raveled points
    form: their distinct values.  Where those give more cells than there are
    points, values that differ by a rounding error (1e-9 of the span) are one."""
    ux, uy = _grid_lines(x, 0.0), _grid_lines(y, 0.0)
    if len(ux) * len(uy) > len(x):
        ux, uy = (_grid_lines(v, 1e-9 * (u[-1] - u[0])) for v, u in ((x, ux), (y, uy)))
    return ux, uy


def _refuse_loose_points(ux, uy, count: int) -> None:
    """ValueError when @p count points fill half of the cells of a grid at most."""
    if len(ux) * len(uy) > 1 and len(ux) * len(uy) >= 2 * count:
        raise ValueError(
            f"a surface needs points on a grid of x columns and y rows; these {count} have "
            f"{len(ux)} different x and {len(uy)} different y values (pass the 2-D arrays of a "
            "curved grid, and loose points to scatter3(x, y, z))")


def _surface_samples(x, y, z) -> bytes:
    """A raveled meshgrid (all X, all Y, all Z) as SurfaceData grids.

    Each z[k] lands at row-major z[row * ncols + col] of the lines it is on; a
    cell without a point is NaN, a hole in the surface.
    """
    np = _numpy()
    ux, uy = _surface_grid(x, y)
    ncols, nrows = len(ux), len(uy)
    _refuse_loose_points(ux, uy, len(x))
    if np is not None:
        ci = np.searchsorted(ux, x, side="right") - 1
        ri = np.searchsorted(uy, y, side="right") - 1
        z_grid = np.full(nrows * ncols, np.nan)
        z_grid[ri * ncols + ci] = np.asarray(z, dtype=np.float64)
        return _samples.surface(ux, uy, z_grid)
    import bisect

    z_grid = [math.nan] * (nrows * ncols)
    for xk, yk, zk in zip(x, y, z):
        ci, ri = bisect.bisect_right(ux, xk) - 1, bisect.bisect_right(uy, yk) - 1
        z_grid[ri * ncols + ci] = zk
    return _samples.surface(ux, uy, z_grid)


def _surface_mesh(x, y, z, rows: int, cols: int) -> bytes:
    """The raveled points of a curved grid (polar, rotated) as MeshData: two
    triangles for each of its faces, but for faces with a point that is not finite."""
    np = _numpy()
    if np is None:   # without normals, the faces are shaded flat
        points = list(zip(x, y, z))
        faces = ((k, k + cols, k + 1, k + 1, k + cols, k + cols + 1)
                 for r in range(rows - 1) for k in range(r * cols, (r + 1) * cols - 1))
        return _samples.mesh(
            [v for p in points for v in (*p, 0.0, 0.0, 0.0)],
            [k for face in faces if all(math.isfinite(v) for k in face for v in points[k])
             for k in face])
    points = np.stack([np.asarray(v, dtype=np.float64).reshape(rows, cols) for v in (x, y, z)], -1)
    with np.errstate(invalid="ignore"):
        normals = np.cross(np.gradient(points, axis=1), np.gradient(points, axis=0))
        size = np.linalg.norm(normals, axis=-1, keepdims=True)
        normals = np.divide(normals, size, out=np.zeros_like(normals), where=size > 0)
    k = np.arange(rows * cols).reshape(rows, cols)
    a, b, c, d = k[:-1, :-1], k[:-1, 1:], k[1:, :-1], k[1:, 1:]
    faces = np.stack([a, c, b, b, c, d], -1).reshape(-1, 6)
    finite = np.isfinite(points).all(-1).ravel()
    return _samples.mesh(np.concatenate([points, normals], -1).ravel(),
                         faces[finite[faces].all(1)].ravel())


# matplotlib drawstyle names -> spectra::DrawStyle (Default, StepsPre, StepsMid, StepsPost).
_DRAWSTYLES = {
    "default": 0,
    "lines": 0,
    "steps": 1,
    "steps-pre": 1,
    "pre": 1,
    "steps-mid": 2,
    "mid": 2,
    "steps-post": 3,
    "post": 3,
}
# spectra::DenseLineMode (Auto, Exact, Density).
_DENSE_MODES = {"auto": 0, "minmax": 0, "exact": 1, "full": 1, "density": 2}

# Document enum values (LineStyle / MarkerStyle in src/doc/schema/doc_state.fbs)
# of the style tokens; the client sends the values, not the tokens.
_LINE_STYLE_IDS = {"": 0, "none": 0, "None": 0, "-": 1, "--": 2, ":": 3, "-.": 4, "-..": 5}
_MARKER_STYLE_IDS = {
    "": 0, "none": 0, "None": 0, ".": 1, "o": 2, "+": 3, "x": 4, "*": 5, "s": 6, "d": 7,
    "^": 8, "v": 9, "<": 10, ">": 11, "p": 12, "h": 13, "O": 14, "S": 15, "D": 16, "A": 17,
    "_": 18, "|": 19,
}
# Colormap::from_name (src/core/colormap.cpp), lower case.
_COLORMAP_TYPES = {
    "none": "None", "viridis": "Viridis", "plasma": "Plasma", "inferno": "Inferno",
    "magma": "Magma", "cividis": "Cividis", "gray": "Grayscale", "grey": "Grayscale",
    "grayscale": "Grayscale", "greyscale": "Grayscale", "coolwarm": "Coolwarm",
    "rdbu": "RdBu", "puor": "PuOr", "twilight": "Twilight", "turbo": "Turbo", "jet": "Jet",
    "hot": "Hot",
}
# The series types with a colormap, and their state tables.
_COLORMAP_TABLES = {
    "scatter": "ScatterState", "scatter3d": "Scatter3DState", "surface": "SurfaceState",
    "image": "ImageState", "contour": "ContourState",
}
_MAX_CONTOUR_LEVELS = 1000   # ipc::MAX_CONTOUR_LEVELS


def parse_drawstyle(value) -> int:
    """matplotlib ``drawstyle`` / step ``where`` value -> spectra::DrawStyle number."""
    key = "default" if value is None else str(value).lower()
    if key not in _DRAWSTYLES:
        raise ValueError(f"invalid drawstyle {value!r}; expected one of {sorted(_DRAWSTYLES)}")
    return _DRAWSTYLES[key]


def parse_dense_mode(value) -> int:
    """``"auto"`` / ``"exact"`` / ``"density"`` -> spectra::DenseLineMode number."""
    key = "auto" if value is None else str(value).lower()
    if key not in _DENSE_MODES:
        raise ValueError(f"invalid dense mode {value!r}; expected one of {sorted(_DENSE_MODES)}")
    return _DENSE_MODES[key]


def colormap_source(cmap):
    """A colormap argument (see :meth:`Series.set_colormap`) -> (ColormapSource
    value of the document state, whether it is reversed)."""
    data = None
    if isinstance(cmap, str):
        name = cmap
    elif hasattr(cmap, "name") and isinstance(getattr(cmap, "name"), str):
        name = cmap.name
    else:
        from ._colors import to_rgba

        colors = list(cmap)
        if not 1 <= len(colors) <= 256:
            raise ValueError("a colour list colormap needs 1 to 256 colours")
        data = []
        for c in colors:
            rgba = to_rgba(c)
            if rgba is None:
                raise ValueError("colormap colours cannot be None")
            data.extend(float(v) for v in rgba)
        name = "custom"
    if data is not None:
        if not all(math.isfinite(v) for v in data):
            raise ValueError("colormap colours must be finite")
        source = ("CustomColormap", {"colors": [tuple(data[i:i + 4]) for i in range(0, len(data), 4)]})
        reversed_ = False
    else:
        # As Colormap::from_name: an "_r" suffix reverses, case is ignored.
        base, reversed_ = name, False
        if len(base) > 2 and base[-2:].lower() == "_r":
            base, reversed_ = base[:-2], True
        kind = _COLORMAP_TYPES.get(base.lower())
        if kind is None:
            from ._colors import _suggest

            names = sorted({k for k, v in _COLORMAP_TYPES.items() if k == v.lower()})
            raise ValueError(
                f"unknown colormap {name!r}{_suggest(base, names) or '.'} Use one of: "
                f"{', '.join(names)} (with '_r' for the reverse), or a list of colours")
        source = ("BuiltinColormap", {"type": kind})
    return source, reversed_


class Series:
    """Proxy for a data series within a figure.

    All mutations are sent to the backend via IPC.
    """

    __slots__ = (
        "_session",
        "_figure_id",
        "_index",
        "_type",
        "_label",
        "_origin",
        "_has_data",
        "_color_values",
        "_draw_style",
        "_dense_mode",
        "_xdata",
        "_ydata",
        "_easy_auto_x",
        "_fitted_axes",
        "_max_points",
        "_grid",
        "_bars",
    )

    def __init__(
        self,
        session: Session,
        figure_id: int,
        series_index: int,
        series_type: str,
        label: str = "",
    ) -> None:
        self._session = session
        self._figure_id = figure_id
        self._index = series_index
        self._type = series_type
        self._label = label
        # Data origins (x, y): values are sent as offsets from them, so large
        # values such as epoch timestamps draw precisely on a float32 GPU.
        # Mirrors the backend's per-series x/y origin.
        self._origin = (0.0, 0.0)
        self._has_data = False
        # Per-point colour values last set by set_color_values (list of
        # floats) or None; the scatter writer carries them when the count
        # still matches the new point count.
        self._color_values = None
        self._bars = None   # Axes.bar(): (positions, lengths, starts, horizontal)
        # Line draw style / dense mode (spectra::DrawStyle / DenseLineMode).
        self._draw_style = 0
        self._dense_mode = 0
        # The x / y last given to set_data() (references, not copies), for
        # get_xdata() / set_ydata(); None once append() made them stale.
        self._xdata = None
        self._ydata = None
        self._easy_auto_x = 0.0
        # The axes whose limits plot() fitted to this series' first data.
        self._fitted_axes = None
        self._max_points = 0
        # Of an image or contour: (rows, cols, channels, function that replaces
        # the values).
        self._grid = None

    @property
    def index(self) -> int:
        return self._index

    @property
    def figure_id(self) -> int:
        return self._figure_id

    @property
    def series_type(self) -> str:
        return self._type

    @property
    def label(self) -> str:
        return self._label

    def set_data(
        self,
        x: Union[List[float], "object"],
        y: Union[List[float], "object", None] = None,
    ) -> None:
        """Set the x/y data for this series, or ``set_data(z)`` the values of an
        image, heatmap or contour plot, in as many rows and columns as before.

        One REQ_SET_SAMPLES carries the SeriesData buffer; arrays exceeding
        CHUNK_SIZE (~128 MiB) are split into multiple chunked messages, which
        the backend reassembles before applying to the figure model.

        The values keep their double precision; those too large for float32
        (e.g. epoch timestamps) are sent as offsets from an origin stored in the
        buffer.
        """
        if self._grid is not None:
            if y is not None:
                raise TypeError(f"set_data(z) of a {self._type!r} series takes one 2D grid")
            self._replace_grid(x)
            return
        if y is None:
            raise TypeError(f"set_data(x, y) of a {self._type!r} series needs x and y")
        if self._type.endswith("3d"):
            raise TypeError(f"set_data(x, y) has no z for a {self._type!r} series; "
                            "use set_data_xyz(x, y, z)")
        self._xdata, self._ydata = x, y
        xa, ya = _as_samples(x), _as_samples(y)
        if xa is not None and ya is not None:
            x, y = xa, ya  # vectorised origin / shift below
        origin = (_choose_data_origin(x), _choose_data_origin(y))
        x = _shift(x, origin[0])
        y = _shift(y, origin[1])
        if self._type == "scatter":
            colors = self._color_values
            if colors is not None and len(colors) != len(x):
                colors = None  # stale: the point count changed
            buf = _samples.scatter(x, y, x_offset=origin[0], y_offset=origin[1],
                                   color_values=colors)
        else:
            buf = _samples.line(x, y, x_offset=origin[0], y_offset=origin[1])
        self._data_changes()
        self._set_samples(buf)
        self._origin = origin
        self._has_data = len(x) > 0

    def _replace_grid(self, values) -> None:
        from ._axes import _grid

        rows, cols, channels, replace = self._grid
        r, c, ch, flat = _grid(values, allow_rgb=channels == 4)
        if (r, c, ch) != (rows, cols, channels):
            kind = {1: "values", 4: "RGB(A) pixels"}
            raise ValueError(
                f"set_data(z) needs {rows} rows and {cols} columns of {kind[channels]}, as "
                f"the plot has; got {r} rows and {c} columns of {kind[ch]}")
        replace(flat)

    def _data_changes(self) -> None:
        if self._fitted_axes is not None:
            from ._easy import _follow_data

            _follow_data(self._fitted_axes)

    # matplotlib Line2D names: update one coordinate and keep the other.

    def get_xdata(self):
        """The x values last given to :meth:`set_data` (matplotlib ``Line2D.get_xdata``)."""
        self._need_cached_data("get_xdata")
        return self._xdata

    def get_ydata(self):
        """The y values last given to :meth:`set_data` (matplotlib ``Line2D.get_ydata``)."""
        self._need_cached_data("get_ydata")
        return self._ydata

    def get_data(self):
        """``(x, y)`` as last given to :meth:`set_data`."""
        self._need_cached_data("get_data")
        return self._xdata, self._ydata

    def set_xdata(self, x) -> None:
        """Replace the x values, keeping y (matplotlib ``Line2D.set_xdata``).

        When the new x has another length than the current y the data is sent
        with the following :meth:`set_ydata` call, as matplotlib does at the
        next draw.
        """
        self._need_cached_data("set_xdata")
        self._xdata = x
        self._send_cached_if_consistent()

    def set_ydata(self, y) -> None:
        """Replace the y values, keeping x (matplotlib ``Line2D.set_ydata``)."""
        self._need_cached_data("set_ydata")
        self._ydata = y
        self._send_cached_if_consistent()

    def _need_cached_data(self, what: str) -> None:
        if self._type in STATS_SERIES_TYPES or self._type.endswith("3d"):
            raise TypeError(f"{what}() needs a 2D line or scatter series, not {self._type!r}")
        if self._xdata is None or self._ydata is None:
            raise RuntimeError(
                f"{what}(): the x/y values of this series are not known in Python "
                "(it was streamed with append()); call set_data(x, y) instead"
            )

    def _send_cached_if_consistent(self) -> None:
        x, y = self._xdata, self._ydata
        try:
            same = len(x) == len(y)
        except TypeError:
            same = True  # generators etc.: let set_data() report problems
        if same:
            self.set_data(x, y)

    def _set_samples(self, buf: bytes) -> None:
        """Send a SeriesData buffer as REQ_SET_SAMPLES, chunked past CHUNK_SIZE.

        A larger buffer goes as chunk_count messages with chunk_index 0..n-1,
        each carrying the next CHUNK_SIZE bytes (memoryview slices, no
        copies); total_size is the whole buffer size."""
        total = len(buf)
        if total <= P.CHUNK_SIZE:
            payload = _codec_fb.encode_fb_req_set_samples(self._figure_id, self._index, buf)
            self._session._request(P.REQ_SET_SAMPLES, payload)
            return
        chunk_count = math.ceil(total / P.CHUNK_SIZE)
        view = memoryview(buf)
        for i in range(chunk_count):
            chunk = view[i * P.CHUNK_SIZE:(i + 1) * P.CHUNK_SIZE]
            payload = _codec_fb.encode_fb_req_set_samples(
                self._figure_id, self._index, chunk,
                chunk_index=i, chunk_count=chunk_count, total_size=total,
            )
            self._session._request(P.REQ_SET_SAMPLES, payload)

    def append(
        self,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
    ) -> None:
        """Append x/y data points to this series (streaming).

        Values are sent relative to the series' data origin (see set_data);
        the first points streamed into an empty series pick that origin.
        """
        if self._type in STATS_SERIES_TYPES:
            raise TypeError(f"append() is not supported for {self._type!r} series; "
                            "create the series again with the full data")
        if self._type.endswith("3d"):
            raise TypeError(f"append(x, y) has no z for a {self._type!r} series; "
                            "use append_xyz(x, y, z)")
        self._xdata = self._ydata = None  # the cached set_data() values are stale now
        xa, ya = _as_float64(x), _as_float64(y)
        if xa is not None and ya is not None:
            x, y = xa, ya
        if not self._has_data:
            xs = _shift(x, 0.0)
            ys = _shift(y, 0.0)
            if len(xs) and len(ys):
                origin = (_choose_stream_origin(xs[0]), _choose_stream_origin(ys[0]))
                if origin != (0.0, 0.0):
                    # Empty samples carry the origin; the appended points
                    # follow, shifted relative to it.
                    writer = _samples.scatter if self._type == "scatter" else _samples.line
                    self._set_samples(writer([], [], x_offset=origin[0], y_offset=origin[1]))
                self._origin = origin
                self._has_data = True
            x, y = xs, ys
        x = _shift(x, self._origin[0])
        y = _shift(y, self._origin[1])
        data = _try_interleave_numpy(x, y)
        if data is None:
            data = _interleave_xy(x, y)
        self._data_changes()
        self._append(data)

    def _append(self, data) -> None:
        payload = codec.encode_req_append_data(
            figure_id=self._figure_id,
            series_index=self._index,
            data=data,
            max_points=self._max_points,
        )
        self._session._request(P.REQ_APPEND_DATA, payload)

    def append_xyz(self, x, y, z) -> None:
        """Append x/y/z points to a 3D line or scatter series (streaming)."""
        if self._type not in ("line3d", "scatter3d"):
            raise TypeError(f"append_xyz() is for 3D line and scatter series, not {self._type!r}")
        x, y, z = (_to_float_list(v) for v in (x, y, z))
        _validate_1d_lengths(("x", x), ("y", y), ("z", z))
        self._append([v for point in zip(x, y, z) for v in point])

    def set_max_points(self, max_points: Optional[int]) -> None:
        """Keep only the newest ``max_points`` points while :meth:`append` and
        :meth:`append_xyz` stream into the series, so that a stream that runs
        for hours needs no more and more memory.  ``None`` keeps all."""
        n = 0 if max_points is None else int(max_points)
        if max_points is not None and not 0 < n < 2 ** 32:
            raise ValueError(f"max_points must be at least 1, or None, got {max_points!r}")
        self._max_points = n

    def set_data_xyz(
        self,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
        z: Union[List[float], "object"],
    ) -> None:
        """Set XYZ data for 3D series (line3d, scatter3d, surface).

        One REQ_SET_SAMPLES buffer; a surface takes the raveled meshgrid
        (all X, all Y, all Z) and becomes SurfaceData grids.  A mesh needs
        triangles, which points do not give: it is refused."""
        if self._type == "mesh":
            raise TypeError("set_data_xyz() cannot give a 'mesh' its triangles")
        xa, ya, za = _as_float64(x), _as_float64(y), _as_float64(z)
        _validate_1d_lengths(*(
            (name, value if array is None else array)
            for name, value, array in (("x", x, xa), ("y", y, ya), ("z", z, za))))
        if self._type == "surface":
            if xa is not None and ya is not None and za is not None:
                x, y, z = xa, ya, za
            self._set_samples(_surface_samples(x, y, z))
            return
        if xa is not None and ya is not None and za is not None:
            x, y, z = xa, ya, za
        else:
            x, y, z = _to_float_list(x), _to_float_list(y), _to_float_list(z)
        writer = _samples.scatter3d if self._type == "scatter3d" else _samples.line3d
        self._set_samples(writer(x, y, z))

    def _set_categories(self, names: List[str], x_count: int = 0) -> None:
        """Category names of a bar series (one tick label per bar), or a
        heatmap's @p x_count column names followed by its row names."""
        # 0x1F (ipc::CATEGORY_SEPARATOR) becomes a space in a name.
        names = [str(n).replace("\x1f", " ") for n in names]
        if self._type == "image":
            values = {"x_categories": names[:x_count], "y_categories": names[x_count:]}
        else:
            values = {"categories": names}
        self._set_kind_or_update(
            {"bar": "BarState", "image": "ImageState"},
            values,
        )

    def _set_properties(self, values: dict) -> None:
        """REQ_SET_PROPERTIES on this series' SeriesState."""
        self._session._set_properties(
            self._figure_id, P.NODE_SERIES, self._index, "SeriesState", values
        )

    def _mark_reference_line(self) -> None:
        """An hline() / vline(): its +/-1e12 span is not data to fit the view to."""
        self._set_properties({"excluded_from_autoscale": True, "reference_line": True})

    def _set_or_update(self, values: dict) -> None:
        """REQ_SET_PROPERTIES on SeriesState."""
        self._set_properties(values)

    def _set_kind_or_update(self, tables, values: dict) -> None:
        """REQ_SET_PROPERTIES on this series type's own table when its type is
        one of @p tables (type -> table name); nothing for another type."""
        table = tables.get(self._type)
        if table is None:
            return
        self._session._set_properties(
            self._figure_id, P.NODE_SERIES_KIND, self._index, table, values
        )

    def _tables(self) -> tuple:
        """The state tables of this series: every series' and its type's."""
        kind = SERIES_TABLES.get(self._type)
        return ("SeriesState", kind) if kind else ("SeriesState",)

    def set(self, **properties) -> None:
        """Set any properties of the series in one message::

            line.set(width=3, line_style="--", color="C1", show_in_legend=False)

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything is sent.
        """
        from . import _props

        changes = _props.resolve(self._tables(), properties, f"a {self._type} series")
        self._session._set_properties_batch([
            (self._figure_id, P.NODE_SERIES if table == "SeriesState" else P.NODE_SERIES_KIND,
             self._index, table, values)
            for table, values in changes.items()
        ])
        # What the other setters send again.
        self._label = changes.get("SeriesState", {}).get("label", self._label)
        if self._type == "line":
            line = changes.get("LineState", {})
            self._draw_style = line.get("draw_style", self._draw_style)
            self._dense_mode = line.get("dense_mode", self._dense_mode)

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes on this series."""
        from . import _props

        return _props.properties(self._tables())

    def set_label(self, label: str) -> None:
        """Set the series label; with ``""`` (or None) it has no legend entry."""
        label = "" if label is None else str(label)
        self._set_properties({"label": label})
        self._label = label

    def set_color(self, r: float, g: float, b: float, a: float = 1.0) -> None:
        self._set_properties({"color": ("ExplicitColor", {"rgba": (r, g, b, a)})})

    def set_color_letter(self, letter: str) -> None:
        """Colour the series with a MATLAB colour letter (r g b c m y k w).

        Unlike set_color(), the window picks the letter's shade for its theme
        (e.g. 'k' is black on a light plot and light gray on a dark one) and
        re-resolves it when the theme changes.
        """
        if len(letter) != 1 or letter not in "rgbcmykw":
            raise ValueError("color letter must be one of r g b c m y k w, got %r" % (letter,))
        self._set_properties({"color": ("LetterColor", {"letter": ord(letter)})})

    def set_palette_index(self, index: int) -> None:
        """Colour the series with slot ``index`` of the data palette ("C<n>").

        Like set_color_letter(), the window resolves the slot from its own
        theme and data palette and re-resolves it when either changes.
        """
        index = int(index)
        if not 0 <= index < 1000000:
            raise ValueError("palette index must be 0 to 999999, got %d" % index)
        self._set_properties({"color": ("PaletteColor", {"slot": index})})

    def set_line_width(self, width: float) -> None:
        table = {"line": "LineState", "line3d": "Line3DState"}.get(self._type)
        if table is None:
            raise TypeError(f"a {self._type!r} series has no line width")
        self._session._set_properties(
            self._figure_id, P.NODE_SERIES_KIND, self._index, table, {"width": float(width)}
        )

    def set_marker_size(self, size: float) -> None:
        # A scatter's point size is its own table's; other types have a marker size.
        if self._type in ("scatter", "scatter3d"):
            self._set_kind_or_update(
                {"scatter": "ScatterState", "scatter3d": "Scatter3DState"},
                {"size": float(size)},
            )
            return
        self._set_or_update({"marker_size": float(size)})

    def set_draw_style(self, drawstyle: str = "default") -> None:
        """How a line connects its points, like matplotlib's ``drawstyle``:
        ``"default"`` (straight segments), ``"steps-pre"`` (also ``"steps"``),
        ``"steps-mid"`` or ``"steps-post"``.  Line series only."""
        self._draw_style = parse_drawstyle(drawstyle)
        self._send_draw_style()

    def set_dense_mode(self, mode: str = "auto") -> None:
        """How a line with far more points than pixels is drawn: ``"auto"``
        (min/max per pixel column, the same picture from fewer points),
        ``"exact"`` (every point) or ``"density"`` (every point translucent,
        so overlaps show where the data is dense).  Line series only."""
        self._dense_mode = parse_dense_mode(mode)
        self._send_draw_style()

    def _send_draw_style(self) -> None:
        if self._type != "line":
            raise ValueError("draw style applies to line series only")
        # DrawStyle and DenseLineMode are in the wire values' order.
        self._set_kind_or_update(
            {"line": "LineState"},
            {"draw_style": self._draw_style, "dense_mode": self._dense_mode},
        )

    def set_line_style(self, style) -> None:
        """Line style: "-", "--", ":", "-.", "-.." or "none" (also "solid",
        "dashed", "dotted", "dashdot")."""
        from ._style import normalize_linestyle

        token = normalize_linestyle(style)
        if token not in _LINE_STYLE_IDS:
            raise ValueError(f"unknown line style {style!r}")
        self._set_or_update({"line_style": _LINE_STYLE_IDS[token]})

    def set_marker_style(self, marker) -> None:
        """Marker: "o", ".", "s", "d", "D", "^", "v", "<", ">", "+", "x", "*",
        "p", "h" or "none" (matplotlib names such as "circle" also work)."""
        from ._style import normalize_marker

        token = normalize_marker(marker)
        if token not in _MARKER_STYLE_IDS:
            raise ValueError(f"unknown marker {marker!r}")
        self._set_or_update({"marker_style": _MARKER_STYLE_IDS[token]})

    def set_depth_shade(self, enabled: bool = True) -> None:
        """3D scatter / line: fade the parts farther from the camera towards the
        background (matplotlib's ``depthshade``).  On by default for 3D scatter."""
        self._set_kind_or_update(
            {"line3d": "Line3DState", "scatter3d": "Scatter3DState"},
            {"depth_shade": bool(enabled)},
        )

    def set_show_edges(self, enabled: bool = True, color=None) -> None:
        """Surface: draw the grid edge lines over the shaded faces.

        ``color`` is an optional RGBA (or RGB) tuple of floats in [0, 1] for
        the edge lines; ``None`` keeps the current edge colour."""
        values = {"show_edges": bool(enabled)}
        if color is not None:
            rgba = [float(c) for c in color]
            if len(rgba) == 3:
                rgba.append(1.0)
            if len(rgba) != 4:
                raise ValueError("color must have 3 or 4 components")
            if not all(math.isfinite(c) for c in rgba):
                raise ValueError("color components must be finite")
            values["edge_color"] = tuple(min(max(c, 0.0), 1.0) for c in rgba)
        self._set_kind_or_update(
            {"surface": "SurfaceState"},
            values,
        )

    def set_contour_projection(self, enabled: bool = True, levels: int = 10) -> None:
        """Surface: project ``levels`` contour lines onto the floor of the 3D box
        (MATLAB's ``surfc``)."""
        if enabled and int(levels) < 1:
            raise ValueError("levels must be at least 1")
        values = {"contour_projection": bool(enabled)}
        if enabled:
            values["contour_levels"] = min(int(levels), _MAX_CONTOUR_LEVELS)
        self._set_kind_or_update(
            {"surface": "SurfaceState"},
            values,
        )

    def set_colormap(self, cmap) -> None:
        """Surface / colormapped scatter: colour by value through ``cmap``.

        ``cmap`` is a matplotlib name ("viridis", "plasma", "turbo", "RdBu",
        ... ; a ``"_r"`` suffix reverses it; "none" turns colormapping off), an
        object with a ``name`` attribute (e.g. a matplotlib Colormap), or a
        sequence of 1 to 256 colours (names, hex strings or RGB(A) tuples)
        spread evenly over the value range, like matplotlib's
        ``LinearSegmentedColormap.from_list``."""
        source, reversed_ = colormap_source(cmap)
        self._set_kind_or_update(
            _COLORMAP_TABLES,
            {"colormap": source, "colormap_reversed": reversed_},
        )

    def set_color_values(self, values) -> None:
        """Scatter (2D / 3D): one value per point, coloured through the
        series colormap (see :meth:`set_colormap`); ``None`` or an empty list
        clears them."""
        data = [] if values is None else [float(v) for v in values]
        # Cached for the next set_data(): the scatter writer carries them in
        # ScatterData while the point count still matches.
        self._color_values = data or None
        # Colour values are samples beside the document, not a property.
        payload = codec.encode_req_set_color_values(self._figure_id, self._index, data)
        self._session._request(P.REQ_SET_COLOR_VALUES, payload)

    def set_colormap_range(self, vmin=None, vmax=None) -> None:
        """Values mapped onto the ends of the colormap (clamped outside).
        Without arguments the data range is used again."""
        if vmin is None and vmax is None:
            enabled, lo, hi = False, 0.0, 0.0
        elif vmin is None or vmax is None:
            raise ValueError("give both vmin and vmax, or neither")
        else:
            enabled, lo, hi = True, float(vmin), float(vmax)
            if not (math.isfinite(lo) and math.isfinite(hi) and lo < hi):
                raise ValueError("vmin must be less than vmax (both finite)")
        # Absent: the data range.
        self._set_kind_or_update(
            _COLORMAP_TABLES,
            {"colormap_range": (lo, hi) if enabled else None},
        )

    def set_format(self, fmt: str) -> None:
        """Apply a MATLAB / matplotlib format string such as "r--o" or "g^"."""
        from ._style import resolve_style

        color, line, marker = resolve_style(fmt)
        if color is not None:
            self.set_color_letter(color)
        if line is not None:
            self.set_line_style(line)
        if marker is not None:
            self.set_marker_style(marker)

    def set_visible(self, visible: bool) -> None:
        self._set_properties({"visible": bool(visible)})

    def set_opacity(self, opacity: float) -> None:
        self._set_properties({"opacity": float(opacity)})

    def __repr__(self) -> str:
        return f"Series(figure_id={self._figure_id}, index={self._index}, type={self._type!r})"

"""Axes proxy — lightweight handle to axes within a figure."""

from __future__ import annotations

import math
import struct
from contextlib import contextmanager
from typing import TYPE_CHECKING, Iterator, List, Optional, Sequence, Tuple, Union

from . import _protocol as P
from . import _codec as codec
from . import _samples
from ._doc_schema import ENUMS
from ._series import _choose_data_origin, _float32_exact, _shift, _unmasked

if TYPE_CHECKING:
    from ._session import Session
    from ._series import Series


def _finite_limits(lo, hi=None) -> Tuple[float, float]:
    """The limits as floats, given as two or as one pair; ValueError for NaN or
    infinity, which draw nothing."""
    if hi is None:
        try:
            lo, hi = lo
        except (TypeError, ValueError):
            raise TypeError(f"axis limits are two values, such as (0, 5), not {lo!r}") from None
    lo, hi = _coord(lo), _coord(hi)
    if not (math.isfinite(lo) and math.isfinite(hi)):
        raise ValueError(f"axis limits must be finite, got {lo} and {hi}")
    return lo, hi


@contextmanager
def _removed_on_error(axes, series) -> Iterator[None]:
    """A call that fails leaves nothing behind: remove @p series again."""
    try:
        yield
    except Exception:
        place = [s is series for s in axes._series_list]
        if any(place):
            try:
                axes.remove_series(place.index(True))
            except Exception:   # the connection is gone: the first error says more
                axes._series_list = [s for s in axes._series_list if s is not series]
        raise


class Axes:
    """Proxy for an axes object within a figure.

    All mutations are sent to the backend via IPC.
    """

    __slots__ = (
        "_session",
        "_figure_id",
        "_index",
        "_series_list",
        "_is_3d",
        "_figure_axes",
        "_annotations",
        "_bar_mode",
        "_twin",
        "_twin_host",
        "_xlim",
        "_ylim",
        "_cell",
    )

    def __init__(self, session: Session, figure_id: int, axes_index: int, is_3d: bool = False) -> None:
        self._session = session
        self._figure_id = figure_id
        self._index = axes_index
        self._series_list: List[Series] = []
        self._is_3d = is_3d
        # The owning Figure's axes list (shared reference), set by Figure. Series
        # indices are figure-wide, so a removal must re-index every axes.
        self._figure_axes: Optional[List["Axes"]] = None
        self._annotations: List["TextAnnotation"] = []
        self._bar_mode = "grouped"
        self._twin: Optional["Axes"] = None
        self._twin_host: Optional["Axes"] = None
        # Limits last sent with set_xlim() / set_ylim() (None: never set).
        self._xlim: Optional[Tuple[float, float]] = None
        self._ylim: Optional[Tuple[float, float]] = None
        # (rows, cols, index) it was made with, set by Figure (None: a twin).
        self._cell: Optional[Tuple[int, int, int]] = None

    @property
    def index(self) -> int:
        return self._index

    @property
    def figure_id(self) -> int:
        return self._figure_id

    def line(
        self,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
        label: str = "",
    ) -> Series:
        """Add a line series to this axes."""
        return self._add_series("line", x, y, label)

    def scatter(
        self,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
        label: str = "",
    ) -> Series:
        """Add a scatter series to this axes."""
        return self._add_series("scatter", x, y, label)

    # ─── Native statistical series ──────────────────────────────────────
    # Each one: REQ_ADD_SERIES, one REQ_SET_PROPERTIES on the series' kind
    # table (doc_state.fbs), then REQ_SET_SAMPLES with the data.

    def bar(
        self,
        x: Union[List[float], List[str], "object"],
        heights: Union[List[float], "object"],
        width: float = 0.8,
        bottom: float = 0.0,
        horizontal: bool = False,
        label: str = "",
        fill_alpha: Optional[float] = None,
        edge_width: Optional[float] = None,
        edge_color: Optional[Sequence[float]] = None,
        stacked: Optional[bool] = None,
        bottoms: Union[List[float], "object", None] = None,
        corner_radius: Optional[float] = None,
    ) -> Series:
        """Add a native bar series (filled bars, legend swatch).

        ``x`` holds bar positions, or category names: bar ``i`` then sits at
        x = i and the axis is labelled with the names.  ``fill_alpha`` (default
        0.88), ``edge_width`` (pixels, default 1) and ``edge_color`` (RGB(A)
        floats; default a theme-aware shade of the fill) style the bars.
        Several bar series at the same positions are drawn side by side
        (grouped); ``stacked=True`` stacks them instead (``stacked=False``
        groups them again), see :meth:`set_bar_mode`.

        ``bottoms`` gives each bar a start of its own, for a waterfall or Gantt
        chart: bar ``i`` then runs from ``bottoms[i]`` to ``bottoms[i] +
        heights[i]``, and stays in its place beside other bar series.

        ``corner_radius`` (pixels, default 0) rounds the corners at the end of each
        bar, of stacked bars only those of the outermost one.  A bar that does not
        start at ``bottom`` is rounded at both ends.
        """
        names = _category_names(x)
        hv = _floats(heights)
        xv = [float(i) for i in range(len(names))] if names is not None else _floats(x)
        if len(xv) != len(hv):
            raise ValueError(f"x has {len(xv)} values but heights has {len(hv)}")
        kind_values = {"bar_width": float(width), "baseline": float(bottom),
                       "orientation": "Horizontal" if horizontal else "Vertical"}
        kind_values.update(_fill_style(fill_alpha, edge_width, edge_color))
        if corner_radius is not None:
            radius = float(corner_radius)
            if not (math.isfinite(radius) and radius >= 0.0):
                raise ValueError(f"corner_radius must be >= 0, got {corner_radius!r}")
            kind_values["corner_radius"] = radius
        if names is not None:
            kind_values["categories"] = [n.replace("\x1f", " ") for n in names]
        offsets = {}
        starts = [float(bottom)] * len(xv)
        if bottoms is not None:
            starts = _floats(bottoms)
            if len(starts) != len(hv):
                raise ValueError(f"bottoms has {len(starts)} values but heights has {len(hv)}")
            kind_values["bottoms"] = starts
            # Of the value axis: dates need one, see Series.set_data.
            offsets["x_offset" if horizontal else "y_offset"] = _choose_data_origin(starts)
        places, offsets["y_offset" if horizontal else "x_offset"] = _from_origin(xv)
        samples = _samples.bar(places, hv, **offsets)
        if stacked is not None:
            self.set_bar_mode("stacked" if stacked else "grouped")
        series = self._add_stats_series("bar", label, "BarState", kind_values, samples)
        series._bars = (xv, hv, starts, horizontal)
        return series

    def histogram(
        self,
        values: Union[List[float], "object"],
        bins: int = 30,
        density: bool = False,
        cumulative: bool = False,
        label: str = "",
        fill_alpha: Optional[float] = None,
        edge_width: Optional[float] = None,
        edge_color: Optional[Sequence[float]] = None,
    ) -> Series:
        """Add a native histogram; the bins are computed by the renderer.

        ``fill_alpha``, ``edge_width`` and ``edge_color`` style the bins as in
        :meth:`bar`.
        """
        from ._easy import _finite_values

        vals = _finite_values(values)
        nbins = max(1, int(bins))
        kind_values = {"bins": nbins, "cumulative": bool(cumulative),
                       "density": bool(density)}
        kind_values.update(_fill_style(fill_alpha, edge_width, edge_color))
        vals, origin = _from_origin(vals)
        return self._add_stats_series(
            "histogram", label, "HistogramState", kind_values,
            _samples.histogram(vals, x_offset=origin))

    def band(
        self,
        x: Union[List[float], "object"],
        lower: Union[List[float], "object"],
        upper: Union[List[float], "object"],
        fill_opacity: float = 0.25,
        edge_width: float = 1.0,
        show_edges: bool = True,
        label: str = "",
    ) -> Series:
        """Add a filled band between ``lower`` and ``upper`` (fill_between)."""
        from ._easy import _to_values

        xv, lo, hi = _to_values(x), _to_values(lower), _to_values(upper)
        if not len(xv) == len(lo) == len(hi):
            raise ValueError(
                f"x, lower and upper must have the same length ({len(xv)}, {len(lo)}, {len(hi)})"
            )
        kind_values = {"fill_opacity": float(fill_opacity), "edge_width": float(edge_width),
                       "show_edges": bool(show_edges)}
        xv, origin = _from_origin(xv)
        return self._add_stats_series(
            "band", label, "BandState", kind_values, _samples.band(xv, lo, hi, x_offset=origin))

    def stem(
        self,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
        baseline: float = 0.0,
        stem_width: float = 1.5,
        show_heads: bool = True,
        label: str = "",
    ) -> Series:
        """Add a native stem series (stems from ``baseline`` with round heads)."""
        xv, yv = _floats(x), _floats(y)
        if len(xv) != len(yv):
            raise ValueError(f"x has {len(xv)} values but y has {len(yv)}")
        kind_values = {"baseline": float(baseline), "stem_width": float(stem_width),
                       "show_heads": bool(show_heads)}
        xv, origin = _from_origin(xv)
        return self._add_stats_series(
            "stem", label, "StemState", kind_values, _samples.stem(xv, yv, x_offset=origin))

    # ─── Grid series: images, heatmaps, contours ────────────────────────
    # Same add / properties / samples path as the statistical series above.

    def imshow(
        self,
        values,
        cmap=None,
        vmin: Optional[float] = None,
        vmax: Optional[float] = None,
        extent: Optional[Sequence[float]] = None,
        origin: str = "upper",
        interpolation: str = "nearest",
        label: str = "",
        alpha: Optional[float] = None,
    ) -> Series:
        """Show a 2D grid as an image: ``values[row][col]``, row 0 at the top.

        A scalar grid is coloured through ``cmap`` (default "viridis") with
        ``vmin`` / ``vmax`` as its ends (default: the data range); an
        ``(rows, cols, 3|4)`` array is drawn as RGB(A) (floats in 0..1, or
        integers in 0..255).  ``extent=(x0, x1, y0, y1)`` places the outer cell
        edges in data space (default: cell (c, r) centred on (c, r)).
        ``origin="lower"`` puts row 0 at the bottom; ``interpolation`` is
        "nearest" (flat cells) or "bilinear".  NaN cells are transparent.
        ``series.set_data(values)`` replaces the values in place, for video or
        a live map.
        """
        rows, cols, channels, flat = _grid(values, allow_rgb=True)
        return self._add_image(flat, rows, cols, channels, cmap=cmap, vmin=vmin, vmax=vmax,
                               extent=extent, origin=origin, interpolation=interpolation,
                               label=label, alpha=alpha)

    def heatmap(
        self,
        values,
        col_names: Optional[Sequence[str]] = None,
        row_names: Optional[Sequence[str]] = None,
        decimals: int = 2,
        cmap=None,
        vmin: Optional[float] = None,
        vmax: Optional[float] = None,
        label: str = "",
    ) -> Series:
        """Heatmap: :meth:`imshow` with each cell's value printed in it.

        ``col_names`` / ``row_names`` label the columns / rows on the axes
        (row 0 at the top); ``decimals`` sets the printed precision.
        """
        rows, cols, _, flat = _grid(values, allow_rgb=False)
        xs = [str(n) for n in col_names] if col_names is not None else []
        ys = [str(n) for n in row_names] if row_names is not None else []
        if xs and len(xs) != cols:
            raise ValueError(f"col_names has {len(xs)} names but the grid has {cols} columns")
        if ys and len(ys) != rows:
            raise ValueError(f"row_names has {len(ys)} names but the grid has {rows} rows")
        return self._add_image(flat, rows, cols, 1, cmap=cmap, vmin=vmin, vmax=vmax,
                               show_values=True, decimals=decimals, x_names=xs, y_names=ys,
                               label=label)

    def contour(
        self,
        z,
        x=None,
        y=None,
        levels: Union[int, Sequence[float]] = 8,
        cmap=None,
        vmin: Optional[float] = None,
        vmax: Optional[float] = None,
        linewidth: float = 1.5,
        label: str = "",
    ) -> Series:
        """Contour lines of ``z[row][col]``, the value at ``(x[col], y[row])``.

        Row 0 is at the bottom.  ``x`` / ``y`` are the node coordinates (1D,
        or 2D meshgrids as from ``numpy.meshgrid``; default 0..cols-1 and
        0..rows-1).  ``levels`` is about that many "nice" levels, or the
        explicit level values.  Lines are coloured per level through ``cmap``
        (default "viridis"); give the series a colour to draw them all in it.
        """
        rows, cols, _, flat = _grid(z, allow_rgb=False)
        if rows < 2 or cols < 2:
            raise ValueError("contour needs a grid of at least 2 x 2 values")
        xs, ys = _node_coords(x, y, cols, rows)
        offsets = {}
        if xs is not None:
            xs, offsets["x_offset"] = _from_origin(xs)
            ys, offsets["y_offset"] = _from_origin(ys)
        count, explicit = _levels_arg(levels)
        kind_values = {"width": float(linewidth), "level_count": count}
        if explicit:
            kind_values["levels"] = explicit
        series = self._add_stats_series(
            "contour", label, "ContourState", kind_values,
            _samples.contour(cols, rows, flat, xs, ys, **offsets))
        with _removed_on_error(self, series):
            _apply_cmap(series, cmap, vmin, vmax, flat)

        def replace(new) -> None:
            if (vmin is None) != (vmax is None):
                _apply_cmap(series, None, vmin, vmax, new)
            series._set_samples(_samples.contour(cols, rows, new, xs, ys, **offsets))

        series._grid = (rows, cols, 1, replace)
        return series

    def contourf(
        self,
        z,
        x=None,
        y=None,
        levels: Union[int, Sequence[float]] = 8,
        cmap=None,
        vmin: Optional[float] = None,
        vmax: Optional[float] = None,
        label: str = "",
    ) -> Series:
        """Filled contours of ``z`` (same layout as :meth:`contour`): colour
        bands between about ``levels`` nice levels, or between the given
        level values (sorted).  ``x`` / ``y`` give the extent (their first and
        last values; the bands are drawn on a uniform grid)."""
        rows, cols, _, flat = _grid(z, allow_rgb=False)
        if rows < 2 or cols < 2:
            raise ValueError("contourf needs a grid of at least 2 x 2 values")
        xs, ys = _node_coords(x, y, cols, rows)
        extent = (xs[0], xs[-1], ys[0], ys[-1]) if xs is not None else None
        count, explicit = _levels_arg(levels)
        if explicit and len(explicit) < 2:
            raise ValueError("contourf needs at least 2 levels")
        lv = sorted(explicit) if explicit else [float(count)]
        return self._add_image(flat, rows, cols, 1, cmap=cmap, vmin=vmin, vmax=vmax,
                               extent=extent, origin="lower", interpolation="bilinear",
                               node_aligned=True, levels=lv, label=label)

    def _add_image(self, flat, rows, cols, channels, cmap=None, vmin=None, vmax=None,
                   extent=None, origin="upper", interpolation="nearest", node_aligned=False,
                   levels=None, show_values=False, decimals=2, x_names=(), y_names=(),
                   label="", alpha=None) -> Series:
        if origin not in ("upper", "lower"):
            raise ValueError(f"origin must be 'upper' or 'lower', not {origin!r}")
        if interpolation not in ("nearest", "bilinear"):
            raise ValueError(
                f"interpolation must be 'nearest' or 'bilinear', not {interpolation!r}")
        kind_values = {
            "interpolation": "Bilinear" if interpolation == "bilinear" else "Nearest",
            "origin": "Lower" if origin == "lower" else "Upper",
            "node_aligned": bool(node_aligned),
            "show_values": bool(show_values),
            "value_decimals": max(0, min(9, int(decimals))),
        }
        if extent is not None:
            ext = _floats(list(extent))
            if len(ext) != 4 or not all(math.isfinite(v) for v in ext):
                raise ValueError("extent must be 4 finite numbers (x0, x1, y0, y1)")
            kind_values["extent"] = tuple(ext)
        if x_names:
            kind_values["x_categories"] = [str(n).replace("\x1f", " ") for n in x_names]
        if y_names:
            kind_values["y_categories"] = [str(n).replace("\x1f", " ") for n in y_names]
        lv = _image_levels(levels, flat, channels)
        if lv:
            kind_values["levels"] = lv
        series = self._add_stats_series(
            "image", label, "ImageState", kind_values,
            _samples.image(cols, rows, channels, flat))
        with _removed_on_error(self, series):
            if channels == 1:
                _apply_cmap(series, cmap, vmin, vmax, flat)
            if alpha is not None:
                series.set_opacity(float(alpha))

        def replace(new) -> None:
            if levels and len(levels) == 1:   # that many over the range of the data
                self._session._set_properties(
                    self._figure_id, P.NODE_SERIES_KIND, series._index, "ImageState",
                    {"levels": _image_levels(levels, new, channels)})
            if (vmin is None) != (vmax is None):
                _apply_cmap(series, None, vmin, vmax, new)
            series._set_samples(_samples.image(cols, rows, channels, new))

        series._grid = (rows, cols, channels, replace)
        return series

    @contextmanager
    def _new_series(self, series_type: str, label: Optional[str]) -> Iterator[Series]:
        """A new series, for the ``with`` block to fill; removed when that fails."""
        from ._series import Series

        label = "" if label is None else str(label)
        payload = codec.encode_req_add_series(
            figure_id=self._figure_id,
            axes_index=self._index,
            series_type=series_type,
            label=label,
        )
        resp = self._session._request(P.REQ_ADD_SERIES, payload)
        _, series_index = codec.decode_resp_series_added(resp["payload"])
        series = Series(self._session, self._figure_id, series_index, series_type, label)
        self._series_list.append(series)
        with _removed_on_error(self, series):
            yield series

    def _add_stats_series(self, series_type: str, label: str, table: str,
                          kind_values: dict, samples: bytes) -> Series:
        if self.is_3d:
            raise ValueError(f"{series_type} series need a 2D axes")
        with self._new_series(series_type, label) as series:
            if kind_values:
                self._session._set_properties(
                    self._figure_id, P.NODE_SERIES_KIND, series._index, table, kind_values)
            series._set_samples(samples)
            series._has_data = True
        return series

    def _add_series(
        self,
        series_type: str,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
        label: str = "",
    ) -> Series:
        from ._series import _validate_1d_lengths

        _validate_1d_lengths(("x", x), ("y", y))
        with self._new_series(series_type, label) as series:
            series.set_data(x, y)
        return series

    def _add_series_3d(
        self,
        series_type: str,
        x: Union[List[float], "object"],
        y: Union[List[float], "object"],
        z: Union[List[float], "object"],
        label: str = "",
    ) -> Series:
        """Add a 3D series and set XYZ data."""
        from ._series import _validate_1d_lengths

        _validate_1d_lengths(("x", x), ("y", y), ("z", z))
        with self._new_series(series_type, label) as series:
            series.set_data_xyz(x, y, z)
        return series

    def _add_mesh(self, samples: bytes, label: str) -> Series:
        """Add a 3D mesh from the MeshData buffer @p samples."""
        with self._new_series("mesh", label) as series:
            series._set_samples(samples)
            series._has_data = True
        return series

    @property
    def series(self) -> List[Series]:
        return list(self._series_list)

    def twinx(self) -> "Axes":
        """A second y axis on the right of this axes, sharing its x axis.

        Series added to the returned axes use its own y limits, ticks, scale
        and label (drawn on the right), while x limits, pan and zoom follow
        this axes.  Its series join this axes' legend and continue its colour
        cycle.  Calling it again returns the same twin; on a twin it returns
        that twin.
        """
        if self._is_3d:
            raise ValueError("twinx() needs a 2D axes")
        if self._twin_host is not None:
            return self
        if self._twin is not None:
            return self._twin
        payload = codec.encode_req_create_axes(
            figure_id=self._figure_id, rows=1, cols=1, index=1, twin_of=self._index
        )
        resp = self._session._request(P.REQ_CREATE_AXES, payload)
        _, axes_index = codec.decode_resp_axes_created(resp["payload"])
        twin = Axes(self._session, self._figure_id, axes_index)
        twin._twin_host = self
        twin._figure_axes = self._figure_axes
        if self._figure_axes is not None:
            self._figure_axes.append(twin)
        self._twin = twin
        return twin

    @property
    def twin(self) -> Optional["Axes"]:
        """The twin made by :meth:`twinx`, or None."""
        return self._twin

    @property
    def twin_host(self) -> Optional["Axes"]:
        """For a twin: the axes it belongs to; None otherwise."""
        return self._twin_host

    def set_xlim(self, xmin: float, xmax: Optional[float] = None) -> None:
        """The x limits, as two values or as one pair (also for y and z)."""
        if self._twin_host is not None:   # a twin's x axis is its host's
            self._twin_host.set_xlim(xmin, xmax)
            return
        limits = _finite_limits(xmin, xmax)
        self._set_properties({"x_limits": limits})
        self._xlim = limits

    def get_xlim(self) -> Optional[Tuple[float, float]]:
        """The x limits last set from Python, or None (the window may have been
        panned or zoomed since: its view is not read back)."""
        if self._twin_host is not None:
            return self._twin_host.get_xlim()
        return self._xlim

    def get_ylim(self) -> Optional[Tuple[float, float]]:
        """The y limits last set from Python, or None (see :meth:`get_xlim`)."""
        return self._ylim

    def set_ylim(self, ymin: float, ymax: Optional[float] = None) -> None:
        limits = _finite_limits(ymin, ymax)
        self._set_properties({"y_limits": limits})
        self._ylim = limits

    def set_zlim(self, zmin: float, zmax: Optional[float] = None) -> None:
        self._set_3d_or_update({"z_limits": _finite_limits(zmin, zmax)})

    def set_light_mode(self, mode: str) -> None:
        """3D axes light: ``"fixed"`` (a direction tied to the data axes) or
        ``"headlight"`` (from the camera, follows it while orbiting)."""
        mode = str(mode).lower()
        if mode not in ("fixed", "headlight"):
            raise ValueError("light mode must be 'fixed' or 'headlight'")
        self._set_3d_or_update(
            {"light_mode": "Headlight" if mode == "headlight" else "Fixed"}
        )

    def set_light_angles(self, azimuth: float, elevation: float) -> None:
        """3D axes fixed light direction: azimuth (degrees from +X towards +Y)
        and elevation (degrees above the XY plane), like MATLAB's lightangle."""
        azimuth, elevation = float(azimuth), float(elevation)
        if not (math.isfinite(azimuth) and math.isfinite(elevation)):
            raise ValueError("light angles must be finite")
        # As Axes3D::light_angles(float, float) turns them into a direction.
        az = math.radians(_float32(azimuth))
        el = math.radians(_float32(elevation))
        direction = (math.cos(el) * math.cos(az), math.cos(el) * math.sin(az), math.sin(el))
        self._set_3d_or_update({"light_dir": direction})

    def set_fog(self, strength: float) -> None:
        """3D axes fog: fade every series towards the background with distance
        from the camera; 0 (off) to 1 (strongest)."""
        strength = float(strength)
        if not math.isfinite(strength):
            raise ValueError("fog strength must be finite")
        self._set_3d_or_update({"fog": min(max(strength, 0.0), 1.0)})

    def set(self, **properties) -> None:
        """Set any properties of the axes in one message::

            ax.set(minor_grid=False, tick_length=8, x_limits=(0, 10), ylabel="V")

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything is sent.  A twin leaves ``title``, ``xlabel`` and
        ``x_limits`` to its host.  ``bar_mode`` goes ahead in a message of its
        own.
        """
        from . import _props

        for name in ("x_limits", "y_limits", "z_limits"):   # dates, as in set_xlim()
            try:
                properties[name] = tuple(map(_coord, properties[name]))
            except (KeyError, TypeError, ValueError):
                pass   # not given, or resolve() says what is wrong with it
        table = "Axes3DState" if self._is_3d else "AxesState"
        values = _props.resolve(
            (table,), properties, "a 3D axes" if self._is_3d else "a 2D axes").get(table, {})
        if "bar_mode" in values:
            # In a message of its own: it refits the limits to the bars, and
            # the limits given here come after that.
            mode = values.pop("bar_mode")
            self.set_bar_mode(next(k for k, v in _BAR_MODES.items() if v == mode))
        host = {}
        if self._twin_host is not None:
            host = {k: values.pop(k) for k in ("title", "xlabel", "x_limits") if k in values}
        parts = [(ax, v) for ax, v in ((self._twin_host, host), (self, values)) if v]
        self._session._set_properties_batch(
            [(ax._figure_id, P.NODE_AXES, ax._index, table, v) for ax, v in parts])
        for ax, v in parts:
            ax._remember_limits(v)

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes on this axes."""
        from . import _props

        return _props.properties(("Axes3DState" if self._is_3d else "AxesState",))

    def _remember_limits(self, values: dict) -> None:
        """Keep get_xlim() / get_ylim() in step with the property @p values sent."""
        # An automatic mode drops the limits the same change does not give.
        dropped = values.get("autoscale_mode", _MANUAL) != _MANUAL
        for name, attr in (("x_limits", "_xlim"), ("y_limits", "_ylim")):
            if name in values:
                lim = values[name]
                setattr(self, attr, None if lim is None else (lim["lower"], lim["upper"]))
            elif dropped:
                setattr(self, attr, None)

    def _set_properties(self, values: dict) -> None:
        """REQ_SET_PROPERTIES on this axes' state table."""
        table = "Axes3DState" if self._is_3d else "AxesState"
        self._session._set_properties(
            self._figure_id, P.NODE_AXES, self._index, table, values
        )

    def _set_or_update(self, values: dict) -> None:
        """REQ_SET_PROPERTIES on this axes with @p values."""
        self._set_properties(values)

    def _set_3d_or_update(self, values: dict) -> None:
        """_set_or_update for a property only a 3D axes has: a 2D axes gets
        nothing."""
        if not self._is_3d:
            return
        self._set_or_update(values)

    def _set_2d_or_update(self, values: dict) -> None:
        """_set_or_update for a property only a 2D axes has (AxesState); a 3D
        axes raises ValueError."""
        if self._is_3d:
            raise ValueError(f"{', '.join(values)} needs a 2D axes (this one is 3D)")
        self._set_or_update(values)

    def set_xlabel(self, label: str) -> None:
        if self._twin_host is not None:   # the host draws the x axis and title
            self._twin_host.set_xlabel(label)
            return
        self._set_properties({"xlabel": label})

    def set_ylabel(self, label: str) -> None:
        self._set_properties({"ylabel": label})

    def set_title(self, title: str, bold: Optional[bool] = None) -> None:
        """Set the title; ``bold`` True or False also sets its weight."""
        if self._twin_host is not None:   # the host draws the x axis and title
            self._twin_host.set_title(title, bold)
            return
        self._set_properties(_title_values(title, bold))

    def set_xscale(self, scale: str) -> None:
        """Set the x axis scale: "linear", "log" (log10), "log2" or "sqrt"."""
        self._send_scale("xscale", scale)

    def set_yscale(self, scale: str) -> None:
        """Set the y axis scale: "linear", "log" (log10), "log2" or "sqrt"."""
        self._send_scale("yscale", scale)

    def _send_scale(self, prop: str, scale: str) -> None:
        wire = scale_to_wire(scale)   # the ScaleType enum's order
        self._set_2d_or_update({prop: wire})

    def set_bar_mode(self, mode: str) -> None:
        """How several bar series at the same positions are drawn.

        ``"grouped"`` (default) puts them side by side, ``"stacked"`` stacks
        them (negative values stack downwards separately) and ``"overlay"``
        draws them over each other.
        """
        if mode not in _BAR_MODES:
            raise ValueError(f"bar mode must be one of {sorted(_BAR_MODES)}, got {mode!r}")
        self._set_2d_or_update(
            {"bar_mode": _BAR_MODES[mode]},   # the BarMode enum's order
        )
        changed = mode != self._bar_mode
        self._bar_mode = mode
        if changed:
            # The easy API fits limits client-side: refit its bars to the mode.
            from . import _easy

            _easy._refit_bars(self)

    @property
    def bar_mode(self) -> str:
        """The bar mode last set from Python (``"grouped"`` by default)."""
        return self._bar_mode

    def set_xaxis_datetime(self, enabled: bool = True) -> None:
        """Show x tick labels as dates/times (x values are Unix epoch seconds, UTC)."""
        self._set_2d_or_update({"x_datetime": bool(enabled)})

    def set_yaxis_datetime(self, enabled: bool = True) -> None:
        """Show y tick labels as dates/times (y values are Unix epoch seconds, UTC)."""
        self._set_2d_or_update({"y_datetime": bool(enabled)})

    def grid(self, visible: bool = True) -> None:
        self._set_properties({"grid": bool(visible)})

    def show_axes(self, visible: bool = True) -> None:
        """``False`` hides all that is drawn around the data: grid, border or
        3D box, ticks, axis labels and 3D arrows.  The title and the legend stay."""
        self._set_properties({"axes_visible": bool(visible)})

    def set_xticks(self, ticks=None, labels=None) -> None:
        """Fixed x ticks at ``ticks`` (inside the limits), labelled with
        ``labels`` or the formatted values; ``[]`` hides the ticks and
        ``None`` goes back to automatic ticks."""
        self._send_ticks(0, ticks, labels)

    def set_yticks(self, ticks=None, labels=None) -> None:
        """Fixed y ticks; see :meth:`set_xticks`."""
        self._send_ticks(1, ticks, labels)

    def _send_ticks(self, axis: int, ticks, labels) -> None:
        if ticks is None:
            pos: List[float] = []
        else:
            pos = _floats(ticks)
            if not all(math.isfinite(p) for p in pos):
                raise ValueError("tick positions must be finite")
        names: List[str] = []
        if labels is not None and ticks is not None:
            names = [str(n) for n in labels]
            if len(names) != len(pos):
                raise ValueError(f"{len(names)} labels for {len(pos)} ticks")
            # A label may not contain the separator; an empty one is drawn blank.
            names = [n.replace("\x1f", " ") or " " for n in names]
        # Absent ticks are automatic; positions are sent whole.
        value = None if ticks is None else {"positions": pos, "labels": names}
        self._set_2d_or_update({"xticks" if axis == 0 else "yticks": value})

    # ── matplotlib-style plot calls (the same ones the easy API and the
    #    Rust client offer), on this axes ────────────────────────────────

    def _easy_call(self, name: str, *args, **kwargs):
        if self._is_3d:
            raise TypeError(f"Axes.{name}() needs a 2D axes (this one is 3D)")
        from . import _easy

        with _easy._target_axes(self):
            return getattr(_easy, name)(*args, **kwargs)

    def plot(self, *args, **kwargs):
        """Line plot with matplotlib arguments, as :func:`spectra.plot`:
        ``ax.plot(y)``, ``ax.plot(x, y, "r--", label="a")``.  Unlike
        :meth:`line` it accepts format strings and fits the limits to the data."""
        return self._easy_call("plot", *args, **kwargs)

    def step(self, *args, where: str = "pre", **kwargs):
        """Step plot, as :func:`spectra.step`."""
        return self._easy_call("step", *args, where=where, **kwargs)

    def errorbar(self, x, y, yerr=None, xerr=None, **kwargs):
        """Data with error bars, as :func:`spectra.errorbar`; returns
        ``(data_series, bar_series)``."""
        return self._easy_call("errorbar", x, y, yerr=yerr, xerr=xerr, **kwargs)

    def fill_between(self, x, y1, y2=0.0, **kwargs):
        """Fill between ``y1`` and ``y2``, as :func:`spectra.fill_between`."""
        return self._easy_call("fill_between", x, y1, y2, **kwargs)

    def hline(self, y: float, color="gray", label: str = ""):
        """Horizontal reference line at ``y``."""
        return self._easy_call("hline", y, color=color, label=label)

    def vline(self, x: float, color="gray", label: str = ""):
        """Vertical reference line at ``x``."""
        return self._easy_call("vline", x, color=color, label=label)

    def boxplot(self, datasets, **kwargs):
        """Box-and-whisker plot of one or more datasets, as :func:`spectra.boxplot`."""
        return self._easy_call("boxplot", datasets, **kwargs)

    def hist(self, values, bins: int = 30, **kwargs):
        """Histogram, as :func:`spectra.hist` (:meth:`histogram` is the
        lower-level call without automatic limits)."""
        return self._easy_call("hist", values, bins=bins, **kwargs)

    def subscribe_topic(self, name: str) -> Series:
        """Plot a live topic (see :class:`spectra.Publisher`): the backend
        feeds a new series in this axes with every sample published on
        *name*.  Returns that series (style it like any other).  The topic
        must already be declared by a publisher (``BackendError`` otherwise)."""
        from ._series import Series

        payload = codec.encode_req_subscribe_topic(str(name), self._figure_id, self._index)
        reply = self._session._request(P.REQ_SUBSCRIBE_TOPIC, payload)
        index = codec.decode_resp_subscribe_topic(reply["payload"])["series_index"]
        series = Series(self._session, self._figure_id, index, "line3d" if self._is_3d else "line", str(name))
        series._has_data = True
        self._series_list.append(series)
        return series

    def colorbar(self, visible: bool = True, label: Optional[str] = None) -> None:
        """Show (or hide) a colorbar for this axes' colormapped series
        (colormapped scatters, surfaces, images).  ``label`` is the text
        along the bar, e.g. ``ax.colorbar(label="Temperature (K)")``."""
        self._set_or_update({"colorbar_visible": bool(visible)})
        if label is not None:
            self.set_colorbar_label(label)

    def set_colorbar_label(self, label: str) -> None:
        """Text along the colorbar (``""`` removes it)."""
        self._set_or_update({"colorbar_label": str(label)})

    def legend(self, visible: bool = True) -> None:
        """Show the legend, or hide it with ``False``.  A figure has one switch
        for the legends of all its axes; a series without a label, or with
        ``show_in_legend=False``, has no entry."""
        self._session._set_properties(self._figure_id, P.NODE_FIGURE, 0, "FigureState",
                                      {"legend_visible": bool(visible)})

    # ─── Text annotations ────────────────────────────────────────────────

    def text(
        self,
        x: float,
        y: float,
        s: str,
        *,
        color: Optional[Tuple[float, float, float, float]] = None,
        fontsize: float = 0.0,
        ha: str = "left",
        va: str = "bottom",
        bbox=None,
        halo=None,
        rotation: float = 0.0,
        clip: bool = True,
        bold: bool = False,
    ) -> "TextAnnotation":
        """Place text with its anchor at data coordinates (x, y) (2D axes only).

        ``color`` is an RGBA tuple (None = theme text colour), ``fontsize`` is in
        pixels (0 = axis-label size), ``ha`` is "left"/"center"/"right" and
        ``va`` is "top"/"middle"/"bottom" (alignment relative to the anchor).
        ``bbox`` draws a background box: True for the theme default, or a dict
        with ``pad`` (pixels), ``facecolor`` / ``edgecolor`` (RGBA tuples) and
        ``linewidth`` (0 = no border).  ``halo`` outlines the glyphs: True for
        the theme background colour or an RGBA tuple.  ``rotation`` is in
        degrees, counter-clockwise about the anchor.

        What lies outside the plot area is cut off; ``clip=False`` draws the
        text wherever its anchor is in the figure, such as a subtitle above the
        plot.  ``bold`` sets the text in bold.
        """
        ann = TextAnnotation(self, len(self._annotations), x, y, s)
        ann._color = tuple(color) if color is not None else None
        ann._font_size = float(fontsize)
        ann._halign = _parse_align(ha, _HALIGN, "ha")
        ann._valign = _parse_align(va, _VALIGN, "va")
        ann._set_style(bbox, halo, rotation)
        ann._clip = bool(clip)
        ann._bold = bool(bold)
        ann._send(append=True)
        self._annotations.append(ann)
        return ann

    def annotate(
        self,
        s: str,
        xy: Tuple[float, float],
        xytext: Optional[Tuple[float, float]] = None,
        *,
        color: Optional[Tuple[float, float, float, float]] = None,
        fontsize: float = 0.0,
        bbox=None,
        halo=None,
        rotation: float = 0.0,
        clip: bool = True,
        bold: bool = False,
    ) -> "TextAnnotation":
        """Place text centred at ``xytext`` with an arrow pointing to ``xy``.

        Without ``xytext`` the text sits at ``xy`` and no arrow is drawn.
        ``bbox``, ``halo``, ``rotation``, ``clip`` and ``bold`` are as in :meth:`text`.
        """
        if xytext is None:
            return self.text(xy[0], xy[1], s, color=color, fontsize=fontsize, bbox=bbox,
                             halo=halo, rotation=rotation, clip=clip, bold=bold)
        ann = TextAnnotation(self, len(self._annotations), xytext[0], xytext[1], s)
        ann._color = tuple(color) if color is not None else None
        ann._font_size = float(fontsize)
        ann._halign = 1
        ann._valign = 1
        ann._arrow = (_coord(xy[0]), _coord(xy[1]))
        ann._set_style(bbox, halo, rotation)
        ann._clip = bool(clip)
        ann._bold = bool(bold)
        ann._send(append=True)
        self._annotations.append(ann)
        return ann

    @property
    def annotations(self) -> List["TextAnnotation"]:
        return list(self._annotations)

    def clear_annotations(self) -> None:
        """Remove every text annotation from this axes."""
        payload = codec.encode_req_clear_annotations(self._figure_id, self._index)
        self._session._request(P.REQ_CLEAR_ANNOTATIONS, payload)
        for ann in self._annotations:
            ann._index = -1
        self._annotations.clear()

    def remove_series(self, index: int) -> None:
        """Remove the series at position ``index`` of this axes (``self.series``).

        The backend addresses series figure-wide, so the position is mapped to
        the series' figure-wide index; removing from the second subplot no
        longer removes a series of the first.
        """
        if not -len(self._series_list) <= index < len(self._series_list):
            raise IndexError(
                f"series index {index} out of range for axes with "
                f"{len(self._series_list)} series"
            )
        figure_index = self._series_list[index]._index
        payload = codec.encode_req_remove_series(
            figure_id=self._figure_id,
            series_index=figure_index,
        )
        self._session._request(P.REQ_REMOVE_SERIES, payload)
        self._on_series_removed(figure_index)

    def clear(self) -> None:
        """Remove all series from this axes."""
        # Remove highest index first so the remaining indices in this axes stay
        # valid; _on_series_removed re-indexes series in sibling axes.
        for s in sorted(self._series_list, key=lambda s: s._index, reverse=True):
            index = s._index
            payload = codec.encode_req_remove_series(
                figure_id=self._figure_id,
                series_index=index,
            )
            self._session._request(P.REQ_REMOVE_SERIES, payload)
            self._on_series_removed(index)
        self._series_list.clear()

    def _sibling_axes(self) -> List["Axes"]:
        """All axes of the owning figure (including self), without duplicates."""
        figure_axes = getattr(self, "_figure_axes", None)
        axes: List[Axes] = list(figure_axes) if figure_axes is not None else []
        if not any(a is self for a in axes):
            axes.append(self)
        return axes

    def _on_series_removed(self, index: int) -> None:
        """Mirror the backend after removing figure-wide series ``index``.

        The backend erases the series and shifts every later series index in
        the figure down by one, so drop the removed proxy from every axes and
        decrement the index of each later Series proxy (once per object).
        """
        seen = set()
        for ax in self._sibling_axes():
            ax._series_list = [s for s in ax._series_list if s._index != index]
            for s in ax._series_list:
                if id(s) in seen:
                    continue
                seen.add(id(s))
                if s._index > index:
                    s._index -= 1

    def batch(self) -> "_AxesBatchContext":
        """Context manager for batching multiple property updates into one IPC call.

        Usage::

            with ax.batch() as b:
                b.set_xlim(0, 10)
                b.set_ylim(-1, 1)
                b.set_xlabel("Time")
                b.set_ylabel("Value")
                b.grid(True)
        """
        return _AxesBatchContext(self)

    @property
    def is_3d(self) -> bool:
        return getattr(self, "_is_3d", False)

    def __repr__(self) -> str:
        is_3d = getattr(self, "_is_3d", False)
        return f"Axes(figure_id={self._figure_id}, index={self._index}, is_3d={is_3d})"



# spectra::ScaleType wire values (src/ipc/axes_format_state.hpp).
_SCALES = {"linear": 0, "log": 1, "log10": 1, "log2": 2, "sqrt": 3}


def _float32(value: float) -> float:
    """@p value rounded to a C++ float, as the backend's float arguments are."""
    return struct.unpack("f", struct.pack("f", value))[0]


def _title_values(title: str, bold: Optional[bool]) -> dict:
    values = {"title": title}
    if bold is not None:
        values["title_bold"] = bool(bold)
    return values


def scale_to_wire(scale: str) -> int:
    key = str(scale).lower()
    if key not in _SCALES:
        raise ValueError(f"unknown scale {scale!r}; expected one of {sorted(_SCALES)}")
    return _SCALES[key]


def _fill_style(fill_alpha: Optional[float], edge_width: Optional[float],
                edge_color: Optional[Sequence[float]]) -> dict:
    """Fill-style property values for the given arguments only ({} keeps the
    defaults)."""
    values = {}
    if fill_alpha is not None:
        a = float(fill_alpha)
        if not (math.isfinite(a) and 0.0 <= a <= 1.0):
            raise ValueError(f"fill_alpha must be in [0, 1], got {fill_alpha!r}")
        values["fill_alpha"] = a
    if edge_width is not None:
        w = float(edge_width)
        if not (math.isfinite(w) and w >= 0.0):
            raise ValueError(f"edge_width must be >= 0, got {edge_width!r}")
        values["edge_width"] = w
    if edge_color is not None:
        c = [float(v) for v in edge_color]
        if len(c) not in (3, 4) or not all(0.0 <= v <= 1.0 for v in c):
            raise ValueError(f"edge_color must be 3 or 4 floats in [0, 1], got {edge_color!r}")
        values["edge_color"] = {"r": c[0], "g": c[1], "b": c[2],
                                "a": c[3] if len(c) == 4 else 1.0}
    return values



def _grid(values, allow_rgb: bool):
    """2D grid (or RGB(A) image) -> (rows, cols, channels, row-major values:
    a float32 array, or a list without NumPy)."""
    try:
        import numpy as np
    except ImportError:  # pragma: no cover - numpy is optional
        np = None
    if np is not None:
        arr = np.asanyarray(values)
        if arr.dtype == object:
            raise ValueError("grid values must be numbers")
        is_int = np.issubdtype(arr.dtype, np.integer) or arr.dtype == np.bool_
        arr = np.asarray(_unmasked(np, arr)).astype(np.float32)
        if arr.ndim == 3 and allow_rgb and arr.shape[2] in (3, 4):
            if is_int:
                arr = arr / 255.0
            rows, cols, ch = arr.shape
            if ch == 3:
                arr = np.concatenate([arr, np.ones((rows, cols, 1), dtype=np.float32)], axis=2)
            return rows, cols, 4, np.clip(arr, 0.0, 1.0).ravel()
        if arr.ndim != 2 or arr.shape[0] == 0 or arr.shape[1] == 0:
            raise ValueError(f"expected a 2D grid of values, got shape {arr.shape}")
        return arr.shape[0], arr.shape[1], 1, arr.ravel()
    rows_list = [list(r) for r in values]
    if not rows_list or not rows_list[0]:
        raise ValueError("expected a non-empty 2D grid of values")
    cols = len(rows_list[0])
    if any(len(r) != cols for r in rows_list):
        raise ValueError("every row of the grid must have the same length")
    return len(rows_list), cols, 1, [float(v) for r in rows_list for v in r]


def _node_coords(x, y, cols: int, rows: int):
    """Contour node coordinates as 1D lists, or (None, None) for the defaults."""
    if x is None and y is None:
        return None, None
    if x is None or y is None:
        raise ValueError("give both x and y, or neither")

    def axis(v, n, along_cols):
        if hasattr(v, "ndim") and getattr(v, "ndim") == 2:
            v = v[0, :] if along_cols else v[:, 0]
        elif not hasattr(v, "ndim"):
            items = list(v)
            if items and isinstance(items[0], (list, tuple)):
                v = items[0] if along_cols else [r[0] for r in items]
        out = _floats(v)
        if len(out) != n:
            raise ValueError(f"expected {n} {'x' if along_cols else 'y'} coordinates, got {len(out)}")
        return out

    return axis(x, cols, True), axis(y, rows, False)


def _levels_arg(levels):
    """(approximate count, explicit values) from an int or a sequence of levels."""
    if isinstance(levels, bool):
        raise TypeError("levels must be an int or a sequence of numbers")
    if isinstance(levels, int):
        return max(1, min(256, levels)), []
    values = [v for v in _floats(levels) if math.isfinite(v)]
    if not values:
        raise ValueError("levels must hold at least one finite number")
    return len(values), values


def _finite_range(values) -> Optional[Tuple[float, float]]:
    """(min, max) of the finite values, or None."""
    from ._easy import _finite_bounds

    bounds = _finite_bounds(values)
    return None if bounds is None else bounds[:2]


def _image_levels(levels, flat, channels) -> List[float]:
    """ImageState.levels for a 1-channel grid: a single value is the number of
    nice levels over the data's range (auto_levels, cover_range); >= 2 finite
    sorted values are sent as given.  Nothing for other channel counts."""
    lv = [float(v) for v in (levels or [])]
    if len(lv) == 1 and channels == 1:
        span = _finite_range(flat)
        if span is None:
            return []
        return _samples.auto_levels(*span, int(max(1.0, min(256.0, lv[0]))), True)
    if len(lv) >= 2 and all(math.isfinite(v) for v in lv) \
            and all(a <= b for a, b in zip(lv, lv[1:])):
        return lv
    return []


def _apply_cmap(series, cmap, vmin, vmax, values) -> None:
    """Colormap and value range; a missing vmin / vmax is the data's."""
    if cmap is not None:
        series.set_colormap(cmap)
    if vmin is None and vmax is None:
        return
    span = _finite_range(values) or (0.0, 1.0)
    lo = span[0] if vmin is None else float(vmin)
    hi = span[1] if vmax is None else float(vmax)
    series.set_colormap_range(lo, hi)

def _floats(data) -> List[float]:
    """Array-like (list, tuple, NumPy, pandas, datetimes) -> list of floats."""
    from ._easy import _to_list

    return _to_list(data)


def _from_origin(values) -> Tuple["object", float]:
    """``(offsets, origin)`` of positions that go as float32: time stamps keep their seconds."""
    origin = _choose_data_origin(values)
    return (_shift(values, origin) if origin else values), origin


def _with_doubles(values: dict) -> dict:
    """@p values of an AnnotationState with the doubles beside the coordinates in it (see
    the schema), 0 where float32 holds the number."""
    out = dict(values)
    arrow = values.get("arrow_to")
    if arrow is not None:
        ax, ay = arrow.values() if isinstance(arrow, dict) else arrow
        values = {**values, "arrow_x": ax, "arrow_y": ay}
    for name in ("x", "y", "arrow_x", "arrow_y"):
        if name in values:
            v = values[name]
            out[name + "64"] = 0.0 if _float32_exact(v) or v != v else v
    return out


def _coord(v) -> float:
    """One position on an axis: a number, or a date as in the data (Unix seconds)."""
    from . import _easy

    return _easy._coord(v)


def _category_names(x) -> Optional[List[str]]:
    """Category names when ``x`` holds strings, else None."""
    if isinstance(x, str):
        return None
    try:
        items = list(x.tolist()) if hasattr(x, "tolist") else list(x)
    except TypeError:
        return None
    if items and all(isinstance(v, str) for v in items):
        return [str(v) for v in items]
    return None


_HALIGN = {"left": 0, "center": 1, "centre": 1, "right": 2}
_MANUAL = ENUMS["AutoscaleMode"][1]["Manual"]
# spectra::BarMode wire values.
_BAR_MODES = {"grouped": 0, "stacked": 1, "overlay": 2}

_VALIGN = {"top": 0, "middle": 1, "center": 1, "centre": 1, "bottom": 2, "baseline": 2}


def _rgba(c) -> Optional[Tuple[float, ...]]:
    """RGBA tuple from None / "none" / an RGB(A) sequence of 0..1 floats."""
    if c is None or (isinstance(c, str) and c.lower() == "none"):
        return None
    if isinstance(c, str):
        from ._colors import to_rgba

        c = to_rgba(c)
    vals = tuple(float(v) for v in c)
    if len(vals) not in (3, 4):
        raise ValueError(f"expected an RGB or RGBA colour, got {c!r}")
    return vals if len(vals) == 4 else vals + (1.0,)


def _parse_align(value, table: dict, what: str) -> int:
    if isinstance(value, int) and 0 <= value <= 2:
        return value
    key = str(value).lower()
    if key not in table:
        raise ValueError(f"invalid {what} {value!r}; expected one of {sorted(set(table))}")
    return table[key]


class TextAnnotation:
    """Proxy for a text annotation on a 2D axes (see :meth:`Axes.text`).

    Setters send the full annotation state, packed like
    ``spectra::ipc::pack_annotation()`` in src/ipc/annotation_state.hpp.
    """

    __slots__ = (
        "_axes",
        "_index",
        "_x",
        "_y",
        "_text",
        "_color",
        "_font_size",
        "_halign",
        "_valign",
        "_arrow",
        "_visible",
        "_bbox",
        "_halo",
        "_halo_color",
        "_halo_width",
        "_rotation",
        "_clip",
        "_bold",
    )

    def __init__(self, axes: Axes, index: int, x: float, y: float, text: str) -> None:
        self._axes = axes
        self._index = index
        self._x = _coord(x)
        self._y = _coord(y)
        self._text = str(text)
        self._color: Optional[Tuple[float, ...]] = None
        self._font_size = 0.0
        self._halign = 0
        self._valign = 2
        self._arrow: Optional[Tuple[float, float]] = None
        self._visible = True
        # Background box: None, or (pad px, fill RGBA or None, edge RGBA or None, edge width).
        self._bbox: Optional[Tuple[float, Optional[Tuple[float, ...]], Optional[Tuple[float, ...]], float]] = None
        self._halo = False
        self._halo_color: Optional[Tuple[float, ...]] = None
        self._halo_width = 2.0
        self._rotation = 0.0
        self._clip = True
        self._bold = False

    def _set_style(self, bbox, halo, rotation) -> None:
        """Store bbox / halo / rotation arguments (see Axes.text)."""
        if bbox is None or bbox is False:
            self._bbox = None
        elif bbox is True:
            self._bbox = (4.0, None, None, 1.0)
        elif isinstance(bbox, dict):
            fc = bbox.get("facecolor", bbox.get("fc"))
            ec = bbox.get("edgecolor", bbox.get("ec"))
            lw = bbox.get("linewidth", bbox.get("lw", 1.0))
            self._bbox = (
                float(bbox.get("pad", 4.0)),
                _rgba(fc),
                _rgba(ec),
                0.0 if ec in ("none", "None") else float(lw),
            )
        else:
            raise TypeError("bbox must be None, True/False or a dict")
        if halo is None or halo is False:
            self._halo = False
        elif halo is True:
            self._halo = True
        else:
            self._halo = True
            self._halo_color = _rgba(halo)
        self._rotation = float(rotation or 0.0)

    @property
    def index(self) -> int:
        return self._index

    @property
    def text(self) -> str:
        return self._text

    @property
    def position(self) -> Tuple[float, float]:
        return (self._x, self._y)

    def _packed(self) -> List[float]:
        c = self._color
        r, g, b, a = (tuple(c) + (1.0,))[:4] if c is not None else (0.0, 0.0, 0.0, 1.0)
        ax, ay = self._arrow if self._arrow is not None else (0.0, 0.0)
        return [
            self._x,
            self._y,
            1.0 if c is not None else 0.0,
            float(r),
            float(g),
            float(b),
            float(a),
            self._font_size,
            float(self._halign),
            float(self._valign),
            1.0 if self._arrow is not None else 0.0,
            float(ax),
            float(ay),
            1.0 if self._visible else 0.0,
        ] + self._packed_style()

    def _packed_style(self) -> List[float]:
        """Optional style tail of ipc::pack_annotation() (box, halo, rotation)."""
        if self._bbox is None and not self._halo and self._rotation == 0.0 \
                and self._halo_color is None and self._halo_width == 2.0:
            return []

        def rgba(c):
            return list((tuple(c) + (1.0,))[:4]) if c is not None else [0.0, 0.0, 0.0, 1.0]

        pad, fill, edge, edge_w = self._bbox if self._bbox is not None else (4.0, None, None, 1.0)
        return (
            [1.0 if self._bbox is not None else 0.0, float(pad)]
            + [1.0 if fill is not None else 0.0] + rgba(fill)
            + [1.0 if edge is not None else 0.0] + rgba(edge)
            + [float(edge_w), 1.0 if self._halo else 0.0]
            + [1.0 if self._halo_color is not None else 0.0] + rgba(self._halo_color)
            + [float(self._halo_width), float(self._rotation)]
        )

    def _doc_values(self) -> dict:
        """The AnnotationState for the backend, as
        ipc::unpack_annotation() and apply_annotation_state() read its
        floats: every property, but a colour or halo colour only when set
        (an unset one kept the one set before)."""
        packed = self._packed()
        style = packed[14:]

        def num(v, fallback, lo, hi):
            return v if math.isfinite(v) and lo <= v <= hi else fallback

        def rgba(i):
            return tuple(num(style[i + k], 1.0 if k == 3 else 0.0, 0.0, 1.0) for k in range(4))

        values = {
            "x": packed[0],
            "y": packed[1],
            "text": self._text,
            "font_size": packed[7] if packed[7] > 0.0 else 0.0,
            "halign": self._halign,
            "valign": self._valign,
            "arrow_to": (packed[11], packed[12]) if packed[10] else None,
            "visible": bool(packed[13]),
            "box": None,
            "halo": False,
            "halo_width": 2.0,
            "rotation": 0.0,
            "clip": self._clip,
            "bold": self._bold,
        }
        if packed[2]:
            values["color"] = tuple(packed[3:7])
        if style:
            if style[0]:
                values["box"] = {
                    "pad": num(style[1], 4.0, 0.0, 1000.0),
                    "fill": rgba(3) if style[2] else None,
                    "edge": rgba(8) if style[7] else None,
                    "edge_width": num(style[12], 1.0, 0.0, 1000.0),
                }
            values["halo"] = bool(style[13])
            if style[14]:
                values["halo_color"] = rgba(15)
            values["halo_width"] = num(style[19], 2.0, 0.0, 1000.0)
            values["rotation"] = num(style[20], 0.0, -1.0e6, 1.0e6)
        return _with_doubles(values)

    def _send(self, append: bool = False) -> None:
        if self._index < 0:
            raise RuntimeError("annotation was removed by clear_annotations()")
        ax = self._axes
        session = ax._session
        values = self._doc_values()
        if not append:
            session._set_properties(ax._figure_id, P.NODE_ANNOTATION, ax._index,
                                    "AnnotationState", values, annotation=self._index)
            return
        from . import _doc_encode

        props, state = _doc_encode.state_and_ids("AnnotationState", values)
        payload = codec.encode_req_add_annotation(ax._figure_id, ax._index, props, state)
        session._request(P.REQ_ADD_ANNOTATION, payload)

    def set(self, **properties) -> "TextAnnotation":
        """Set any properties of the annotation in one message::

            note.set(text="peak", color="C1", box={"fill": "white"}, rotation=30)

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything is sent.
        """
        from . import _props

        if self._index < 0:
            raise RuntimeError("annotation was removed by clear_annotations()")
        values = _props.resolve(
            ("AnnotationState",), properties, "a text annotation").get("AnnotationState")
        if not values:
            return self
        ax = self._axes
        # A 0 only where it takes the place of a double.
        before = _with_doubles({"x": self._x, "y": self._y, "arrow_to": self._arrow})
        sent = {name: v for name, v in _with_doubles(values).items()
                if name in values or v != 0.0 or before.get(name)}
        ax._session._set_properties(ax._figure_id, P.NODE_ANNOTATION, ax._index,
                                    "AnnotationState", sent, annotation=self._index)
        # The other setters send the whole annotation again.
        for name, value in values.items():
            if name == "box" and value is not None:
                fill, edge = value.get("fill"), value.get("edge")
                value = (value.get("pad", 4.0), fill and tuple(fill.values()),
                         edge and tuple(edge.values()), value.get("edge_width", 1.0))
            elif isinstance(value, dict):
                value = tuple(value.values())
            setattr(self, {"box": "_bbox", "arrow_to": "_arrow"}.get(name, "_" + name), value)
        return self

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes."""
        from . import _props

        return _props.properties(("AnnotationState",))

    def set_text(self, text: str) -> "TextAnnotation":
        self._text = str(text)
        self._send()
        return self

    def set_position(self, x: float, y: float) -> "TextAnnotation":
        self._x, self._y = _coord(x), _coord(y)
        self._send()
        return self

    def set_color(self, r: float, g: float, b: float, a: float = 1.0) -> "TextAnnotation":
        self._color = (float(r), float(g), float(b), float(a))
        self._send()
        return self

    def set_fontsize(self, px: float) -> "TextAnnotation":
        self._font_size = max(0.0, float(px))
        self._send()
        return self

    def set_alignment(self, ha: str = "left", va: str = "bottom") -> "TextAnnotation":
        self._halign = _parse_align(ha, _HALIGN, "ha")
        self._valign = _parse_align(va, _VALIGN, "va")
        self._send()
        return self

    def set_arrow(self, x: Optional[float], y: Optional[float] = None) -> "TextAnnotation":
        """Point an arrow at (x, y); ``set_arrow(None)`` removes it."""
        self._arrow = None if x is None else (_coord(x), _coord(y if y is not None else 0.0))
        self._send()
        return self

    def set_visible(self, visible: bool = True) -> "TextAnnotation":
        self._visible = bool(visible)
        self._send()
        return self

    def set_bbox(self, bbox=True) -> "TextAnnotation":
        """Background box: True (theme default), False/None (none) or a dict
        with ``pad``, ``facecolor``, ``edgecolor``, ``linewidth``."""
        self._set_style(bbox, self._halo, self._rotation)
        self._send()
        return self

    def set_halo(self, halo=True, width: Optional[float] = None) -> "TextAnnotation":
        """Glyph outline: True (theme background), an RGBA tuple, or False."""
        self._halo_color = None
        bb = self._bbox
        self._set_style(None, halo, self._rotation)
        self._bbox = bb
        if width is not None:
            self._halo_width = max(0.0, float(width))
        self._send()
        return self

    def set_rotation(self, degrees: float) -> "TextAnnotation":
        """Rotation in degrees, counter-clockwise about the anchor."""
        self._rotation = float(degrees)
        self._send()
        return self

    def __repr__(self) -> str:
        return f"TextAnnotation(index={self._index}, text={self._text!r}, x={self._x}, y={self._y})"


class _AxesBatchContext:
    """Collects property changes and sends them in one REQ_SET_PROPERTIES."""

    __slots__ = ("_axes", "_changes")

    def __init__(self, axes: Axes) -> None:
        self._axes = axes
        self._changes: list = []    # REQ_SET_PROPERTIES changes

    def __enter__(self) -> "_AxesBatchContext":
        return self

    def __exit__(self, *args) -> None:
        session = self._axes._session
        session._set_properties_batch(self._changes)
        self._changes.clear()

    def _add(self, values: Optional[dict]) -> None:
        ax = self._axes
        if values is not None:
            table = "Axes3DState" if ax._is_3d else "AxesState"
            self._changes.append((ax._figure_id, P.NODE_AXES, ax._index, table, values))

    def set_xlim(self, xmin: float, xmax: Optional[float] = None) -> None:
        self._add({"x_limits": _finite_limits(xmin, xmax)})

    def set_ylim(self, ymin: float, ymax: Optional[float] = None) -> None:
        self._add({"y_limits": _finite_limits(ymin, ymax)})

    def set_xlabel(self, label: str) -> None:
        self._add({"xlabel": label})

    def set_ylabel(self, label: str) -> None:
        self._add({"ylabel": label})

    def set_title(self, title: str, bold: Optional[bool] = None) -> None:
        self._add(_title_values(title, bold))

    def grid(self, visible: bool = True) -> None:
        self._add({"grid": bool(visible)})

    def show_axes(self, visible: bool = True) -> None:
        self._add({"axes_visible": bool(visible)})

    def legend(self, visible: bool = True) -> None:
        self._changes.append((self._axes._figure_id, P.NODE_FIGURE, 0, "FigureState",
                              {"legend_visible": bool(visible)}))

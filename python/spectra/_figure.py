"""Figure proxy — lightweight handle to a backend-owned figure."""

from __future__ import annotations

from typing import TYPE_CHECKING, List, Optional

from . import _protocol as P
from . import _codec as codec
from ._errors import BackendError
from ._launcher import LOCAL_HAS_NO_WINDOWS

if TYPE_CHECKING:
    from ._session import Session
    from ._axes import Axes


# Share modes of Figure.set_layout(sharex=..., sharey=...), as spectra::ShareAxes.
_SHARE_MODES = {False: 0, "none": 0, True: 1, "all": 1, "row": 2, "col": 3}


def share_mode(mode) -> int:
    """matplotlib sharex/sharey value (True/"all", "row", "col", False/"none") -> ShareAxes."""
    if mode is None:
        return 0
    key = mode.lower() if isinstance(mode, str) else bool(mode)
    if key not in _SHARE_MODES:
        raise ValueError(f"share mode must be True, False, 'all', 'row', 'col' or 'none', got {mode!r}")
    return _SHARE_MODES[key]


class Figure:
    """Proxy for a figure managed by the spectra-backend.

    All mutations are sent to the backend via IPC.
    """

    __slots__ = (
        "_session",
        "_id",
        "_title",
        "_axes_list",
        "_visible",
        "_shown_once",
        "_window_id",
        "_opened_by_plot",
        "_suptitle",
        "_layout",
        "_size",
        "_style",
    )

    def __init__(self, session: Session, figure_id: int, title: str = "") -> None:
        self._session = session
        self._id = figure_id
        self._title = title
        self._axes_list: List[Axes] = []
        self._visible = False
        self._shown_once = False
        self._window_id: int = 0
        self._opened_by_plot = False  # an Easy API plot call opened the window, no show()
        self._suptitle = ""
        self._layout = [True, 0, 0]  # constrained, sharex, sharey
        self._size = None  # (width, height) the figure was created with, if known
        self._style: Optional[str] = None

    @property
    def id(self) -> int:
        return self._id

    @property
    def title(self) -> str:
        return self._title

    @title.setter
    def title(self, value: str) -> None:
        # The window tab's title (FigureStore::set_properties).
        self._set_or_update({"tab_title": value})
        self._title = value

    @property
    def style(self) -> Optional[str]:
        """Name of the plot style applied with :meth:`apply_style`, or ``None``."""
        return self._style

    def apply_style(self, name: str) -> None:
        """Apply the built-in plot style ``name`` to this figure.

        ``"default"``, ``"paper"``, ``"talk"``, ``"minimal"`` or ``"dark-paper"``
        (see :mod:`spectra.style`).  Existing axes and series are restyled; axes
        and series added later follow the style too.
        """
        from . import style as _style

        _style._check(name)
        self._session._request(P.REQ_APPLY_STYLE, codec.encode_req_apply_style(self._id, name))
        self._style = name

    def suptitle(self, text: str) -> None:
        """Set the figure title drawn centred above the subplot grid ("" removes it)."""
        text = str(text)
        self._set_or_update({"suptitle": text})
        self._suptitle = text

    def get_suptitle(self) -> str:
        return self._suptitle

    def set_layout(self, constrained: Optional[bool] = None, sharex=None, sharey=None) -> None:
        """Change the subplot layout.

        ``constrained`` sizes margins and gaps from the labels so they never
        overlap (on by default).  ``sharex`` / ``sharey`` link axis limits
        between subplots like matplotlib: ``True``/``"all"``, ``"row"``,
        ``"col"`` or ``False``/``"none"``; arguments left as None keep their value.
        """
        if constrained is not None:
            self._layout[0] = bool(constrained)
        for i, mode in ((1, sharex), (2, sharey)):
            if mode is not None:
                self._layout[i] = share_mode(mode)
        self._set_or_update(
            {   # ShareAxes is in the wire values' order
                "constrained_layout": bool(self._layout[0]),
                "share_x": self._layout[1],
                "share_y": self._layout[2],
            }
        )

    def set(self, **properties) -> None:
        """Set any properties of the figure in one message::

            fig.set(legend_position="TopLeft", margin_left=90, background="white")

        The names are those of :meth:`properties`; docs/python_properties.md
        has their defaults and notes.  ValueError for a wrong name or value,
        before anything is sent.
        """
        from . import _props
        from . import style as _style

        values = _props.resolve(("FigureState",), properties, "a figure").get("FigureState")
        if not values:
            return
        if values.get("style_name"):
            _style._check(values["style_name"])
        self._set_or_update(values)
        # What the other methods send again or read.
        self._title = values.get("tab_title", self._title)
        self._suptitle = values.get("suptitle", self._suptitle)
        if "style_name" in values:
            self._style = values["style_name"] or None
        for i, name in enumerate(("constrained_layout", "share_x", "share_y")):
            self._layout[i] = values.get(name, self._layout[i])
        width, height = self._size or (None, None)
        width, height = values.get("width", width), values.get("height", height)
        if width is not None and height is not None:
            self._size = (width, height)

    def properties(self) -> dict:
        """{name: type} of every property :meth:`set` takes."""
        from . import _props

        return _props.properties(("FigureState",))

    def _set_or_update(self, values: dict) -> None:
        """Send REQ_SET_PROPERTIES on FigureState with ``values``."""
        self._session._set_properties(self._id, P.NODE_FIGURE, 0, "FigureState", values)

    def tight_layout(self) -> None:
        """Turn on constrained layout (labels sized into the subplot spacing)."""
        self.set_layout(constrained=True)

    def subplot(self, rows: int, cols: int, index: int) -> Axes:
        """Create or get a subplot axes. Uses 1-based MATLAB-style indexing."""
        return self._subplot(rows, cols, index, is_3d=False)

    def subplot3d(self, rows: int = 1, cols: int = 1, index: int = 1) -> Axes:
        """Create or get a 3D subplot axes. Uses 1-based MATLAB-style indexing."""
        return self._subplot(rows, cols, index, is_3d=True)

    def _subplot(self, rows: int, cols: int, index: int, is_3d: bool) -> Axes:
        from ._axes import Axes

        if rows < 1 or cols < 1:
            raise ValueError(f"subplot: a grid of {rows} x {cols} has no cells")
        if not 1 <= index <= rows * cols:
            raise ValueError(
                f"subplot: index must be 1..{rows * cols} in a {rows} x {cols} grid, got {index}")
        payload = codec.encode_req_create_axes(
            figure_id=self._id,
            rows=rows,
            cols=cols,
            index=index,
            is_3d=is_3d,
        )
        resp = self._session._request(P.REQ_CREATE_AXES, payload)
        _, axes_index = codec.decode_resp_axes_created(resp["payload"])

        for ax in self._axes_list:
            if ax.index == axes_index:
                return ax
        ax = Axes(self._session, self._id, axes_index, is_3d=is_3d)
        ax._cell = (int(rows), int(cols), int(index))
        ax._figure_axes = self._axes_list
        self._axes_list.append(ax)
        return ax

    @property
    def axes(self) -> List[Axes]:
        return list(self._axes_list)

    @property
    def is_visible(self) -> bool:
        """Whether this figure's window is currently open."""
        if self._visible and self._session is not None:
            self._session._read_waiting_events()
        return self._visible

    @property
    def window_id(self) -> int:
        """The window ID this figure is displayed in (0 if not shown yet)."""
        return self._window_id

    def show(self, window_id: int = 0) -> None:
        """Show this figure in a window.  One that is open stays as it is.

        Args:
            window_id: If non-zero, add this figure as a tab in the specified
                       window instead of spawning a new window. Use
                       ``other_fig.window_id`` to get a valid window ID.

        Raises :class:`~spectra.BackendError` in a session without a backend
        (``transport="local"``): it has no windows.
        """
        if getattr(self._session, "_local", False):
            raise BackendError(501, LOCAL_HAS_NO_WINDOWS)
        self._opened_by_plot = False
        if self.is_visible and window_id in (0, self._window_id):
            return
        payload = codec.encode_req_show(self._id, window_id=window_id)
        resp = self._session._request(P.REQ_SHOW, payload)
        # Backend returns the window_id in the response header
        resp_wid = resp.get("header", {}).get("window_id", 0)
        if resp_wid:
            self._window_id = resp_wid
        self._visible = True
        self._shown_once = True

    def savefig(
        self,
        path,
        width: int = 0,
        height: int = 0,
        format: Optional[str] = None,
        theme: Optional[str] = None,
        dpi=None,
        transparent: bool = False,
        vectors_only: bool = False,
        embed_font: bool = False,
    ) -> str:
        """Write this figure to a PNG, SVG, PDF or HTML file and return its absolute path.

        An HTML file is an interactive page for any browser: zoom, pan, read
        values.  It needs no network connection and holds the data of the
        figure's visible curves, so whoever has the file has that data.

        ``path`` may also be a binary file object (``io.BytesIO()``, an open
        file): the image bytes are written to it (PNG unless ``format`` is
        given) and ``""`` is returned.

        The backend renders the figure offscreen (no window has to be open)
        and replies once the file is written.  ``format`` is "png", "svg",
        "pdf" or "html"; by default it follows the file extension.
        ``width`` / ``height`` set the PNG size in pixels (0 = figure size);
        Files use the light theme unless ``theme`` names another one
        ("dark", a registered theme name, or "" for the theme saved in the
        Spectra settings) or a plot style was applied to the figure
        (:meth:`apply_style`), which then decides.
        ``dpi`` scales the raster PNG size relative to 96 DPI when ``width``
        and ``height`` are not specified explicitly.
        ``transparent`` leaves the figure background out.  An SVG or PDF holds
        a very large series as a picture, so that the file stays small;
        ``vectors_only`` writes it as shapes too.
        ``embed_font`` puts the letters it uses into an SVG (some 30-60 KB), so
        that the text looks the same where the Inter font is not installed; a
        PDF or HTML file always has them.

        In an SVG, text set to ``fontsize`` N has ``font-size`` N / 1.21: Spectra
        counts the height of a line of Inter, as on the screen, and SVG its em.
        A line of width W has ``stroke-width`` W + 1, the soft edge it has on
        the screen.

        Raises :class:`~spectra.BackendError` when the backend cannot write
        the file (bad directory, unknown theme, no GPU/Vulkan driver, ...).
        """
        import os

        if hasattr(path, "write") and not isinstance(path, (str, bytes, os.PathLike)):
            # A binary file object (io.BytesIO, an open file): render to a
            # temporary file and copy the bytes.  PNG unless format= says else.
            import tempfile

            fmt = (format or "png").lower()
            if fmt not in ("png", "svg", "pdf", "html"):
                raise ValueError(
                    f"unsupported format {format!r}; use 'png', 'svg', 'pdf' or 'html'"
                )
            with tempfile.TemporaryDirectory(prefix="spectra-savefig-") as tmp:
                tmp_path = os.path.join(tmp, "figure." + fmt)
                self.savefig(tmp_path, width=width, height=height, format=fmt, theme=theme, dpi=dpi,
                             transparent=transparent, vectors_only=vectors_only,
                             embed_font=embed_font)
                with open(tmp_path, "rb") as f:
                    path.write(f.read())
            return ""

        target = os.path.abspath(os.path.expanduser(os.fspath(path)))
        fmt = (format or "").lower()
        if not fmt:
            ext = os.path.splitext(target)[1].lower().lstrip(".")
            if ext and ext not in ("png", "svg", "pdf", "html", "htm"):
                # Never write PNG bytes under a .jpg/.eps/... name.
                raise ValueError(
                    f"cannot save {ext!r} files; use a .png, .svg, .pdf or .html name "
                    "or pass format='png'|'svg'|'pdf'|'html'"
                )
        if fmt not in ("", "png", "svg", "pdf", "html"):
            raise ValueError(
                f"unsupported format {format!r}; use 'png', 'svg', 'pdf' or 'html'"
            )
        w = int(width)
        h = int(height)
        if w < 0 or h < 0:
            raise ValueError("width and height must be >= 0")
        if theme is None:
            # A file is usually read on a white page; a plot style keeps its look.
            theme = "light" if self._style is None else ""
        if dpi is not None:
            dpi_val = float(dpi)
            if dpi_val <= 0:
                raise ValueError(f"dpi must be > 0, got {dpi!r}")
            eff_fmt = fmt or (os.path.splitext(target)[1].lower().lstrip(".") or "png")
            if eff_fmt == "png" and w == 0 and h == 0:
                base_w, base_h = self._size if self._size else (1280, 720)
                scale = dpi_val / 96.0
                w = max(1, int(round(base_w * scale)))
                h = max(1, int(round(base_h * scale)))
        payload = codec.encode_req_export_figure(
            figure_id=self._id,
            path=target,
            fmt=fmt,
            width=w,
            height=h,
            theme=str(theme),
            transparent=bool(transparent),
            vectors_only=bool(vectors_only),
            embed_font=bool(embed_font),
        )
        self._session._request(P.REQ_EXPORT_FIGURE, payload)
        return target

    def record(
        self,
        path,
        callback,
        duration: float = 5.0,
        fps: float = 30.0,
        width: int = 0,
        height: int = 0,
        theme: Optional[str] = None,
    ) -> str:
        """Save a video of this figure while ``callback`` changes it; returns the absolute path.

        ``callback(t)`` or ``callback(t, dt)`` is called before each frame and
        updates the figure, for example with ``series.set_data(x, y)``.  ``t``
        is the time in the video: 0, 1/fps, 2/fps, ..., whatever a frame takes
        to draw.  The video has ``duration * fps`` frames.

        The ending of ``path`` picks the format: .mp4, .mov, .mkv, .webm or
        .gif.  ``width`` / ``height`` and ``theme`` are as in :meth:`savefig`;
        frames are drawn offscreen, so no window has to be open.

        Needs the ffmpeg program on the ``PATH``, or the one that
        ``pip install "spectra-plot[video]"`` brings.  An error in the callback
        ends the recording and is raised; the file is written only when the
        video is complete.

        Usage::

            fig.record("wave.mp4", lambda t: line.set_data(x, np.sin(x + t)), duration=10)
        """
        from . import _record

        call = _record.frame_callback(callback)
        return _record.record(self, path, lambda t, dt: call(t, dt, None), duration, fps,
                              int(width), int(height), theme)

    def close_window(self) -> None:
        """Close this figure's window but keep the figure in the model.

        The figure can be shown again with show().
        """
        payload = codec.encode_req_close_figure(self._id)
        self._session._request(P.REQ_CLOSE_FIGURE, payload)
        self._visible = False

    def close(self) -> None:
        """Destroy this figure (removes from backend model)."""
        payload = codec.encode_req_destroy_figure(self._id)
        self._session._request(P.REQ_DESTROY_FIGURE, payload)
        self._visible = False
        try:
            self._session._figures.remove(self)
        except ValueError:
            pass

    def to_png(self) -> Optional[bytes]:
        """PNG bytes of this figure rendered offscreen (None if it cannot be rendered).

        Uses the inline settings of :func:`spectra.use_inline` (size, theme).
        """
        from ._inline import render_png

        return render_png(self)

    def _repr_png_(self) -> Optional[bytes]:
        """IPython/Jupyter rich display: the figure as an inline PNG image."""
        return self.to_png()

    def __repr__(self) -> str:
        return f"Figure(id={self._id}, title={self._title!r})"

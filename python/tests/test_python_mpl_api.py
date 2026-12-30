"""Native bar/hist/band/stem series, axis scales, datetime axes, savefig and
spectra.pyplot — without a backend.

The easy state's axes/figure are replaced by fakes that record calls; the
proxy-level payload layout is checked with a fake session that captures the
IPC requests.  (test_ipc_roundtrip.py covers the same calls against a real
spectra-backend.)
"""

import datetime as dt
import math
import os
import sys
import warnings

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra as sp  # noqa: E402
import spectra._easy as easy  # noqa: E402
import spectra.pyplot as plt  # noqa: E402
from spectra import _codec as codec  # noqa: E402
from spectra import _codec_fb as fb  # noqa: E402
from spectra import _protocol as P  # noqa: E402
from spectra._axes import Axes  # noqa: E402
from tests.doc_decode import RecordingSession  # noqa: E402


PT = 100 / 72   # pixels per point at matplotlib's default dpi


# ─── Fakes ────────────────────────────────────────────────────────────────────

class _FakeSeries:
    def __init__(self, kind, **kw):
        self.kind = kind
        self.kw = kw
        self.letter = None
        self.rgb = None
        self.width = None
        self.marker_size = None
        self.opacity = None
        self.line_style = None
        self.marker_style = None

    def set_line_style(self, style):
        self.line_style = style

    def set_marker_style(self, marker):
        self.marker_style = marker

    def set_color_letter(self, letter):
        self.letter = letter

    def set_color(self, r, g, b, a=1.0):
        self.rgb = (r, g, b, a)

    def set_line_width(self, w):
        self.width = w

    def set_marker_size(self, s):
        self.marker_size = s

    def set_opacity(self, o):
        self.opacity = o

    def set_palette_index(self, slot):
        self.slot = slot

    def set_color_values(self, v):
        self.color_values = list(v)

    def set_colormap(self, cmap):
        self.cmap = cmap

    def set_colormap_range(self, lo, hi):
        self.cmap_range = (lo, hi)


class _FakeAxes:
    def __init__(self, index=0):
        self._figure_id = 1
        self._index = index
        self.created = self.series = []
        self.limits = [None, None]
        self.scales = {}
        self.datetime_calls = []

    def _add(self, kind, **kw):
        s = _FakeSeries(kind, **kw)
        self.created.append(s)
        return s

    def line(self, x, y, label=""):
        return self._add("line", x=list(x), y=list(y), label=label)

    def scatter(self, x, y, label=""):
        return self._add("scatter", x=list(x), y=list(y), label=label)

    bar_mode = "grouped"

    def bar(self, x, heights, width=0.8, bottom=0.0, horizontal=False, label="", stacked=None,
            **style):
        if stacked is not None:
            self.bar_mode = "stacked" if stacked else "grouped"
        return self._add("bar", x=list(x), heights=list(heights), width=width, bottom=bottom,
                         horizontal=horizontal, label=label, **style)

    def histogram(self, values, bins=30, density=False, cumulative=False, label="", **style):
        return self._add("histogram", values=list(values), bins=bins, density=density,
                         cumulative=cumulative, label=label, **style)

    def band(self, x, lower, upper, fill_opacity=0.25, edge_width=1.0, show_edges=True,
             label=""):
        return self._add("band", x=list(x), lower=list(lower), upper=list(upper),
                         fill_opacity=fill_opacity, show_edges=show_edges,
                         edge_width=edge_width, label=label)

    def stem(self, x, y, baseline=0.0, stem_width=1.5, show_heads=True, label=""):
        return self._add("stem", x=list(x), y=list(y), baseline=baseline, label=label)

    def imshow(self, values, **kw):
        s = self._add("imshow", values=values, **kw)
        s._grid = (len(values), len(values[0]), 1, None)
        return s

    def heatmap(self, values, **kw):
        s = self._add("heatmap", values=values, **kw)
        s._grid = (len(values), len(values[0]), 1, None)
        return s

    def contour(self, z, x=None, y=None, **kw):
        return self._add("contour", z=z, xs=x, ys=y, **kw)

    def contourf(self, z, x=None, y=None, **kw):
        return self._add("contourf", z=z, xs=x, ys=y, **kw)

    def set_xlim(self, a, b):
        self.limits[0] = (a, b)

    def set_ylim(self, a, b):
        self.limits[1] = (a, b)

    def set_xscale(self, s):
        self.scales["x"] = s

    def set_yscale(self, s):
        self.scales["y"] = s

    def set_xaxis_datetime(self, on=True):
        self.datetime_calls.append(on)

    def set_title(self, t):
        self.title = t

    def set_xlabel(self, t):
        self.xlabel = t

    def set_ylabel(self, t):
        self.ylabel = t

    def grid(self, v=True):
        self.grid_on = v

    def show_axes(self, v=True):
        self.axes_on = v

    def legend(self, v=True):
        self.legend_on = v

    def colorbar(self, v=True, label=None):
        self.colorbar_on = v
        if label is not None:
            self.colorbar_label = label

    def set_colorbar_label(self, label):
        self.colorbar_label = label

    def set_xticks(self, ticks=None, labels=None):
        self.xticks = (ticks, labels)

    def set_yticks(self, ticks=None, labels=None):
        self.yticks = (ticks, labels)

    def clear(self):
        self.cleared = getattr(self, "cleared", 0) + 1
        self.created.clear()

    _twin_host = None

    def twinx(self):
        if self._twin_host is not None:
            return self
        if getattr(self, "_twin", None) is None:
            self._twin = _FakeAxes(self._index + 100)
            self._twin._twin_host = self
        return self._twin


class _FakeFigure:
    def __init__(self):
        self.saved = []
        self.title = ""
        self.axes = {}

    def savefig(self, path, **kw):
        self.saved.append((path, kw))
        return os.path.abspath(str(path))

    def subplot(self, rows, cols, index):
        return self.axes.setdefault((rows, cols, index), _FakeAxes(index - 1))

    def suptitle(self, text):
        self.sup = text

    def set_layout(self, constrained=None, sharex=None, sharey=None):
        self.layout_calls = getattr(self, "layout_calls", []) + [(constrained, sharex, sharey)]

    def tight_layout(self):
        self.set_layout(constrained=True)


@pytest.fixture
def fake(monkeypatch):
    ax = _FakeAxes()
    fig = _FakeFigure()
    st = easy._state
    monkeypatch.setattr(st, "_ensure_axes", lambda: ax)
    monkeypatch.setattr(st, "_show_if_pending", lambda: None)
    monkeypatch.setattr(st, "_current_fig", fig)
    for d in (st._axes_bounds, st._axes_sticky, st._axes_scales, st._axes_bars):
        d.clear()
    st._datetime_axes.clear()
    st._manual_limits.clear()
    yield ax, fig
    for d in (st._axes_bounds, st._axes_sticky, st._axes_scales, st._axes_bars):
        d.clear()
    st._datetime_axes.clear()
    st._manual_limits.clear()


# ─── Native statistical series (easy API) ─────────────────────────────────────

def test_hist_uses_native_histogram_and_fits_counts(fake):
    ax, _ = fake
    s = sp.hist([1, 2, 2, 3, 3, 3, float("nan")], bins=3, color="r", label="h")
    assert s.kind == "histogram"
    assert s.kw["values"] == [1, 2, 2, 3, 3, 3]  # NaN dropped
    assert (s.kw["bins"], s.kw["label"], s.letter) == (3, "h", "r")
    lo, hi = ax.limits[1]
    assert lo == 0 and 3 < hi  # y fits 0..max count (3), no padding below the baseline
    assert ax.limits[0][0] < 1 and ax.limits[0][1] > 3


def test_hist_density_and_validation(fake):
    ax, _ = fake
    lo, hi, counts = easy._histogram_counts([0.0, 1.0, 1.0, 2.0], 2, True, False)
    assert (lo, hi) == (0.0, 2.0)
    assert math.isclose(sum(c * 1.0 for c in counts), 1.0)  # bin width 1
    _, _, cdf = easy._histogram_counts([0.0, 1.0, 1.0, 2.0], 2, True, True)
    assert cdf[-1] == 1.0
    s = sp.hist([1, 2, 3], bins=4, density=True, cumulative=True)
    assert s.kw["density"] and s.kw["cumulative"]
    with pytest.raises(TypeError):
        sp.hist([1, 2], bins=[0, 1, 2])
    with pytest.raises(ValueError):
        sp.hist([1, 2], bins=0)
    assert sp.hist([]) is None


def test_bar_positions_categories_and_horizontal(fake):
    ax, _ = fake
    s = sp.bar([1, 2, 3], [10, 20, 15], color="g", label="b")
    assert s.kind == "bar" and s.kw["x"] == [1.0, 2.0, 3.0] and s.kw["width"] == 0.8
    assert ax.limits[0][0] < 0.6 and ax.limits[0][1] > 3.4
    c = sp.bar(["a", "b"], [1, 2], width=0.5)
    assert c.kw["x"] == ["a", "b"] and c.kw["width"] == 0.5
    h = sp.barh([1, 2], [5, 6], height=0.4, left=1.0)
    assert h.kw["horizontal"] and h.kw["bottom"] == 1.0 and h.kw["width"] == 0.4
    with pytest.raises(ValueError):
        sp.bar([1, 2], [1])


def test_bars_pass_their_corner_radius_on(fake_plt):
    for draw in (sp.bar, sp.barh, plt.bar, plt.barh):
        assert draw([0, 1], [1, 2], corner_radius=6).kw["corner_radius"] == 6.0
        assert "corner_radius" not in draw([0, 1], [1, 2]).kw


def test_bar_value_axis_sticks_to_the_baseline(fake):
    ax, _ = fake
    sp.bar([0, 1, 2], [2, 4, 10])
    assert ax.limits[1] == (0.0, 10.5)  # no margin below the bars
    assert ax.limits[0][0] < -0.4  # the category axis keeps its margin


def test_bar_negative_bars_hang_from_the_baseline(fake):
    ax, _ = fake
    sp.bar([0, 1], [-2, -10])
    assert ax.limits[1] == (-10.5, 0.0)


def test_bar_stacked_fits_the_stack(fake):
    ax, _ = fake
    sp.bar([0, 1, 2], [2, -1, 3], stacked=True)
    sp.bar([0, 1, 2], [4, -2, 1], stacked=True)
    assert ax.bar_mode == "stacked"
    lo, hi = ax.limits[1]
    assert lo < -3 and hi > 6  # 2+4 up, -1-2 down


def test_bar_mode_change_refits_every_orientation(fake):
    ax, _ = fake
    sp.barh([0], [5])
    sp.barh([0], [5])
    assert ax.limits[0] == (0.0, 5.25)  # grouped: side by side
    sp.bar([1], [1], stacked=True)  # axes-wide: the horizontal bars stack too
    assert ax.limits[0][0] == 0.0 and ax.limits[0][1] >= 10.0


def test_set_bar_mode_refits_easy_api_bars(fake):
    ax, _ = fake
    sp.bar([0, 1], [2, 3])
    sp.bar([0, 1], [2, 3])
    assert ax.limits[1] == (0.0, 3.15)
    ax.bar_mode = "stacked"  # what Axes.set_bar_mode("stacked") records before refitting
    easy._refit_bars(ax)
    assert ax.limits[1] == (0.0, 6.3)


def test_pyplot_bars_start_at_their_bottom(fake_plt):
    ax, _ = fake_plt
    plt.bar([0, 1], [1, 2])
    s = plt.bar([0, 1], [3, 4], bottom=[1, 2])
    assert s.kw["bottoms"] == [1.0, 2.0]
    assert ax.limits[1] == (0.0, 6.3)
    plt.barh([0, 1], [1, 2], left=0.5)   # also a scalar: matplotlib ends them at left + width
    assert ax.created[-1].kw["bottoms"] == [0.5, 0.5]
    assert "bottoms" not in plt.bar([0, 1], [1, 2], bottom=0).kw
    with pytest.raises(ValueError, match="bottoms has 1 values but heights has 2"):
        plt.bar([0, 1], [1, 2], bottom=[1])


def test_pyplot_waterfall_and_gantt_fit_the_bars(fake_plt):
    ax, _ = fake_plt
    plt.bar(range(5), [5, 3, -2, 4, -6], bottom=[0, 5, 8, 6, 10])
    assert ax.limits[1] == (0.0, 10.0)   # no margin beyond the bottom of a bar, as in matplotlib
    ax2, days = easy._state._ensure_axes(), [dt.date(2026, 1, 5), dt.date(2026, 1, 7)]
    easy._forget_axes_extent(ax2)
    s = plt.barh(["a", "b"], [dt.timedelta(days=2), dt.timedelta(days=5)], left=days)
    t0 = 1767571200.0
    assert s.kw["bottoms"] == [t0, t0 + 2 * 86400] and s.kw["heights"] == [172800.0, 432000.0]
    assert ax.limits[0][0] == t0 and ax.limits[0][1] > t0 + 7 * 86400
    assert ax.datetime_calls == [True]


def test_axes_set_bar_mode_sends_property():
    sess = RecordingSession()
    a = Axes(sess, 1, 0)
    assert a.bar_mode == "grouped"
    calls = []
    orig = easy._refit_bars
    easy._refit_bars = calls.append
    try:
        a.set_bar_mode("overlay")
        a.set_bar_mode("overlay")  # unchanged: no refit
    finally:
        easy._refit_bars = orig
    assert calls == [a]
    assert a.bar_mode == "overlay" and len(sess.requests) == 2
    assert sess.requests[0][0] == P.REQ_SET_PROPERTIES
    assert [(c["node"], c["index"], c["table"], c["values"]) for c in sess.changes] == [
        (P.NODE_AXES, 0, "AxesState", {"bar_mode": "Overlay"})] * 2
    with pytest.raises(ValueError):
        a.set_bar_mode("sideways")


def test_fill_between_orders_bounds_and_accepts_scalar(fake):
    ax, _ = fake
    s = sp.fill_between([0, 1, 2], [1, 5, 2], [3, 0, 2], alpha=0.4, color="b", label="ci")
    assert s.kind == "band"
    assert s.kw["lower"] == [1, 0, 2] and s.kw["upper"] == [3, 5, 2]
    assert s.kw["fill_opacity"] == 0.4 and s.letter == "b"
    z = sp.fill_between([0, 1], [2, 3])
    assert z.kw["lower"] == [0.0, 0.0] and z.kw["upper"] == [2, 3]
    with pytest.raises(ValueError):
        sp.fill_between([0, 1], [1, 2, 3])


def test_stem_is_native(fake):
    ax, _ = fake
    s = sp.stem([0, 1, 2], [3, -1, 2], color="m", baseline=0.5)
    assert s.kind == "stem" and s.kw["baseline"] == 0.5 and s.letter == "m"
    assert len(ax.created) == 1  # one series, not line + scatter
    assert ax.limits[1][0] < -1 and ax.limits[1][1] > 3


# ─── Scales ──────────────────────────────────────────────────────────────────

def test_log_scale_refits_to_positive_data(fake):
    ax, _ = fake
    sp.bar([1, 2, 3], [1, 10, 1000])  # bars start at 0 (sticky baseline)
    assert ax.limits[1][0] == 0
    sp.yscale("log")
    assert ax.scales["y"] == "log"
    lo, hi = ax.limits[1]
    assert 0 < lo < 1 and hi > 1000
    sp.xscale("sqrt")
    assert ax.limits[0][0] >= 0
    with pytest.raises(ValueError):
        sp.xscale("symlog")


def test_semilog_and_loglog(fake):
    ax, _ = fake
    sp.semilogy([1, 2, 3], [1, 100, 10000])
    assert ax.scales == {"y": "log"}
    sp.semilogx([1, 10], [1, 2])
    assert ax.scales == {"x": "log", "y": "log"}
    ax.scales.clear()
    sp.loglog([1, 10], [1, 10])
    assert ax.scales == {"x": "log", "y": "log"}


def test_fit_range_helpers():
    assert easy._fit_range(0.0, 10.0, 1.0, "linear") == (-0.5, 10.5)
    lo, hi = easy._fit_range(-5.0, 100.0, 1.0, "log")
    assert 0 < lo < 1 and hi > 100
    assert easy._fit_range(-5.0, -1.0, None, "log") is None
    assert easy._fit_range(0.0, 4.0, 1.0, "sqrt")[0] == 0.0


# ─── Datetime x data ─────────────────────────────────────────────────────────

def test_datetime_list_enables_datetime_axis_once(fake):
    ax, _ = fake
    t0 = dt.datetime(2026, 1, 1, tzinfo=dt.timezone.utc)
    ts = [t0 + dt.timedelta(hours=i) for i in range(3)]
    s = sp.plot(ts, [1, 2, 3])
    assert s.kw["x"][0] == t0.timestamp()
    sp.scatter(ts, [3, 2, 1])
    assert ax.datetime_calls == [True]
    sp.plot([1, 2], [1, 2])  # numeric data does not toggle anything
    assert ax.datetime_calls == [True]


def test_numpy_and_pandas_datetimes(fake):
    np = pytest.importorskip("numpy")
    ax, _ = fake
    assert easy._is_datetime_like(np.array(["2026-01-01", "2026-01-02"], dtype="datetime64[D]"))
    assert not easy._is_datetime_like(np.array([1.0, 2.0]))
    assert not easy._is_datetime_like([1.0, 2.0])
    pd = pytest.importorskip("pandas")
    idx = pd.date_range("2026-01-01", periods=4, freq="D")
    ser = pd.Series([1.0, 2.0, 3.0, 4.0], index=idx)
    sp.plot(ser)
    assert ax.datetime_calls == [True]
    easy._state._datetime_axes.clear()
    sp.fill_between(idx, [0, 0, 0, 0], [1, 2, 3, 4])
    assert ax.datetime_calls == [True, True]
    assert easy._is_datetime_like(pd.Series(idx))


# ─── savefig ─────────────────────────────────────────────────────────────────

def test_savefig_delegates_to_current_figure(fake):
    _, fig = fake
    out = sp.savefig("x.png", width=640, height=480)
    assert out == os.path.abspath("x.png")
    assert fig.saved == [("x.png", {"width": 640, "height": 480, "format": None,
                                    "theme": None, "dpi": None, "transparent": False,
                                    "vectors_only": False, "embed_font": False})]


def test_savefig_without_figure(monkeypatch):
    monkeypatch.setattr(easy._state, "_current_fig", None)
    with pytest.raises(RuntimeError):
        sp.savefig("x.png")


# ─── Proxy payloads (fake session) ────────────────────────────────────────────

class _CaptureSession(RecordingSession):
    """Records requests; answers REQ_ADD_SERIES with increasing indices."""

    def __init__(self):
        super().__init__()
        self.next_index = 0

    def reply(self, msg_type, payload):
        if msg_type == P.REQ_ADD_SERIES:
            import flatbuffers
            from spectra._fb_generated.spectra.ipc.fb import RespSeriesAddedPayload as R

            b = flatbuffers.Builder(32)
            R.Start(b)
            R.AddRequestId(b, 1)
            R.AddSeriesIndex(b, self.next_index)
            b.Finish(R.End(b))
            self.next_index += 1
            return {"payload": fb.FB_PREFIX + bytes(b.Output()), "header": {}}
        return {"payload": b"", "header": {}}


def test_axes_stats_payload_layout():
    sess = _CaptureSession()
    ax = Axes(sess, 5, 0)
    bar = ax.bar(["x", "y"], [2.0, 4.0], width=0.5, bottom=1.0, label="b")
    ax.histogram([1.0, float("nan"), 3.0], bins=7, density=True)
    ax.band([0.0, 1.0], [0.0, -1.0], [1.0, 2.0], fill_opacity=0.3, show_edges=False)
    ax.stem([0.0, 1.0], [5.0, 6.0], baseline=0.5, stem_width=2.0)

    from spectra._fb_generated.spectra.ipc.fb.ReqAddSeriesPayload import ReqAddSeriesPayload

    types = [ReqAddSeriesPayload.GetRootAs(bytearray(p[1:]), 0).SeriesType().decode()
             for p in sess.of_type(P.REQ_ADD_SERIES)]
    assert types == ["bar", "histogram", "band", "stem"]
    assert [s.series_type for s in ax.series] == ["bar", "histogram", "band", "stem"]

    # One REQ_SET_PROPERTIES batch on each series' kind table, then the samples.
    assert [(c["table"], c["node"], c["index"]) for c in sess.changes] == [
        ("BarState", P.NODE_SERIES_KIND, 0),
        ("HistogramState", P.NODE_SERIES_KIND, 1),
        ("BandState", P.NODE_SERIES_KIND, 2),
        ("StemState", P.NODE_SERIES_KIND, 3),
    ]
    assert sess.changes[0]["values"] == {
        "bar_width": 0.5, "baseline": 1.0, "orientation": "Vertical",
        "categories": ["x", "y"]}   # the categories travel in the batch
    assert sess.changes[1]["values"] == {"bins": 7, "cumulative": False, "density": True}
    band_values = sess.changes[2]["values"]
    assert band_values["fill_opacity"] == pytest.approx(0.3)
    assert band_values["edge_width"] == pytest.approx(1.0)
    assert band_values["show_edges"] is False
    assert sess.changes[3]["values"] == {"baseline": 0.5, "stem_width": 2.0,
                                         "show_heads": True}

    from tests.test_samples import _series as read_series, _vec
    from tests.test_series_samples import _decode

    bufs = [_decode(p)[2] for t, p in sess.requests if t == P.REQ_SET_SAMPLES]
    assert len(bufs) == 4
    xoff, yoff, t, m = read_series(bufs[0])
    assert (t, _vec(m, 0), _vec(m, 1)) == (10, [0.0, 1.0], [2.0, 4.0])   # BarData
    xoff, yoff, t, m = read_series(bufs[1])
    assert (t, _vec(m, 0)) == (9, [1.0, 3.0])       # HistogramData, NaN dropped
    xoff, yoff, t, m = read_series(bufs[2])
    assert (t, _vec(m, 0), _vec(m, 1), _vec(m, 2)) == (
        6, [0.0, 1.0], [0.0, -1.0], [1.0, 2.0])     # BandData
    xoff, yoff, t, m = read_series(bufs[3])
    assert (t, _vec(m, 0), _vec(m, 1)) == (11, [0.0, 1.0], [5.0, 6.0])   # StemData

    # Bars that start at dates: the starts are a property, relative to no origin,
    # and the origin of the value axis keeps them exact as floats.
    ax.bar([0.0, 1.0], [60.0, 60.0], horizontal=True, bottoms=[1.734e9, 1.734e9 + 60])
    assert sess.changes[-1]["values"]["bottoms"] == [1.734e9, 1.734e9 + 60]
    xoff, yoff, t, m = read_series(
        [_decode(p)[2] for t, p in sess.requests if t == P.REQ_SET_SAMPLES][-1])
    assert (xoff, yoff, _vec(m, 1)) == (1.734e9 + 30, 0.0, [60.0, 60.0])

    with pytest.raises(TypeError):
        bar.append([1.0], [1.0])
    with pytest.raises(ValueError):
        ax.band([0.0], [0.0, 1.0], [1.0])


def test_axes_scale_properties():
    sess = _CaptureSession()
    ax = Axes(sess, 5, 2)
    ax.set_xscale("log")
    ax.set_yscale("sqrt")
    ax.set_xaxis_datetime(True)
    assert [(c["index"], name, value) for c in sess.changes
            for name, value in c["values"].items()] == [
        (2, "xscale", "Log10"), (2, "yscale", "Sqrt"), (2, "x_datetime", True)]
    with pytest.raises(ValueError):
        ax.set_xscale("logit")
    assert len(sess.requests) == 3


def test_figure_savefig_request(tmp_path):
    from spectra._figure import Figure

    sess = _CaptureSession()
    fig = Figure(sess, 9)
    out = fig.savefig(tmp_path / "a.svg", width=10, height=20, theme="light")
    assert out == str(tmp_path / "a.svg")
    ((mt, payload),) = sess.requests
    assert mt == P.REQ_EXPORT_FIGURE
    d = codec.decode_req_export_figure(payload)
    assert d == {"figure_id": 9, "path": out, "format": "", "width": 10, "height": 20,
                 "theme": "light", "transparent": False, "vectors_only": False,
                 "embed_font": False}
    # No theme given: files are light; "" keeps the saved theme; a plot style decides itself.
    sess.requests.clear()
    fig.savefig(tmp_path / "b.png")
    assert codec.decode_req_export_figure(sess.requests[0][1])["theme"] == "light"
    sess.requests.clear()
    fig.savefig(tmp_path / "b.png", theme="")
    assert codec.decode_req_export_figure(sess.requests[0][1])["theme"] == ""
    fig._style = "ieee"
    sess.requests.clear()
    fig.savefig(tmp_path / "b.png")
    assert codec.decode_req_export_figure(sess.requests[0][1])["theme"] == ""
    fig._style = None
    sess.requests.clear()
    fig.savefig(tmp_path / "a.svg", embed_font=True)
    assert codec.decode_req_export_figure(sess.requests[0][1])["embed_font"] is True
    sess.requests.clear()
    fig.savefig(tmp_path / "a.pdf", transparent=True, vectors_only=True)
    ((_, payload),) = sess.requests
    d = codec.decode_req_export_figure(payload)
    assert d["path"].endswith("a.pdf")
    assert d["transparent"] is True and d["vectors_only"] is True
    with pytest.raises(ValueError):
        fig.savefig("a.jpg")
    with pytest.raises(ValueError):
        fig.savefig("a.png", format="jpeg")
    with pytest.raises(ValueError):
        fig.savefig("a.png", width=-1)


# ─── spectra.pyplot ──────────────────────────────────────────────────────────

def test_parse_fmt():
    assert plt._parse_fmt("r--o") == ("r", "o", "--")
    assert plt._parse_fmt("o") == (None, "o", None)
    assert plt._parse_fmt("k:") == ("k", None, ":")
    assert plt._parse_fmt("-.b") == ("b", None, "-.")
    with pytest.raises(ValueError):
        plt._parse_fmt("zz")


def test_split_plot_args():
    assert plt._split_plot_args(([1, 2],)) == [(None, [1, 2], "")]
    assert plt._split_plot_args(([1], [2], "r", [3], [4])) == [([1], [2], "r"), ([3], [4], "")]
    assert plt._split_plot_args(([1], "o")) == [(None, [1], "o")]


@pytest.fixture
def fake_plt(fake, monkeypatch):
    ax, fig = fake
    # plt.figure() / plt.subplots() must not start a real Session (backend
    # process) in a unit test: route them to the fakes as well.
    monkeypatch.setattr(easy, "figure", lambda title="", width=0, height=0: fig)
    monkeypatch.setattr(easy, "subplot", lambda rows, cols, index: ax)
    plt._warned.clear()
    yield fake
    plt._warned.clear()


def test_pyplot_plot_routes_fmt(fake_plt):
    ax, _ = fake_plt
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        lines = plt.plot([0, 1], [1, 2], "r-", [0, 1], [2, 3], "bo", lw=3, label="L")
        plt.plot([0, 1], [1, 2], "g--")
        plt.plot([0, 1], [1, 2], "g--")
    assert [s.kind for s in lines] == ["line", "scatter"]
    assert lines[0].letter == "r" and lines[0].width == 3.0
    assert lines[0].line_style == "-"
    assert lines[1].letter == "b" and lines[1].marker_size == pytest.approx(6 * PT)
    assert lines[1].marker_style == "o"
    dashed = ax.created[-1]
    assert dashed.letter == "g" and dashed.line_style == "--"
    assert not [str(x.message) for x in w]  # line styles are drawn, not ignored


def test_pyplot_plot_line_with_markers_and_keywords(fake_plt):
    ax, _ = fake_plt
    (s,) = plt.plot([0, 1], [1, 2], "k-.^")
    assert s.kind == "line" and s.letter == "k"
    assert s.line_style == "-." and s.marker_style == "^"
    (s,) = plt.plot([0, 1], [1, 2], linestyle="dotted", marker="s", ms=4)
    assert s.line_style == ":" and s.marker_style == "s" and s.marker_size == pytest.approx(4 * PT)
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        (s,) = plt.plot([0, 1], [1, 2], linestyle=(0, (5, 2)), marker="8")
    assert s.line_style is None and s.marker_style is None
    assert len(w) == 2  # unsupported dash tuple and marker warn instead of failing


# What matplotlib 3.10 draws: a line (its style, None: the default "-") or loose
# points, and the marker.
@pytest.mark.parametrize("fmt, keywords, line, marker", [
    ("", {"marker": "o"}, "-", "o"),
    ("r", {"marker": "s"}, "-", "s"),
    ("C1", {"marker": "o"}, "-", "o"),
    ("--", {"marker": "o"}, "--", "o"),
    ("", {"marker": "o", "ls": ":"}, ":", "o"),
    ("", {"marker": "o", "drawstyle": "steps"}, "-", "o"),
    ("", {"marker": "o", "ls": ""}, "none", "o"),
    ("r-", {"marker": "o", "linestyle": "none"}, "none", "o"),
    ("o", {}, "none", "o"),
    ("ro", {}, "none", "o"),
    ("C1^", {}, "none", "^"),
    ("o", {"marker": "s"}, "none", "s"),
    ("o", {"ls": "-"}, "-", "o"),
    ("o", {"ls": ""}, "none", "o"),
    ("o-", {}, "-", "o"),
    ("-o", {}, "-", "o"),
    ("k-.s", {}, "-.", "s"),
    ("r", {}, "-", None),
    (":", {}, ":", None),
])
def test_pyplot_marker_keyword_keeps_the_line(fake_plt, fmt, keywords, line, marker):
    (s,) = plt.plot([0, 1, 2], [1, 2, 0], *([fmt] if fmt else []), **keywords)
    drawn = "none" if s.kind == "scatter" else s.line_style or "-"
    assert (drawn, s.marker_style) == (line, marker)


def test_pyplot_unsupported_marker_in_a_format_draws_no_line(fake_plt):
    with pytest.warns(UserWarning, match="marker '1'"):
        (s,) = plt.plot([0, 1], [1, 2], "1")
    assert s.kind == "scatter"


def test_pyplot_unknown_kwargs_warn_once(fake_plt):
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        plt.scatter([1], [2], s=25, c="k", zorder=3)
        plt.scatter([1], [2], zorder=4)
    assert [str(x.message) for x in w] == [
        "spectra.pyplot.scatter: keyword 'zorder' is not supported and was ignored"]
    ax, _ = fake_plt
    assert ax.created[0].marker_size == pytest.approx(5 * PT) and ax.created[0].letter == "k"


def test_pyplot_hist_returns_counts_and_edges(fake_plt):
    counts, edges, series = plt.hist([0.0, 1.0, 1.0, 2.0], bins=2)
    assert list(counts) == [1.0, 3.0] and list(edges) == [0.0, 1.0, 2.0]
    assert series.kind == "histogram" and series.kw["bins"] == 2


def test_pyplot_bar_fill_errorbar_stem(fake_plt):
    ax, _ = fake_plt
    plt.bar(["a", "b"], [1, 2], width=0.5, color="c", edgecolor="k")
    plt.barh([1, 2], [3, 4], height=0.3)
    plt.fill_between([0, 1], [0, 1], [1, 2], alpha=0.5, color="g")
    plt.errorbar([0, 1, 2], [1, 2, 3], yerr=0.1, fmt="o", capsize=3)
    plt.stem([0, 1], [1, 2], linefmt="r-")
    kinds = [s.kind for s in ax.created]
    assert kinds[:3] == ["bar", "bar", "band"]
    assert "scatter" in kinds and kinds[-1] == "stem"
    assert ax.created[-1].letter == "r"
    assert ax.created[2].kw["fill_opacity"] == 0.5
    assert ax.created[0].kw["edge_color"] == (0.0, 0.0, 0.0, 1.0)  # edgecolor="k"
    assert "edge_color" not in ax.created[1].kw  # theme-aware default


def test_pyplot_errorbar_draws_what_its_arguments_say(fake_plt):
    ax, _ = fake_plt
    data, bars = plt.errorbar([0, 1], [1, 2], yerr=0.1, fmt="-o", ecolor="red", capsize=3,
                              elinewidth=1, lw=2)
    assert (data.kind, data.marker_style, data.line_style) == ("line", "o", "-")
    assert (data.slot, data.width) == (0, 2.0)
    # The caps are markers: 6 pixels long at any zoom.
    assert (bars.letter, bars.width, bars.marker_style, bars.marker_size) == ("r", 1.0, "_", 6.0)
    assert bars.kw["x"][:2] == [0.0, 0.0] and len(bars.kw["x"]) == 6
    data, _ = plt.errorbar([0, 1], [1, 2], yerr=0.1, fmt="--s")
    assert (data.kind, data.marker_style, data.line_style, data.slot) == ("line", "s", "--", 2)
    data, bars = plt.errorbar([0, 1], [1, 2], yerr=0.1, xerr=0.2, color="tab:red", ls="none",
                              marker="d", capsize=2)
    assert (data.kind, data.marker_style) == ("scatter", "d")
    assert [s.marker_style for s in ax.created[-2:]] == ["_", "|"] and bars is ax.created[-2]
    assert plt.errorbar([0, 1], [1, 2], yerr=0.1, fmt="none", label="e")[0] is None
    assert ax.created[-1].kw["label"] == "e"


def test_bar_hist_fill_style_and_sticky_baseline(fake):
    ax, _ = fake
    s = sp.bar([1, 2], [3, 5], fill_alpha=0.5, edge_width=2, edge_color=(1, 0, 0))
    assert (s.kw["fill_alpha"], s.kw["edge_width"]) == (0.5, 2.0)
    assert s.kw["edge_color"] == (1.0, 0.0, 0.0, 1.0)
    lo, hi = ax.limits[1]
    assert lo == 0 and hi > 5  # padding above only
    h = sp.hist([1, 2, 3], bins=3, edge_width=0)
    assert h.kw["edge_width"] == 0.0 and "fill_alpha" not in h.kw
    sp.plot([0, 3], [-1, 1])  # data below the baseline: padded again
    assert ax.limits[1][0] < -1


def test_fill_between_where(fake):
    ax, _ = fake
    s = sp.fill_between([0, 1, 2, 3], [1, 3, -1, -2], where=[True, True, False, False])
    assert s.kw["x"] == [0, 1, 2, 3]
    assert s.kw["upper"][:2] == [1, 3] and s.kw["lower"][:2] == [0, 0]
    assert all(math.isnan(v) for v in s.kw["upper"][2:] + s.kw["lower"][2:])
    assert ax.limits[1][0] == 0   # the baseline stays sticky
    # interpolate goes on to the crossing at x = 1.75, from either side
    for where, kept in (([1, 1, 0, 0], [0, 1, 2]), ([0, 0, 1, 1], [2, 3, 4])):
        s = sp.fill_between([0, 1, 2, 3], [1, 3, -1, -2], 0, where=where, interpolate=True)
        assert s.kw["x"] == [0, 1, 1.75, 2, 3]
        assert [i for i, v in enumerate(s.kw["upper"]) if not math.isnan(v)] == kept
        assert s.kw["upper"][2] == s.kw["lower"][2] == 0
    with pytest.raises(ValueError, match="where has 2 values"):
        sp.fill_between([0, 1, 2], [1, 2, 3], where=[True, False])


def test_pyplot_fill_between_takes_matplotlibs_arguments(fake_plt):
    ax, _ = fake_plt
    with warnings.catch_warnings():
        warnings.simplefilter("error")
        s = plt.fill_between([0, 1, 2], [1, 2, 3], where=[True, True, False], facecolor="green",
                             interpolate=True, linewidth=0)
        assert s.letter == "g" and math.isnan(s.kw["upper"][2])
        assert s.kw["show_edges"] is False
        s = plt.fill_between([0, 1], [1, 2], color="r", edgecolor="r", lw=2)
        assert s.kw["show_edges"] is True and s.kw["edge_width"] == 2.0
        assert plt.fill([0, 1, 1], [0, 0, 1], ec="none")[0].kw["show_edges"] is False
    with pytest.warns(UserWarning, match="edgecolor"):
        plt.fill_between([0, 1], [1, 2], color="r", edgecolor="k")


def test_barh_sticky_x_and_fill_between_to_zero(fake):
    ax, _ = fake
    sp.barh([1, 2], [3, 4], left=1.0)
    assert ax.limits[0][0] == 1.0 and ax.limits[0][1] > 4
    assert ax.limits[1][0] < 0.6  # category axis keeps its padding


def test_fill_between_to_constant_is_sticky(fake):
    ax, _ = fake
    sp.fill_between([0, 1, 2], [1, 3, 2])  # down to 0
    assert ax.limits[1][0] == 0


def test_sticky_baseline_keeps_span_for_constant_data(fake):
    ax, _ = fake
    sp.bar([1, 2], [0, 0])  # all bars at their baseline
    lo, hi = ax.limits[1]
    assert lo == 0 and hi > 0


def test_fill_style_property_values():
    from spectra._axes import _fill_style

    assert _fill_style(None, None, None) == {}    # defaults: nothing is sent
    assert _fill_style(0.5, None, (0.1, 0.2, 0.3)) == {
        "fill_alpha": 0.5,
        "edge_color": {"r": 0.1, "g": 0.2, "b": 0.3, "a": 1.0},
    }
    with pytest.raises(ValueError):
        _fill_style(1.5, None, None)
    with pytest.raises(ValueError):
        _fill_style(None, -1, None)


def test_pyplot_labels_limits_scales(fake_plt):
    ax, fig = fake_plt
    plt.plot([1, 2, 3], [1, 2, 3])
    plt.xlabel("x")
    plt.ylabel("y")
    plt.title("t")
    plt.xlim(0, 5)
    assert ax.limits[0] == (0.0, 5.0)
    plt.ylim(bottom=-1)
    assert ax.limits[1][0] == -1.0
    assert plt.xlim() == (1, 3)  # data bounds
    plt.yscale("log")
    assert ax.scales["y"] == "log"
    plt.tight_layout()
    assert (ax.xlabel, ax.ylabel, ax.title) == ("x", "y", "t")


def test_pyplot_subplots_shapes_and_axes_methods(monkeypatch, fake_plt):
    np = pytest.importorskip("numpy")
    created = []

    def fake_figure(title="", width=0, height=0):
        f = _FakeFigure()
        f.size = (width, height)
        created.append(f)
        easy._state._current_fig = f
        return f

    monkeypatch.setattr(easy, "figure", fake_figure)
    monkeypatch.setattr(easy._state, "_ensure_axes", lambda: easy._state._current_axes)
    monkeypatch.setattr(easy, "subplot",
                        lambda r, c, i: easy._state._current_fig.subplot(r, c, i))
    fig, ax = plt.subplots()
    assert isinstance(ax, plt.Axes)
    fig, axs = plt.subplots(1, 3, figsize=(6, 2))
    assert axs.shape == (3,) and created[-1].size == (600, 200)
    fig, axs = plt.subplots(2, 2)
    assert axs.shape == (2, 2)
    axs[1, 0].plot([0, 1], [0, 1], "k")
    under = axs[1, 0].spectra_axes
    assert under.created[0].kind == "line" and under.created[0].letter == "k"
    axs[0, 1].set_title("top right")
    assert axs[0, 1].spectra_axes.title == "top right"
    with pytest.raises(AttributeError):
        axs[0, 0].no_such_method
    fig.suptitle("S")
    assert fig.spectra_figure.sup == "S"
    fig.tight_layout()
    assert fig.spectra_figure.layout_calls[-1] == (True, None, None)


def test_pyplot_subplots_sharex_links_limits(monkeypatch, fake_plt):
    pytest.importorskip("numpy")

    def fake_figure(title="", width=0, height=0):
        f = _FakeFigure()
        easy._state._current_fig = f
        return f

    monkeypatch.setattr(easy, "figure", fake_figure)
    monkeypatch.setattr(easy._state, "_ensure_axes", lambda: easy._state._current_axes)
    monkeypatch.setattr(easy, "subplot",
                        lambda r, c, i: easy._state._current_fig.subplot(r, c, i))
    easy._state._share_groups.clear()
    easy._state._share_members.clear()
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        fig, axs = plt.subplots(2, 2, sharex="col", sharey=True)
    assert not [x for x in w if "sharex" in str(x.message) or "sharey" in str(x.message)]
    assert fig.spectra_figure.layout_calls[0] == (None, "col", True)
    axs[0, 0].plot([0, 1], [0, 1])
    axs[1, 0].plot([5, 10], [0, 100])
    top, bottom = axs[0, 0].spectra_axes, axs[1, 0].spectra_axes
    right = axs[0, 1].spectra_axes
    assert top.limits[0] == bottom.limits[0]  # same column: shared x
    assert top.limits[0][0] < 0 and top.limits[0][1] > 10
    assert top.limits[1] == bottom.limits[1] == right.limits[1]  # sharey=True: all
    assert top.limits[1][1] > 100
    assert right.limits[0] is None  # other column, no data: x untouched
    easy._state._share_groups.clear()
    easy._state._share_members.clear()


def test_pyplot_savefig_dpi_scales_figsize(monkeypatch, fake_plt):
    def fake_figure(title="", width=0, height=0):
        f = _FakeFigure()
        easy._state._current_fig = f
        return f

    monkeypatch.setattr(easy, "figure", fake_figure)
    fig = plt.figure(figsize=(4, 3))
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        plt.savefig("o.png", dpi=200, bbox_inches="tight", transparent=True, metadata={})
    assert fig.spectra_figure.saved[-1][1]["transparent"] is True
    assert fig.spectra_figure.saved[-1][1]["width"] == 800
    assert fig.spectra_figure.saved[-1][1]["height"] == 600
    assert [str(x.message) for x in w] == [
        "spectra.pyplot.savefig: keyword 'metadata' is not supported and was ignored"]
    fig.savefig("p.svg")
    assert fig.spectra_figure.saved[-1][0] == "p.svg"


# ─── Reference lines, clearing and interactive mode ──────────────────────────

def test_pyplot_axhline_axvline_style(fake_plt):
    ax, _ = fake_plt
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        h = plt.axhline(0.5, color="k", linestyle="--", lw=2, alpha=0.5, label="zero")
        v = plt.axvline(2)
        plt.axhline(1, xmin=0.2)
    assert h.kw["y"] == [0.5, 0.5] and h.kw["label"] == "zero"
    assert (h.letter, h.line_style, h.width, h.opacity) == ("k", "--", 2.0, 0.5)
    assert v.kw["x"] == [2.0, 2.0] and v.letter is None and v.rgb is None  # auto colour
    assert [str(x.message) for x in w] == [
        "spectra.pyplot.axhline: keyword 'xmin/xmax' is not supported and was ignored"]


def test_pyplot_cla_forgets_fitted_extent(fake_plt):
    ax, _ = fake_plt
    plt.plot([0, 100], [0, 100])
    plt.cla()
    assert ax.cleared == 1 and ax.created == []
    plt.plot([0, 1], [0, 1])
    assert ax.limits[0][1] < 2  # fits the new data only


def test_pyplot_clf_clears_every_axes(monkeypatch, fake_plt):
    _, fig = fake_plt
    a, b = _FakeAxes(0), _FakeAxes(1)
    fig.axes = [a, b]
    plt.clf()
    assert a.cleared == 1 and b.cleared == 1


def test_pyplot_interactive_mode_and_pause(monkeypatch, fake_plt):
    shown = []
    monkeypatch.setattr(easy._state, "_show_all_pending", lambda: shown.append(1))
    monkeypatch.setattr(easy._state, "_session", None)
    slept = []
    import time

    monkeypatch.setattr(time, "sleep", lambda t: slept.append(t))
    plt.ion()
    assert plt.isinteractive()
    plt.pause(0.05)
    plt.draw()
    plt.ioff()
    assert not plt.isinteractive()
    assert shown == [1, 1] and slept == [0.05]


def test_pyplot_axes_methods_include_reference_lines(monkeypatch, fake_plt):
    ax, fig = fake_plt
    _, axs = plt.subplots(1, 1)
    axs.axhline(1.0)  # the fixture routes every axes call to `ax`
    assert ax.created[-1].kw["y"] == [1.0, 1.0]
    axs.cla()
    assert ax.cleared == 1


# ─── scatter(c=values) ───────────────────────────────────────────────────────

def test_pyplot_scatter_colours_points_by_value(fake_plt):
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        s = plt.scatter([0, 1, 2], [0, 1, 4], c=[3.0, 1.0, 2.0], cmap="plasma")
        d = plt.scatter([0, 1], [0, 1], c=[5, 6])
        r = plt.scatter([0, 1], [0, 1], c=[5, 6], vmax=10)
        k = plt.scatter([0, 1], [0, 1], c=["red", "blue"])
    assert s.color_values == [3.0, 1.0, 2.0] and s.cmap == "plasma"
    assert not hasattr(s, "cmap_range")
    assert d.cmap == "viridis"
    assert r.cmap_range == (5.0, 10)  # the missing end comes from the data
    assert not hasattr(k, "color_values")
    assert [str(x.message) for x in w] == [
        "spectra.pyplot.scatter: keyword 'c (per-point colours)' is not supported and was ignored"]


def test_easy_scatter_c_validates_length_and_range(fake):
    with pytest.raises(ValueError, match="c has 1 values but there are 2 points"):
        sp.scatter([0, 1], [0, 1], c=[1.0])
    with pytest.raises(ValueError, match="both vmin and vmax"):
        sp.scatter([0, 1], [0, 1], c=[1.0, 2.0], vmin=0)
    s = sp.scatter([0, 1], [0, 1], c=[1.0, 2.0], cmap="turbo", vmin=0, vmax=4)
    assert (s.color_values, s.cmap, s.cmap_range) == ([1.0, 2.0], "turbo", (0, 4))


def test_pyplot_colorbar_turns_on_the_axes_colorbar(monkeypatch, fake_plt):
    ax, _ = fake_plt
    monkeypatch.setattr(easy._state, "_current_axes3d", None)
    sc = plt.scatter([0, 1], [0, 1], c=[0.0, 1.0])
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        cb = plt.colorbar(sc, label="speed")
        cb.set_label("speed")
    assert ax.colorbar_on is True
    assert not w and ax.colorbar_label == "speed"   # label= and set_label are drawn
    cb.remove()
    assert ax.colorbar_on is False
    other = _FakeAxes(3)
    plt.gcf().colorbar(sc, ax=plt.Axes(plt.gcf(), other, (1, 1, 1)))
    assert other.colorbar_on is True


def test_pyplot_xticks_yticks_and_axes_methods(fake_plt):
    ax, _ = fake_plt
    plt._fixed_ticks.clear()
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        locs, labels = plt.xticks([0, 1, 2], ["a", "b", "c"], rotation=45)
    assert ax.xticks == ([0.0, 1.0, 2.0], ["a", "b", "c"])
    assert (locs, labels) == ([0.0, 1.0, 2.0], ["a", "b", "c"])
    assert len(w) == 1  # rotation
    assert plt.xticks() == ([0.0, 1.0, 2.0], [])
    plt.yticks([])
    assert ax.yticks == ([], None)
    _, axs = plt.subplots(1, 1)
    axs.set_yticks([0.5, 1.5])
    axs.set_yticklabels(["lo", "hi"])
    assert ax.yticks == ([0.5, 1.5], ["lo", "hi"])
    plt._fixed_ticks.clear()
    with pytest.raises(TypeError, match="labels need tick positions"):
        axs.set_xticklabels(["x"])


def test_twinx_plots_on_a_right_axis_sharing_the_x_fit(fake):
    ax, _ = fake
    st = easy._state
    st._share_groups.clear()
    st._share_members.clear()
    sp.plot([0, 1, 2], [0, 1, 0.5])
    tw = sp.twinx()
    assert tw._twin_host is ax and st._current_axes is tw
    assert sp.twinx(ax) is tw
    easy._auto_fit_axes(tw, [0, 10], [100, 300])   # what plot() does on the twin
    # The twin fits its own y, while x fits both (the host's group).
    assert tw.limits[1][0] < 100 and tw.limits[1][1] > 300
    assert ax.limits[1][1] < 2
    assert ax.limits[0][1] > 10 and tw.limits[0] == ax.limits[0]
    st._share_groups.clear()
    st._share_members.clear()


def test_pyplot_twinx_returns_a_wrapper(fake_plt):
    ax, _ = fake_plt
    easy._state._share_groups.clear()
    easy._state._share_members.clear()
    t = plt.twinx()
    assert isinstance(t, plt.Axes) and t.spectra_axes._twin_host is ax
    assert plt.gca().twinx().spectra_axes is t.spectra_axes
    easy._state._share_groups.clear()
    easy._state._share_members.clear()


def test_grid_plots_fit_their_extent_tightly(fake):
    ax, _ = fake
    easy._state._axes_bounds.clear()
    easy._state._axes_sticky.clear()
    sp.imshow([[1, 2, 3], [4, 5, 6]], cmap="magma")
    assert ax.created[-1].kind == "imshow" and ax.created[-1].kw["cmap"] == "magma"
    assert ax.limits == [(-0.5, 2.5), (-0.5, 1.5)]
    easy._state._axes_bounds.clear()
    easy._state._axes_sticky.clear()
    sp.contourf([0, 1, 2], [10, 20], [[0, 1, 2], [1, 2, 3]], levels=5)
    assert ax.created[-1].kind == "contourf" and ax.created[-1].kw["levels"] == 5
    assert ax.limits == [(0.0, 2.0), (10.0, 20.0)]
    with pytest.raises(TypeError):
        sp.contour([0, 1], [[0, 1], [1, 2]])
    easy._state._axes_bounds.clear()
    easy._state._axes_sticky.clear()


def test_pyplot_grid_plots_map_matplotlib_arguments(fake_plt):
    ax, _ = fake_plt
    plt.imshow([[1, 2], [3, 4]], cmap="gray", vmin=0, vmax=5, origin="lower",
               interpolation="bilinear", aspect="auto")
    img = ax.created[-1]
    kw = img.kw
    assert (img.kind, kw["cmap"], kw["vmin"], kw["vmax"]) == ("imshow", "gray", 0, 5)
    assert kw["origin"] == "lower" and kw["interpolation"] == "bilinear"
    plt.contour([[0, 1], [1, 2]], 4, colors="k", linewidths=2)
    con = ax.created[-1]
    assert con.kind == "contour" and con.kw["levels"] == 4 and con.kw["linewidth"] == 2.0
    assert con.letter == "k"
    plt.gca().contourf([[0, 1], [1, 2]], levels=[0, 1, 2])
    assert ax.created[-1].kind == "contourf" and ax.created[-1].kw["levels"] == [0, 1, 2]
    easy._state._axes_bounds.clear()
    easy._state._axes_sticky.clear()


def test_easy_name_aliases():
    import spectra as sp

    assert sp.histogram is sp.hist
    assert sp.box_plot is sp.boxplot
    assert sp.violinplot is sp.violin_plot and sp.violin is sp.violin_plot


def test_native_axes_plot_methods_leave_easy_state_alone():
    """ax.plot / ax.errorbar / ... of a spectra.Axes run the easy-API code on
    that axes without touching the current figure / axes."""
    import spectra._easy as easy
    from spectra._axes import Axes

    class _NativeLike(_FakeAxes):
        _is_3d = False
        _easy_call = Axes._easy_call
        plot = Axes.plot
        errorbar = Axes.errorbar
        fill_between = Axes.fill_between
        hline = Axes.hline

    before = (easy._state._current_fig, easy._state._current_axes)
    ax = _NativeLike()
    line = ax.plot([0, 1, 2], [0, 1, 4], "r--", label="sq")
    assert line.kind == "line" and line.kw["label"] == "sq"
    data, bars = ax.errorbar([0, 1], [1, 2], yerr=0.5, fmt="o")
    assert data.kind == "scatter" and bars.kind == "line"
    ax.hline(0.5)
    assert len(ax.created) == 4
    assert (easy._state._current_fig, easy._state._current_axes) == before

    ax._is_3d = True
    with pytest.raises(TypeError, match="2D axes"):
        ax.plot([1, 2])
    for name in ("plot", "step", "errorbar", "fill_between", "hline", "vline", "boxplot", "hist"):
        assert callable(getattr(Axes, name))


def test_figure_savefig_to_file_object(tmp_path):
    """savefig(io.BytesIO()) writes the image bytes into the object."""
    import io

    from spectra._figure import Figure

    class _Writing(_CaptureSession):
        def _request(self, msg_type, payload=b""):
            if msg_type == P.REQ_EXPORT_FIGURE:
                d = codec.decode_req_export_figure(payload)
                self.requests.append((msg_type, payload))
                with open(d["path"], "wb") as f:
                    f.write(b"IMG:" + d["format"].encode())
                return {"header": {}, "payload": b""}
            return super()._request(msg_type, payload)

    fig = Figure(_Writing(), 3)
    buf = io.BytesIO()
    assert fig.savefig(buf) == ""
    assert buf.getvalue() == b"IMG:png"
    buf = io.BytesIO()
    fig.savefig(buf, format="svg")
    assert buf.getvalue() == b"IMG:svg"
    with pytest.raises(ValueError):
        fig.savefig(io.BytesIO(), format="jpg")


def test_pyplot_plot_category_names_on_x(fake_plt):
    ax, _ = fake_plt
    (line,) = plt.plot(["mon", "tue", "wed"], [1, 3, 2])
    assert line.kw["x"] == [0, 1, 2]
    assert ax.xticks == ([0, 1, 2], ["mon", "tue", "wed"])
    plt.plot([0, 1], [1, 2])          # numbers: ticks untouched
    assert ax.xticks == ([0, 1, 2], ["mon", "tue", "wed"])


def test_pandas_plotting_backend(fake_plt):
    pd = pytest.importorskip("pandas")
    import spectra as sp
    import spectra._pandas_backend as backend

    ax, _ = fake_plt
    df = pd.DataFrame({"a": [1.0, 2.0, 3.0], "b": [3.0, 2.0, 1.0], "who": ["x", "y", "z"]})
    out = backend.plot(df, kind="line", title="T")
    assert out is not None
    assert [s.kind for s in ax.created] == ["line", "line"]
    assert [s.kw["label"] for s in ax.created] == ["a", "b"]
    n = len(ax.created)
    backend.plot(df["a"], kind="hist", bins=2)
    assert ax.created[n].kind in ("histogram", "bar")
    with pytest.raises(NotImplementedError, match="not supported yet"):
        backend.plot(df, kind="pie")
    # pandas without the entry point calls spectra.plot(data, kind=...).
    n = len(ax.created)
    sp.plot(df, kind="line")
    assert len(ax.created) == n + 2


def test_colorbar_label(fake_plt):
    ax, _ = fake_plt
    cb = plt.colorbar(label="Temperature (K)")
    assert ax.colorbar_on is True and ax.colorbar_label == "Temperature (K)"
    cb.set_label("Depth (m)")
    assert ax.colorbar_label == "Depth (m)"

    from spectra._axes import Axes

    sess = RecordingSession()
    native = Axes(sess, 4, 1)
    native.colorbar(label="K")
    assert [(name, value) for c in sess.changes for name, value in c["values"].items()] == [
        ("colorbar_visible", True), ("colorbar_label", "K")]

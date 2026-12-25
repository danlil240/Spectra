"""spectra.pyplot: real Axes methods, the matplotlib calls added for the
2026-12 compatibility probe, and clear errors for what is not supported."""

import inspect
import math
import os
import sys
import warnings

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra._easy as easy  # noqa: E402
import spectra.pyplot as plt  # noqa: E402
from spectra._series import Series  # noqa: E402
from tests.test_python_mpl_api import fake, fake_plt  # noqa: E402,F401


def test_axes_methods_are_real_documented_methods():
    names = [n for n in dir(plt.Axes) if not n.startswith("_")]
    for name in ("plot", "scatter", "bar", "hist", "set_xlabel", "set_xlim", "get_xlim",
                 "get_ylim", "set", "set_aspect", "axis", "invert_xaxis", "invert_yaxis",
                 "tick_params", "margins", "relim", "autoscale_view", "lines", "hlines",
                 "vlines", "axhspan", "axvspan", "boxplot", "violinplot", "text", "annotate",
                 "step", "stairs", "get_figure", "hist2d", "fill", "pcolormesh", "twinx"):
        assert name in names, name
    sig = inspect.signature(plt.Axes.scatter)
    assert list(sig.parameters)[:4] == ["self", "x", "y", "s"]
    assert "Scatter plot" in plt.Axes.scatter.__doc__
    assert plt.Axes.set_xlabel.__name__ == "set_xlabel"
    assert plt.Axes.plot.__doc__ == plt.plot.__doc__
    # every public method says what it does
    for name in names:
        attr = inspect.getattr_static(plt.Axes, name)
        if inspect.isfunction(attr):
            assert attr.__doc__, name


def test_package_ships_py_typed():
    assert os.path.exists(os.path.join(os.path.dirname(plt.__file__), "py.typed"))


def test_unsupported_features_raise_not_implemented():
    assert not hasattr(plt, "ginput")           # feature tests stay simple
    for name in ("pie", "quiver", "polar", "figtext", "ginput"):
        with pytest.raises(NotImplementedError, match="not supported yet"):
            getattr(plt, name)
    with pytest.raises(AttributeError):
        plt.definitely_not_matplotlib
    ax = plt.Axes(plt.Figure(object()), object(), (1, 1, 1))
    for call in (lambda: ax.pie([1, 2]), lambda: ax.quiver([0], [0], [1], [1]),
                 lambda: ax.spines, lambda: ax.xaxis, lambda: ax.twiny()):
        with pytest.raises(NotImplementedError, match="not supported yet"):
            call()
    with pytest.raises(NotImplementedError):
        plt.Figure(object()).add_axes([0, 0, 1, 1])
    with pytest.raises(NotImplementedError, match="viridis"):
        plt.cm.tab10


def test_axes_set_and_limits(fake_plt):
    ax, fig = fake_plt
    wrapped = plt.gca()
    wrapped.plot([1, 2, 3], [10, 20, 30])
    wrapped.set(title="T", xlabel="X", ylabel="Y", xlim=(0, 4), yscale="log")
    assert (ax.title, ax.xlabel, ax.ylabel) == ("T", "X", "Y")
    assert ax.limits[0] == (0.0, 4.0) and ax.scales["y"] == "log"
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        wrapped.set(facecolor="k")
    assert len(w) == 1 and "facecolor" in str(w[0].message)
    assert wrapped.get_figure() is wrapped.figure
    assert plt.axis([0, 1, 2, 3]) == (0.0, 1.0, 2.0, 3.0)
    assert ax.limits == [(0.0, 1.0), (2.0, 3.0)]
    # limits set by hand survive later plot calls, until autoscale() / cla()
    wrapped.plot([0, 100], [0, 100])
    assert ax.limits == [(0.0, 1.0), (2.0, 3.0)]
    ax.series = []
    wrapped.autoscale()
    wrapped.plot([0, 100], [1, 100])
    assert ax.limits[0][1] > 100


def test_get_limits_follow_what_was_set(monkeypatch, fake_plt):
    ax, _ = fake_plt
    ax._xlim, ax._ylim = (0.0, 4.0), (-1.0, 1.0)
    wrapped = plt.gca()
    assert wrapped.get_xlim() == (0.0, 4.0) and wrapped.get_ylim() == (-1.0, 1.0)
    assert plt.xlim() == (0.0, 4.0) and plt.axis() == (0.0, 4.0, -1.0, 1.0)
    wrapped.invert_yaxis()
    assert ax.limits[1] == (1.0, -1.0)
    wrapped.invert_xaxis()
    assert ax.limits[0] == (4.0, 0.0)


def test_axis_off_hides_the_axes(fake_plt):
    ax, _ = fake_plt
    wrapped = plt.gca()
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        for hide, show in ((lambda: plt.axis("off"), lambda: plt.axis("on")),
                           (lambda: plt.axis(False), lambda: plt.axis(True)),
                           (wrapped.set_axis_off, wrapped.set_axis_on),
                           (lambda: wrapped.axis("off"), lambda: wrapped.axis("on"))):
            hide()
            assert ax.axes_on is False
            show()
            assert ax.axes_on is True
    assert not w


def test_axis_on_and_off_keep_the_limits(fake_plt):
    ax, _ = fake_plt
    plt.plot([0, 100], [0, 100])
    plt.axis([0, 1, 2, 3])
    plt.axis("off")
    plt.axis("on")
    assert ax.limits == [(0.0, 1.0), (2.0, 3.0)]


def test_aspect_tick_params_warn_once(fake_plt):
    wrapped = plt.gca()
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        wrapped.set_aspect("auto")
        wrapped.set_aspect("equal")
        wrapped.set_aspect("equal")
        wrapped.tick_params(axis="x", labelsize=8)
        assert wrapped.margins() == (0.05, 0.05)
        plt.subplots_adjust(left=0.2)
    assert len(w) == 2


def test_arguments_without_effect_warn(fake_plt):
    x, y = [0, 1, 2], [1, 2, 3]
    for call, name in (
        (lambda: plt.axhline(1, zorder=3), "zorder"),
        (lambda: plt.axhspan(0, 1, edgecolor="k", zorder=0), "edgecolor"),
        (lambda: plt.boxplot(y, notch=True), "notch"),
        (lambda: plt.boxplot(y, patch_artist=True), "patch_artist"),
        (lambda: plt.violinplot(y, showmeans=True), "showmeans"),
        (lambda: plt.violinplot(y, bw_method=0.2), "bw_method"),
        (lambda: plt.hist(y, histtype="barstacked"), "histtype"),
        (lambda: plt.grid(axis="y"), "axis"),
        (lambda: plt.pcolormesh([[1, 2], [3, 4]], shading="gouraud"), "shading"),
    ):
        with pytest.warns(UserWarning, match=name):
            call()
    plt._warned.clear()
    with warnings.catch_warnings():
        warnings.simplefilter("error")
        plt.axhspan(0, 1, edgecolor="none", lw=0)
        plt.boxplot(y, notch=False, patch_artist=False, whis=1.5)
        plt.violinplot(y, showmeans=False, showmedians=True, showextrema=False, points=60)
        plt.hist(y, histtype="stepfilled")
        plt.grid(True, which="both", axis="both")
        plt.pcolormesh([[1, 2], [3, 4]], shading="auto", edgecolors="none")


def test_white_contour_lines_are_white(fake_plt):
    ax, _ = fake_plt
    for colors in ("w", "white", ["w"]):
        line = plt.contour([[1, 2], [3, 4]], colors=colors)
        # Pure white would be drawn dark on a light background.
        assert line.letter is None and [round(255 * v) for v in line.rgb[:3]] == [255] * 3
        assert line.rgb[0] < 1.0
    assert plt.contour([[1, 2], [3, 4]], colors="k").letter == "k"


def test_contourf_alpha_box_whiskers_and_step_histogram(fake_plt):
    ax, _ = fake_plt
    assert plt.contourf([[1, 2], [3, 4]], alpha=0.3).opacity == 0.3
    data = [1, 2, 3, 4, 100]
    lines = plt.boxplot(data)["boxes"][0]
    assert max(v for v in lines.kw["y"] if not math.isnan(v)) == 4   # 100 is an outlier
    assert ax.created[-1].kind == "scatter" and ax.created[-1].kw["y"] == [100]
    n = len(ax.created)
    lines = plt.boxplot(data, whis=(0, 100))["boxes"][0]
    assert max(v for v in lines.kw["y"] if not math.isnan(v)) == 100
    assert len(ax.created) == n + 1
    counts, edges, line = plt.hist([0, 0, 1], bins=2, histtype="step", color="r")
    assert line.kind == "line" and line.letter == "r"
    assert line.kw["x"] == [0, 0, 0.5, 0.5, 1, 1] and line.kw["y"] == [0, 2, 2, 1, 1, 0]
    assert list(counts) == [2, 1] and list(edges) == [0, 0.5, 1]


def test_hlines_vlines_are_one_series_with_gaps(fake_plt):
    ax, _ = fake_plt
    s = plt.hlines([1, 2], 0, [5, 6], colors="r", linestyles="--", label="h")
    assert s.kind == "line" and s.letter == "r" and s.line_style == "--"
    assert s.kw["y"][:2] == [1.0, 1.0] and math.isnan(s.kw["y"][2])
    assert s.kw["x"][:2] == [0.0, 5.0] and s.kw["x"][3:5] == [0.0, 6.0]
    v = plt.gca().vlines(3, -1, 1)
    assert v.kw["x"][:2] == [3.0, 3.0] and v.kw["y"][:2] == [-1.0, 1.0]
    with pytest.raises(ValueError):
        plt.hlines([1, 2], [0, 1, 2], 5)


def test_spans_are_bands_without_edges(fake_plt):
    ax, _ = fake_plt
    s = plt.axhspan(1, 2, color="g", alpha=0.5)
    assert s.kind == "band" and s.kw["lower"] == [1.0, 1.0] and s.kw["upper"] == [2.0, 2.0]
    assert s.kw["fill_opacity"] == 0.5 and s.kw["show_edges"] is False and s.letter == "g"
    v = plt.gca().axvspan(4, 3)
    assert v.kw["x"] == [3.0, 4.0] and v.kw["fill_opacity"] == 0.25
    assert v.kw["lower"][0] < -1e11 and v.kw["upper"][0] > 1e11


def test_fill_polygon_envelope(fake_plt):
    cuts, lower, upper = plt._polygon_envelope([0, 2, 4, 2], [0, -1, 0, 3])
    assert cuts == [0, 2, 4] and lower == [0, -1, 0] and upper == [0, 3, 0]
    # a square has vertical sides
    cuts, lower, upper = plt._polygon_envelope([0, 1, 1, 0], [0, 0, 2, 2])
    assert (cuts, lower, upper) == ([0, 1], [0, 0], [2, 2])
    (band,) = plt.fill([0, 2, 4, 2], [0, -1, 0, 3], "r", alpha=0.4)
    assert band.kind == "band" and band.letter == "r" and band.kw["fill_opacity"] == 0.4
    with pytest.raises(ValueError):
        plt.fill([0, 1], [0, 1])


def test_hist2d_counts_and_image(fake_plt):
    ax, _ = fake_plt
    h, xe, ye, image = plt.hist2d([0, 0, 1, 1, 1], [0, 1, 0, 1, 1], bins=2)
    assert [list(r) for r in h] == [[1.0, 1.0], [1.0, 2.0]]
    assert list(xe) == [0.0, 0.5, 1.0] and list(ye) == [0.0, 0.5, 1.0]
    assert image.kind == "imshow"
    assert image.kw["values"] == [[1.0, 1.0], [1.0, 2.0]]   # rows are y bins
    assert image.kw["extent"] == [0.0, 1.0, 0.0, 1.0] and image.kw["origin"] == "lower"
    h, _, _, _ = plt.hist2d([0, 3], [0, 3], bins=(3, 1), range=[[0, 3], [0, 3]])
    assert [list(r) for r in h] == [[1.0], [0.0], [1.0]]


def test_pcolormesh_regular_grid_only(fake_plt):
    c = [[1, 2, 3], [4, 5, 6]]
    im = plt.pcolormesh([0, 1, 2], [10, 20], c)                 # centres
    assert im.kw["extent"] == [-0.5, 2.5, 5.0, 25.0] and im.kw["origin"] == "lower"
    im = plt.gca().pcolormesh([0, 1, 2, 3], [10, 20, 30], c)    # edges
    assert im.kw["extent"] == [0.0, 3.0, 10.0, 30.0]
    assert plt.pcolormesh(c).kw["origin"] == "lower"
    with pytest.raises(NotImplementedError, match="non-uniform"):
        plt.pcolormesh([0, 1, 5], [10, 20], c)


def test_boxplot_and_violinplot_take_matplotlib_input(fake_plt):
    ax, _ = fake_plt
    out = plt.boxplot([[1, 2, 3, 4], [2, 3, 4, 9]], labels=["a", "b"])
    assert list(out) == ["boxes"]
    assert ax.xticks == ([1.0, 2.0], ["a", "b"])
    plt.gca().boxplot([1, 2, 3, 4, 5])           # one flat dataset
    out = plt.violinplot([[1, 2, 3], [2, 3, 4]], showmeans=True)
    assert list(out) == ["bodies"]
    assert plt._datasets([1.0, 2.0]) == [[1.0, 2.0]]
    assert plt._datasets([[1], [2, 3]]) == [[1], [2, 3]]


def test_legend_takes_labels(fake_plt):
    ax, _ = fake_plt

    class _S:
        label = ""

        def set_label(self, text):
            self.label = text

    a, b = _S(), _S()
    ax.series = [a, b]
    plt.legend(["first", "second"])
    assert (a.label, b.label) == ("first", "second") and ax.legend_on is True
    plt.gca().legend([b], ["only b"])
    assert b.label == "only b"
    assert plt.gca().get_legend_handles_labels() == ([a, b], ["first", "only b"])


def test_get_cmap_is_a_name_carrier():
    cmap = plt.get_cmap("plasma")
    assert cmap.name == "plasma" and cmap.reversed().name == "plasma_r"
    assert cmap.reversed().reversed().name == "plasma"
    assert plt.get_cmap().name == "viridis" and plt.get_cmap(cmap) is cmap


# ─── Series.set_xdata / set_ydata ─────────────────────────────────────────────

class _Sess:
    def __init__(self):
        self.sent = []

    def _request(self, msg_type, payload=b""):
        self.sent.append(msg_type)
        return {"header": {}, "payload": b""}


def test_series_set_ydata_and_set_xdata():
    sess = _Sess()
    s = Series(sess, 1, 0, "line")
    s.set_data([0, 1, 2], [5, 6, 7])
    n = len(sess.sent)
    s.set_ydata([7, 8, 9])
    assert len(sess.sent) > n
    assert list(s.get_xdata()) == [0, 1, 2] and list(s.get_ydata()) == [7, 8, 9]
    # another length: x first is held back until y matches, like matplotlib
    n = len(sess.sent)
    s.set_xdata([0, 1, 2, 3])
    assert len(sess.sent) == n
    s.set_ydata([1, 2, 3, 4])
    assert len(sess.sent) > n
    assert s.get_data() == ([0, 1, 2, 3], [1, 2, 3, 4])


def test_series_set_ydata_needs_known_data():
    sess = _Sess()
    s = Series(sess, 1, 0, "line")
    s.set_data([0.0], [1.0])
    s.append([1.0], [2.0])
    with pytest.raises(RuntimeError, match="set_data"):
        s.set_ydata([1, 2])
    with pytest.raises(TypeError):
        Series(sess, 1, 1, "bar").set_ydata([1])


def test_relim_refits_to_current_series_data(fake_plt):
    ax, _ = fake_plt

    class _S:
        def __init__(self, x, y):
            self._xdata, self._ydata = x, y

    ax.series = [_S([0, 1, 2], [0, 10, 20]), _S([-1e12, 1e12], [5, 5])]
    key = (ax._figure_id, ax._index)
    easy._state._axes_bounds[key] = [0, 100, 0, 100, None, None]
    plt.gca().relim()
    assert easy._state._axes_bounds[key][:4] == [0, 2, 0, 20]   # the reference line is ignored
    assert ax.limits[0][1] < 3 and ax.limits[1][1] < 25
    plt.gca().autoscale_view()


# ─── Small calls of typical matplotlib scripts ───────────────────────────────

def test_a_colour_name_is_a_format(fake_plt):
    s, = plt.plot([0, 1], [0, 1], "tab:red")
    assert s.kind == "line" and s.rgb == pytest.approx((0xD6 / 255, 0x27 / 255, 0x28 / 255, 1))
    s, = plt.plot([0, 1], [0, 1], "red")
    assert s.letter == "r"
    with pytest.raises(ValueError, match="format string"):
        plt.plot([0, 1], [0, 1], "reddish")


def test_hist_returns_arrays_and_takes_a_facecolor(fake_plt):
    np = pytest.importorskip("numpy")
    counts, edges, series = plt.hist([0, 1, 1, 2], bins=2, density=True, facecolor="g")
    assert isinstance(counts, np.ndarray) and isinstance(edges, np.ndarray)
    assert list(edges - 1) == [-1, 0, 1] and series.letter == "g"


def test_colormaps_give_colours():
    cmap = plt.cm.viridis
    assert cmap(0.0) == cmap(-3.0) == cmap(0) == pytest.approx((68 / 255, 1 / 255, 84 / 255, 1))
    assert cmap(1.0) == cmap(255) == plt.cm.viridis_r(0.0)
    assert cmap(0.5, alpha=0.3)[3] == 0.3 and cmap(float("nan")) == (0, 0, 0, 0)
    assert plt.get_cmap("RdBu")(0.5) == plt.cm.RdBu(128) and cmap.N == 256
    np = pytest.importorskip("numpy")
    rgba = cmap(np.array([[0.0, 0.5], [1.0, np.nan]]))
    assert rgba.shape == (2, 2, 4)
    assert tuple(rgba[0, 1]) == cmap(0.5) and tuple(rgba[1, 1]) == (0, 0, 0, 0)
    assert tuple(cmap(np.array([3]))[0]) == cmap(3)


def test_colormap_tables_are_those_of_the_renderer():
    import re

    from spectra._colormap_tables import TABLES

    header = os.path.join(os.path.dirname(__file__), "../../src/core/colormap_tables.hpp")
    if not os.path.exists(header):
        pytest.skip("no source tree")
    with open(header, encoding="utf-8") as f:
        text = f.read()
    found = dict(re.findall(r"// matplotlib '(\w+)'\n[^\n]*\{\{\n(.*?)\n\}\};", text, re.S))
    assert {n.lower() for n in found} == set(TABLES)
    for name, body in found.items():
        assert bytes(int(v) for v in re.findall(r"\d+", body)).hex() == TABLES[name.lower()]


def test_bar_label_writes_the_heights(fake_plt, monkeypatch):
    texts = []
    monkeypatch.setattr(easy, "text", lambda x, y, s, **kw: texts.append((x, y, s, kw["ha"],
                                                                         kw["va"])))
    bars = plt.bar([1, 2], [3, -4.5])
    bars._bars = ([1.0, 2.0], [3.0, -4.5], [0.0, 1.0], False)   # as Axes.bar()
    assert len(plt.bar_label(bars)) == 2
    assert texts == [(1, 3, "3", "center", "bottom"), (2, -3.5, "-4.5", "center", "top")]
    texts.clear()
    bars._bars = ([1.0], [3.0], [0.0], True)
    plt.gca().bar_label(bars, fmt="{:.1f}", label_type="center")
    plt.bar_label(bars, labels=["three"])
    assert texts == [(1.5, 1, "3.0", "center", "center"), (3, 1, "three", "left", "center")]
    with pytest.raises(TypeError, match="bar"):
        plt.bar_label(plt.plot([1, 2])[0])


def test_stackplot_stacks_the_areas(fake_plt):
    a, b = plt.stackplot([0, 1], [1, 2], [3, 1], labels=["a", "b"], colors=["r", "g"])
    assert a.kw["lower"] == [0, 0] and a.kw["upper"] == [1, 2] == b.kw["lower"]
    assert b.kw["upper"] == [4, 3] and b.kw["label"] == "b" and b.letter == "g"
    assert len(plt.stackplot([0, 1], [[1, 2], [3, 1], [1, 1]])) == 3


def test_calls_that_only_arrange_labels_are_accepted(fake_plt):
    fig = plt.gcf()
    fig.autofmt_xdate(rotation=30)
    fig.align_ylabels()
    plt.gca().label_outer()
    with pytest.warns(UserWarning, match="contour lines"):
        assert plt.gca().clabel(None) == []


def test_rc_params(fake_plt, monkeypatch):
    made = []
    monkeypatch.setattr(easy, "figure", lambda **kw: made.append(kw) or object())
    try:
        plt.rcParams["figure.figsize"] = (8, 5)
        plt.rcParams.update({"font.size": 12, "savefig.dpi": 200})
        plt.rc("lines", lw=3)
        plt.figure()
        assert (made[0]["width"], made[0]["height"]) == (800, 500)
        plt.figure(figsize=(2, 1))
        assert (made[1]["width"], made[1]["height"]) == (200, 100)

        class NewAxes:
            def set(self, **values):
                self.values = values

        ax = NewAxes()
        easy._state._axes_made(ax)
        assert ax.values == {"default_line_width": 3.0, "label_size": 18.0,
                             "title_size": pytest.approx(21.6), "tick_size": pytest.approx(15.6)}
        with plt.rc_context({"lines.linewidth": 1}):
            assert plt.rcParams["lines.linewidth"] == 1
        assert plt.rcParams["lines.linewidth"] == 3
        with pytest.warns(UserWarning, match="axes.titleweight"):
            plt.rcParams["axes.titleweight"] = "bold"
    finally:
        plt.rcdefaults()
    assert plt.rcParams["font.size"] == 10.0
    with pytest.raises(KeyError):
        plt.rcParams["no.such.setting"]


def test_matplotlib_styles_are_ignored_with_a_warning():
    for name in ("ggplot", "seaborn-v0_8-whitegrid"):
        with pytest.warns(UserWarning, match="paper"):
            plt.style.use(name)
        assert plt.style.current() is None


# ─── 3D axes ─────────────────────────────────────────────────────────────────

class _Series3D:
    label = ""

    def __init__(self, kind, args, kw):
        self.series_type, self.args, self.kw, self.calls = kind, args, kw, []

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        return lambda *a: self.calls.append((name, *a))


class _Ax3D:
    _figure_id, _index, is_3d = 1, 0, True
    _twin_host = _xlim = _ylim = None

    def __init__(self):
        self.calls, self.series, self._series_list = [], [], []

    def __getattr__(self, name):
        if name.startswith("_") or name == "values":
            raise AttributeError(name)
        return lambda *a, **k: self.calls.append((name, a, k))


@pytest.fixture
def fake_3d(fake_plt, monkeypatch):
    raw = _Ax3D()

    def subplot3d(r, c, i):
        easy._state._current_axes, easy._state._current_axes3d = None, raw
        return raw

    def add(kind):
        return lambda *args, **kw: (made.append(_Series3D(kind, args, kw)), made[-1])[1]

    made = []
    monkeypatch.setattr(easy, "subplot3d", subplot3d)
    for name, kind in (("plot3", "line3d"), ("scatter3", "scatter3d"), ("surf", "surface")):
        monkeypatch.setattr(easy, name, add(kind))
    monkeypatch.setattr(easy, "_apply_series_style", lambda series, **kw: series.kw.update(
        {k: v for k, v in kw.items() if v is not None}))
    yield raw, made
    easy._state._current_axes3d = None


def test_projection_3d(fake_3d):
    raw, made = fake_3d
    fig = plt.gcf()
    ax = fig.add_subplot(1, 2, 1, projection="3d")
    assert isinstance(ax, plt.Axes3D) and plt.gca() is ax
    assert isinstance(plt.subplot(111, projection="3d"), plt.Axes3D)
    assert isinstance(plt.axes(projection="3d"), plt.Axes3D)
    with pytest.raises(NotImplementedError, match="polar"):
        plt.subplot(111, projection="polar")

    line, = ax.plot([0, 1], [0, 1], [2, 3], "r", lw=3)
    assert line.series_type == "line3d" and line.kw["color"] == "r" and line.kw["width"] == 3
    dots, = ax.plot([0, 1], [0, 1], 5, "go")
    assert dots.series_type == "scatter3d" and dots.args[2] == [5.0, 5.0]
    with pytest.warns(UserWarning, match="'--'"):
        ax.plot([0, 1], [0, 1], [2, 3], "--")
    points = ax.scatter([0, 1], [0, 1], [2, 3], c=[1, 2], cmap="plasma", s=36)
    assert points.kw["size"] == 6.0
    assert points.calls == [("set_color_values", [1.0, 2.0]), ("set_colormap", "plasma")]
    surface = ax.plot_surface([[0, 1]] * 2, [[0, 0], [1, 1]], [[1, 2], [3, 4]], cmap="viridis",
                              vmax=3, linewidth=0, antialiased=False)
    assert surface.kw["vmin"] == 1.0 and surface.kw["vmax"] == 3 and not surface.kw["edges"]

    assert ax.set_zlim(-1, 1) == (-1.0, 1.0) == ax.get_zlim()
    ax.set_zlabel("height")
    ax.view_init(20, -30)
    assert ("set_zlim", (-1.0, 1.0), {}) in raw.calls
    assert ("set", (), {"zlabel": "height"}) in raw.calls
    assert ("set", (), {"camera_elevation": 20.0, "camera_azimuth": -30.0}) in raw.calls
    with pytest.raises(NotImplementedError, match="Axes.*bar"):
        ax.bar([1], [2])


def test_3d_limits_hold_every_plot():
    raw = _Ax3D()
    easy._state._axes_bounds.clear()
    try:
        easy._auto_fit_axes3d(raw, [0, 10], [0, 10], [0, 10])
        easy._mark_manual_limits(raw, "z")
        raw.calls.clear()
        easy._auto_fit_axes3d(raw, [4, 20], [4, 5], [40, 50])
        assert raw.calls == [("set_xlim", (-1.0, 21.0), {}), ("set_ylim", (-0.5, 10.5), {})]
    finally:
        easy._state._axes_bounds.clear()
        easy._state._manual_limits.clear()

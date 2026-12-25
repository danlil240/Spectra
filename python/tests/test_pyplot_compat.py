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
    assert not hasattr(plt, "rcParams")           # feature tests stay simple
    for name in ("rcParams", "pie", "quiver", "polar", "figtext", "cm"):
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
    with pytest.raises(NotImplementedError):
        plt.get_cmap("viridis")(0.5)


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


def test_aspect_axis_off_tick_params_warn_once(fake_plt):
    wrapped = plt.gca()
    with warnings.catch_warnings(record=True) as w:
        warnings.simplefilter("always")
        wrapped.set_aspect("auto")
        wrapped.set_aspect("equal")
        wrapped.set_aspect("equal")
        plt.axis("off")
        wrapped.tick_params(axis="x", labelsize=8)
        assert wrapped.margins() == (0.05, 0.05)
        plt.subplots_adjust(left=0.2)
    assert len(w) == 3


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

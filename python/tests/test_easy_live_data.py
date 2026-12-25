"""spectra.plot() and its relatives against a real backend: what their arguments
do, and how the view follows data that changes."""

import math
import os
import sys
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra as sp  # noqa: E402
from spectra import _codec as codec, _easy, _protocol as P, pyplot as plt  # noqa: E402
from tests.test_ipc_roundtrip import _doc, backend_session, session  # noqa: E402,F401


@pytest.fixture
def easy(session, monkeypatch):  # noqa: F811
    """The easy API on a session of its own; its figures get no window."""
    state = _easy._EasyState()
    state._session = session
    monkeypatch.setattr(_easy, "_state", state)
    monkeypatch.setattr(state, "_show_figure", lambda fig, explicit: None)
    return state


def _axes(easy):
    return _doc(easy._session, easy._current_fig.id)["axes"][0]["axes"][1]


def _series(easy):
    if easy._current_fig is None:
        return []
    return _doc(easy._session, easy._current_fig.id)["series"]


def test_several_curves_in_one_call(easy):
    x = [0.0, 1.0, 2.0]
    curves = sp.plot(x, [1.0, 2.0, 3.0], x, [5.0, 6.0, 7.0], "r--")
    assert len(curves) == 2
    assert len(_series(easy)) == 2
    assert easy._axes_bounds[(easy._current_fig.id, 0)][:4] == [0.0, 2.0, 1.0, 7.0]


def test_a_curve_that_does_not_fit_leaves_nothing_behind(easy):
    with pytest.raises(ValueError):
        sp.plot([0, 1], [1, 2], [0, 1], [1, 2, 3])
    with pytest.raises(TypeError, match="3 positional"):
        sp.scatter([0, 1], [1, 2], [3, 4])
    assert _series(easy) == []


def test_matplotlib_names_of_the_style_keywords(easy):
    sp.plot([0, 1], [1, 2], lw=3, alpha=0.5)
    sp.plot([0, 1], [1, 2], linewidth=4, ls="--")
    first, second = _series(easy)
    assert first["series"]["opacity"] == 0.5
    assert [s["kind"][1]["width"] for s in (first, second)] == [3.0, 4.0]


@pytest.mark.parametrize("call", [
    lambda **kw: sp.plot([0, 1], [1, 2], **kw),
    lambda **kw: sp.step([0, 1], [1, 2], **kw),
    lambda **kw: sp.scatter([0, 1], [1, 2], **kw),
    lambda **kw: sp.fplot(lambda x: x, 0, 1, **kw),
])
def test_an_unknown_keyword_is_an_error(easy, call):
    with pytest.raises(TypeError, match="'colour'; did you mean 'color'"):
        call(colour="red")
    assert _series(easy) == []


def test_limits_must_be_finite(easy):
    sp.plot([0, 1], [1, 2])
    nan, inf = float("nan"), float("inf")
    ax = easy._current_axes
    for call in (sp.xlim, sp.ylim, ax.set_xlim, ax.set_ylim):
        for limits in ((nan, 1.0), (0.0, inf)):
            with pytest.raises(ValueError, match="finite"):
                call(*limits)
    before = _axes(easy)["y_limits"]
    # A client without that check.
    with pytest.raises(sp.BackendError, match="finite"):
        ax._set_properties({"y_limits": (0.0, nan)})
    assert _axes(easy)["y_limits"] == before


def test_the_view_follows_data_that_changes(easy):
    line = sp.plot([0.0], [0.0])
    assert _axes(easy).get("x_limits") is not None
    line.set_data([0.0, 50.0], [0.0, 9.0])
    state = _axes(easy)
    assert state.get("x_limits") is None and state.get("y_limits") is None

    # So does a line that sp.append() extends; a new line fits the axes again.
    line = sp.plot([0.0, 1.0], [0.0, 1.0])
    assert _axes(easy).get("x_limits") is not None
    sp.append(line, 60.0, 5.0)
    assert _axes(easy).get("x_limits") is None


def test_limits_the_user_set_stay(easy):
    line = sp.plot([0.0], [0.0])
    sp.xlim(0, 10)
    easy._current_axes.set_ylim(-3, 3)
    line.set_data([0.0, 50.0], [0.0, 9.0])
    state = _axes(easy)
    assert (state["x_limits"]["lower"], state["x_limits"]["upper"]) == (0.0, 10.0)
    assert (state["y_limits"]["lower"], state["y_limits"]["upper"]) == (-3.0, 3.0)


def test_pyplot_keeps_the_view_as_matplotlib_does(easy):
    line, = plt.plot([0.0, 1.0], [0.0, 1.0])
    before = _axes(easy)["x_limits"]
    line.set_data([0.0, 50.0], [0.0, 9.0])
    assert _axes(easy)["x_limits"] == before


class _Column:
    """What the pandas backend uses of a pandas Series (pandas is optional)."""

    name = "a"

    def __init__(self, values, index=None):
        np = pytest.importorskip("numpy")
        self.values = np.asarray(values)
        self.dtype = self.values.dtype
        self.index = index

    def to_numpy(self):
        return self.values

    def fillna(self, value):
        np = pytest.importorskip("numpy")
        return _Column(np.where(np.isnan(self.values), value, self.values), self.index)


class _Frame(dict):
    """As _Column, for a DataFrame of numbers."""

    index = _Column([0, 1, 2])

    @property
    def columns(self):
        return list(self)

    def select_dtypes(self, include):
        return self


def test_pandas_options_without_effect_are_reported(easy, recwarn):
    from spectra import _pandas_backend

    _pandas_backend._warned.clear()
    data = _Column([1.0, 2.0], _Column([0, 1]))
    _pandas_backend.plot(data, logy=True, title="t", label="speed", style=None)
    assert _series(easy)[0]["series"]["label"] == "speed"
    _pandas_backend.plot(data, logy=True, legend=False)   # reported once
    assert [str(w.message) for w in recwarn if "pandas" in str(w.message)] == [
        "the spectra pandas backend ignores the option 'logy'"]


def test_pandas_areas_and_bars_are_stacked(easy, recwarn):
    from spectra import _pandas_backend

    nan = float("nan")
    frame = _Frame(a=_Column([1.0, 2.0, 3.0]), b=_Column([-1.0, 0.0, -2.0]),
                   c=_Column([nan, 4.0, 1.0]))

    def bands():
        return [tuple(d["samples"][1][k] for k in ("lower", "upper"))
                for d in _doc(easy._session, easy._current_fig.id)["data"].values()]

    _pandas_backend.plot(frame, kind="area")
    assert bands() == [([0, 0, 0], [1, 2, 3]), ([-1, 0, -2], [0, 0, 0]), ([1, 2, 3], [1, 6, 4])]
    _pandas_backend.plot(_Frame(a=frame["a"], c=_Column([5.0, 4.0, 1.0])), kind="area",
                         stacked=False)
    assert bands() == [([0, 0, 0], [1, 2, 3]), ([0, 0, 0], [5, 4, 1])]
    mixed = _Frame(a=_Column([1.0, -2.0, 3.0]), b=_Column([-3.0, -1.0, 1.0]))
    with pytest.raises(ValueError, match="'a' has both"):
        _pandas_backend.plot(mixed, kind="area")
    ax = _pandas_backend.plot(mixed, kind="bar", stacked=True)
    assert [s._bars[2] for s in ax.spectra_axes.series] == [[0, 0, 0], [0, -2, 3]]
    assert not [w for w in recwarn if "pandas" in str(w.message)]


def _run_live(easy, callback, seconds, **kwargs):
    stop = sp.live(callback, **kwargs)
    time.sleep(seconds)
    stop.set()
    for thread in easy._live_threads:
        thread.join(5)
        assert not thread.is_alive()


def test_live_time_is_the_clocks_also_for_a_slow_callback(easy):
    sp.plot([0.0], [0.0])
    easy._current_fig._visible = True   # it has no window here
    calls = []

    def slow(t, dt):
        calls.append((time.perf_counter(), t, dt))
        time.sleep(0.05)

    _run_live(easy, slow, 0.6, fps=100)
    clock = calls[-1][0] - calls[0][0]
    assert calls[0][1] == 0.0
    assert calls[-1][1] == pytest.approx(clock, abs=0.03)
    assert sum(dt for _, _, dt in calls[1:]) == pytest.approx(calls[-1][1])


def _live(easy, callback, points, **kwargs):
    """sp.live(callback) until @p points values were returned: its axes and line."""
    easy._ensure_figure()._visible = True   # it has no window here
    calls = []

    def count(t):
        if len(calls) == points:
            easy._live_stop_events[-1].set()
            return None
        calls.append(t)
        return callback(t)

    sp.live(count, **{"fps": 1000, **kwargs})
    easy._live_threads[-1].join(20)
    assert len(calls) == points
    doc = _doc(easy._session, easy._current_fig.id)
    axes = {"live_window": 0.0, "x_limits": None, "y_limits": None, **doc["axes"][0]["axes"][1]}
    return axes, doc["data"][len(doc["series"]) - 1]["samples"][1]


@pytest.mark.parametrize("window", [10, 3, None])
def test_live_leaves_the_view_to_the_window(easy, window):
    # Limits set for every value would undo each zoom and pan in the window.
    axes, line = _live(easy, lambda t: 0.001 * t, 20, window=window)
    assert (axes["live_window"], axes["x_limits"], axes["y_limits"]) == (window or 0.0, None, None)
    assert len(line["x"]) == len(line["y"]) == 20


@pytest.mark.parametrize("window", [0, -1, float("nan")])
def test_live_needs_a_window_of_some_seconds(easy, window):
    with pytest.raises(ValueError, match="window"):
        sp.live(lambda t: t, window=window)


def test_live_keeps_old_values_and_the_limits_of_the_user(easy):
    sp.plot([0, 100], [3, 4])   # further right than the values: they stay in view
    sp.ylim(-5, 5)
    x = iter(range(50))
    axes, line = _live(easy, lambda t: (next(x), t), 50)
    assert line["x"] == list(range(50))
    assert (axes["live_window"], axes["live_window_edge"]) == (10.0, {"value": 49.0})
    assert (axes["x_limits"], axes["y_limits"]) == (
        None, {"lower": -5.0, "upper": 5.0})


def test_live_curve_whose_x_is_no_time(easy):
    angles = iter(range(30))

    def circle(t):
        a = next(angles)
        return [math.cos(a)], [math.sin(a)]

    axes, line = _live(easy, circle, 30, window=0.01)
    assert (axes["live_window"], axes["x_limits"], axes["y_limits"]) == (0.0, None, None)
    assert len(line["x"]) == 10   # the newest window * fps points, as a tail


@pytest.mark.parametrize("fps", [0, -5, float("nan")])
def test_live_needs_a_frame_rate(easy, fps):
    with pytest.raises(ValueError, match="fps"):
        sp.live(lambda t: t, fps=fps)
    assert easy._session._live_thread_count == 0


def test_a_subplot_that_does_not_exist_is_an_error(easy):
    for position in ((2, 2, 5), (2, 2, 0), (0, 1, 1)):
        with pytest.raises(ValueError, match="subplot"):
            sp.subplot(*position)
    with pytest.raises(sp.BackendError, match="No subplot 5 in a grid of 2 x 2") as info:
        easy._session._request(
            P.REQ_CREATE_AXES,
            codec.encode_req_create_axes(easy._current_fig.id, rows=2, cols=2, index=5))
    assert info.value.code == 400
    assert not _doc(easy._session, easy._current_fig.id)["axes"]


def test_subplots_are_where_they_were_asked_for(easy):
    bottom = sp.subplot(2, 2, 3)
    top = sp.subplot(222)
    cells = [a.get("cell") for a in _doc(easy._session, easy._current_fig.id)["axes"]]
    assert cells == [1, 2]
    # The same position again is the same axes.
    fig = easy._current_fig
    assert fig.subplot(2, 2, 3) is bottom and fig.subplot(2, 2, 2) is top
    assert len(fig.axes) == 2
    # A wide one below two others.
    fig = sp.figure()
    for position in ((2, 2, 1), (2, 2, 2), (2, 1, 2)):
        sp.subplot(*position)
    assert [a.get("cell") for a in _doc(easy._session, fig.id)["axes"]] == [0, 1, 2]


def test_a_restored_session_has_its_subplots(easy, tmp_path):
    fig = sp.figure(title="saved")
    sp.subplot(2, 1, 2)
    sp.plot([0, 1], [1, 2], label="low")
    sp.twinx()
    sp.subplot3d(2, 1, 1)
    path = str(tmp_path / "session.json")
    sp.save_session(easy._session, path)
    restored = sp.restore_session(easy._session, path)[-1]
    old, new = (_doc(easy._session, f)["axes"] for f in (fig.id, restored))
    assert [(a.get("cell"), a.get("twin_of"), a["axes"][0]) for a in new] == [
        (a.get("cell"), a.get("twin_of"), a["axes"][0]) for a in old]
    assert [a["axes"][0] for a in new if a["cell"] == 0] == ["Axes3DState"]
    assert [a["axes"][0] for a in new if a["cell"] == 1][0] == "AxesState" and len(new) == 3


def _samples_x(easy, series):
    return _doc(easy._session, series.figure_id)["data"][series.index]["samples"][1]["x"]


def test_a_stream_keeps_its_newest_points(easy):
    line = sp.plot([0.0, 1.0], [0.0, 1.0])
    line.set_max_points(100)
    for i in range(30):
        line.append([10.0 * i + k for k in range(10)], [float(i)] * 10)
    x = _samples_x(easy, line)
    assert len(x) == 100 and x[0] == 200.0 and x[-1] == 299.0
    line.set_max_points(None)
    line.append([300.0], [0.0])
    assert len(_samples_x(easy, line)) == 101
    for bad in (0, -1):
        with pytest.raises(ValueError, match="max_points"):
            line.set_max_points(bad)

    track = sp.plot3([0.0], [0.0], [0.0])
    track.set_max_points(3)
    track.append_xyz([1, 2, 3], [4, 5, 6], [7, 8, 9])
    assert list(_samples_x(easy, track)) == [1, 2, 3]
    with pytest.raises(TypeError, match="append_xyz"):
        line.append_xyz([1], [2], [3])


def test_dates_without_a_time(easy):
    import datetime

    days = [datetime.date(2026, 3, d) for d in (1, 2, 3)]
    line = sp.plot(days, [1, 2, 3])
    data = _doc(easy._session, line.figure_id)["data"][line.index]
    assert data["x_offset"] + _samples_x(easy, line)[0] == (
        datetime.datetime(2026, 3, 1, tzinfo=datetime.timezone.utc).timestamp())
    assert _doc(easy._session, line.figure_id)["axes"][0]["axes"][1]["x_datetime"]


GRID = [[float(row + col) for col in range(8)] for row in range(6)]
SMALL = [row[:3] for row in GRID[:3]]


# The limits (left, right, bottom, top) of matplotlib 3.10 after the same calls.
@pytest.mark.parametrize("calls, limits", [
    (lambda ax: ax.imshow(GRID), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: ax.imshow(GRID, origin="upper"), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: ax.imshow(GRID, origin="lower"), (-0.5, 7.5, -0.5, 5.5)),
    (lambda ax: ax.imshow(GRID, extent=(0, 10, 0, 5)), (0, 10, 0, 5)),
    (lambda ax: ax.imshow(GRID, extent=(0, 10, 5, 0)), (0, 10, 5, 0)),
    (lambda ax: ax.imshow(GRID, extent=(10, 0, 5, 0), origin="lower"), (10, 0, 5, 0)),
    # What is drawn on top keeps the direction, and fits the data of all.
    (lambda ax: (ax.imshow(GRID), ax.plot([0], [0], "r*")), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: (ax.imshow(GRID), ax.plot([0, 20], [0, 20])), (-0.5, 21.025, 21.025, -0.5)),
    (lambda ax: (ax.imshow(GRID), ax.axhline(3)), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: (ax.imshow(GRID), ax.contour(GRID)), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: (ax.plot([0, 20], [0, 20]), ax.imshow(GRID)), (-0.5, 7.5, 5.5, -0.5)),
    # The last image sets the limits.
    (lambda ax: (ax.imshow(GRID), ax.imshow(SMALL)), (-0.5, 2.5, 2.5, -0.5)),
    (lambda ax: (ax.imshow(SMALL), ax.imshow(GRID)), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: (ax.imshow(GRID), ax.imshow(SMALL, origin="lower")), (-0.5, 2.5, -0.5, 2.5)),
    (lambda ax: (ax.imshow(GRID), ax.imshow(SMALL), ax.plot([1], [1])), (-0.5, 7.5, 5.5, -0.5)),
    # Limits set by hand stay, until autoscale().
    (lambda ax: (ax.set_ylim(0, 3), ax.imshow(GRID)), (-0.5, 7.5, 0, 3)),
    (lambda ax: (ax.imshow(GRID), ax.invert_yaxis()), (-0.5, 7.5, -0.5, 5.5)),
    (lambda ax: (ax.imshow(GRID), ax.set_ylim(3, 0), ax.autoscale()), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: (ax.imshow(GRID), ax.axis("tight")), (-0.5, 7.5, 5.5, -0.5)),
    (lambda ax: (ax.imshow(GRID), ax.cla(), ax.plot([0, 20], [0, 20])), (-1, 21, -1, 21)),
])
def test_an_image_in_pyplot_sets_the_limits_of_matplotlib(easy, calls, limits):
    ax = plt.subplots()[1]
    calls(ax)
    assert ax.get_xlim() + ax.get_ylim() == pytest.approx(limits)
    sent = _axes(easy)
    assert [sent[k][e] for k in ("x_limits", "y_limits") for e in ("lower", "upper")] == (
        pytest.approx(list(limits)))


def test_images_in_pyplot_share_their_limits(easy):
    left, right = plt.subplots(1, 2, sharey=True)[1]
    left.imshow(GRID)
    right.plot([0, 1], [0, 9])
    assert left.get_ylim() == right.get_ylim() == pytest.approx((9.475, -0.5))


def test_new_data_does_not_turn_an_image_in_pyplot(easy):
    ax = plt.subplots()[1]
    ax.imshow(GRID)
    (line,) = ax.plot([0, 1], [0, 1])
    line.set_data([0, 7], [5, 0])
    assert _axes(easy)["y_limits"] == {"lower": 5.5, "upper": -0.5}


def test_the_first_row_of_an_image_is_where_the_axis_says(easy):
    # The middle of each cell of the first row, from what the backend was sent.
    def first_row(**keywords):
        plt.figure()
        plt.imshow([[1, 2, 3], [4, 5, 6]], **keywords)
        image = _series(easy)[-1]["kind"][1]
        x0, x1, y0, y1 = (image["extent"][k] for k in ("x0", "x1", "y0", "y1"))
        return y1 + (y0 - y1) / 4 if image["origin"] == "Upper" else y0 + (y1 - y0) / 4

    assert first_row() == 0.0
    assert first_row(extent=(0, 3, 0, 4)) == 3.0
    assert first_row(extent=(0, 3, 4, 0)) == 1.0
    assert first_row(extent=(0, 3, 0, 4), origin="lower") == 1.0
    assert first_row(extent=(0, 3, 4, 0), origin="lower") == 3.0


def test_an_image_of_the_easy_api_keeps_its_axis_upward(easy):
    sp.imshow(GRID)
    assert _axes(easy)["y_limits"] == {"lower": -0.5, "upper": 5.5}
    sp.plot([0], [0])
    assert _axes(easy)["y_limits"] == {"lower": -0.5, "upper": 5.5}


def test_an_error_names_the_argument_and_leaves_nothing(easy):
    with pytest.raises(ValueError, match="x must be a list or array of numbers"):
        sp.plot(["a", "b"], [1, 2])
    with pytest.raises(TypeError, match="y must be a list or array of numbers"):
        sp.plot([1, 2], None)
    with pytest.raises(ValueError):
        sp.plot([1, 2], [3, 4], width="a")
    with pytest.raises(TypeError, match="no line width"):
        sp.scatter([1, 2], [3, 4], lw=2)
    assert _series(easy) == []
    sp.plot([1, 2], [3, 4], label=3)
    assert _series(easy)[0]["series"]["label"] == "3"


def test_values_that_cannot_be_drawn_give_a_warning(easy):
    with pytest.warns(UserWarning, match="too large to draw"):
        sp.plot([0, 1], [0, 1e300])


def test_a_surface_from_the_x_of_columns_and_the_y_of_rows(easy):
    before = sp.plot([0, 1], [0, 1])
    with pytest.raises(ValueError, match="got 3 x, 2 y and 5 z values"):
        sp.surf([0, 1, 2], [0, 1], [1, 2, 3, 4, 5])
    with pytest.raises(ValueError, match="x and z must have same length"):
        sp.plot3([1, 2], [1, 2], [1, 2, 3])
    # A refused one leaves the figure as it was.
    assert len(_doc(easy._session, before.figure_id)["axes"]) == 1

    short = sp.surf([0, 1, 2], [10, 20], [[1, 2, 3], [4, 5, 6]])
    full = sp.surf([0, 1, 2] * 2, [10] * 3 + [20] * 3, [1, 2, 3, 4, 5, 6])
    data = _doc(easy._session, short.figure_id)["data"]
    assert data[short.index]["samples"] == data[full.index]["samples"]


def test_a_surface_keeps_every_line_of_a_fine_grid(easy):
    np = pytest.importorskip("numpy")
    for g in (np.linspace(0, 5e-6, 20), np.linspace(0, 5e-9, 20), np.logspace(-12, 0, 20),
              1.7e9 + np.arange(20) * 1e-3):
        for x, y in (np.meshgrid(g, g), np.meshgrid(g, g, indexing="ij")):
            s = sp.surf(x, y, np.sin(x / g[-1]))
            held = _doc(easy._session, s.figure_id)["data"][s.index]["samples"][1]
            assert (len(held["x_grid"]), len(held["y_grid"]), len(held["z"])) == (20, 20, 400)
    # Points of a line that are apart by a rounding error are on one line.
    s = sp.surf([0.0, 0.3, 1e-13, 0.1 + 0.2], [0, 0, 1, 1], [1, 2, 3, 4])
    held = _doc(easy._session, s.figure_id)["data"][s.index]["samples"][1]
    assert (len(held["x_grid"]), held["z"]) == (2, [1, 2, 3, 4])


def test_a_surface_over_a_polar_grid_is_a_mesh(easy):
    np = pytest.importorskip("numpy")
    r, t = np.meshgrid(np.linspace(0.05, 1, 4), np.linspace(0, 2 * np.pi, 6))
    x, y, z = r * np.cos(t), r * np.sin(t), np.cos(4 * r)
    for arrays in ((x, y, z), (x.tolist(), y.tolist(), z.tolist())):
        s = sp.surf(*arrays, color="r", label="bowl")
        doc = _doc(easy._session, s.figure_id)
        assert doc["series"][s.index]["kind"][0] == "MeshState"
        assert doc["series"][s.index]["series"]["label"] == "bowl"
        held = doc["data"][s.index]["samples"][1]
        vertices = np.reshape(held["vertices"], (24, 6))
        assert np.allclose(vertices[:, :3], np.column_stack([x.ravel(), y.ravel(), z.ravel()]))
        assert np.allclose(np.linalg.norm(vertices[:, 3:], axis=1), 1)
        assert (len(held["indices"]), max(held["indices"])) == (5 * 3 * 2 * 3, 23)
    with pytest.warns(UserWarning, match="cmap and edges"):
        sp.surf(x, y, z, cmap="viridis", edges=True)
    z[2, 2] = np.nan   # its four faces are left out
    s = sp.surf(x, y, z)
    held = _doc(easy._session, s.figure_id)["data"][s.index]["samples"][1]
    assert len(held["indices"]) == (15 - 4) * 2 * 3 and 2 * 4 + 2 not in held["indices"]


def test_loose_points_are_no_surface(easy):
    np = pytest.importorskip("numpy")
    v = np.random.default_rng(1).random(60)
    before = sp.plot([0, 1], [0, 1])
    for points in ((v, v[::-1], 5 + v), (v.tolist(),) * 3):
        with pytest.raises(ValueError, match="scatter3"):
            sp.surf(*points)
    with pytest.raises(ValueError, match="same shape"):
        sp.surf(np.zeros((3, 4)), np.zeros((3, 4)), np.zeros((4, 3)))
    doc = _doc(easy._session, before.figure_id)
    assert (len(doc["axes"]), len(doc["series"])) == (1, 1)
    # A grid with a few points left out has holes there, not zeros.
    x, y = (g.ravel()[:-1] for g in np.meshgrid([0, 1, 2], [0, 1, 2]))
    s = sp.surf(x, y, x + 1)
    z = _doc(easy._session, s.figure_id)["data"][s.index]["samples"][1]["z"]
    assert z[:8] == [1, 2, 3, 1, 2, 3, 1, 2] and np.isnan(z[8])


def test_a_colorbar_belongs_to_the_axes_of_its_picture(easy):
    np = pytest.importorskip("numpy")

    def shown():
        return [a["axes"][1].get("colorbar_visible", False)
                for a in _doc(easy._session, easy._current_fig.id)["axes"]]

    fig, axs = plt.subplots(1, 2)
    image = axs[0].imshow(np.arange(12).reshape(3, 4))
    axs[1].imshow(np.arange(12).reshape(3, 4) * 10)
    fig.colorbar(image)   # axs[1] is the current axes
    assert shown() == [True, False]
    fig, axs = plt.subplots(1, 3)
    points = axs[1].scatter([0, 1], [0, 1], c=[1, 2])
    fig.colorbar(points, ax=axs, label="K").set_label("mK")
    assert shown() == [False, True, False]
    fig.colorbar(ax=axs[2:])   # no picture: the axes that are given
    assert shown() == [False, True, True]
    line, = axs[0].plot([0, 1], [0, 1])
    for plain in (line, axs[0].scatter([0, 1], [0, 1])):
        with pytest.raises(TypeError, match="has no colour scale"):
            fig.colorbar(plain)


def test_new_values_of_an_image_in_place(easy):
    def samples(series):
        return _doc(easy._session, series.figure_id)["data"][series.index]["samples"][1]

    image = sp.imshow([[1, 2, 3], [4, 5, 6]])
    image.set_data([[6, 5, 4], [3, 2, float("nan")]])
    held = samples(image)
    assert (held["cols"], held["rows"]) == (3, 2)
    assert held["values"][:5] == [6, 5, 4, 3, 2]
    assert len(_series(easy)) == 1   # it is the same series
    with pytest.raises(ValueError, match="needs 2 rows and 3 columns of values"):
        image.set_data([[1, 2], [3, 4]])
    with pytest.raises(ValueError, match="expected a 2D grid"):
        image.set_data([[[1, 2, 3]] * 3] * 2)
    with pytest.raises(TypeError, match="one 2D grid"):
        image.set_data([1], [2])
    with pytest.raises(TypeError, match="needs x and y"):
        sp.plot([1, 2], [3, 4]).set_data([1, 2])

    lines = sp.contour([0, 1], [5, 6], [[1, 2], [3, 4]])
    lines.set_data([[4, 3], [2, 1]])
    held = samples(lines)
    assert held["z"] == [4, 3, 2, 1] and held["y_coords"] == [5, 6]

    # About so many levels, over the range of the values that are shown.
    filled = sp.contourf([[0, 1], [2, 3]], levels=4)
    filled.set_data([[0, 10], [20, 30]])
    levels = _series(easy)[filled.index]["kind"][1]["levels"]
    assert levels[-1] >= 30


def test_a_histogram_and_a_band_from_arrays(easy):
    np = pytest.importorskip("numpy")
    values = np.array([0.0, 1.0, 1.0, np.nan, 4.0, np.inf])
    assert _easy._histogram_counts(values[[0, 1, 2, 4]], 4, False, False) == \
        _easy._histogram_counts([0.0, 1.0, 1.0, 4.0], 4, False, False) == \
        (0.0, 4.0, [1.0, 2.0, 0.0, 1.0])
    sp.hist(values, bins=4)
    sp.fill_between(np.arange(3.0), np.array([1.0, -1.0, 2.0]))
    doc = _doc(easy._session, easy._current_fig.id)["data"]
    assert list(doc[0]["samples"][1]["values"]) == [0, 1, 1, 4]
    assert list(doc[1]["samples"][1]["lower"]) == [0, -1, 0]
    assert list(doc[1]["samples"][1]["upper"]) == [1, 0, 2]


# ─── 2-D data ────────────────────────────────────────────────────────────────

def _xy(easy, series):
    data = _doc(easy._session, series.figure_id)["data"][series.index]
    return [list(data["samples"][1][axis]) for axis in "xy"]


def test_plot_draws_one_line_per_column(easy):
    np = pytest.importorskip("numpy")
    x = np.arange(4.0)
    table = np.column_stack([x, 2 * x, 3 * x])
    lines = sp.plot(table, label=["a", "b", "c"])
    assert [s.label for s in lines] == ["a", "b", "c"]
    assert [_xy(easy, s)[1] for s in lines] == [[0, 1, 2, 3], [0, 2, 4, 6], [0, 3, 6, 9]]
    assert _xy(easy, lines[2])[0] == [0, 1, 2, 3]
    lines = sp.plot(10 * x, table, "r--", x, x)
    assert len(lines) == 4 and _xy(easy, lines[1]) == [[0, 10, 20, 30], [0, 2, 4, 6]]
    lines = plt.plot(table, 5 * table, "o", label="p")
    assert [s.series_type for s in lines] == ["scatter"] * 3
    assert _xy(easy, lines[1]) == [[0, 2, 4, 6], [0, 10, 20, 30]] and lines[2].label == "p"
    assert [_xy(easy, s)[1] for s in plt.plot([[1, 2], [3, 4], [5, 6]])] == [[1, 3, 5], [2, 4, 6]]
    # One row or one column is one line.
    assert _xy(easy, sp.plot(x.reshape(-1, 1)))[1] == [0, 1, 2, 3] == _xy(easy, sp.plot([list(x)]))[1]


def test_2d_data_elsewhere_name_their_shape(easy):
    np = pytest.importorskip("numpy")
    table = np.zeros((10, 3))
    before = len(_series(easy))
    for call, message in (
            (lambda: sp.plot(np.arange(9), table), r"rows.*\(9,\) and \(10, 3\)"),
            (lambda: sp.plot(table, np.zeros((10, 2))), r"\(10, 3\) and \(10, 2\)"),
            (lambda: sp.plot(np.zeros((2, 3, 4))), r"\(2, 3, 4\)"),
            (lambda: sp.plot(table, label=["a"]), "1 names for 3 columns"),
            (lambda: sp.scatter(np.arange(10), table), r"1-D.*\(10,\) and \(10, 3\)"),
            (lambda: sp.scatter(table), r"\(10, 3\)"),
            (lambda: sp.stem(table), r"\(10, 3\)"),
            (lambda: sp.hist(table), r"\(10, 3\).*ravel"),
            (lambda: plt.hist(table), r"\(10, 3\).*ravel")):
        with pytest.raises(ValueError, match=message):
            call()
    assert len(_series(easy)) == before
    assert len(_xy(easy, sp.scatter(table, table))[0]) == 30   # as matplotlib


def test_gca_after_a_3d_plot_is_the_3d_axes(easy):
    """It made an empty 2D axes on top of the plot, and that one became current."""
    sp.surf([0, 1], [0, 1], [[0, 1], [1, 2]])
    ax = sp.gca()
    assert ax.is_3d
    assert len(easy._current_fig.axes) == 1
    ax.set(camera_azimuth=120)

    assert sp.subplot3d(1, 1, 1) is sp.gca()
    flat = sp.subplot(1, 2, 2)
    assert sp.gca() is flat


@pytest.mark.parametrize("draw", [lambda: sp.plot([1, 2, 3]), lambda: sp.scatter([1, 2], [3, 4]),
                                  lambda: sp.hist([1, 2, 2, 3]), lambda: sp.hline(1.0)])
def test_gca_is_the_axes_of_the_latest_plot(easy, draw):
    """After plot3() and then plot() it was still the 3D axes."""
    sp.plot3([0, 1], [0, 1], [0, 1])
    cube = sp.gca()
    draw()
    flat = sp.gca()
    assert cube.is_3d and not flat.is_3d

    sp.plot3([0, 1], [1, 0], [0, 1])          # back to the same 3D axes
    assert sp.gca() is cube
    assert len(easy._current_fig.axes) == 2


def test_settings_and_notes_on_the_2d_axes_keep_the_3d_one_current(easy):
    flat = sp.plot([1, 2, 3]) and sp.gca()
    sp.plot3([0, 1], [0, 1], [0, 1])
    cube = sp.gca()
    assert cube.is_3d
    sp.xscale("log")                          # only 2D axes have a scale
    sp.text(1, 2, "note")
    assert sp.gca() is cube
    flat.plot([3, 2, 1])                      # on an axes given by name
    assert sp.gca() is cube


def test_subplots_after_a_3d_plot_makes_its_first_axes_current(easy):
    sp.plot3([0, 1], [0, 1], [0, 1])
    axes = sp.subplots(1, 2)
    assert sp.gca() is axes[0]

"""spectra.plot() and its relatives against a real backend: what their arguments
do, and how the view follows data that changes."""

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


def test_pandas_options_without_effect_are_reported(easy, recwarn):
    from spectra import _pandas_backend

    _pandas_backend._warned.clear()
    data = _Column([1.0, 2.0], _Column([0, 1]))
    _pandas_backend.plot(data, logy=True, title="t", label="speed", style=None)
    assert _series(easy)[0]["series"]["label"] == "speed"
    _pandas_backend.plot(data, logy=True, legend=False)   # reported once
    assert [str(w.message) for w in recwarn if "pandas" in str(w.message)] == [
        "the spectra pandas backend ignores the option 'logy'"]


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
    assert cells == [2, 1]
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
    assert len(new) == 3 and new[0]["cell"] == 1 and new[1]["twin_of"] == 0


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
    assert _samples_x(easy, line)[0] == datetime.datetime(2026, 3, 1).timestamp()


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

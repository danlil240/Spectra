"""spectra.plot() and its relatives against a real backend: what their arguments
do, and how the view follows data that changes."""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra as sp  # noqa: E402
from spectra import _easy, pyplot as plt  # noqa: E402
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

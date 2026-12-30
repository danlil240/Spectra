"""Step draw styles, dense-line modes and annotation box / halo / rotation from
Python: the REQ_SET_PROPERTIES changes and REQ_ADD_ANNOTATION requests the
setters send (no backend needed).

Run: python -m pytest tests/test_plot_extras.py -v
"""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import spectra._easy as easy  # noqa: E402
import spectra.pyplot as plt  # noqa: E402
from spectra import _protocol as P  # noqa: E402
from spectra._axes import Axes  # noqa: E402
from spectra._series import Series, parse_dense_mode, parse_drawstyle  # noqa: E402
from tests.doc_decode import RecordingSession  # noqa: E402


def _draw_styles(session):
    """The draw_style of every LineState change, in order (enum names)."""
    return [c["values"]["draw_style"] for c in session.changes
            if c["table"] == "LineState" and "draw_style" in c["values"]]


class _TestSeries(Series):
    """Series proxy that also keeps the data it was created with."""

    __slots__ = ("x", "y")


class _FakeAxes(Axes):
    """Axes proxy with an instance dict, so the test can replace line()."""


@pytest.fixture
def fake(monkeypatch):
    session = RecordingSession()
    ax = _FakeAxes(session, 5, 0)
    ax.lines = []

    def line(x, y, label=""):
        s = _TestSeries(session, 5, len(ax.lines), "line", label)
        s.x, s.y = list(x), list(y)
        ax.lines.append(s)
        return s

    ax.line = line
    st = easy._state
    monkeypatch.setattr(st, "_ensure_axes", lambda: ax)
    monkeypatch.setattr(st, "_show_if_pending", lambda: None)
    monkeypatch.setattr(easy, "_auto_fit_axes", lambda *a, **k: None)
    monkeypatch.setattr(easy, "_mark_datetime_x", lambda *a, **k: None)
    plt._warned.clear()
    yield session, ax
    plt._warned.clear()


def test_parse_drawstyle_and_dense_mode():
    assert parse_drawstyle("default") == 0
    assert parse_drawstyle("steps") == 1 and parse_drawstyle("steps-pre") == 1
    assert parse_drawstyle("steps-mid") == 2
    assert parse_drawstyle("post") == 3
    assert parse_dense_mode("auto") == 0
    assert parse_dense_mode("exact") == 1
    assert parse_dense_mode("density") == 2
    with pytest.raises(ValueError):
        parse_drawstyle("zigzag")
    with pytest.raises(ValueError):
        parse_dense_mode("blob")


def test_easy_plot_drawstyle_and_dense(fake):
    session, ax = fake
    easy.plot([0, 1, 2], [1, 2, 3], drawstyle="steps-post", dense="density")
    (change,) = [c for c in session.changes if "draw_style" in c["values"]]
    assert change["node"] == P.NODE_SERIES_KIND
    assert change["index"] == 0
    assert change["table"] == "LineState"
    assert change["values"] == {"draw_style": "StepsPost", "dense_mode": "Density"}


def test_easy_step_defaults_to_pre_and_where(fake):
    session, _ = fake
    easy.step([0, 1, 2], [1, 2, 3])
    easy.step([0, 1, 2], [1, 2, 3], where="mid")
    assert _draw_styles(session) == ["StepsPre", "StepsMid"]


def test_easy_stairs_builds_post_steps(fake):
    session, ax = fake
    easy.stairs([3, 5, 2], [0, 1, 2, 4])
    line = ax.lines[-1]
    assert line.x == [0.0, 1.0, 2.0, 4.0]
    assert line.y == [3.0, 5.0, 2.0, 2.0]
    assert _draw_styles(session)[-1] == "StepsPost"
    with pytest.raises(ValueError):
        easy.stairs([1, 2], [0, 1])


def test_pyplot_step_and_drawstyle(fake):
    session, _ = fake
    plt.step([0, 1], [1, 2], where="post")
    plt.plot([0, 1], [1, 2], drawstyle="steps-mid")
    plt.plot([0, 1], [1, 2], ds="steps")
    assert _draw_styles(session) == ["StepsPost", "StepsMid", "StepsPre"]


def test_series_setters_send_both_values():
    session = RecordingSession()
    s = Series(session, 1, 4, "line")
    s.set_dense_mode("exact")
    s.set_draw_style("steps-mid")
    first, second = session.changes
    assert (first["values"]["draw_style"], first["values"]["dense_mode"]) == ("Default", "Exact")
    assert (second["values"]["draw_style"], second["values"]["dense_mode"]) == ("StepsMid", "Exact")
    with pytest.raises(ValueError):
        Series(session, 1, 5, "scatter").set_draw_style("steps")


def _annotation_axes():
    session = RecordingSession()
    return session, Axes(session, 3, 1)


def test_text_bbox_halo_rotation_pack_style_tail():
    session, ax = _annotation_axes()
    ax.text(1, 2, "plain")
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    # No style tail: no box, no halo, no rotation.
    assert v["box"] is None and v["halo"] is False and v["rotation"] == 0.0

    ax.text(1, 2, "boxed", bbox={"pad": 6, "facecolor": (1, 1, 0.8, 0.7), "linewidth": 0},
            halo=(0, 0, 0, 1), rotation=30)
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    box = v["box"]
    assert box is not None and box["pad"] == pytest.approx(6.0)
    assert box["fill"]["r"] == 1.0 and box["fill"]["a"] == pytest.approx(0.7)
    assert box.get("edge") is None  # theme edge colour: none sent
    assert box["edge_width"] == pytest.approx(0.0)  # no border
    assert v["halo"] is True  # halo with explicit colour
    assert v["halo_color"] == {"r": 0.0, "g": 0.0, "b": 0.0, "a": 1.0}
    assert v["halo_width"] == pytest.approx(2.0)
    assert v["rotation"] == pytest.approx(30.0)


def test_annotation_setters_and_defaults():
    session, ax = _annotation_axes()
    ann = ax.annotate("max", xy=(3, 1), xytext=(4, 2), bbox=True)
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    assert v["box"] is not None and v["box"]["pad"] == pytest.approx(4.0)
    assert v["box"].get("fill") is None
    ann.set_rotation(90)
    assert session.changes[-1]["values"]["rotation"] == pytest.approx(90.0)
    ann.set_halo(True, width=3)
    v = session.changes[-1]["values"]
    assert v["box"] is not None  # box kept
    assert v["halo"] is True and v.get("halo_color") is None  # halo colour not sent
    assert v["halo_width"] == pytest.approx(3.0)
    ann.set_bbox(False)
    assert session.changes[-1]["values"]["box"] is None


def test_pyplot_text_maps_matplotlib_kwargs(fake):
    session = RecordingSession()
    ax = Axes(session, 1, 0)
    easy._state._ensure_axes = lambda: ax
    plt.text(1, 2, "hi", fontsize=20, rotation="vertical",
             bbox=dict(boxstyle="round", facecolor="white", pad=0.5))
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    assert v["box"] is not None
    assert v["box"]["pad"] == pytest.approx(10.0)  # 0.5 x font size 20
    assert v["box"]["fill"]["r"] == 1.0 and v["box"]["fill"]["g"] == pytest.approx(1.0)
    assert v["rotation"] == pytest.approx(90.0)
    assert v["clip"] is True
    plt.text(1, 2, "subtitle", clip_on=False)
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["clip"] is False
    for weight, bold in [("bold", True), ("semibold", True), (700, True), ("normal", False),
                         (400, False), ("medium", False)]:
        plt.text(1, 2, "w", fontweight=weight)
        assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["bold"] is bold
    with pytest.raises(ValueError):
        plt.text(1, 2, "w", weight="bald")
    plt.title("t", fontweight="bold")
    assert session.changes[-1]["values"] == {"title": "t", "title_bold": True}
    plt.annotate("pt", (1, 1), (2, 2), rotation=15)
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["rotation"] == pytest.approx(15.0)

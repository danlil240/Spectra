"""Text annotations over IPC — Axes.text()/annotate() send REQ_ADD_ANNOTATION;
edits send REQ_SET_PROPERTIES on the AnnotationState table; clearing sends
REQ_CLEAR_ANNOTATIONS (see spectra._axes).

Run: python -m pytest tests/test_text_annotations.py -v
"""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P
from spectra._axes import Axes, TextAnnotation
from tests.doc_decode import RecordingSession  # noqa: E402


def _axes():
    session = RecordingSession()
    return session, Axes(session, 3, 1)


def test_text_appends_with_defaults():
    session, ax = _axes()
    ann = ax.text(1.5, 2.0, "peak")
    assert isinstance(ann, TextAnnotation)
    assert ann.index == 0
    (msg,) = session.of_type(P.REQ_ADD_ANNOTATION)
    assert msg["figure_id"] == 3 and msg["axes_index"] == 1
    v = msg["values"]
    assert v["text"] == "peak"
    assert v["x"] == pytest.approx(1.5) and v["y"] == pytest.approx(2.0)
    assert v.get("color") is None  # theme colour (unset)
    assert v["font_size"] == pytest.approx(0.0)  # default font size
    assert v["halign"] == "Left" and v["valign"] == "Bottom"
    assert v["arrow_to"] is None  # no arrow
    assert v["visible"] is True
    assert v["clip"] is True


def test_bold_text_and_title():
    session, ax = _axes()
    ax.text(0, 1, "plain")
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["bold"] is False
    ann = ax.text(0, 1, "loud", bold=True)
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["bold"] is True
    ann.set_text("other")
    assert session.changes[-1]["values"]["bold"] is True
    ax.annotate("peak", (1, 1), (2, 2), bold=True)
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["bold"] is True
    ax.set_title("t")   # keeps the weight it has
    assert session.changes[-1]["values"] == {"title": "t"}
    ax.set_title("t", bold=True)
    assert session.changes[-1]["values"] == {"title": "t", "title_bold": True}


def test_text_may_leave_the_plot():
    session, ax = _axes()
    ann = ax.text(0, 1.1, "subtitle", clip=False)
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["clip"] is False
    ann.set_text("other")   # the setters send every property again
    assert session.changes[-1]["values"]["clip"] is False
    ax.annotate("peak", (1, 1), (2, 2), clip=False)
    assert session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]["clip"] is False


def test_text_style_and_setters_address_index():
    session, ax = _axes()
    ax.text(0, 0, "a")
    ann = ax.text(1, 1, "b", color=(1.0, 0.0, 0.0, 0.5), fontsize=18, ha="right", va="top")
    assert ann.index == 1
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    assert v["color"] == {"r": pytest.approx(1.0), "g": pytest.approx(0.0),
                          "b": pytest.approx(0.0), "a": pytest.approx(0.5)}
    assert v["font_size"] == pytest.approx(18.0)
    assert v["halign"] == "Right" and v["valign"] == "Top"

    ann.set_text("b2").set_position(4, 5).set_visible(False)
    last = session.changes[-1]
    assert last["node"] == P.NODE_ANNOTATION and last["annotation"] == 1
    assert last["table"] == "AnnotationState"
    v = last["values"]
    assert v["text"] == "b2"
    assert v["x"] == pytest.approx(4.0)
    assert v["visible"] is False


def test_annotate_sets_arrow_and_centres_text():
    session, ax = _axes()
    ax.annotate("max", xy=(3.0, 0.9), xytext=(4.0, 1.2))
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    assert v["x"] == pytest.approx(4.0) and v["y"] == pytest.approx(1.2)
    assert v["halign"] == "Center" and v["valign"] == "Middle"
    arrow = v["arrow_to"]
    assert arrow["x"] == pytest.approx(3.0) and arrow["y"] == pytest.approx(0.9)


def test_time_stamps_keep_their_seconds():
    t0 = 1734000000.0  # floats are 128 s apart here
    session, ax = _axes()
    ann = ax.annotate("event", xy=(t0 + 60, 0.5), xytext=(t0 + 90.5, 2.0))
    v = session.of_type(P.REQ_ADD_ANNOTATION)[-1]["values"]
    assert (v["x64"], v["y64"]) == (t0 + 90.5, 0.0)
    assert (v["arrow_x64"], v["arrow_y64"]) == (t0 + 60, 0.0)
    ann.set(x=t0 + 30)
    assert session.changes[-1]["values"]["x64"] == t0 + 30
    ann.set_position(t0, 1)  # a float holds it: the old double must not stay
    assert session.changes[-1]["values"]["x64"] == 0.0


def test_clear_annotations_invalidates_proxies():
    session, ax = _axes()
    ann = ax.text(0, 0, "x")
    ax.clear_annotations()
    msg_type, decoded = session.requests[-1]
    assert msg_type == P.REQ_CLEAR_ANNOTATIONS
    assert decoded == {"figure_id": 3, "axes_index": 1}
    assert ax.annotations == []
    with pytest.raises(RuntimeError):
        ann.set_text("gone")


def test_bad_alignment_rejected():
    _, ax = _axes()
    with pytest.raises(ValueError):
        ax.text(0, 0, "x", ha="middle-ish")


def test_easy_api_exports():
    import spectra

    assert callable(spectra.text)
    assert callable(spectra.annotate)
    assert spectra.TextAnnotation is TextAnnotation

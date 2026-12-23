"""Every property a Python client can set, set with set() and read back from the
figure's document (REQ_GET_DOCUMENT), on a real spectra-backend and in a session
that draws in this process.

The names and types come from the schema, so a property added there is tested
here.  Needs a built backend, like test_ipc_roundtrip.py.
"""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra._doc_schema import PROPERTIES, SERIES_TABLES  # noqa: E402
from tests.doc_decode import decode_document  # noqa: E402
from tests.property_samples import same, sample  # noqa: E402
from tests.test_ipc_roundtrip import backend_session, session  # noqa: E402,F401

NODES = ["FigureState", "AxesState", "Axes3DState", "AnnotationState", "SeriesState"]


def _series(fig, kind):
    """A series of @p kind with data, made as a user makes it."""
    if kind in ("line3d", "scatter3d", "surface"):
        ax = fig.subplot3d(1, 1, 1)
        grid = ([0.0, 1.0, 0.0, 1.0], [0.0, 0.0, 1.0, 1.0], [0.0, 1.0, 2.0, 3.0])
        return ax._add_series_3d(kind, *grid)
    ax = fig.subplot(1, 1, 1)
    x, y = [1.0, 2.0, 3.0], [3.0, 1.0, 2.0]
    return {
        "line": lambda: ax.line(x, y), "scatter": lambda: ax.scatter(x, y),
        "bar": lambda: ax.bar(x, y), "histogram": lambda: ax.histogram(y),
        "band": lambda: ax.band(x, y, [4.0, 4.0, 4.0]), "stem": lambda: ax.stem(x, y),
        "image": lambda: ax.imshow([[1.0, 2.0], [3.0, 4.0]]),
        "contour": lambda: ax.contour([[1.0, 2.0], [3.0, 4.0]]),
    }[kind]()


def _node(session, table):
    """(the proxy that has @p table's properties, a function reading them back)."""
    fig = session.figure("f")
    if table == "FigureState":
        node, pick = fig, lambda d: d["figure"]
    elif table == "Axes3DState":
        node, pick = fig.subplot3d(1, 1, 1), lambda d: d["axes"][0]["axes"][1]
    elif table in ("AxesState", "AnnotationState"):
        node, pick = fig.subplot(1, 1, 1), lambda d: d["axes"][0]["axes"][1]
        if table == "AnnotationState":
            node, pick = node.text(1.0, 2.0, "n"), lambda d: d["axes"][0]["annotations"][0]
    elif table == "SeriesState":
        node, pick = _series(fig, "line"), lambda d: d["series"][-1]["series"]
    else:
        node = _series(fig, {t: k for k, t in SERIES_TABLES.items()}[table])

        def pick(d):
            member, values = d["series"][-1]["kind"]
            assert member == table
            return values
    return node, lambda: pick(decode_document(session._get_document(fig.id)["doc"]))


@pytest.mark.parametrize("table", NODES + list(SERIES_TABLES.values()))
def test_every_property_reaches_the_backend(session, table):  # noqa: F811
    wrong = []
    for name in PROPERTIES[table]:
        node, read = _node(session, table)   # a new one: properties can depend on others
        given, wanted = sample(table, name)
        node.set(**{name: given})
        got = read().get(name)
        if not same(got, wanted):
            wrong.append((name, given, got))
    assert not wrong


def test_none_makes_a_property_automatic_again(session):  # noqa: F811
    node, read = _node(session, "AxesState")
    node.set(x_limits=(0, 1), xticks={"positions": [0, 1]}, tick_color="red")
    assert {"x_limits", "xticks"} <= set(read())
    node.set(x_limits=None, xticks=None, tick_color=None)
    state = read()
    assert "x_limits" not in state and "xticks" not in state
    assert state["tick_color"] == {"r": 0, "g": 0, "b": 0, "a": 0}   # the theme's


def test_twin_axes_and_a_whole_series_in_one_call(session):  # noqa: F811
    fig = session.figure("f")
    host = fig.subplot(1, 1, 1)
    line = host.line([0, 1], [0, 1])
    twin = host.twinx()
    twin.set(title="t", x_limits=(0, 2), ylabel="right")
    line.set(width=3, opacity=0.5, label="a", draw_style="steps-mid")
    doc = decode_document(session._get_document(fig.id)["doc"])
    states = [a["axes"][1] for a in doc["axes"]]
    assert states[0]["title"] == "t" and states[0]["x_limits"] == {"lower": 0, "upper": 2}
    assert states[1]["ylabel"] == "right" and not states[1].get("title")
    entry = doc["series"][0]
    assert entry["series"]["label"] == "a" and entry["series"]["opacity"] == 0.5
    assert entry["kind"][1]["width"] == 3 and entry["kind"][1]["draw_style"] == "StepsMid"

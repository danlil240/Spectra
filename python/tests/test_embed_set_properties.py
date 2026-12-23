"""Every property of the embed classes, set with set() and read back from the
figure's document.  The names and types come from the schema.  Needs a built
libspectra_embed and a Vulkan device, like test_embed.py.
"""

import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra._doc_schema import PROPERTIES  # noqa: E402
from tests.doc_decode import decode_document  # noqa: E402
from tests.property_samples import same, sample  # noqa: E402

try:
    from spectra._embed import EmbedSurface, _load_lib

    _load_lib()
    _WHY = None
except (ImportError, OSError) as exc:   # FileNotFoundError: not built
    _WHY = str(exc).strip().splitlines()[0]

pytestmark = pytest.mark.skipif(_WHY is not None, reason=f"libspectra_embed: {_WHY}")

X, Y = [1.0, 2.0, 3.0], [3.0, 1.0, 2.0]
SERIES = {
    "LineState": lambda f: f.subplot().line(X, Y),
    "ScatterState": lambda f: f.subplot().scatter(X, Y),
    "HistogramState": lambda f: f.subplot().histogram(Y),
    "BarState": lambda f: f.subplot().bar(X, Y),
    "StemState": lambda f: f.subplot().stem(X, Y),
    "Line3DState": lambda f: f.subplot3d().line3d(X, Y, X),
    "Scatter3DState": lambda f: f.subplot3d().scatter3d(X, Y, X),
    "SurfaceState": lambda f: f.subplot3d().surf([0.0, 1.0], [0.0, 1.0], [0.0, 1.0, 2.0, 3.0]),
}


@pytest.fixture
def surface():
    with EmbedSurface(160, 120) as s:
        yield s


def _node(fig, table):
    """(what sets @p table's properties, a function reading them back)."""
    if table == "FigureState":
        return fig.set, lambda d: d["figure"]
    if table == "Axes3DState":
        return fig.subplot3d().set, lambda d: d["axes"][0]["axes"][1]
    if table == "AxesState":
        return fig.subplot().set, lambda d: d["axes"][0]["axes"][1]
    if table == "AnnotationState":
        ax = fig.subplot()
        i = ax.text(1.0, 2.0, "n")
        return lambda **p: ax.set_annotation(i, **p), lambda d: d["axes"][0]["annotations"][0]
    if table == "SeriesState":
        return SERIES["LineState"](fig).set, lambda d: d["series"][0]["series"]

    def kind(d):
        member, values = d["series"][0]["kind"]
        assert member == table
        return values
    return SERIES[table](fig).set, kind


@pytest.mark.parametrize("table", ["FigureState", "AxesState", "Axes3DState", "AnnotationState",
                                   "SeriesState", *SERIES])
def test_every_property_is_set(surface, table):
    fig = surface.figure()   # each call makes a new one
    set_, read = _node(fig, table)
    wrong = []
    for name in PROPERTIES[table]:
        given, wanted = sample(table, name)
        set_(**{name: given})
        got = read(decode_document(fig._document())).get(name)
        if not same(got, wanted):
            wrong.append((name, given, got))
    assert not wrong


def test_properties_lists_what_set_takes(surface):
    fig = surface.figure()
    line = SERIES["LineState"](fig)
    assert set(line.properties()) == {*PROPERTIES["SeriesState"], *PROPERTIES["LineState"]}
    assert set(fig.properties()) == set(PROPERTIES["FigureState"])


def test_a_wrong_property_changes_nothing(surface):
    fig = surface.figure()
    ax = fig.subplot()
    before = fig._document()
    assert decode_document(before)["axes"]
    with pytest.raises(ValueError, match="tick_length"):
        ax.set(minor_grid=False, tick_lenght=8)
    with pytest.raises(ValueError):
        ax.set(minor_grid=False, tick_length="long")
    with pytest.raises(ValueError):
        ax.set_annotation(3, rotation=30)
    assert fig._document() == before
    ax.set(minor_grid=False)
    assert fig._document() != before


def test_set_tells_the_surface_and_shows(surface):
    ax = surface.figure().subplot()
    line = ax.line(X, Y)
    calls = []
    surface.add_change_listener(lambda: calls.append(1))
    before = surface.render()
    assert line.set(width=9, color="red") is line
    assert calls
    calls.clear()
    line.properties()
    assert not calls
    assert surface.render() != before

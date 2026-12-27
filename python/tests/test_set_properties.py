"""set() and properties() on Figure, Axes, Series and TextAnnotation.

Without a backend: a RecordingSession decodes what would be sent.  Every
property of the schema is sent and read back here, and once more through a real
backend in test_set_properties_backend.py.
"""

import os
import re
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P  # noqa: E402
from spectra._axes import Axes  # noqa: E402
from spectra._doc_schema import NODES, PROPERTIES, SERIES_TABLES  # noqa: E402
from spectra._figure import Figure  # noqa: E402
from spectra._series import Series  # noqa: E402
from tests.doc_decode import RecordingSession  # noqa: E402
from tests.property_samples import same, sample  # noqa: E402

# Tables of series no Python method makes.
NO_CLIENT = {"BoxPlotState", "ViolinState", "MeshState", "ChunkedLineState", "ShapesState",
             "Shapes3DState", "CustomState", "StatesState"}


def _node(session, table):
    """The proxy whose set() takes @p table's properties."""
    if table == "FigureState":
        return Figure(session, 7, "f")
    if table == "AnnotationState":
        return Axes(session, 7, 0).text(1.0, 2.0, "note")
    if table in ("AxesState", "Axes3DState"):
        return Axes(session, 7, 0, is_3d=table == "Axes3DState")
    kinds = {t: k for k, t in SERIES_TABLES.items()}
    return Series(session, 7, 3, kinds.get(table, "line"), "s")


CASES = [(t, n) for t in PROPERTIES if t not in NO_CLIENT for n in PROPERTIES[t]]


def test_every_table_has_a_client_or_a_reason():
    tables = {"FigureState", "AxesState", "Axes3DState", "AnnotationState", "SeriesState"}
    assert set(NODES) == tables | set(SERIES_TABLES.values()) | NO_CLIENT


@pytest.mark.parametrize("table,name", CASES)
def test_every_property_is_sent(table, name):
    session = RecordingSession()
    node = _node(session, table)
    given, wanted = sample(table, name)
    session.changes.clear()
    node.set(**{name: given})
    sent = {k: v for c in session.changes if c["table"] == table for k, v in c["values"].items()}
    assert same(sent[name], wanted), (sent[name], wanted)
    # Nothing else, but for a colormap's direction, which its name gives.
    assert set(sent) - {name} <= ({"colormap_reversed"} if name == "colormap" else set())
    assert name in node.properties()


@pytest.mark.parametrize("table", sorted({t for t, _ in CASES}))
def test_every_property_in_one_message(table):
    session = RecordingSession()
    node = _node(session, table)
    values = {n: sample(table, n) for n in PROPERTIES[table] if n != "bar_mode"}
    session.requests.clear()
    session.changes.clear()
    node.set(**{n: v[0] for n, v in values.items()})
    assert [t for t, _ in session.requests] == [P.REQ_SET_PROPERTIES]
    sent = {k: v for c in session.changes for k, v in c["values"].items()}
    assert same(sent, {n: v[1] for n, v in values.items()})


# ─── Names and values ────────────────────────────────────────────────────────


def _refused(node, session, match, **properties):
    session.requests.clear()
    with pytest.raises(ValueError, match=match):
        node.set(**properties)
    assert session.requests == []


def test_unknown_names_suggest_the_nearest():
    session = RecordingSession()
    ax = Axes(session, 7, 0)
    _refused(ax, session, "no property 'tick_lenght'.*'tick_length'", tick_lenght=3)
    _refused(ax, session, "'x_limits'", xlim=(0, 1))
    # A type's properties are its own.
    line = Series(session, 7, 0, "line", "")
    _refused(line, session, "line series has no property 'bins'", bins=3)
    # Nothing is sent when one of several is wrong, in either table.
    _refused(line, session, "opacity", width=3, opacity="full")
    _refused(line, session, "width", width="wide", opacity=0.5)


@pytest.mark.parametrize("name,value", [
    ("grid", "yes"), ("grid", 2), ("grid", None),
    ("tick_length", "6"), ("tick_length", True), ("tick_length", float("nan")),
    ("tick_length", 1e300), ("tick_length", None),
    ("title", 5), ("x_limits", (1,)), ("x_limits", (1, 2, 3)), ("x_limits", 4),
    ("x_limits", {"lower": 1}), ("x_limits", {"lower": 1, "high": 2}),
    ("xticks", {"position": [1]}), ("xticks", [1, 2]),
    ("xticks", {"positions": [1, 2], "labels": ["a"]}),
    ("live_window", -1), ("tick_color", "bleu"), ("tick_color", (255, 0, 0)),
    ("tick_color", (1, 0)), ("xscale", "cubic"), ("xscale", 9), ("autoscale_mode", 1.5),
])
def test_wrong_values_name_the_property(name, value):
    session = RecordingSession()
    _refused(Axes(session, 7, 0), session, name, **{name: value})


def test_ranges_and_integers():
    session = RecordingSession()
    hist = Series(session, 7, 0, "histogram", "")
    _refused(hist, session, "bins.*1 to 1000000", bins=0)
    _refused(hist, session, "bins", bins=2.5)
    _refused(hist, session, "bins", bins=True)
    hist.set(bins=12.0)
    assert session.changes[-1]["values"] == {"bins": 12}
    scatter = Series(session, 7, 0, "scatter", "")
    _refused(scatter, session, "colormap_range", colormap_range=(2, 1))


@pytest.mark.parametrize("name,given,wanted", [
    ("line_style", "--", "Dashed"), ("line_style", "dash dot", "DashDot"),
    ("line_style", "dashdot", "DashDot"), ("line_style", 3, "Dotted"),
    ("line_style", None, "None"), ("marker_style", "o", "Circle"),
    ("marker_style", "D", "FilledDiamond"), ("marker_style", "d", "Diamond"),
    ("marker_style", "triangle_up", "TriangleUp"), ("marker_style", "circle", "Circle"),
    ("draw_style", "steps-pre", "StepsPre"), ("draw_style", "steps", "StepsPre"),
    ("dense_mode", "exact", "Exact"),
])
def test_series_enum_spellings(name, given, wanted):
    session = RecordingSession()
    Series(session, 7, 0, "line", "").set(**{name: given})
    assert session.changes[-1]["values"] == {name: wanted}


def test_axes_and_figure_enum_spellings():
    session = RecordingSession()
    Axes(session, 7, 0).set(xscale="log", yscale="log2", tick_direction="in")
    assert session.changes[-1]["values"] == {
        "xscale": "Log10", "yscale": "Log2", "tick_direction": "In"}
    Figure(session, 7).set(share_x=True, share_y="row", legend_position="top left")
    assert session.changes[-1]["values"] == {
        "share_x": "All", "share_y": "Row", "legend_position": "TopLeft"}


def test_colours():
    session = RecordingSession()
    s = Series(session, 7, 0, "line", "")
    for given, member in (("C2", ("PaletteColor", {"slot": 2})),
                          ("red", ("LetterColor", {"letter": ord("r")})),
                          (None, None)):
        s.set(color=given)
        assert session.changes[-1]["values"]["color"] == member
    s.set(color=(0.5, 0.25, 0))
    member, value = session.changes[-1]["values"]["color"]
    assert member == "ExplicitColor"
    assert value["rgba"] == {"r": 0.5, "g": 0.25, "b": 0.0, "a": 1.0}

    ax = Axes(session, 7, 0)
    ax.set(tick_color="#ff000080", label_color=(0, 0, 1))
    v = session.changes[-1]["values"]
    assert v["tick_color"] == pytest.approx({"r": 1, "g": 0, "b": 0, "a": 128 / 255})
    assert v["label_color"] == {"r": 0, "g": 0, "b": 1, "a": 1}


def test_colormaps():
    session = RecordingSession()
    s = Series(session, 7, 0, "scatter", "")
    s.set(colormap="viridis_r")
    assert session.changes[-1]["values"] == {
        "colormap": ("BuiltinColormap", {"type": "Viridis"}), "colormap_reversed": True}
    s.set(colormap="plasma", colormap_reversed=True)
    assert session.changes[-1]["values"]["colormap_reversed"] is True
    s.set(colormap=["#000000", (1, 1, 1)])
    member, value = session.changes[-1]["values"]["colormap"]
    assert member == "CustomColormap"
    assert value["colors"] == [{"r": 0, "g": 0, "b": 0, "a": 1}, {"r": 1, "g": 1, "b": 1, "a": 1}]
    s.set(colormap=None)
    assert session.changes[-1]["values"] == {"colormap": None}
    _refused(s, session, "colormap", colormap="virids")


def test_numpy_values():
    np = pytest.importorskip("numpy")
    session = RecordingSession()
    Axes(session, 7, 0).set(grid=np.bool_(False), tick_length=np.float32(6),
                            x_limits=np.array([0.0, 2.0]),
                            xticks={"positions": np.arange(3)})
    assert session.changes[-1]["values"] == {
        "grid": False, "tick_length": 6.0, "x_limits": {"lower": 0.0, "upper": 2.0},
        "xticks": {"positions": [0.0, 1.0, 2.0]}}
    hist = Series(session, 7, 0, "histogram", "")
    hist.set(bins=np.int64(5))
    assert session.changes[-1]["values"] == {"bins": 5}


def test_set_without_properties_sends_nothing():
    session = RecordingSession()
    for node in (Figure(session, 7), Axes(session, 7, 0), Series(session, 7, 0, "line", "")):
        node.set()
    assert session.requests == []


def test_properties_lists_names_and_types():
    session = RecordingSession()
    props = Axes(session, 7, 0).properties()
    assert props["tick_length"] == "number" and props["grid"] == "bool"
    assert props["x_limits"] == "(lower, upper) or None"
    assert "zlabel" not in props and "zlabel" in Axes(session, 7, 0, is_3d=True).properties()
    line = Series(session, 7, 0, "line", "").properties()
    assert "opacity" in line and "width" in line and "bins" not in line
    # A type this client does not know has what every series has.
    assert set(Series(session, 7, 0, "custom:x", "").properties()) == set(PROPERTIES["SeriesState"])


# ─── What the proxies remember ───────────────────────────────────────────────


def test_series_remembers_what_set_changed():
    session = RecordingSession()
    s = Series(session, 7, 3, "line", "old")
    s.set(label="new", draw_style="StepsMid", width=4)
    assert [(c["node"], c["index"], c["table"]) for c in session.changes] == [
        (P.NODE_SERIES, 3, "SeriesState"), (P.NODE_SERIES_KIND, 3, "LineState")]
    assert s.label == "new"
    s.set_dense_mode("exact")   # sends both modes
    assert session.changes[-1]["values"] == {"draw_style": "StepsMid", "dense_mode": "Exact"}


def test_axes_remembers_limits():
    session = RecordingSession()
    ax = Axes(session, 7, 0)
    ax.set(x_limits=(1, 5), y_limits={"lower": -1, "upper": 1})
    assert ax.get_xlim() == (1.0, 5.0) and ax.get_ylim() == (-1.0, 1.0)
    ax.set(x_limits=None)
    assert ax.get_xlim() is None and ax.get_ylim() == (-1.0, 1.0)
    # An automatic mode drops the limits the same call does not give.
    ax.set(autoscale_mode="Tight", x_limits=(0, 1))
    assert ax.get_xlim() == (0.0, 1.0) and ax.get_ylim() is None
    ax.set(autoscale_mode="Manual")
    assert ax.get_xlim() == (0.0, 1.0)


def test_marked_ranges_need_only_what_is_given():
    session = RecordingSession()
    ax = Axes(session, 7, 0)
    session.changes.clear()
    ax.set(marked_ranges=[{"start": 0.5, "end": 0.8, "name": "Take-off"}])
    sent = session.changes[0]["values"]["marked_ranges"]
    assert [(r["start"], r["end"], r["name"]) for r in sent] == [(0.5, 0.8, "Take-off")]
    with pytest.raises(ValueError, match="no key 'begin'"):
        ax.set(marked_ranges=[{"begin": 0.5}])


def test_axes_bar_mode_refits_the_bars(monkeypatch):
    from spectra import _easy

    session = RecordingSession()
    ax = Axes(session, 7, 0)
    refits = []
    monkeypatch.setattr(_easy, "_refit_bars", lambda a: (refits.append(a.bar_mode),
                                                         a.set_ylim(0, 100)))
    ax.set(bar_mode="Stacked", y_limits=(0, 9))
    assert refits == ["stacked"] and ax.bar_mode == "stacked"
    # The limits given win over the refitted ones.
    assert session.changes[-1]["values"] == {"y_limits": {"lower": 0.0, "upper": 9.0}}
    assert ax.get_ylim() == (0.0, 9.0)


def test_twin_axes_leave_the_x_axis_and_title_to_their_host():
    session = RecordingSession()
    host = Axes(session, 7, 0)
    twin = Axes(session, 7, 1)
    twin._twin_host = host
    twin.set(title="t", xlabel="x", x_limits=(0, 1), ylabel="y", y_limits=(2, 3))
    assert [(c["index"], set(c["values"])) for c in session.changes] == [
        (0, {"title", "xlabel", "x_limits"}), (1, {"ylabel", "y_limits"})]
    assert host.get_xlim() == (0.0, 1.0) and twin.get_xlim() == (0.0, 1.0)
    assert twin.get_ylim() == (2.0, 3.0) and host.get_ylim() is None


def test_figure_remembers_what_set_changed():
    session = RecordingSession()
    fig = Figure(session, 7, "f")
    fig._size = (800, 600)
    fig.set(tab_title="tab", suptitle="sup", share_x="Col", width=1000, style_name="paper")
    assert fig.title == "tab" and fig.get_suptitle() == "sup"
    assert fig._size == (1000, 600) and fig.style == "paper"
    fig.set_layout(sharey="row")   # sends the whole layout
    assert session.changes[-1]["values"] == {
        "constrained_layout": True, "share_x": "Col", "share_y": "Row"}
    fig.set(constrained_layout=False)
    fig.set_layout(sharey=False)
    assert session.changes[-1]["values"]["constrained_layout"] is False
    fig.set(style_name="")
    assert fig.style is None
    _refused(fig, session, re.escape("unknown style 'papr'"), style_name="papr")


@pytest.mark.parametrize("name", sorted(PROPERTIES["AnnotationState"]))
def test_annotation_setters_keep_what_set_changed(name):
    """Every named setter sends the whole annotation."""
    session = RecordingSession()
    ann = Axes(session, 7, 0).text(1.0, 2.0, "note")
    given, wanted = sample("AnnotationState", name)
    assert ann.set(**{name: given}) is ann   # like its setters
    (ann.set_visible if name != "visible" else ann.set_fontsize)(True)
    assert same(session.changes[-1]["values"][name], wanted)


@pytest.mark.parametrize("setter", [
    lambda a: a.set_bbox(True), lambda a: a.set_rotation(10), lambda a: a.set_text("t")])
def test_annotation_halo_stays_off(setter):
    ann = Axes(RecordingSession(), 7, 0).text(1.0, 2.0, "note", halo=(1, 0, 0, 1))
    ann.set(halo=False)
    setter(ann)
    v = ann._axes._session.changes[-1]["values"]
    assert v["halo"] is False and v["halo_color"]["r"] == 1.0


def test_annotation_box_defaults_and_removal():
    session = RecordingSession()
    ann = Axes(session, 7, 0).text(1.0, 2.0, "note")
    ann.set(box={"fill": "white"}, arrow_to=(3, 4))
    ann.set_text("t")
    v = session.changes[-1]["values"]
    assert v["box"] == {"pad": 4.0, "fill": {"r": 1, "g": 1, "b": 1, "a": 1}, "edge_width": 1.0}
    ann.set(box=None, arrow_to=None)
    ann.set_text("u")
    v = session.changes[-1]["values"]
    assert v["box"] is None and v["arrow_to"] is None


def test_annotation_removed():
    ax = Axes(RecordingSession(), 7, 0)
    ann = ax.text(1.0, 2.0, "note")
    ax.clear_annotations()
    with pytest.raises(RuntimeError, match="removed"):
        ann.set(text="x")

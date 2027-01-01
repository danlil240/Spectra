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
    if table == "SeriesState":   # with values on both sides of the sample limits
        line = fig.subplot().line(X, [3.0, 0.0, 2.0])
        return line.set, lambda d: d["series"][0]["series"]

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


def _lines(fig):
    fig.subplot(2, 2, 1).line(X, Y, label="a")
    fig.subplot(2, 2, 2).line([10.0, 20.0, 30.0], [30.0, 10.0, 20.0], label="b")
    dates = fig.subplot(2, 2, 3)
    dates.line([1.8e9, 1.8e9 + 3600.0, 1.8e9 + 7200.0], Y)
    dates.set(x_datetime=True)


def _bars(fig):
    ax = fig.subplot()
    ax.bar(X, Y, label="a")
    ax.bar(X, X, label="b")
    ax.set(title="t", xlabel="x", ylabel="y")


def _surface(fig):
    ax = fig.subplot3d()
    z = [0.0, 1.0, 2.0, 1.0, 3.0, 2.0, 2.0, 2.0, 0.0]
    ax.surf([0.0, 1.0, 5.0], [0.0, 1.0, 2.0], z).set(colormap="viridis")
    ax.set(title="t", xlabel="x")


# What is in the figure besides what _node() makes.
SCENES = {
    "FigureState": _lines,
    "AxesState": _bars,
    "Axes3DState": _surface,
    "AnnotationState": lambda f: f.subplot().set(x_limits=(0, 4), y_limits=(0, 4)),
}
# What has to be set for a property to matter.
NEEDS = {
    **dict.fromkeys(["margin_top", "margin_bottom", "margin_left", "margin_right",
                     "subplot_hgap", "subplot_vgap"], {"constrained_layout": False}),
    **dict.fromkeys(["halo_color", "halo_width"], {"halo": True}),
    **dict.fromkeys(["colormap_reversed", "colormap_range"], {"colormap": "viridis"}),
    **dict.fromkeys(["colormap_alpha_min", "colormap_alpha_max"],
                    {"colormap": "viridis", "colormap_alpha": True}),
    "camera_ortho_size": {"camera_projection": "Orthographic"},
    "live_window_edge": {"live_window": 1.0},
    "marker_size": {"marker_style": "Circle"},
    "show_in_legend": {"label": "a"},
}
NEEDS_HERE = {("AxesState", "keep_y_fitted"): {"x_limits": (1.5, 2.5)},
              ("AxesState", "fitted_y_reversed"): {"keep_y_fitted": True},
              ("Axes3DState", "colorbar_label"): {"colorbar_visible": True},
              ("AnnotationState", "clip"): {"x": 4.0},   # at the right edge of the plot
              ("SurfaceState", "edge_color"): {"show_edges": True}}
# Properties that do not show in these pictures.
NOT_SHOWN = {
    "FigureState": {
        "width", "height",       # the surface's
        "tab_title", "spectrum", "style_name",   # notes about the figure
        "palette",               # the sample is no palette's name
        "min_subplot_height",    # of plots that scroll
        "constrained_layout",    # the texts fit in the margins
        "legend_position",       # the sample is where Best puts it
    },
    "AxesState": {
        "autoscale_mode",        # Fit pads like Padded
        "x_time_origin", "readout_x_name", "readout_y_name", "readout_slope",   # for readouts
        "colorbar_visible", "colorbar_label",             # no series with a colormap
        "default_line_width", "default_marker_size",      # for series added later
    },
    "Axes3DState": {
        "camera_near_clip", "camera_far_clip",            # all is between them
        "default_line_width", "default_marker_size",      # for series added later
    },
    "AnnotationState": {"halo"},           # nothing behind the text
    "SeriesState": {"reference_line", "data_binding", "computed_from"},    # notes about the series
    "LineState": {"dense_mode"},           # three samples
    "ScatterState": {"colormap", "colormap_reversed", "colormap_range"},      # no colour values
    "Scatter3DState": {"colormap", "colormap_reversed", "colormap_range",
                       "blend_mode"},      # nothing draws it
    "Line3DState": {"blend_mode"},
    "SurfaceState": {
        "blend_mode", "double_sided",      # nothing draws them
        "specular",                        # no highlight from here
        "contour_levels",                  # as many round levels as before
    },
}


@pytest.mark.parametrize("table", ["FigureState", "AxesState", "Axes3DState", "AnnotationState",
                                   "SeriesState", *SERIES])
def test_every_property_shows(table):
    without_effect = []
    for name in PROPERTIES[table]:
        if name in NOT_SHOWN.get(table, ()):
            continue
        with EmbedSurface(400, 300) as surface:
            fig = surface.figure()
            SCENES.get(table, lambda f: None)(fig)
            set_, _read = _node(fig, table)
            set_(**NEEDS_HERE.get((table, name), NEEDS.get(name, {})))
            before = surface.render()
            set_(**{name: sample(table, name)[0]})
            if surface.render() == before:
                without_effect.append(name)
    assert not without_effect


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

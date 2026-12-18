"""Python IPC round trip against a real spectra-backend.

Data and properties sent from Python must arrive in the backend's figure model
unchanged: the test sends them over the socket, asks the backend for its state
snapshot (REQ_GET_SNAPSHOT) and checks the decoded values, not just that a
capture happened.

Needs a built backend: set SPECTRA_BACKEND_PATH (CI does) or build it at
build/spectra-backend.  No window is opened (no figure is shown), so no
display or GPU is needed.  Skipped on Windows (UNIX socket path) and when no
backend binary is found.

Run: python -m pytest python/tests/test_ipc_roundtrip.py -v
"""

import math
import os
import subprocess
import sys
import tempfile
import time

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from spectra import _protocol as P  # noqa: E402
from spectra._session import Session  # noqa: E402

_REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def _backend_binary():
    env = os.environ.get("SPECTRA_BACKEND_PATH")
    if env and os.path.isfile(env):
        return env
    local = os.path.join(_REPO, "build", "spectra-backend")
    return local if os.path.isfile(local) else None


pytestmark = [
    pytest.mark.skipif(sys.platform == "win32", reason="UNIX socket backend"),
    pytest.mark.skipif(_backend_binary() is None, reason="spectra-backend not built"),
]


@pytest.fixture
def session():
    # Short private socket path (sun_path limit), own backend process.
    sock_dir = tempfile.mkdtemp(prefix="spx")
    sock = os.path.join(sock_dir, "b.sock")
    log = open(os.path.join(sock_dir, "backend.log"), "wb")
    proc = subprocess.Popen([_backend_binary(), "--socket", sock], stdout=log, stderr=log)
    try:
        deadline = time.monotonic() + 10.0
        while not os.path.exists(sock):
            if proc.poll() is not None or time.monotonic() > deadline:
                pytest.fail(f"backend did not start (exit={proc.poll()})")
            time.sleep(0.05)
        s = Session(socket=sock, auto_launch=False)
        try:
            yield s
        finally:
            s.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
        log.close()


def _snapshot(session):
    """The backend's figure model, decoded into plain dicts."""
    from spectra._fb_generated.spectra.ipc.fb.StateSnapshotPayload import (
        StateSnapshotPayload,
    )

    resp = session._request(P.REQ_GET_SNAPSHOT, b"")
    assert resp["header"]["type"] == P.RESP_SNAPSHOT
    payload = resp["payload"]
    assert payload[0] == P.PAYLOAD_FORMAT_FLATBUFFERS
    snap = StateSnapshotPayload.GetRootAs(bytearray(payload[1:]), 0)

    def s(raw):
        return raw.decode("utf-8") if raw else ""

    figures = {}
    for i in range(snap.FiguresLength()):
        f = snap.Figures(i)
        axes = []
        for a in range(f.AxesLength()):
            ax = f.Axes(a)
            axes.append(
                {
                    "xlim": (ax.XMin(), ax.XMax()),
                    "ylim": (ax.YMin(), ax.YMax()),
                    "grid": ax.GridVisible(),
                    "xlabel": s(ax.XLabel()),
                    "ylabel": s(ax.YLabel()),
                    "title": s(ax.Title()),
                    "scale": (ax.XScale(), ax.YScale()),
                    "datetime": (ax.XDatetime(), ax.YDatetime()),
                    "colorbar": ax.ColorbarVisible(),
                    "twin_of": ax.TwinOf(),
                    "xticks": (ax.XticksSet(),
                               [ax.XtickPositions(j) for j in range(ax.XtickPositionsLength())],
                               [s(ax.XtickLabels(j)) for j in range(ax.XtickLabelsLength())]),
                    "annotation_styles": [
                        [ax.Annotations(n).Style(j)
                         for j in range(ax.Annotations(n).StyleLength())]
                        for n in range(ax.AnnotationsLength())
                    ],
                    "annotations": [
                        (a.X(), a.Y(), s(a.Text()), a.HasColor(),
                         (a.ColorR(), a.ColorG(), a.ColorB(), a.ColorA()), a.FontSize(),
                         a.Halign(), a.Valign(), a.HasArrow(), (a.ArrowX(), a.ArrowY()),
                         a.Visible())
                        for a in (ax.Annotations(n) for n in range(ax.AnnotationsLength()))
                    ],
                }
            )
        series = []
        for k in range(f.SeriesLength()):
            se = f.Series(k)
            series.append(
                {
                    "name": s(se.Name()),
                    "type": s(se.SeriesType()),
                    "axes": se.AxesIndex(),
                    "points": se.PointCount(),
                    # Logical values (the model may store data relative to an origin).
                    "data": [se.Data(j) for j in range(se.DataLength())],
                    "origin": (se.XOrigin(), se.YOrigin()),
                    "color": (se.ColorR(), se.ColorG(), se.ColorB(), se.ColorA()),
                    "line_width": se.LineWidth(),
                    "visible": se.Visible(),
                    "categories": [s(se.Categories(j)) for j in range(se.CategoriesLength())],
                    "line_style": se.LineStyle(),
                    "marker_style": se.MarkerStyle(),
                    "draw_style": (se.DrawStyle(), se.DenseMode()),
                    "colormap": se.Colormap(),
                    "color_values": [se.ColorValues(j) for j in range(se.ColorValuesLength())],
                }
            )
        figures[f.FigureId()] = {
            "title": s(f.Title()),
            "grid": (f.GridRows(), f.GridCols()),
            "axes": axes,
            "series": series,
            "live_fps": f.LiveFps(),
        }
    return figures


def _xy(series):
    """Interleaved [x0, y0, x1, y1, ...] -> absolute (x, y) pairs."""
    d = series["data"]
    ox, oy = series["origin"]
    return [(d[i] + ox, d[i + 1] + oy) for i in range(0, len(d) - 1, 2)]


def _close(a, b, tol=1e-5):
    return all(math.isclose(p, q, rel_tol=tol, abs_tol=tol) for p, q in zip(a, b))


def test_series_data_round_trips(session):
    fig = session.figure(title="IPC round trip")
    ax = fig.subplot(1, 1, 1)
    x = [0.0, 0.5, 1.0, 1.5, 2.0]
    y = [3.25, -1.0, 0.0, 1e-3, 42.0]
    line = ax.line(x, y, label="signal")
    pts = ax.scatter([10.0, 20.0], [-5.5, 7.75], label="events")

    snap = _snapshot(session)
    assert fig.id in snap
    f = snap[fig.id]
    assert f["title"] == "IPC round trip"
    assert [s["name"] for s in f["series"]] == ["signal", "events"]
    sig, ev = f["series"]
    assert sig["type"] == "line" and ev["type"] == "scatter"
    assert sig["points"] == len(x)
    pairs = _xy(sig)
    assert len(pairs) == len(x)
    for (px, py), ex, ey in zip(pairs, x, y):
        assert _close((px, py), (ex, ey)), (px, py, ex, ey)
    assert _close([c for p in _xy(ev) for c in p], [10.0, -5.5, 20.0, 7.75])

    # Replacing and appending data reaches the model too.
    line.set_data([1.0, 2.0], [9.0, 8.0])
    pts.append([30.0], [1.25])
    sig, ev = _snapshot(session)[fig.id]["series"]
    assert _close([c for p in _xy(sig) for c in p], [1.0, 9.0, 2.0, 8.0])
    assert ev["points"] == 3
    assert _close(_xy(ev)[-1], (30.0, 1.25))


def test_large_epoch_values_keep_precision(session):
    """Epoch-second timestamps survive the trip without float32 rounding."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t0 = 1_700_000_000.0
    x = [t0, t0 + 0.25, t0 + 0.5]
    ax.line(x, [1.0, 2.0, 3.0], label="epoch")
    (sig,) = _snapshot(session)[fig.id]["series"]
    xs = [p[0] for p in _xy(sig)]
    # Differences of a quarter second must be preserved (float32 alone has
    # 128 s resolution at this magnitude).
    assert math.isclose(xs[1] - xs[0], 0.25, abs_tol=1e-3), xs
    assert math.isclose(xs[0], t0, rel_tol=0.0, abs_tol=1e-3), xs
    assert _close([p[1] for p in _xy(sig)], [1.0, 2.0, 3.0])


def test_streamed_epoch_values_keep_precision(session):
    """append() into an empty series picks an origin from the first point."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    live = ax.line([], [], label="live")
    t0 = 1_700_000_000.0
    live.append([t0, t0 + 0.1], [5.0, 6.0])
    live.append([t0 + 0.2], [7.0])
    (sig,) = _snapshot(session)[fig.id]["series"]
    assert sig["points"] == 3
    xs = [p[0] for p in _xy(sig)]
    assert all(math.isclose(a, b, rel_tol=0.0, abs_tol=1e-3) for a, b in zip(xs, [t0, t0 + 0.1, t0 + 0.2])), xs
    assert _close([p[1] for p in _xy(sig)], [5.0, 6.0, 7.0])

    # Replacing with small values drops the origin again.
    live.set_data([0.0, 1.0], [2.0, 3.0])
    (sig,) = _snapshot(session)[fig.id]["series"]
    assert sig["origin"] == (0.0, 0.0)
    assert _close([c for p in _xy(sig) for c in p], [0.0, 2.0, 1.0, 3.0])


def test_numpy_epoch_values_keep_precision(session):
    np = pytest.importorskip("numpy")
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t = 1_700_000_000.0 + np.arange(4, dtype=np.float64) * 0.05
    ax.line(t, np.array([1.0, 2.0, 3.0, 4.0]), label="np")
    (sig,) = _snapshot(session)[fig.id]["series"]
    xs = [p[0] for p in _xy(sig)]
    assert all(math.isclose(a, b, rel_tol=0.0, abs_tol=1e-3) for a, b in zip(xs, t.tolist())), xs


def test_axes_and_series_properties_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    line = ax.line([0.0, 1.0], [0.0, 1.0], label="before")
    ax.set_xlim(-2.0, 8.5)
    ax.set_ylim(-1.0, 3.0)
    ax.set_xlabel("time (s)")
    ax.set_ylabel("volts")
    ax.set_title("Battery")
    ax.grid(True)
    line.set_label("after")
    line.set_color(0.25, 0.5, 0.75, 1.0)
    line.set_line_width(3.5)
    line.set_visible(False)

    f = _snapshot(session)[fig.id]
    a = f["axes"][0]
    assert _close(a["xlim"], (-2.0, 8.5))
    assert _close(a["ylim"], (-1.0, 3.0))
    assert (a["xlabel"], a["ylabel"], a["title"]) == ("time (s)", "volts", "Battery")
    assert a["grid"] is True
    (s,) = f["series"]
    assert s["name"] == "after"
    assert _close(s["color"], (0.25, 0.5, 0.75, 1.0))
    assert math.isclose(s["line_width"], 3.5)
    assert s["visible"] is False


def test_set_properties_matches_the_old_requests(session):
    """A 1.2 backend gets REQ_SET_PROPERTIES; an older one REQ_UPDATE_PROPERTY.
    Both leave the backend's figure the same."""
    sent = []
    request = session._request

    def spy(msg_type, payload=b""):
        sent.append(msg_type)
        return request(msg_type, payload)

    def make():
        fig = session.figure()
        ax = fig.subplot(1, 1, 1)
        a = ax.line([0.0, 1.0], [0.0, 1.0], label="a")
        b = ax.line([0.0, 1.0], [1.0, 2.0], label="b")
        c = ax.line([0.0, 1.0], [2.0, 3.0], label="c")
        box = session.figure().subplot3d(1, 1, 1)
        box._add_series_3d("line3d", [0.0, 1.0], [0.0, 1.0], [0.0, 1.0])
        del sent[:]
        ax.set_xlabel("x")
        ax.set_ylabel("y")
        ax.set_title("t")
        ax.grid(False)
        a.set_label("first")
        a.set_color(0.25, 0.5, 0.75, 1.0)
        b.set_color_letter("r")
        c.set_palette_index(3)
        b.set_visible(False)
        c.set_opacity(0.5)
        ax.set_xlim(-2.0, 8.5)
        x_only = _snapshot(session)[fig.id]["axes"]   # the y range as set_xlim left it
        ax.set_ylim(-1.0, 3.0)
        a.set_line_width(3.5)
        box.set_xlim(-4.0, 4.0)
        box.set_ylim(-3.0, 3.0)
        kinds = set(sent) - {P.REQ_GET_SNAPSHOT}
        state = _snapshot(session)[fig.id]
        return kinds, x_only, state["axes"], state["series"], _snapshot(session)[box._figure_id]["axes"]

    session._request = spy
    try:
        assert session._backend_protocol >= (1, 2)
        kinds, *new = make()
        assert kinds == {P.REQ_SET_PROPERTIES}
        session._backend_protocol = (1, 1)
        kinds, *old = make()
        assert kinds == {P.REQ_UPDATE_PROPERTY}
    finally:
        session._request = request
        session._backend_protocol = (P.PROTOCOL_MAJOR, P.PROTOCOL_MINOR)
    assert new == old
    x_only, axes, series, box = new
    assert [s["name"] for s in series] == ["first", "b", "c"]
    assert series[1]["visible"] is False
    assert _close(x_only[0]["xlim"], (-2.0, 8.5))
    assert _close(axes[0]["xlim"], (-2.0, 8.5)) and _close(axes[0]["ylim"], (-1.0, 3.0))
    assert math.isclose(series[0]["line_width"], 3.5)
    assert _close(box[0]["xlim"], (-4.0, 4.0)) and _close(box[0]["ylim"], (-3.0, 3.0))


def test_set_line_width_without_a_width_sends_nothing(session):
    """Only line series have a width: on a scatter the setter sends nothing
    (the backend's old request ignored it)."""
    ax = session.figure().subplot(1, 1, 1)
    dots = ax.scatter([0.0, 1.0], [0.0, 1.0])
    sent = []
    request = session._request
    session._request = lambda t, p=b"": (sent.append(t), request(t, p))[1]
    try:
        dots.set_line_width(4.0)
    finally:
        session._request = request
    assert sent == []


def test_every_setter_by_id_matches_the_old_requests(session):
    """Every setter that sets a document property sends REQ_SET_PROPERTIES to a
    1.2 backend and its old request to an older one; both leave the backend's
    figures the same.  Properties the snapshot does not report are covered by
    the message kinds only."""
    sent = []
    request = session._request

    def spy(msg_type, payload=b""):
        sent.append(msg_type)
        return request(msg_type, payload)

    def make():
        fig = session.figure()
        ax = fig.subplot(1, 2, 1)
        line = ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 0.5], label="line")
        dots = ax.scatter([0.0, 1.0], [1.0, 2.0], label="dots")
        bars = ax.bar(["a", "b"], [1.0, 2.0])
        other = fig.subplot(1, 2, 2)
        heat = other.heatmap([[1.0, 2.0], [3.0, 4.0]], col_names=["c1", "c2"], row_names=["r1", "r2"])
        box_fig = session.figure()
        box = box_fig.subplot3d(1, 1, 1)
        l3 = box._add_series_3d("line3d", [0.0, 1.0], [0.0, 1.0], [0.0, 1.0])
        s3 = box._add_series_3d("scatter3d", [0.0, 1.0], [1.0, 0.0], [0.5, 0.5])
        surf = box._add_series_3d("surface", [0.0, 1.0, 0.0, 1.0], [0.0, 0.0, 1.0, 1.0],
                                  [0.0, 1.0, 1.0, 2.0])
        del sent[:]

        fig.title = "tab"
        box_fig.title = "box"   # else its default name differs between the two runs
        fig.suptitle("sup")
        fig.set_layout(constrained=False, sharex="col")
        ax.set_xscale("log")
        ax.set_yscale("sqrt")
        ax.set_bar_mode("stacked")
        ax.set_xaxis_datetime(True)
        ax.set_yaxis_datetime(False)
        ax.set_xticks([0.0, 2.5, 5.0], ["lo", "mid", ""])
        ax.set_yticks([])
        other.set_yticks([1.0])
        other.set_yticks(None)
        ax.colorbar(True, label="cb")
        ax.legend(True)
        line.set_marker_size(7.5)
        line.set_line_style("--")
        line.set_marker_style("o")
        line.set_draw_style("steps-mid")
        line.set_dense_mode("exact")
        dots.set_marker_size(3.0)
        dots.set_colormap("RdBu_r")
        dots.set_colormap_range(0.0, 2.0)
        dots.set_colormap(["red", (0.0, 0.0, 1.0)])
        bars.set_line_style(":")
        heat.set_colormap("grey")
        box.set_zlim(-1.0, 1.0)
        box.set_light_mode("headlight")
        box.set_light_angles(30.0, 45.0)
        box.set_fog(0.4)
        box.colorbar(True)
        l3.set_depth_shade(True)
        s3.set_depth_shade(False)
        s3.set_marker_size(2.0)
        surf.set_show_edges(True, (1.0, 0.0, 0.0))
        surf.set_contour_projection(True, 12)
        surf.set_colormap("plasma")
        surf.set_colormap_range(-1.0, 1.0)
        surf.set_colormap_range()
        with other.batch() as b:
            b.set_xlim(-1.0, 3.0)
            b.set_ylim(0.0, 2.0)
            b.set_xlabel("bx")
            b.set_ylabel("by")
            b.set_title("bt")
            b.grid(True)
            b.legend(False)
        # Not properties: a style sheet, annotations, samples beside the
        # document, a knob.
        box_fig.apply_style("paper")
        note = ax.text(1.0, 2.0, "note", color=(0.1, 0.2, 0.3, 1.0), ha="center")
        note.set_arrow(1.5, 0.5)
        note.set_bbox({"pad": 6.0, "edgecolor": (1.0, 0.0, 0.0, 1.0)})
        note.set_halo((0.0, 0.0, 0.0, 0.5), width=3.0)
        note.set_rotation(30.0)
        note.set_text("edited")
        plain = ax.text(0.5, 0.5, "plain", fontsize=14.0)
        plain.set_halo(True)   # no colour: the one set before stays
        plain.set_visible(False)
        gone = other.text(0.0, 0.0, "gone")
        other.clear_annotations()
        other.text(0.2, 0.3, "after clear")
        del gone
        dots.set_color_values([0.5, 1.5])
        line.set_data([1.7e9, 1.7e9 + 1.0, 1.7e9 + 2.0], [0.0, 1.0, 0.5])   # sends an origin
        session._add_knob(fig.id, "gain", 0.5, 0.0, 1.0)
        kinds = set(sent) - {P.REQ_GET_SNAPSHOT}
        snap = _snapshot(session)
        return kinds, snap[fig.id], snap[box_fig.id]

    session._request = spy
    try:
        assert session._backend_protocol >= (1, 2)
        kinds, *new = make()
        assert kinds == {
            P.REQ_SET_PROPERTIES, P.REQ_APPLY_STYLE, P.REQ_ADD_ANNOTATION,
            P.REQ_CLEAR_ANNOTATIONS, P.REQ_SET_COLOR_VALUES, P.REQ_SET_DATA,
            P.REQ_SET_DATA_ORIGIN, P.REQ_ADD_KNOB,
        }
        session._backend_protocol = (1, 1)
        kinds, *old = make()
        assert kinds == {P.REQ_UPDATE_PROPERTY, P.REQ_UPDATE_BATCH, P.REQ_SET_DATA}
    finally:
        session._request = request
        session._backend_protocol = (P.PROTOCOL_MAJOR, P.PROTOCOL_MINOR)

    def without_ids(figure):
        return {k: v for k, v in figure.items() if k not in ("id", "figure_id")}

    assert [without_ids(f) for f in new] == [without_ids(f) for f in old]
    flat, box = new
    a = flat["axes"]
    assert (a[1]["xlabel"], a[1]["ylabel"], a[1]["title"]) == ("bx", "by", "bt")
    assert _close(a[1]["xlim"], (-1.0, 3.0)) and _close(a[1]["ylim"], (0.0, 2.0))
    assert a[0]["xticks"][1] == [0.0, 2.5, 5.0]
    notes = a[0]["annotations"]
    assert [n[2] for n in notes] == ["edited", "plain"]
    assert notes[0][3] and notes[0][8] and notes[0][6] == 1   # colour, arrow, centred
    assert not notes[1][10]                                      # hidden
    assert [n[2] for n in a[1]["annotations"]] == ["after clear"]
    assert flat["series"][0]["origin"][0] > 1.0e9


def test_property_changes_in_one_request_stop_at_the_first_refused(session):
    """Several changes in one REQ_SET_PROPERTIES: the ones before a refused
    change are applied, the error names it."""
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0], [1.0, 2.0])
    with pytest.raises(BackendError) as err:
        session._set_properties_batch([
            (fig.id, P.NODE_AXES, 0, "AxesState", {"title": "applied"}),
            (fig.id, P.NODE_AXES, 4, "AxesState", {"title": "no such axes"}),
            (fig.id, P.NODE_AXES, 0, "AxesState", {"title": "not applied"}),
        ])
    assert err.value.code == 400
    assert "Change 1 of 3" in str(err.value)
    assert _snapshot(session)[fig.id]["axes"][0]["title"] == "applied"


def test_set_properties_sends_structs_tables_and_vectors(session):
    """The encoder writes every kind of field the schema has."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0], [1.0, 2.0])
    assert session._set_properties(fig.id, P.NODE_AXES, 0, "AxesState", {
        "x_limits": (-1.0, 5.0),                                   # struct
        "xticks": {"positions": [0.0, 2.5, 5.0],                  # table of vectors
                   "labels": ["lo", "mid", "hi"]},
        "tick_color": {"r": 0.5, "g": 0.25, "b": 0.0, "a": 1.0},  # inline struct
        "tick_direction": "In",                                   # enum by name
    })
    a = _snapshot(session)[fig.id]["axes"][0]
    assert _close(a["xlim"], (-1.0, 5.0))
    assert a["xticks"] == (True, [0.0, 2.5, 5.0], ["lo", "mid", "hi"])


def test_set_properties_refusals_say_why(session):
    from spectra import BackendError
    from spectra import _codec as codec
    from spectra import _doc_encode

    fig = session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [1.0, 2.0])
    props, state = _doc_encode.state_and_ids("SeriesState", {"label": "x"})
    with pytest.raises(BackendError) as err:
        session._request(P.REQ_SET_PROPERTIES, codec.encode_req_set_properties(
            fig.id, P.NODE_SERIES, 7, props, state))
    assert err.value.code == 400
    assert "no series 7" in str(err.value)
    with pytest.raises(BackendError) as err:
        session._request(P.REQ_SET_PROPERTIES, codec.encode_req_set_properties(
            fig.id, P.NODE_SERIES, 0, [999], state))
    assert "property ID" in str(err.value)
    with pytest.raises(_doc_encode.DocStateError):
        _doc_encode.state_and_ids("SeriesState", {"no_such_field": 1})


def test_draw_style_and_annotation_style_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    line = ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 0.5])
    line.set_draw_style("steps-post")
    line.set_dense_mode("density")
    ax.text(1.0, 0.5, "boxed", bbox=True, rotation=30)
    ax.text(0.5, 0.5, "plain")

    f = _snapshot(session)[fig.id]
    assert f["series"][0]["draw_style"] == (3, 2)
    styles = f["axes"][0]["annotation_styles"]
    assert len(styles) == 2
    assert len(styles[0]) == 21 and styles[0][0] == 1.0  # has_bbox
    assert math.isclose(styles[0][20], 30.0)  # rotation
    assert styles[1] == []  # plain text carries no style


def test_subplots_and_series_removal(session):
    fig = session.figure()
    top = fig.subplot(2, 1, 1)
    bottom = fig.subplot(2, 1, 2)
    top.line([0.0, 1.0], [1.0, 2.0], label="top")
    bottom.line([0.0, 1.0], [5.0, 6.0], label="bottom-a")
    bottom.line([0.0, 1.0], [7.0, 8.0], label="bottom-b")

    f = _snapshot(session)[fig.id]
    assert f["grid"] == (2, 1)
    assert len(f["axes"]) == 2
    by_name = {s["name"]: s for s in f["series"]}
    assert by_name["top"]["axes"] == 0
    assert by_name["bottom-a"]["axes"] == 1
    assert by_name["bottom-b"]["axes"] == 1

    bottom.remove_series(0)
    names = [s["name"] for s in _snapshot(session)[fig.id]["series"]]
    assert names == ["top", "bottom-b"], "remove_series(i) addresses the axes' own series"
    with pytest.raises(IndexError):
        bottom.remove_series(5)
    top.remove_series(0)
    assert [s["name"] for s in _snapshot(session)[fig.id]["series"]] == ["bottom-b"]


# ─── Native statistical series, axis scales and export ───────────────────────


def test_native_stats_series_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.bar(["a", "b", "c"], [3.0, 7.0, 5.0], width=0.5, label="bars")
    ax.histogram([1.0, 2.0, 2.5, 9.0], bins=4, density=True, label="hist")
    ax.band([0.0, 1.0], [-1.0, -2.0], [1.0, 2.0], fill_opacity=0.5, label="band")
    ax.stem([0.0, 1.0, 2.0], [4.0, 5.0, 6.0], baseline=1.0, label="stem")

    bar, hist, band, stem = _snapshot(session)[fig.id]["series"]
    assert [x["type"] for x in (bar, hist, band, stem)] == ["bar", "histogram", "band", "stem"]
    assert bar["name"] == "bars"
    # [width, baseline, orientation, gradient, n, positions..., heights...]
    assert _close(bar["data"], [0.5, 0.0, 0.0, 0.0, 3.0, 0.0, 1.0, 2.0, 3.0, 7.0, 5.0])
    assert bar["categories"] == ["a", "b", "c"]
    assert _close(hist["data"], [4.0, 0.0, 1.0, 0.0, 4.0, 1.0, 2.0, 2.5, 9.0])
    assert _close(band["data"], [0.5, 1.0, 1.0, 0.0, 2.0, 0.0, 1.0, -1.0, -2.0, 1.0, 2.0])
    assert _close(stem["data"], [1.0, 1.5, 1.0, 0.0, 3.0, 0.0, 1.0, 2.0, 4.0, 5.0, 6.0])


def test_series_on_a_missing_axes_is_refused(session):
    from spectra import BackendError
    from spectra import _codec as codec

    fig = session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [1.0, 2.0])
    with pytest.raises(BackendError) as err:
        session._request(P.REQ_ADD_SERIES, codec.encode_req_add_series(
            figure_id=fig.id, axes_index=5, series_type="line"))
    assert err.value.code == 400
    assert "no axes 5" in str(err.value)
    assert len(_snapshot(session)[fig.id]["series"]) == 1


def test_append_to_stats_series_is_rejected(session):
    from spectra import BackendError

    fig = session.figure()
    s = fig.subplot(1, 1, 1).bar([1.0], [2.0])
    with pytest.raises(TypeError):
        s.append([2.0], [3.0])
    # A raw append from another client is refused by the backend too.
    from spectra import _codec as codec

    with pytest.raises(BackendError):
        session._request(P.REQ_APPEND_DATA, codec.encode_req_append_data(
            figure_id=fig.id, series_index=s.index, data=[1.0, 2.0]))
    assert len(_snapshot(session)[fig.id]["series"][0]["data"]) == 7  # payload untouched


def test_axis_scale_and_datetime_round_trip(session):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([1.0, 10.0], [1.0, 100.0])
    ax.set_yscale("log")
    ax.set_xscale("sqrt")
    ax.set_xaxis_datetime(True)
    a = _snapshot(session)[fig.id]["axes"][0]
    assert a["scale"] == (3, 1)
    assert a["datetime"] == (True, False)
    ax.set_xscale("linear")
    ax.set_xaxis_datetime(False)
    a = _snapshot(session)[fig.id]["axes"][0]
    assert a["scale"] == (0, 1)
    assert a["datetime"] == (False, False)
    with pytest.raises(ValueError):
        ax.set_yscale("symlog")
    ax3 = fig.subplot3d(1, 1, 1)
    with pytest.raises(ValueError):   # a 3D axes has no scale (the backend refused it too)
        ax3.set_xscale("log")


def test_savefig_writes_png_and_svg(session, tmp_path):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.bar([0.0, 1.0, 2.0], [3.0, 1.0, 2.0])
    ax.set_xlim(-1.0, 3.0)
    ax.set_ylim(0.0, 4.0)
    try:
        png = fig.savefig(str(tmp_path / "out.png"), width=400, height=300)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise
    with open(png, "rb") as f:
        head = f.read(24)
    assert head[:8] == b"\x89PNG\r\n\x1a\n"
    assert int.from_bytes(head[16:20], "big") == 400
    assert int.from_bytes(head[20:24], "big") == 300

    svg = fig.savefig(tmp_path / "out.svg")
    with open(svg, encoding="utf-8") as f:
        assert "<svg" in f.read()

    # Relative paths resolve against the client's working directory.
    cwd = os.getcwd()
    os.chdir(tmp_path)
    try:
        rel = fig.savefig("rel.png")
    finally:
        os.chdir(cwd)
    assert rel == str(tmp_path / "rel.png") and os.path.getsize(rel) > 0

    with pytest.raises(BackendError) as err:
        fig.savefig(tmp_path / "missing" / "x.png")
    assert err.value.code == 400
    assert sorted(p.name for p in tmp_path.iterdir()) == ["out.png", "out.svg", "rel.png"]


# spectra::LineStyle / spectra::MarkerStyle wire values (include/spectra/plot_style.hpp).
_LS_NONE, _LS_SOLID, _LS_DASHED, _LS_DOTTED, _LS_DASHDOT = 0, 1, 2, 3, 4
_MS_NONE, _MS_CIRCLE, _MS_SQUARE, _MS_TRIANGLE_UP = 0, 2, 6, 8
_UNSET = 255


def test_line_and_marker_style_round_trip(session):
    from spectra import BackendError
    from spectra import _codec as codec

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    plain = ax.line([0.0, 1.0], [1.0, 2.0])
    fmt = ax.line([0.0, 1.0], [2.0, 3.0])
    fmt.set_format("r--o")
    markers = ax.line([0.0, 1.0], [3.0, 4.0])
    markers.set_format("g^")
    kw = ax.scatter([0.0, 1.0], [4.0, 5.0])
    kw.set_marker_style("square")
    plain2 = ax.line([0.0, 1.0], [5.0, 6.0])
    plain2.set_line_style("dashdot")

    series = _snapshot(session)[fig.id]["series"]
    styles = [(se["line_style"], se["marker_style"]) for se in series]
    assert styles == [
        (_UNSET, _UNSET),                # untouched: the series type's defaults
        (_LS_DASHED, _MS_CIRCLE),        # "r--o"
        (_LS_NONE, _MS_TRIANGLE_UP),     # "g^": markers only
        (_UNSET, _MS_SQUARE),
        (_LS_DASHDOT, _UNSET),
    ]

    # The backend validates the tokens too.
    payload = codec.encode_req_update_property(
        figure_id=fig.id, series_index=plain.index, prop="line_style", str_val="wavy")
    with pytest.raises(BackendError):
        session._request(P.REQ_UPDATE_PROPERTY, payload)


def test_figure_renders_inline_png(session, tmp_path):
    from spectra import BackendError
    from spectra import _inline

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    ax.line([0.0, 1.0, 2.0], [0.0, 1.0, 0.5]).set_format("r--o")
    try:
        fig.savefig(tmp_path / "probe.png", width=64, height=48)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise
    png = fig._repr_png_()
    assert png is not None and png[:8] == b"\x89PNG\r\n\x1a\n"
    # Default-sized figures render at the inline size.
    assert int.from_bytes(png[16:20], "big") == _inline._settings.width
    assert int.from_bytes(png[20:24], "big") == _inline._settings.height


def test_large_numpy_series_round_trips_quickly(session):
    np = pytest.importorskip("numpy")

    n = 1_000_000
    x = np.linspace(0.0, 10.0, n)
    y = np.sin(x)
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t0 = time.perf_counter()
    ax.line(x, y)
    elapsed = time.perf_counter() - t0
    series = _snapshot(session)[fig.id]["series"]
    assert series[0]["points"] == n
    # 1M points used to take ~1.5 s in Python alone; vectorised it is ~0.1 s.
    assert elapsed < 5.0


def test_anim_stop_turns_live_redraw_off(session):
    from spectra._animation import BackendAnimator

    fig = session.figure()
    fig.subplot(1, 1, 1).line([0.0, 1.0], [0.0, 1.0])
    anim = BackendAnimator(session, fig.id, fps=30)
    anim.start()
    assert _snapshot(session)[fig.id]["live_fps"] == pytest.approx(30.0)
    # REQ_ANIM_STOP used to get no reply, so stop() hung until the IPC timeout.
    t0 = time.perf_counter()
    anim.stop()
    assert time.perf_counter() - t0 < 2.0
    assert _snapshot(session)[fig.id]["live_fps"] == 0.0


def test_topic_subscription_follows_data(session):
    from spectra import _codec as codec
    from spectra.topic import Publisher

    pub = Publisher("it/follow", socket=session._socket_path, auto_launch=False)
    try:
        fig = session.figure()
        ax = fig.subplot(1, 1, 1)
        payload = codec.encode_req_subscribe_topic("it/follow", fig.id, 0)
        session._request(P.REQ_SUBSCRIBE_TOPIC, payload)
        for i in range(50):
            pub.publish(i * 0.1, 10.0 + i)
        # Only the backend sees topic data, so it must fit the axes. The view
        # used to stay at the 0..1 default.
        deadline = time.monotonic() + 5.0
        while True:
            a = _snapshot(session)[fig.id]["axes"][0]
            if a["xlim"][1] > 4.0 or time.monotonic() > deadline:
                break
            time.sleep(0.05)
        assert a["xlim"][0] < 0.0 < 4.9 < a["xlim"][1]
        assert a["ylim"][0] < 10.0 and 59.0 < a["ylim"][1] < 70.0

        # Limits set by the client stop the axes following the topic.
        ax.set_ylim(-1.0, 1.0)
        pub.publish(5.0, 500.0)
        time.sleep(0.3)
        assert _snapshot(session)[fig.id]["axes"][0]["ylim"] == (-1.0, 1.0)
    finally:
        pub.close()


def test_scatter_color_values_round_trip_and_render(session, tmp_path):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    xs = [float(i) for i in range(20)]
    pts = ax.scatter(xs, xs)
    pts.set_marker_size(14.0)
    pts.set_color_values(xs)
    pts.set_colormap("viridis")
    ax.set_xlim(-1.0, 20.0)
    ax.set_ylim(-1.0, 20.0)

    se = _snapshot(session)[fig.id]["series"][0]
    assert se["color_values"] == xs
    assert se["colormap"] != _UNSET

    try:
        png = fig.savefig(str(tmp_path / "c.png"), width=400, height=400)
    except BackendError as e:
        if e.code == 503:
            pytest.skip(f"no Vulkan device in the backend: {e}")
        raise
    Image = pytest.importorskip("PIL.Image")
    img = Image.open(png).convert("RGB")
    # Viridis runs from purple (low values, bottom left) to yellow (top right).
    colors = img.getcolors(400 * 400)
    yellowish = sum(n for n, (r, g, b) in colors if r > 180 and g > 180 and b < 100)
    purplish = sum(n for n, (r, g, b) in colors if r > 50 and b > 70 and g < 40)
    assert yellowish > 20 and purplish > 20

    # A colorbar takes a strip on the right of the plot.
    ax.colorbar(True)
    assert _snapshot(session)[fig.id]["axes"][0]["colorbar"] is True
    bar = Image.open(fig.savefig(str(tmp_path / "cb.png"), width=400, height=400)).convert("RGB")
    # The low (purple) end of the bar sits right of the plot, where the plot
    # without a colorbar only has background.
    def purple_in_strip(im):
        strip = im.crop((305, 290, 330, 340)).getcolors(25 * 50)
        return sum(n for n, (r, g, b) in strip if r > 50 and b > 70 and g < 40)

    assert purple_in_strip(bar) > 50
    assert purple_in_strip(img) == 0

    pts.set_color_values(None)
    assert _snapshot(session)[fig.id]["series"][0]["color_values"] == []


def test_fixed_ticks_round_trip_and_validate(session):
    from spectra import BackendError

    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    t0 = 1.7e9
    ax.set_xticks([t0, t0 + 0.5, t0 + 1.0], ["start", "", "end"])
    assert _snapshot(session)[fig.id]["axes"][0]["xticks"] == (
        True, [t0, t0 + 0.5, t0 + 1.0], ["start", " ", "end"])
    ax.set_xticks([])
    assert _snapshot(session)[fig.id]["axes"][0]["xticks"] == (True, [], [])
    ax.set_xticks(None)
    assert _snapshot(session)[fig.id]["axes"][0]["xticks"] == (False, [], [])
    with pytest.raises(ValueError):
        ax.set_xticks([0, 1], ["only one"])
    from spectra import _codec as codec

    bad = codec.encode_req_update_property(
        figure_id=fig.id, axes_index=0, prop="ticks", f1=5.0, bool_val=True, data=[0.0])
    with pytest.raises(BackendError):
        session._request(P.REQ_UPDATE_PROPERTY, bad)


def test_twinx_round_trip(session):
    fig = session.figure()
    ax = fig.subplot(1, 2, 1)
    other = fig.subplot(1, 2, 2)
    tw = ax.twinx()
    assert tw.twin_host is ax and ax.twin is tw
    assert ax.twinx() is tw and tw.twinx() is tw
    assert tw.index not in (ax.index, other.index)
    ax.set_xlim(2.0, 4.0)
    tw.set_ylim(10.0, 20.0)
    tw.set_ylabel("right")
    tw.set_title("shared title")   # goes to the host
    axes = _snapshot(session)[fig.id]["axes"]
    assert axes[tw.index]["twin_of"] == ax.index
    assert axes[ax.index]["twin_of"] == -1
    assert axes[tw.index]["xlim"] == (2.0, 4.0)
    assert axes[tw.index]["ylim"] == (10.0, 20.0)
    assert axes[tw.index]["ylabel"] == "right"
    assert axes[ax.index]["title"] == "shared title"
    tw.set_xlim(5.0, 6.0)   # a twin's x axis is its host's
    axes = _snapshot(session)[fig.id]["axes"]
    assert axes[ax.index]["xlim"] == (5.0, 6.0)
    assert axes[tw.index]["xlim"] == (5.0, 6.0)


def test_grid_series_round_trip(session):
    """imshow / heatmap / contour / contourf reach the model as native payloads
    (layouts in src/ui/app/figure_snapshot.hpp)."""
    fig = session.figure()
    ax = fig.subplot(1, 1, 1)
    img = ax.imshow([[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]], cmap="magma", vmin=0.0)
    heat = ax.heatmap([[1, 2], [3, 4]], col_names=["a", "b"], row_names=["x", "y"],
                      decimals=1)
    xs, ys = [0.0, 1.0, 2.0], [10.0, 20.0]
    con = ax.contour([[0, 1, 2], [1, 2, 3]], xs, ys, levels=[0.5, 1.5])
    filled = ax.contourf([[0, 1], [2, 3]], levels=4)
    rgb = ax.imshow([[[255, 0, 0], [0, 255, 0]]])

    series = _snapshot(session)[fig.id]["series"]
    by_index = {s.index: series[s.index] for s in (img, heat, con, filled, rgb)}

    d = by_index[img.index]
    assert d["type"] == "image"
    assert d["data"][13:16] == [3.0, 2.0, 1.0]           # cols, rows, channels
    assert d["data"][16:] == [1.0, 2.0, 3.0, 4.0, 5.0, 6.0]
    assert d["colormap"] != 255                           # set (magma)

    h = by_index[heat.index]
    assert h["data"][3] == 1.0 and h["data"][4] == 1.0   # show_values, decimals
    assert h["data"][10:12] == [2.0, 2.0]                 # n col names, n row names
    assert h["categories"] == ["a", "b", "x", "y"]

    c = by_index[con.index]
    assert c["type"] == "contour"
    assert c["data"][3] == 1.0                            # node coordinates follow
    assert c["data"][8:11] == [2.0, 0.5, 1.5]             # explicit levels
    assert c["data"][11:13] == [3.0, 2.0]
    assert c["data"][13:18] == xs + ys

    f = by_index[filled.index]
    assert f["data"][2] == 1.0                            # node aligned
    assert f["data"][12:14] == [1.0, 4.0]                 # one value = a level count

    r = by_index[rgb.index]
    assert r["data"][13:16] == [2.0, 1.0, 4.0]
    assert r["data"][16:20] == [1.0, 0.0, 0.0, 1.0]


def test_grid_series_reject_bad_shapes(session):
    ax = session.figure().subplot(1, 1, 1)
    with pytest.raises(ValueError):
        ax.imshow([1.0, 2.0])
    with pytest.raises(ValueError):
        ax.heatmap([[1, 2]], col_names=["only one"])
    with pytest.raises(ValueError):
        ax.contour([[1, 2, 3]])
    with pytest.raises(ValueError):
        ax.contour([[1, 2], [3, 4]], x=[0, 1])

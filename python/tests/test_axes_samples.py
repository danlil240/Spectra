"""Statistical and grid series send one REQ_SET_PROPERTIES batch on their kind
table, then REQ_SET_SAMPLES with the data (no flat float payload).

The kind values are read back from the wire (doc_decode's RecordingSession);
the SeriesData buffers with the low-level helpers of tests.test_samples.  No
backend needed.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import flatbuffers  # noqa: E402
import flatbuffers.number_types as _nt  # noqa: E402
import pytest  # noqa: E402

from spectra import _codec_fb as fb  # noqa: E402
from spectra import _protocol as P  # noqa: E402
from spectra._axes import Axes  # noqa: E402
from spectra._samples import auto_levels  # noqa: E402
from tests.doc_decode import RecordingSession  # noqa: E402
from tests.test_samples import _scalar, _series as read_series, _vec  # noqa: E402
from tests.test_series_samples import _decode  # noqa: E402


class _Session(RecordingSession):
    """Records requests; answers REQ_ADD_SERIES with increasing indices."""

    def __init__(self):
        super().__init__()
        self.next_index = 0

    def reply(self, msg_type, payload):
        if msg_type == P.REQ_ADD_SERIES:
            from spectra._fb_generated.spectra.ipc.fb import RespSeriesAddedPayload as R

            b = flatbuffers.Builder(32)
            R.Start(b)
            R.AddRequestId(b, 1)
            R.AddSeriesIndex(b, self.next_index)
            b.Finish(R.End(b))
            self.next_index += 1
            return {"payload": fb.FB_PREFIX + bytes(b.Output()), "header": {}}
        return {"payload": b"", "header": {}}


def _kind_changes(session, table):
    return [c for c in session.changes if c["table"] == table]


def _samples(session):
    return [_decode(p)[2] for t, p in session.requests if t == P.REQ_SET_SAMPLES]


def test_bar_names_orientation_and_fill_style():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.bar(["a", "b", "c"], [1.0, 2.5, 0.0], width=0.5, bottom=1.0,
           fill_alpha=0.5, edge_width=2.0, edge_color=(1.0, 0.0, 0.0))
    (change,) = _kind_changes(sess, "BarState")
    assert change["node"] == P.NODE_SERIES_KIND and change["index"] == 0
    v = change["values"]
    assert v["bar_width"] == pytest.approx(0.5)
    assert v["baseline"] == pytest.approx(1.0)
    assert v["orientation"] == "Vertical"
    assert v["categories"] == ["a", "b", "c"]
    assert v["fill_alpha"] == pytest.approx(0.5)
    assert v["edge_width"] == pytest.approx(2.0)
    assert v["edge_color"] == {"r": 1.0, "g": 0.0, "b": 0.0, "a": 1.0}
    # The categories travel in the same property call: no separate message.
    assert [c["table"] for c in sess.changes] == ["BarState"]
    (buf,) = _samples(sess)
    xoff, yoff, t, m = read_series(buf)
    assert (t, xoff, yoff) == (10, 0.0, 0.0)      # BarData
    assert _vec(m, 0) == [0.0, 1.0, 2.0]          # positions: one per name
    assert _vec(m, 1) == [1.0, 2.5, 0.0]          # heights


def test_bar_corner_radius():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.bar([0, 1], [1, 2], corner_radius=6)
    ax.bar([0, 1], [1, 2])
    first, second = _kind_changes(sess, "BarState")
    assert first["values"]["corner_radius"] == pytest.approx(6.0)
    assert "corner_radius" not in second["values"]
    for bad in (-1, float("nan")):
        with pytest.raises(ValueError):
            ax.bar([0, 1], [1, 2], corner_radius=bad)


def test_bar_positions_horizontal_and_defaults():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.bar([0.0, 2.0], [3.0, 4.0], horizontal=True)
    v = _kind_changes(sess, "BarState")[0]["values"]
    assert set(v) == {"bar_width", "baseline", "orientation"}
    assert v["orientation"] == "Horizontal"
    assert v["bar_width"] == pytest.approx(0.8)   # the defaults are sent
    assert v["baseline"] == pytest.approx(0.0)
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert (t, _vec(m, 0), _vec(m, 1)) == (10, [0.0, 2.0], [3.0, 4.0])


def test_histogram_properties_and_samples():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.histogram([1.0, float("nan"), 3.0, 2.0], bins=7, cumulative=True, density=True)
    (change,) = _kind_changes(sess, "HistogramState")
    assert change["node"] == P.NODE_SERIES_KIND
    v = change["values"]
    assert v["bins"] == 7 and v["cumulative"] is True and v["density"] is True
    (buf,) = _samples(sess)
    xoff, yoff, t, m = read_series(buf)
    assert t == 9                                 # HistogramData
    assert _vec(m, 0) == [1.0, 3.0, 2.0]          # NaN dropped


def test_time_stamps_keep_their_seconds():
    t0 = 1734000000.0  # floats are 128 s apart here
    t = [t0 + 60 * i for i in range(10)]
    ones = [1.0] * 10
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.bar(t, ones)
    ax.bar(t, ones, horizontal=True)
    ax.band(t, ones, ones)
    ax.stem(t, ones)
    ax.histogram(t)
    for i, buf in enumerate(_samples(sess)):
        xoff, yoff, _t, m = read_series(buf)
        offset, other = (yoff, xoff) if i == 1 else (xoff, yoff)
        assert [offset + v for v in _vec(m, 0)] == t
        assert other == 0.0


def test_band_properties_and_samples():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.band([0.0, 1.0, 2.0], [0.0, -1.0, -2.0], [1.0, 2.0, 3.0],
            fill_opacity=0.3, edge_width=2.0, show_edges=False)
    v = _kind_changes(sess, "BandState")[0]["values"]
    assert v["fill_opacity"] == pytest.approx(0.3)
    assert v["edge_width"] == pytest.approx(2.0)
    assert v["show_edges"] is False
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 6                                 # BandData
    assert _vec(m, 0) == [0.0, 1.0, 2.0]
    assert _vec(m, 1) == [0.0, -1.0, -2.0]
    assert _vec(m, 2) == [1.0, 2.0, 3.0]


def test_stem_properties_and_samples():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.stem([0.0, 1.0], [5.0, 6.0], baseline=0.5, stem_width=2.0, show_heads=False)
    v = _kind_changes(sess, "StemState")[0]["values"]
    assert v["baseline"] == pytest.approx(0.5)
    assert v["stem_width"] == pytest.approx(2.0)
    assert v["show_heads"] is False
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 11                                # StemData
    assert _vec(m, 0) == [0.0, 1.0]
    assert _vec(m, 1) == [5.0, 6.0]


def test_contour_with_coords_and_explicit_levels():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.contour([[0.0, 1.0], [2.0, 3.0]], x=[10.0, 20.0], y=[100.0, 200.0],
               levels=[0.5, 1.5, 2.5], linewidth=2.0)
    v = _kind_changes(sess, "ContourState")[0]["values"]
    assert v["width"] == pytest.approx(2.0)
    assert v["level_count"] == 3
    assert v["levels"] == [0.5, 1.5, 2.5]
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 5                                 # ContourData
    assert _scalar(m, 0, _nt.Uint32Flags) == 2    # cols
    assert _scalar(m, 1, _nt.Uint32Flags) == 2    # rows
    assert _vec(m, 2) == [0.0, 1.0, 2.0, 3.0]     # z
    assert _vec(m, 3) == [10.0, 20.0]             # x_coords
    assert _vec(m, 4) == [100.0, 200.0]           # y_coords


def test_contour_coords_keep_their_seconds():
    t0 = 1734000000.0
    sess = _Session()
    ax = Axes(sess, 5, 0)
    x, y = [t0, t0 + 10.0], [t0 + 1.0, t0 + 3.0]
    s = ax.contour([[0.0, 1.0], [2.0, 3.0]], x=x, y=y)
    s.set_data([[4.0, 5.0], [6.0, 7.0]])
    for buf in _samples(sess):
        xoff, yoff, _t, m = read_series(buf)
        assert [xoff + v for v in _vec(m, 3)] == x
        assert [yoff + v for v in _vec(m, 4)] == y


def test_contour_without_coords_or_explicit_levels():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.contour([[0.0, 1.0], [2.0, 3.0]], levels=6)
    v = _kind_changes(sess, "ContourState")[0]["values"]
    assert v["level_count"] == 6
    assert "levels" not in v                      # only explicit levels are sent
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 5
    assert _vec(m, 3) is None and _vec(m, 4) is None


def test_imshow_rgba_sends_no_levels():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.imshow([[[255, 0, 0]], [[0, 255, 0]]])
    v = _kind_changes(sess, "ImageState")[0]["values"]
    assert v["interpolation"] == "Nearest"
    assert v["origin"] == "Upper"
    assert v["node_aligned"] is False
    assert v["show_values"] is False
    assert v["value_decimals"] == 2
    assert "extent" not in v
    assert "x_categories" not in v and "y_categories" not in v
    assert "levels" not in v                      # RGBA: no levels
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 4                                 # ImageData
    assert _scalar(m, 0, _nt.Uint32Flags) == 1    # cols
    assert _scalar(m, 1, _nt.Uint32Flags) == 2    # rows
    assert _scalar(m, 2, _nt.Uint8Flags) == 4     # channels
    assert _vec(m, 3) == [1.0, 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0]


def test_contourf_auto_levels_and_explicit_levels():
    z = [[0.0, 1.0, 2.0], [3.0, 4.0, 5.0]]
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.contourf(z, levels=5)
    v = _kind_changes(sess, "ImageState")[0]["values"]
    assert v["interpolation"] == "Bilinear"
    assert v["origin"] == "Lower"
    assert v["node_aligned"] is True
    assert "extent" not in v
    assert v["levels"] == pytest.approx(auto_levels(0.0, 5.0, 5, True))
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 4
    assert _scalar(m, 0, _nt.Uint32Flags) == 3    # cols
    assert _scalar(m, 1, _nt.Uint32Flags) == 2    # rows

    sess2 = _Session()
    ax2 = Axes(sess2, 5, 0)
    ax2.contourf(z, x=[0.0, 1.0, 2.0], y=[0.0, 1.0], levels=[0.5, 2.5])
    v2 = _kind_changes(sess2, "ImageState")[0]["values"]
    assert v2["levels"] == [0.5, 2.5]
    assert v2["extent"] == {"x0": 0.0, "x1": 2.0, "y0": 0.0, "y1": 1.0}


def test_heatmap_categories_and_values():
    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.heatmap([[1.0, 2.0], [3.0, 4.0]], col_names=["c1", "c2"],
               row_names=["r1", "r2"], decimals=3)
    v = _kind_changes(sess, "ImageState")[0]["values"]
    assert v["x_categories"] == ["c1", "c2"]
    assert v["y_categories"] == ["r1", "r2"]
    assert v["show_values"] is True
    assert v["value_decimals"] == 3
    assert "levels" not in v
    xoff, yoff, t, m = read_series(_samples(sess)[0])
    assert t == 4
    assert _scalar(m, 0, _nt.Uint32Flags) == 2    # cols
    assert _scalar(m, 1, _nt.Uint32Flags) == 2    # rows (channels == 1 is the
    assert _vec(m, 3) == [1.0, 2.0, 3.0, 4.0]     # default: field omitted)

    ax.heatmap([[1.0, 2.0], [3.0, 4.0]], decimals=99)
    v2 = _kind_changes(sess, "ImageState")[-1]["values"]
    assert v2["value_decimals"] == 9              # clamped to the schema range
    assert "x_categories" not in v2


def test_stats_series_need_2d_axes():
    sess = _Session()
    ax = Axes(sess, 5, 0, is_3d=True)
    with pytest.raises(ValueError):
        ax.bar([0.0], [1.0])
    assert sess.requests == []


@pytest.mark.parametrize("add", [
    lambda ax: ax.line(["a", "b"], [1, 2], label="ghost"),
    lambda ax: ax.imshow([[1, 2], [3, 4]], cmap="nope"),
    lambda ax: ax.imshow([[1, 2], [3, 4]], alpha="nope"),
    lambda ax: ax.heatmap([[1, 2], [3, 4]], cmap="nope"),
    lambda ax: ax.contour([[1, 2], [3, 4]], cmap="nope"),
    lambda ax: ax.contourf([[1, 2], [3, 4]], vmin="nope"),
    lambda ax: ax.scatter([1, 2], [1, object()]),
])
def test_a_call_that_fails_leaves_no_series(add):
    sess = _Session()
    ax = Axes(sess, 5, 0)
    keep = ax.line([0, 1], [0, 1])
    with pytest.raises((ValueError, TypeError)):
        add(ax)
    assert ax.series == [keep]
    kinds = [t for t, _ in sess.requests]
    assert kinds.count(P.REQ_ADD_SERIES) == 1 + kinds.count(P.REQ_REMOVE_SERIES)


def test_a_label_of_none_is_no_label():
    from spectra._fb_generated.spectra.ipc.fb.ReqAddSeriesPayload import ReqAddSeriesPayload

    sess = _Session()
    ax = Axes(sess, 5, 0)
    ax.line([0, 1], [0, 1], label=None)
    ax.bar([0, 1], [0, 1], label=None)
    ax._add_mesh(b"", None)
    ax.line([0, 1], [0, 1], label=7)
    sent = [ReqAddSeriesPayload.GetRootAs(bytearray(p[1:]), 0).Label().decode()
            for t, p in sess.requests if t == P.REQ_ADD_SERIES]
    assert sent == ["", "", "", "7"]
    ax.series[0].set_label("a")
    ax.series[0].set_label(None)
    assert ax.series[0].label == ""

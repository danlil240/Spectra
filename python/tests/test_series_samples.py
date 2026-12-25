"""Series data paths send REQ_SET_SAMPLES buffers (the set-data messages are gone).

The sent ReqSetSamplesPayload is read back with the generated reader and the
SeriesData inside with the low-level helpers of tests.test_samples.  No
backend needed: the session is replaced by a fake that records requests.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import flatbuffers  # noqa: E402
import numpy as np  # noqa: E402
import pytest  # noqa: E402

from spectra import _protocol as P  # noqa: E402
from spectra._series import Series  # noqa: E402
from spectra._fb_generated.spectra.ipc.fb.ReqSetSamplesPayload import (  # noqa: E402
    ReqSetSamplesPayload,
)
from spectra._codec import decode_req_append_data  # noqa: E402
from tests.test_samples import _series as read_series, _vec, _vec64  # noqa: E402


class _FakeSession:
    """Records (msg_type, payload) of every request; empty replies."""

    def __init__(self):
        self.requests = []

    def _request(self, msg_type, payload=b""):
        self.requests.append((msg_type, payload))
        return {"payload": b""}


def _decode(payload):
    """(figure_id, series_index, samples bytes, chunk_index, chunk_count, total).

    Raw payloads carry the 1-byte FlatBuffers format prefix first; a
    doc_decode.RecordingSession stores decode_request's dict instead."""
    if isinstance(payload, dict):
        return (payload["figure_id"], payload["series_index"], payload["samples"],
                payload["chunk_index"], payload["chunk_count"], payload["total_size"])
    req = ReqSetSamplesPayload.GetRootAs(payload[1:])
    return (req.FigureId(), req.SeriesIndex(), bytes(req.SamplesAsNumpy()),
            req.ChunkIndex(), req.ChunkCount(), req.TotalSize())


def test_line_set_data_one_samples_message():
    sess = _FakeSession()
    s = Series(sess, 7, 2, "line")
    x = 1.7e9 + np.arange(100)          # epoch-like: needs a non-zero origin
    y = np.arange(100) * 0.5
    s.set_data(x, y)
    assert [t for t, _ in sess.requests] == [P.REQ_SET_SAMPLES]
    fig, idx, buf, ci, cc, ts = _decode(sess.requests[0][1])
    assert (fig, idx, ci, cc) == (7, 2, 0, 1)
    xoff, yoff, t, m = read_series(buf)
    assert t == 1                       # LineData
    assert xoff == pytest.approx(1.7e9 + 49.5, abs=1e-3)  # centre of the range
    assert yoff == 0.0
    xs, ys = _vec(m, 0), _vec(m, 1)
    assert len(xs) == 100 and len(ys) == 100
    assert xs[0] == pytest.approx(-49.5, abs=1e-3)
    assert xs[-1] == pytest.approx(49.5, abs=1e-3)
    assert ys[-1] == pytest.approx(49.5, abs=1e-3)
    # The origin travels in the buffer: no separate origin message.
    assert s._origin == pytest.approx((1.7e9 + 49.5, 0.0), abs=1e-3)


def test_epoch_milliseconds_are_exact():
    """24 hours after the first sample at 1 kHz: float32 offsets merged there."""
    t = np.concatenate(([1.7e9], 1.7e9 + 86400.0 + np.arange(200) * 1e-3))
    for series_type, x64_slot in (("line", 2), ("scatter", 3)):
        sess = _FakeSession()
        s = Series(sess, 7, 0, series_type)
        s.set_data(t, np.arange(201.0))
        xoff, _, _, m = read_series(_decode(sess.requests[0][1])[2])
        assert _vec(m, 0) is None                       # no float32 x
        assert (xoff + _vec64(m, x64_slot) == t).all()
        assert _vec(m, 1) == list(range(201))           # y fits float32
        assert _vec64(m, x64_slot + 1) is None

        sess.requests.clear()
        s = Series(sess, 7, 0, series_type)
        s.append(t, np.arange(201.0))
        assert [r[0] for r in sess.requests] == [P.REQ_SET_SAMPLES, P.REQ_APPEND_DATA]
        sent = decode_req_append_data(sess.requests[1][1])["data"]
        assert (s._origin[0] + np.asarray(sent[0::2]) == t).all()


def test_scatter_sends_cached_color_values():
    sess = _FakeSession()
    s = Series(sess, 7, 0, "scatter")
    s.set_color_values([1.0, 2.5, 4.0])
    assert [t for t, _ in sess.requests] == [P.REQ_SET_COLOR_VALUES]
    s.set_data([0.0, 1.0, 2.0], [3.0, 4.0, 5.0])
    assert [t for t, _ in sess.requests] == [P.REQ_SET_COLOR_VALUES,
                                             P.REQ_SET_SAMPLES]
    xoff, yoff, t, m = read_series(_decode(sess.requests[1][1])[2])
    assert (t, xoff, yoff) == (2, 0.0, 0.0)   # ScatterData, no origin needed
    assert _vec(m, 0) == [0.0, 1.0, 2.0]
    assert _vec(m, 2) == [1.0, 2.5, 4.0]
    # Cleared: the next buffer omits the color values.
    s.set_color_values(None)
    s.set_data([0.0, 1.0], [3.0, 4.0])
    xoff, yoff, t, m = read_series(_decode(sess.requests[3][1])[2])
    assert _vec(m, 2) is None
    # Stale length: dropped as well.
    s.set_color_values([9.0])
    s.set_data([0.0, 1.0, 2.0], [3.0, 4.0, 5.0])
    xoff, yoff, t, m = read_series(_decode(sess.requests[5][1])[2])
    assert _vec(m, 2) is None


def test_chunking_past_chunk_size(monkeypatch):
    monkeypatch.setattr(P, "CHUNK_SIZE", 64)
    sess = _FakeSession()
    s = Series(sess, 7, 1, "line")
    s.set_data(np.arange(200), np.arange(200))
    assert sess.requests and all(t == P.REQ_SET_SAMPLES for t, _ in sess.requests)
    msgs = [_decode(p) for _, p in sess.requests]
    assert len(msgs) > 2
    assert [m[3] for m in msgs] == list(range(len(msgs)))   # chunk_index in order
    assert {m[4] for m in msgs} == {len(msgs)}              # chunk_count
    total = sum(len(m[2]) for m in msgs)
    assert {m[5] for m in msgs} == {total}                  # total_size
    assert all(len(m[2]) == 64 for m in msgs[:-1])
    joined = b"".join(m[2] for m in msgs)
    assert len(joined) == total
    xoff, yoff, t, m = read_series(joined)
    assert (t, xoff, yoff) == (1, 0.0, 0.0)
    assert _vec(m, 0) == [float(i) for i in range(200)]


@pytest.mark.parametrize("series_type", ["line", "scatter"])
def test_append_into_empty_series_sends_origin_samples(series_type):
    sess = _FakeSession()
    s = Series(sess, 7, 0, series_type)
    s.append([1.7e9, 1.7e9 + 1.0], [10.0, 11.0])
    assert [t for t, _ in sess.requests] == [P.REQ_SET_SAMPLES, P.REQ_APPEND_DATA]
    xoff, yoff, t, m = read_series(_decode(sess.requests[0][1])[2])
    assert t == (2 if series_type == "scatter" else 1)
    assert _vec(m, 0) == [] and _vec(m, 1) == []
    assert xoff == pytest.approx(1.7e9)   # stream origin: first x >= 1000
    assert yoff == 0.0                    # 10 < 1000
    assert s._origin == (1.7e9, 0.0)


def test_surface_meshgrid_converted_to_grids():
    sess = _FakeSession()
    s = Series(sess, 7, 0, "surface")
    xg, yg = [1.0, 2.0, 3.0, 4.0], [10.0, 20.0, 30.0]   # 3 rows x 4 cols
    X, Y = np.meshgrid(xg, yg)
    Z = np.arange(12).reshape(3, 4)
    s.set_data_xyz(X.ravel(), Y.ravel(), Z.ravel())
    assert [t for t, _ in sess.requests] == [P.REQ_SET_SAMPLES]
    xoff, yoff, t, m = read_series(_decode(sess.requests[0][1])[2])
    assert (t, xoff, yoff) == (15, 0.0, 0.0)            # SurfaceData
    assert _vec(m, 0) == xg                             # x_grid: 4 cols
    assert _vec(m, 1) == yg                             # y_grid: 3 rows
    assert _vec(m, 2) == [float(v) for v in range(12)]  # z, row-major


def test_surface_list_input_matches(monkeypatch):
    from spectra import _series

    monkeypatch.setattr(_series, "_numpy", lambda: None)  # pure-Python path
    sess = _FakeSession()
    s = Series(sess, 7, 0, "surface")
    xg, yg = [1.0, 2.0, 3.0, 4.0], [10.0, 20.0, 30.0]
    X, Y = np.meshgrid(xg, yg)
    Z = np.arange(12).reshape(3, 4)
    s.set_data_xyz(X.ravel().tolist(), Y.ravel().tolist(), Z.ravel().tolist())
    xoff, yoff, t, m = read_series(_decode(sess.requests[0][1])[2])
    assert t == 15
    assert _vec(m, 0) == xg
    assert _vec(m, 1) == yg
    assert _vec(m, 2) == [float(v) for v in range(12)]


def test_mesh_of_a_curved_grid_without_numpy(monkeypatch):
    from spectra import _series

    x, y, z = [0.0, 1.0, 1.0, 2.0, 2.0, 3.0], [0.0, 0.0, 1.0, 1.0, 2.0, float("nan")], [5.0] * 6
    with_numpy = read_series(_series._surface_mesh(x, y, z, 3, 2))[3]
    monkeypatch.setattr(_series, "_numpy", lambda: None)
    xoff, yoff, t, m = read_series(_series._surface_mesh(x, y, z, 3, 2))
    assert t == 16                                      # MeshData
    assert _vec(m, 0)[6:12] == [1.0, 0.0, 5.0, 0.0, 0.0, 0.0]
    # The face with the NaN corner is left out.
    o = m.Offset(6)
    count, start = m.VectorLen(o), m.Vector(o)
    indices = [m.Get(flatbuffers.number_types.Uint32Flags, start + 4 * i) for i in range(count)]
    assert indices == [0, 2, 1, 1, 2, 3]
    assert with_numpy.VectorLen(with_numpy.Offset(6)) == 6


def test_line3d_and_scatter3d_send_their_tables_a_mesh_refuses_points():
    sess = _FakeSession()
    s = Series(sess, 7, 0, "line3d")
    with pytest.raises(ValueError, match="x and y must have same length"):
        s.set_data_xyz([0.0, 1.0, 2.0, 3.0], [3.0, 4.0, 5.0], [6.0, 7.0, 8.0])
    assert sess.requests == []
    s.set_data_xyz([0.0, 1.0, 2.0], [3.0, 4.0, 5.0], [6.0, 7.0, 8.0])
    assert [t for t, _ in sess.requests] == [P.REQ_SET_SAMPLES]
    xoff, yoff, t, m = read_series(_decode(sess.requests[0][1])[2])
    assert t == 13                                     # Line3DData
    assert _vec(m, 0) == [0.0, 1.0, 2.0]
    assert _vec(m, 1) == [3.0, 4.0, 5.0]
    assert _vec(m, 2) == [6.0, 7.0, 8.0]

    sess2 = _FakeSession()
    Series(sess2, 7, 1, "scatter3d").set_data_xyz([0.0, 1.0], [2.0, 3.0], [4.0, 5.0])
    xoff, yoff, t, m = read_series(_decode(sess2.requests[0][1])[2])
    assert t == 14                                     # Scatter3DData
    assert _vec(m, 0) == [0.0, 1.0]

    # A "mesh" is a MeshSeries in the backend: points give no triangles.
    sess3 = _FakeSession()
    with pytest.raises(TypeError):
        Series(sess3, 7, 2, "mesh").set_data_xyz([0.0, 1.0], [2.0, 3.0], [4.0, 5.0])
    assert sess3.requests == []

@pytest.mark.parametrize("values", [
    [0.0, 1.5, -2.25, 3.0],
    [1.7e9, 1.7e9 + 0.5, 1.7e9 + 1.0, 1.7e9 + 128.0],
    [float("nan"), 1.0, float("inf"), 2.0],
    [float("nan")] * 4,
    [5.0] * 4,
])
@pytest.mark.parametrize("kind", ["line", "scatter"])
def test_set_data_sends_float32_arrays_like_their_float64_values(values, kind):
    """float32 arrays take a path without conversions; the message is the same."""
    def sent(arr):
        sess = _FakeSession()
        Series(sess, 7, 2, kind).set_data(np.arange(4, dtype=arr.dtype), arr)
        return sess.requests

    narrow = np.array(values, dtype=np.float32)
    assert sent(narrow) == sent(narrow.astype(np.float64))

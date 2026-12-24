"""Round trips through spectra._samples and the REQ_SET_SAMPLES codec.

The SeriesData buffers are read back with flatbuffers' low-level reader:
a field at slot i lives at vtable offset 4 + 2 * slot; vectors and tables
resolve through Table.Vector / Table.Indirect.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import flatbuffers  # noqa: E402
import flatbuffers.encode  # noqa: E402
import flatbuffers.number_types as _nt  # noqa: E402
import flatbuffers.packer  # noqa: E402  (encode.Get needs flatbuffers.packer.*)
import flatbuffers.table  # noqa: E402
import numpy as np  # noqa: E402

from spectra import _codec_fb, _samples  # noqa: E402
from spectra._fb_generated.spectra.ipc.fb.ReqSetSamplesPayload import (  # noqa: E402
    ReqSetSamplesPayload,
)


def _root(buf: bytes) -> flatbuffers.table.Table:
    return flatbuffers.table.Table(buf, flatbuffers.encode.Get(flatbuffers.packer.uoffset, buf, 0))


def _field(tab, slot: int) -> int:
    """The vtable offset of the field at slot i."""
    return tab.Offset(4 + 2 * slot)


def _scalar(tab, slot: int, flags):
    """A scalar at slot i; 0 when absent."""
    o = _field(tab, slot)
    return tab.Get(flags, o + tab.Pos) if o else 0


def _vec(tab, slot: int):
    """A [float] vector at slot i as a list of floats; None when absent."""
    o = _field(tab, slot)
    if o == 0:
        return None
    start = tab.Vector(o)
    return [tab.Get(_nt.Float32Flags, start + 4 * i) for i in range(tab.VectorLen(o))]


def _vec64(tab, slot: int):
    """A [double] vector at slot i as a NumPy array; None when absent."""
    o = _field(tab, slot)
    if o == 0:
        return None
    return np.frombuffer(tab.Bytes, "<f8", tab.VectorLen(o), tab.Vector(o))


def _tables(tab, slot: int):
    """A [table] vector at slot i as a list of Tables; None when absent."""
    o = _field(tab, slot)
    if o == 0:
        return None
    start = tab.Vector(o)
    return [flatbuffers.table.Table(tab.Bytes, tab.Indirect(start + 4 * i))
            for i in range(tab.VectorLen(o))]


def _series(buf: bytes):
    """(x_offset, y_offset, union type, member table) of a SeriesData buffer."""
    tab = _root(buf)
    return (_scalar(tab, 0, _nt.Float64Flags), _scalar(tab, 1, _nt.Float64Flags),
            _scalar(tab, 2, _nt.Uint8Flags),
            flatbuffers.table.Table(tab.Bytes, tab.Indirect(_field(tab, 3) + tab.Pos)))


def test_line():
    xoff, yoff, t, m = _series(_samples.line([1.0, 2.0], [3.0, 4.0],
                                             x_offset=100.0, y_offset=-2.5))
    assert (xoff, yoff, t) == (100.0, -2.5, 1)
    assert _vec(m, 0) == [1.0, 2.0]
    assert _vec(m, 1) == [3.0, 4.0]


def test_doubles_only_where_float32_rounds():
    _, _, _, m = _series(_samples.line([0.1, 2.0], [0.5, float("nan")]))
    assert _vec(m, 0) is None and _vec64(m, 2).tolist() == [0.1, 2.0]
    assert len(_vec(m, 1)) == 2 and _vec64(m, 3) is None
    _, _, _, m = _series(_samples.scatter([1.0, 2.0], [0.1, 0.2], color_values=[0.1, 0.2]))
    assert _vec(m, 0) == [1.0, 2.0] and _vec64(m, 3) is None
    assert _vec(m, 1) is None and _vec64(m, 4).tolist() == [0.1, 0.2]
    assert len(_vec(m, 2)) == 2                         # colour values stay float32


def test_bar():
    xoff, yoff, t, m = _series(_samples.bar([0.0, 1.0], [5.0, 6.0]))
    assert (xoff, yoff, t) == (0.0, 0.0, 10)
    assert _vec(m, 0) == [0.0, 1.0]
    assert _vec(m, 1) == [5.0, 6.0]


def test_box():
    boxes = [
        {"position": 1.0, "median": 2.0, "q1": 1.5, "q3": 2.5,
         "whisker_low": 0.5, "whisker_high": 3.5, "outliers": [4.0, 5.0], "count": 10},
        {"position": 2.0, "median": 3.0, "q1": 2.5, "q3": 3.5,
         "whisker_low": 2.0, "whisker_high": 4.0, "outliers": [], "count": 0},
    ]
    xoff, yoff, t, m = _series(_samples.box(boxes))
    assert (xoff, yoff, t) == (0.0, 0.0, 7)
    stats = _tables(m, 0)
    assert len(stats) == 2
    for b, st in zip(boxes, stats):
        scalars = [_scalar(st, s, _nt.Float32Flags) for s in range(6)]
        assert scalars == [b["position"], b["median"], b["q1"], b["q3"],
                           b["whisker_low"], b["whisker_high"]]
        assert _scalar(st, 7, _nt.Uint32Flags) == b["count"]
    assert _vec(stats[0], 6) == [4.0, 5.0]
    assert _vec(stats[1], 6) == []


def test_violin():
    violins = [(0.5, [1.0, 2.0, 3.0]), (1.5, [4.0, 5.0])]
    xoff, yoff, t, m = _series(_samples.violin(violins))
    assert (xoff, yoff, t) == (0.0, 0.0, 8)
    items = _tables(m, 0)
    assert len(items) == 2
    for (position, values), v in zip(violins, items):
        assert _scalar(v, 0, _nt.Float32Flags) == position
        assert _vec(v, 1) == values


def test_image():
    values = [[1.0, 2.0, 3.0], [4.0, 5.0, 6.0], [7.0, 8.0, 9.0], [10.0, 11.0, 12.0]]
    xoff, yoff, t, m = _series(_samples.image(2, 2, 3, values))
    assert (xoff, yoff, t) == (0.0, 0.0, 4)
    assert _scalar(m, 0, _nt.Uint32Flags) == 2
    assert _scalar(m, 1, _nt.Uint32Flags) == 2
    assert _scalar(m, 2, _nt.Uint8Flags) == 3
    assert _vec(m, 3) == [float(v) for row in values for v in row]


def test_contour():
    z = [[1.0, 2.0], [3.0, 4.0]]
    xoff, yoff, t, m = _series(_samples.contour(2, 2, z))
    assert (xoff, yoff, t) == (0.0, 0.0, 5)
    assert _scalar(m, 0, _nt.Uint32Flags) == 2
    assert _scalar(m, 1, _nt.Uint32Flags) == 2
    assert _vec(m, 2) == [1.0, 2.0, 3.0, 4.0]
    assert _vec(m, 3) is None
    assert _vec(m, 4) is None
    xoff, yoff, t, m = _series(_samples.contour(2, 2, z,
                                                x_coords=[10.0, 20.0],
                                                y_coords=[30.0, 40.0]))
    assert (xoff, yoff, t) == (0.0, 0.0, 5)
    assert _vec(m, 3) == [10.0, 20.0]
    assert _vec(m, 4) == [30.0, 40.0]


def test_surface():
    z = np.array([[1.0, 2.0], [3.0, 4.0]])
    xoff, yoff, t, m = _series(_samples.surface([0.0, 1.0], [0.0, 1.0], z))
    assert (xoff, yoff, t) == (0.0, 0.0, 15)
    assert _vec(m, 0) == [0.0, 1.0]
    assert _vec(m, 1) == [0.0, 1.0]
    assert _vec(m, 2) == [1.0, 2.0, 3.0, 4.0]


def test_3d_doubles():
    """Floats for every backend, and doubles beside those that floats round."""
    x, y, z = [0.5, 1.0], [5250000.01, 5250000.02], [0.1, 0.2]
    for writer, first64 in ((_samples.line3d, 3), (_samples.scatter3d, 5)):
        for conv in (list, np.array):
            _, _, _, m = _series(writer(conv(x), conv(y), conv(z)))
            assert _vec(m, 0) == x and _vec(m, 1) == _f32(y) and _vec(m, 2) == _f32(z)
            assert _vec64(m, first64) is None
            assert _vec64(m, first64 + 1).tolist() == y
            assert _vec64(m, first64 + 2).tolist() == z
    _, _, _, m = _series(_samples.surface(x, y, np.array([[0.1, 0.2], [0.3, 0.4]])))
    assert _vec64(m, 3) is None
    assert _vec64(m, 4).tolist() == y
    assert _vec64(m, 5).tolist() == [0.1, 0.2, 0.3, 0.4]


def _f32(values):
    return [float(np.float32(v)) for v in values]


def test_auto_levels():
    assert _samples.auto_levels(0.0, 1.0, 5, True) == _f32([0.0, 0.2, 0.4, 0.6, 0.8, 1.0])
    assert _samples.auto_levels(0.0, 10.0, 4, False) == _f32([2.5, 5.0, 7.5])
    assert _samples.auto_levels(3.0, 3.0, 5, True) == _f32([2.5, 3.5])
    assert _samples.auto_levels(float("nan"), 1.0, 5, True) == []


def _all_writers():
    """Buffers of every writer from plain lists (2-D as nested lists)."""
    return [
        _samples.line([1.0, 2.5], [3.0, 1e39], 1e9, -2.0),
        _samples.scatter([0.1, 0.2], [0.3, 0.4], color_values=[0.5, -1e40]),
        _samples.line3d([0.0], [1.0], [2.0]),
        _samples.scatter3d([0.0, 1.0], [1.0, 0.0], [0.5, 0.5]),
        _samples.surface([0.0, 1.0], [0.0, 1.0], [[1.0, 2.0], [3.0, 4.0]]),
        _samples.line3d([0.1], [5250000.01], [2.0]),
        _samples.bar([1.0], [2.0]),
        _samples.histogram([0.1, 0.7, 0.7]),
        _samples.band([0.0, 1.0], [0.0, 0.1], [1.0, 1.1]),
        _samples.stem([0.0], [1.0]),
        _samples.image(2, 2, 1, [[0.1, 0.2], [0.3, 0.4]]),
        _samples.contour(2, 2, [1.0, 2.0, 3.0, 4.0], [0.0, 1.0], [0.0, 3.0]),
        _samples.auto_levels(0.1, 0.7, 5, True),
        _samples.auto_levels(1e39, 1e39, 5, True),
    ]


def test_writers_without_numpy(monkeypatch):
    """NumPy is optional: without it the writers give the same bytes."""
    with_numpy = _all_writers()
    monkeypatch.setitem(sys.modules, "numpy", None)   # `import numpy` raises
    assert _all_writers() == with_numpy


def test_encode_req_set_samples_roundtrip():
    buf = _samples.line([1.0, 2.0], [3.0, 4.0])
    payload = _codec_fb.encode_fb_req_set_samples(7, 2, buf, 1, 3, 99)
    root = ReqSetSamplesPayload.GetRootAs(bytearray(_codec_fb._strip(payload)), 0)
    assert root.FigureId() == 7
    assert root.SeriesIndex() == 2
    assert root.ChunkIndex() == 1
    assert root.ChunkCount() == 3
    assert root.TotalSize() == 99
    assert root.SamplesLength() == len(buf)
    assert bytes(root.Samples(j) for j in range(root.SamplesLength())) == buf
    payload = _codec_fb.encode_fb_req_set_samples(1, 0, buf)
    root = ReqSetSamplesPayload.GetRootAs(bytearray(_codec_fb._strip(payload)), 0)
    assert (root.ChunkIndex(), root.ChunkCount(), root.TotalSize()) == (0, 1, 0)


def test_builder_room_follows_the_dtype_and_stays_below_the_limit():
    from spectra import _samples

    class Huge:   # its size only, no memory
        nbytes = 3 << 30

        def __len__(self):
            return 3 << 27

    f32 = np.zeros(1000, np.float32)
    assert len(_samples._builder(f32, f32).Bytes) == 256 + 8000
    assert len(_samples._builder(f32.astype(np.float64), None).Bytes) == 256 + 8000
    assert len(_samples._builder([1.0, 2.0], []).Bytes) == 256 + 16
    seen = []
    real, _samples.flatbuffers.Builder = _samples.flatbuffers.Builder, None
    try:
        class Fake:
            MAX_BUFFER_SIZE = real.MAX_BUFFER_SIZE

            def __init__(self, size):
                seen.append(size)
        _samples.flatbuffers.Builder = Fake
        _samples._builder(Huge())
    finally:
        _samples.flatbuffers.Builder = real
    assert seen == [1 << 30]
